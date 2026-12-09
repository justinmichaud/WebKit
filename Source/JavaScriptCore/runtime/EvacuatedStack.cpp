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
#include "EvacuatedStack.h"

#if ENABLE(WEBASSEMBLY)

#include "CallFrame.h"
#include "JSCConfig.h"

#include <wtf/RawPointer.h>

extern "C" void* SYSV_ABI getSentinelFrameReturnPC(const void* signatureSP);

namespace JSC {

static constexpr bool verbose = false;

std::unique_ptr<EvacuatedStackSlice> EvacuatedStackSlice::create(std::span<Register> stackSpan)
{
    ASSERT(stackSpan.size() > CallerFrameAndPC::sizeInRegisters);
    ASSERT(isStackAligned(stackSpan.data()));
    ASSERT(isMultipleOf(stackAlignmentRegisters(), stackSpan.size()));
    auto slice = std::unique_ptr<EvacuatedStackSlice> {
        new (NotNull, fastMalloc(Base::allocationSize(stackSpan.size()))) EvacuatedStackSlice(stackSpan)
    };
    return slice;
}

WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN

EvacuatedStackSlice::EvacuatedStackSlice(std::span<Register> stackSpan)
    : Base(stackSpan.size())
    , m_originalBase(stackSpan.data())
{
    memcpySpan(slots(), stackSpan);
}

CallFrame* EvacuatedStackSlice::implant(Register* base, CallFrame* lastFrame)
{
    ASSERT(isStackAligned(lastFrame));

    // Copy the captured stack data onto the new stack.
    memcpySpan(std::span<Register>(base, size()), slots());

    dataLogLnIf(verbose, "Implanting stack onto new location, the new base of the slice is ", RawPointer(base), " until ", RawPointer(base + size()));
    dataLogLnIf(verbose, "We return to ", RawPointer(entryPC()), " to resume execution.");

    // Walk all frames on the new stack, link each to its relocated caller, and re-sign the
    // return PC signatures. The first frame visited is at the lowest stack address (the
    // Suspending frame record, which is not itself executed); we stop at the frame whose
    // caller is outside the slice (the JSToWasm frame), which is linked to 'lastFrame'.
    const Register* originalEnd = m_originalBase + size();
    SUPPRESS_MEMORY_UNSAFE_CAST // cast validity is guaranteed by stack construction
    auto* frameRecord = reinterpret_cast<CallerFrameAndPC*>(base);
    CallFrame* bottommostFrame = nullptr;
    while (true) {
        auto* originalCaller = reinterpret_cast<const Register*>(frameRecord->callerFrame);
        if (originalCaller < m_originalBase || originalCaller >= originalEnd) {
            frameRecord->callerFrame = lastFrame;
            frameRecord->returnPC = getSentinelFrameReturnPC(frameRecord + 1);
            break;
        }
        ASSERT(isStackAligned(originalCaller));
        auto* originalRecord = reinterpret_cast<const CallerFrameAndPC*>(m_originalBase + (reinterpret_cast<Register*>(frameRecord) - base));
        auto* newCaller = base + (originalCaller - m_originalBase);
        ASSERT(newCaller > reinterpret_cast<Register*>(frameRecord));
        frameRecord->callerFrame = static_cast<CallFrame*>(static_cast<void*>(newCaller));
        if (frameRecord != reinterpret_cast<CallerFrameAndPC*>(base)) {
            // The Suspending frame record does not need to be re-signed: the entry PC is
            // re-signed by the caller for the return frame.
            frameRecord->returnPC = relocateReturnPC(frameRecord->returnPC, originalRecord + 1, frameRecord + 1);
        } else
            bottommostFrame = frameRecord->callerFrame;
        SUPPRESS_MEMORY_UNSAFE_CAST
        frameRecord = reinterpret_cast<CallerFrameAndPC*>(newCaller);
    }

    ASSERT(bottommostFrame);
    return bottommostFrame;
}

void EvacuatedStackSlice::dump(PrintStream& out) const
{
    out.print("EvacuatedStackSlice{ size: ", size());
    out.print(", originalBase=", RawPointer(m_originalBase));
    out.print(", entryPC=", RawPointer(entryPC()), " }");
}

/*
    Slicing Strategies Overview

    Before slicing (always initiated by a Suspending function), the stack is in one of the
    following configurations, as indicated by the value of JSPIContext::purpose of
    vmTopJSPIContext (Promising vs Completing). There is always one or more Wasm frames
    (IPInt, BBQ, or OMG) between JSToWasm and WasmToJS frames. The position of
    JSPIContext::limitFrame is indicated by an arrow. Higher addresses/older calls are on
    top.

    Promising stack configuration:

    ->  Promising
        VM entry frame  <- VM.topEntryFrame
        JSToWasm
        Wasm +
        WasmToJS
        Suspending

    Completing stack configuration:

    The JSToWasm frame is shown in brackets to indicate that it may or may not be present,
    depending on whether the slice is from the (logical) bottom of the original stack or
    not. WasmToJS frame is always present because slicing is always initiated by a
    Suspending function, reached by Wasm via a WasmToJSFrame.

    ->  PinballHandlerFulfillFunction
        Sentinel                      <- VM.topEntryFrame
        [JSToWasm]
        Wasm +
        WasmToJS
        Suspending
*/

} // namespace JSC

#endif // ENABLE(WEBASSEMBLY)
