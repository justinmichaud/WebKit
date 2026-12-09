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

#pragma once

#if ENABLE(WEBASSEMBLY)

#include <JavaScriptCore/CallFrame.h>
#include <JavaScriptCore/ExecutableAllocator.h>
#include <JavaScriptCore/JSGlobalObject.h>
#include <JavaScriptCore/Options.h>
#include <JavaScriptCore/Register.h>
#include <JavaScriptCore/VMEntryRecord.h>
#include <JavaScriptCore/WasmCompilationMode.h>

#include <wtf/TrailingArray.h>
#include <wtf/Vector.h>

namespace JSC {

// TERMINOLOGY: 'top' and 'bottom' are ambiguous terms when stacks are involved. To agree
// with the VM naming convention, we use these terms in the physical (memory address)
// sense, so the 'bottom' frame is the most recently executed one (top of the call stack).

// A fragment of the main execution stack copied to the heap as a unit. A slice
// includes three or more frames (it must include JSToWasm/WasmToJS). The first two slots
// are the frame record of the Suspending frame; the remaining frame records are found by
// following the caller frame chain from there. In addition to the actual copied stack
// data, it carries the original stack address of the data, which allows us to implant the
// slice back onto the execution stack and kick off the execution of the bottom frame.
class EvacuatedStackSlice final : public TrailingArray<EvacuatedStackSlice, Register> {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(EvacuatedStackSlice);
    friend class LLIntOffsetsExtractor;
public:
    using Base = TrailingArray<EvacuatedStackSlice, Register>;

    // 'stackSpan' must begin with the frame record of the Suspending frame.
    static std::unique_ptr<EvacuatedStackSlice> create(std::span<Register> stackSpan);

    std::span<Register> slots();

    // Copy the stack data captured by this instance to the memory location identified by
    // 'base' and prepare it for execution by relocating all internal pointers. Link the
    // top frame to return to the specified 'previousFrame' (running _exit_implanted_slice
    // function implemented in InPlaceInterpreter.asm). Returns the bottommost implanted frame
    // (the WasmToJS frame), which the entry PC returns into.
    CallFrame* implant(Register* base, CallFrame* previousFrame);

    // The PC to return to to enter the bottom frame of the slice, i.e. the return PC of the
    // Suspending frame. On ARM64E, it is signed with entryPCDiscriminator().
    const void* entryPC() const { return entryFrameRecord().returnPC; }
    const void* entryPCDiscriminator() const;

    void dump(PrintStream& out) const;

private:
    EvacuatedStackSlice(std::span<Register> stackSpan);

    const CallerFrameAndPC& entryFrameRecord() const;

    // The stack address the slots were copied from. Caller frame pointers and return PC
    // signatures in the slots are still relative to this address.
    const Register* m_originalBase;
};

WTF_ALLOW_UNSAFE_BUFFER_USAGE_BEGIN

inline std::span<Register> EvacuatedStackSlice::slots()
{
    return { &first(), size() };
}

inline const CallerFrameAndPC& EvacuatedStackSlice::entryFrameRecord() const
{
    SUPPRESS_MEMORY_UNSAFE_CAST // the slice begins with the Suspending frame record by construction
    return *reinterpret_cast<const CallerFrameAndPC*>(&first());
}

inline const void* EvacuatedStackSlice::entryPCDiscriminator() const
{
    SUPPRESS_MEMORY_UNSAFE_CAST
    return reinterpret_cast<const CallerFrameAndPC*>(m_originalBase) + 1;
}

WTF_ALLOW_UNSAFE_BUFFER_USAGE_END

extern "C" void* SYSV_ABI relocateJITReturnPC(const void* codePtr, const void* oldSignatureSP, const void* newSignatureSP);

ALWAYS_INLINE void* relocateReturnPC(void* returnPC, const void* originalDiscriminator, const void* newDiscriminator)
{
#if CPU(ARM64E)
    if (Options::useJITCage() && isJITPC(removeCodePtrTag(returnPC)))
        return relocateJITReturnPC(returnPC, originalDiscriminator, newDiscriminator);
    return ptrauth_auth_and_resign(returnPC, ptrauth_key_asib, originalDiscriminator, ptrauth_key_asib, newDiscriminator);
#else
    UNUSED_PARAM(originalDiscriminator);
    UNUSED_PARAM(newDiscriminator);
    return returnPC;
#endif
}

} // namespace JSC

#endif // ENABLE(WEBASSEMBLY)
