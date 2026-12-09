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
#include "WebAssemblyPromising.h"

#if ENABLE(WEBASSEMBLY)

#include "ArgList.h"
#include "ExceptionHelpers.h"
#include "JSFunctionWithFields.h"
#include "JSObjectInlines.h"
#include "JSPIContextInlines.h"
#include "JSPromise.h"
#include "CallFrameInlines.h"
#include "PinballHandlerContext.h"
#include "StackAlignment.h"
#include "WebAssemblyFunction.h"

namespace JSC {

extern "C" JSC_DECLARE_HOST_FUNCTION(enterWebAssemblyPromisingFunction);

extern "C" uintptr_t SYSV_ABI webAssemblyPromisingInitContext(JSGlobalObject*, CallFrame*, PinballHandlerContext*) REFERENCED_FROM_ASM WTF_INTERNAL;
extern "C" void* SYSV_ABI webAssemblyPromisingPrepareCall(PinballHandlerContext*, Register*) REFERENCED_FROM_ASM WTF_INTERNAL;
extern "C" EncodedJSValue SYSV_ABI webAssemblyPromisingFinish(PinballHandlerContext*) REFERENCED_FROM_ASM WTF_INTERNAL;

// This implements the logic invoked when a function produced by the expression
// 'WebAssembly.promising(wrappedFunction)' is called. The entry point is the offlineasm function
// 'enterWebAssemblyPromisingFunction', which works like the pinball handlers: it saves the callee
// saves, calls the wrapped function from a sentinel frame, and restores them. If the Wasm code
// suspends, it teleports out of the JSToWasm frame into the sentinel frame without restoring
// callee saves.

static JSObject* wrappedFunction(JSFunctionWithFields* promisingFunction)
{
    return uncheckedDowncast<JSObject>(promisingFunction->getField(JSFunctionWithFields::Field::WebAssemblyPromisingWrappedFunction));
}

// Returns non-zero if the wrapped function should be called from the sentinel frame, or zero if
// this function already called it and stored the result in context->arguments[0].
uintptr_t webAssemblyPromisingInitContext(JSGlobalObject* globalObject, CallFrame* callFrame, PinballHandlerContext* context)
{
    VM& vm = globalObject->vm();
    JSPromise* resultPromise = JSPromise::create(vm, globalObject->promiseStructure());
    JSObject* function = wrappedFunction(uncheckedDowncast<JSFunctionWithFields>(callFrame->jsCallee()));

    if (is<WebAssemblyFunction>(function) && !vm.disallowVMEntryCount) [[likely]] {
        size_t frameSize = CallFrame::headerSizeInRegisters + roundArgumentCountToAlignFrame(callFrame->argumentCountIncludingThis());
        new (context) PinballHandlerContext(globalObject, callFrame, resultPromise, frameSize * sizeof(Register));
        return 1;
    }

    // A re-exported JS function (WebAssemblyWrapperFunction) runs JS code before any Wasm code,
    // so it can't suspend; call it the ordinary way. The same goes when VM entry is disallowed,
    // which call() reports.
    new (context) PinballHandlerContext(globalObject, callFrame, resultPromise, 0);
    auto scope = DECLARE_THROW_SCOPE(vm);
    MarkedArgumentBuffer args;
    for (unsigned i = 0; i < callFrame->argumentCount(); ++i)
        args.append(callFrame->uncheckedArgument(i));
    if (args.hasOverflowed()) [[unlikely]] {
        throwOutOfMemoryError(globalObject, scope);
        return 0;
    }
    auto callData = JSC::getCallData(function);
    ASSERT(callData.type != CallData::Type::None);
    context->arguments[0] = JSValue::encode(call(globalObject, function, callData, jsUndefined(), args));
    RETURN_IF_EXCEPTION(scope, 0);
    return 0;
}

// Called from the sentinel frame, with the stack allocated for the wrapped function's call frame
// at base. Fills in the frame like vmEntryToJavaScript does with the ProtoCallFrame made by
// callWebAssemblyFunction() (except that |this| is undefined), and returns the entry point to call.
void* webAssemblyPromisingPrepareCall(PinballHandlerContext* context, Register* base)
{
    ASSERT(context->magic == PinballHandlerContext::expectedMagic);

    VM& vm = *context->vm;
    CallFrame* callFrame = context->jspiContext.limitFrame;
    auto* wasmFunction = uncheckedDowncast<WebAssemblyFunction>(wrappedFunction(context->handler));
    unsigned argumentCount = callFrame->argumentCount();
    unsigned paddedArgumentCount = context->sliceByteSize / sizeof(Register) - CallFrame::headerSizeInRegisters - 1;
    ASSERT(paddedArgumentCount >= argumentCount);

    SUPPRESS_MEMORY_UNSAFE_CAST // base is the stack space for the call frame
    CallFrame* calleeFrame = reinterpret_cast<CallFrame*>(base);
    WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN
    base[static_cast<int>(CallFrameSlot::codeBlock)] = wasmFunction->instance();
    base[static_cast<int>(CallFrameSlot::argumentCountIncludingThis)] = Register();
    WTF_ALLOW_UNSAFE_BUFFER_USAGE_END
    calleeFrame->setCallee(wasmFunction);
    calleeFrame->setArgumentCountIncludingThis(argumentCount + 1);
    calleeFrame->setThisValue(jsUndefined());
    for (unsigned i = 0; i < argumentCount; ++i)
        calleeFrame->setArgument(i, callFrame->uncheckedArgument(i));
    for (unsigned i = argumentCount; i < paddedArgumentCount; ++i)
        calleeFrame->setArgument(i, jsUndefined());

    vm.topCallFrame = calleeFrame;
    vm.didEnterVM = true;
    return retagCodePtr<WasmEntryPtrTag, JSEntryPtrTag>(wasmFunction->jsToWasm(ArityCheckMode::MustCheckArity).taggedPtr());
}

// Settles the result promise unless the call suspended, and returns it.
EncodedJSValue webAssemblyPromisingFinish(PinballHandlerContext* context)
{
    ASSERT(context->magic == PinballHandlerContext::expectedMagic);

    VM& vm = *context->vm;
    auto scope = DECLARE_THROW_SCOPE(vm);
    JSGlobalObject* globalObject = context->globalObject;
    JSPromise* resultPromise = context->jspiContext.resultPromise;
    bool suspended = !!context->jspiContext.completion;
    bool stackOverflowDetected = !!context->stackOverflowDetected;
    JSValue result = JSValue::decode(context->arguments[0]);

    context->jspiContext.deactivate(vm);
    context->~PinballHandlerContext(); // context is in asm caller frame data, we destruct it from here

    if (stackOverflowDetected) [[unlikely]]
        resultPromise->reject(vm, createStackOverflowError(globalObject));
    else if (scope.exception()) [[unlikely]] {
        // An exception was thrown in wasm code
        JSValue exceptionValue = scope.exception()->value();
        TRY_CLEAR_EXCEPTION(scope, { });
        resultPromise->reject(vm, exceptionValue);
    } else if (!suspended) [[likely]] {
        // The call returned without suspending, result is the returned value
        resultPromise->resolve(globalObject, vm, result);
    }
    // If none of the the above conditions are true, the call was suspended
    // and all the promises involved are fully hooked up to do the right thing.

    scope.release();
    return JSValue::encode(resultPromise);
}

JSFunctionWithFields* createWebAssemblyPromisingFunction(VM& vm, JSGlobalObject* globalObject, JSFunction* wrappedFunction)
{
    const String name = "WebAssembly.promising"_s;
    constexpr unsigned length = 1;
    NativeExecutable* executable = vm.getHostFunction(enterWebAssemblyPromisingFunction, ImplementationVisibility::Private, NoIntrinsic, callHostFunctionAsConstructor, nullptr, length, name);
    JSFunctionWithFields* function = JSFunctionWithFields::create(vm, globalObject, executable);
    function->setField(vm, JSFunctionWithFields::Field::WebAssemblyPromisingWrappedFunction, wrappedFunction);
    return function;
}

} // namespace JSC

#endif
