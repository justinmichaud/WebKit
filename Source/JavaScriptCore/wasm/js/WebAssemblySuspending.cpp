/*
 * Copyright (C) 2025 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebAssemblySuspending.h"

#if ENABLE(WEBASSEMBLY)

#include "ArgList.h"
#include "Debugger.h"
#include "EvacuatedStack.h"
#include "ExceptionHelpers.h"
#include "InterpreterInlines.h"
#include "JSFunctionWithFields.h"
#include "JSObjectInlines.h"
#include "JSPIContext.h"
#include "JSPromise.h"
#include "JSWebAssemblySuspendError.h"
#include "NativeCallee.h"
#include "PinballCompletion.h"
#include "PinballHandlerContext.h"
#include "VMInspector.h"
#include "WasmCallee.h"
#include <wtf/RawPointer.h>

#if ASAN_ENABLED
#include <sanitizer/asan_interface.h>
#endif

namespace JSC {

extern "C" JSC_DECLARE_HOST_FUNCTION(enterWebAssemblySuspendingFunction);
JSC_DECLARE_HOST_FUNCTION(runWebAssemblySuspendingFunction);

static constexpr bool verbose = false;

static std::optional<Wasm::CompilationMode> compilationModeOfCallee(CalleeBits calleeBits)
{
    if (!calleeBits.isNativeCallee())
        return std::nullopt;
    auto* nativeCallee = calleeBits.asNativeCallee();
    if (nativeCallee->category() != NativeCallee::Category::Wasm)
        return std::nullopt;
    return uncheckedDowncast<Wasm::Callee>(nativeCallee)->compilationMode();
}

// Walk the frames between the Suspending frame and the VM entry frame, checking that they are
// all Wasm frames: WasmToJS at the bottom, JSToWasm at the top. Returns the JSToWasm frame, or
// nullptr if there are other (i.e. JS) frames in between.
static CallFrame* findTeleportFrame(VM& vm, CallFrame* suspendingFrame)
{
    EntryFrame* entryFrame = vm.topEntryFrame;
    CallFrame* frame = suspendingFrame->callerFrame();
    if (compilationModeOfCallee(frame->callee()) != Wasm::CompilationMode::WasmToJSMode)
        return nullptr;
    while (true) {
        auto mode = compilationModeOfCallee(frame->callee());
        if (!mode || *mode == Wasm::CompilationMode::WasmBuiltinMode)
            return nullptr;
        bool isJSToWasm = *mode == Wasm::CompilationMode::JSToWasmMode || *mode == Wasm::CompilationMode::JSToWasmICMode;
        if (frame->callerFrameOrEntryFrame() == entryFrame)
            return isJSToWasm ? frame : nullptr;
        // JSToWasm not called from the VM entry means JS code called back into Wasm.
        if (isJSToWasm)
            return nullptr;
        frame = frame->callerFrame();
    }
}

extern "C" void* SYSV_ABI runWebAssemblySuspendingFunction(JSGlobalObject* globalObject, CallFrame* callFrame, CPURegister* originalCalleeSaves) REFERENCED_FROM_ASM WTF_INTERNAL;

// Executes when a function produced by the expression 'new WebAssembly.Suspending(wrappedFunction)'
// is called. The initial entry point is the offlineasm function
// 'enterWebAssemblySuspendingFunction', which calls here. In the entry function we capture the
// original values of callee saves before they've been tampered with by this function's prologue.
// They are saved in the PinballCompletion and later used as the initial state of callee saves for
// running the suspended Wasm frames.
//
// Returns the frame the entry function should return out of (the JSToWasm frame) to skip the
// evacuated frames, or a nullptr for a normal return.

void* runWebAssemblySuspendingFunction(JSGlobalObject* globalObject, CallFrame* callFrame, CPURegister* originalCalleeSaves)
{
    VM& vm = globalObject->vm();

    auto scope = DECLARE_THROW_SCOPE(vm);

    // If the topJSPIContext frame was not the entry frame then there could be interleaved C++ or something else.
    // This does not rule out JS frames between the Wasm frames, because JS and Wasm call each other
    // without a VM entry; findTeleportFrame() checks for those below.
    JSPIContext* context = vm.topJSPIContext;
    if (!context || vmEntryRecord(vm.topEntryFrame)->prevTopCallFrame() != context->limitFrame) {
        throwException(globalObject, scope, createJSWebAssemblySuspendError(globalObject, vm, "Suspending function called outside of a promising() context"_s));
        return { };
    }

    JSObject* callee = callFrame->jsCallee();
    JSFunctionWithFields* self = uncheckedDowncast<JSFunctionWithFields>(callee);
    JSValue wrappedFunction = self->getField(JSFunctionWithFields::Field::WebAssemblySuspendingWrappedFunction);

    MarkedArgumentBuffer args;
    for (unsigned i = 0; i < callFrame->argumentCount(); ++i)
        args.append(callFrame->uncheckedArgument(i));
    if (args.hasOverflowed()) [[unlikely]] {
        throwOutOfMemoryError(globalObject, scope);
        return { };
    }

    auto callData = JSC::getCallData(wrappedFunction);
    if (callData.type == CallData::Type::None) [[unlikely]] {
        throwTypeError(globalObject, scope, "Object is not callable"_s);
        return { };
    }

    JSValue result = call(globalObject, wrappedFunction, callData, jsUndefined(), args);
    RETURN_IF_EXCEPTION(scope, { });

    JSPromise* promise = dynamicDowncast<JSPromise>(result);
    if (!promise) {
        // The spec requires us to suspend even if the wrapped function returned a real value.
        promise = JSPromise::create(vm, globalObject->promiseStructure());
        promise->resolve(globalObject, vm, result);
        RETURN_IF_EXCEPTION(scope, { });
    }

    // Our stack now:
    /*
     * High memory address
     *
     *   enterWebAssemblyPromisingFunction or
     *   pinballHandlerFulfillFunction   <- context->limitFrame
     *     {PinballHandlerContext}
     *   Sentinel frame                  <- vm.topEntryFrame
     *
     *   {VMEntryRecord}
     *   JSToWasm                        <- teleportFrame
     *   Wasm frames...
     *   WasmToJS
     *   Suspending (callFrame, called from WasmToJS)
     *   enterWebAssemblySuspendingFunction
     *   This function
     *
     * Low memory address
     */
    // We evacuate everything from the Suspending frame record up to the VMEntryRecord as a single
    // slice. When this function returns, enterWebAssemblySuspendingFunction returns out of the
    // JSToWasm frame, so execution continues in the sentinel frame as if the Wasm call had
    // returned. The function that created that frame restores its own callee saves, so
    // nothing needs to unwind them through the evacuated frames. When the slice is resumed, it is
    // implanted right below a new sentinel's VMEntryRecord, so its layout relative to the entry
    // record is unchanged, and we return into WasmToJS with the return PC of the Suspending frame.
    CallFrame* teleportFrame = findTeleportFrame(vm, callFrame);
    if (!teleportFrame) {
        throwException(globalObject, scope, createJSWebAssemblySuspendError(globalObject, vm, "JavaScript frames found between WebAssembly.Suspending and WebAssembly.promising"_s));
        return { };
    }

    Register* low = callFrame->registers();
    SUPPRESS_MEMORY_UNSAFE_CAST // the VMEntryRecord is stack memory directly above the JSToWasm frame's arguments
    Register* high = reinterpret_cast<Register*>(vmEntryRecord(vm.topEntryFrame));
    ASSERT(teleportFrame->registers() < high);

    if constexpr (verbose) {
        dataLogLn("Suspending: evacuating ", RawPointer(low), " to ", RawPointer(high), " (", high - low, " slots) with return PC ", RawPointer(callFrame->rawReturnPC()), ", teleporting out of ", RawPointer(teleportFrame));
        // The PinballHandlerContext is allocated right above the sentinel frame record (see _exit_implanted_slice).
        SUPPRESS_MEMORY_UNSAFE_CAST
        auto* handlerContext = reinterpret_cast<PinballHandlerContext*>(reinterpret_cast<Register*>(vm.topEntryFrame) + CallerFrameAndPC::sizeInRegisters);
        dataLogLn("  limit frame ", RawPointer(context->limitFrame), " is a ", context->purpose == JSPIContext::Purpose::Completing ? "pinball handler" : "promising wrapper", ", context ", RawPointer(handlerContext));
#if ASSERT_ENABLED
        dataLogLn("  magic ", RawHex(handlerContext->magic), handlerContext->magic == PinballHandlerContext::expectedMagic ? " (ok)" : " (BAD)");
#endif
        dataLogLn("  pinball ", RawPointer(handlerContext->pinball), ", previous slice bytes ", handlerContext->sliceByteSize, ", handler JSPIContext matches: ", &handlerContext->jspiContext == context);
        VMInspector::dumpStack(&vm, callFrame, 4);
        dataLogLn();
    }

    auto evacuatedStack = EvacuatedStackSlice::create(unsafeMakeSpan(low, high - low));

    // TODO: avoid allocation here, the promising() should pre-allocate room for all of this and we should re-use the fulfil and reject handlers
    auto* pinball = PinballCompletion::create(vm, WTF::move(evacuatedStack), originalCalleeSaves, vm.topJSPIContext->resultPromise);
    vm.topJSPIContext->completion = pinball;

    auto* fulfiller = createPinballCompletionFulfillHandler(vm, globalObject, pinball);
    auto* rejecter = createPinballCompletionRejectHandler(vm, globalObject, pinball);
    promise->performPromiseThen(vm, globalObject, fulfiller, rejecter, jsUndefined());

    return teleportFrame;
}

JSFunctionWithFields* createWebAssemblySuspendingFunction(VM& vm, JSGlobalObject* globalObject, JSObject* wrappedFunction)
{
    const String name = "WebAssembly.Suspending"_s;
    NativeExecutable* executable = vm.getHostFunction(enterWebAssemblySuspendingFunction, ImplementationVisibility::Private, NoIntrinsic, callHostFunctionAsConstructor, nullptr, 0, name);
    JSFunctionWithFields* function = JSFunctionWithFields::create(vm, globalObject, executable);
    function->setField(vm, JSFunctionWithFields::Field::WebAssemblySuspendingWrappedFunction, wrappedFunction);
    return function;
}

}

#endif // ENABLE(WEBASSEMBLY)
