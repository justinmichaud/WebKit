/*
 * Copyright (C) 2026 Igalia S.L. All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#include "CallFrameInlines.h"
#include "CodeBlock.h"
#include "StackVisitor.h"

namespace JSC {

ALWAYS_INLINE StackVisitor::StackVisitor(InlineTag, CallFrame* startFrame, VM& vm, bool skipFirstFrame)
{
    CallFrame* topFrame = nullptr;
    if (startFrame) {
        ASSERT(!vm.topCallFrame || static_cast<void*>(vm.topCallFrame) != vm.topEntryFrame);

        m_frame.m_entryFrame = vm.topEntryFrame;
        topFrame = vm.topCallFrame;
        if (topFrame) {
            m_previousReturnPC = vm.maybeReturnPC;
            if (skipFirstFrame || topFrame->isZombieFrame()) [[unlikely]] {
                m_previousReturnPC = topFrame->rawReturnPC();
                topFrame = topFrame->callerFrame(m_frame.m_entryFrame);
                m_topEntryFrameIsEmpty = (m_frame.m_entryFrame != vm.topEntryFrame);
                if (startFrame == vm.topCallFrame)
                    startFrame = topFrame;
            }
        }
    }
    readFrame(topFrame);

    // Find the frame the caller wants to start unwinding from.
    while (m_frame.callFrame() && m_frame.callFrame() != startFrame)
        gotoNextFrameInline();
}

template <StackVisitor::EmptyEntryFrameAction action, StackVisitorFunctor Functor>
ALWAYS_INLINE void StackVisitor::visitInline(CallFrame* startFrame, VM& vm, NOESCAPE const Functor& functor, bool skipFirstFrame)
{
    StackVisitor visitor(InlineTag::Inline, startFrame, vm, skipFirstFrame);
    if (action == TerminateIfTopEntryFrameIsEmpty && visitor.topEntryFrameIsEmpty())
        return;
    while (visitor->callFrame()) {
        IterationStatus status = functor(visitor);
        if (status != IterationStatus::Continue)
            break;
        visitor.gotoNextFrameInline();
    }
}

ALWAYS_INLINE void StackVisitor::gotoNextFrameInline()
{
    m_frame.m_index++;
#if ENABLE(DFG_JIT)
    if (m_frame.isInlinedDFGFrame()) [[unlikely]] {
        gotoNextFrameFromInlinedDFGFrame();
        return;
    }
#endif
    m_frame.m_entryFrame = m_frame.m_callerEntryFrame;
    readFrame(m_frame.m_callerFrame);
}

ALWAYS_INLINE void StackVisitor::readFrame(CallFrame* callFrame)
{
    if (!callFrame) [[unlikely]] {
        m_frame.setToEnd();
        return;
    }

    CalleeBits callee = callFrame->callee();
    if (callee.isNativeCallee()) [[unlikely]] {
        readNativeCalleeFrame(callFrame);
        return;
    }

    CodeBlock* codeBlock = callFrame->codeBlock();
    if (!codeBlock) {
        readMachineFrame(callFrame, callee, nullptr, BytecodeIndex(0));
        return;
    }

#if ENABLE(DFG_JIT)
    // Only DFG and FTL code may have inlined frames, and their call site index is a code origin's.
    if (codeBlock->hasCodeOrigins()) [[unlikely]] {
        readOptimizedFrame(callFrame, codeBlock);
        return;
    }
#endif

    readMachineFrame(callFrame, callee, codeBlock, callFrame->callSiteIndex().bytecodeIndex());
}

ALWAYS_INLINE void StackVisitor::updatePreviousReturnPC(CallFrame* callFrame)
{
    if (m_frame.m_callFrame && m_frame.m_callFrame != callFrame)
        m_previousReturnPC = m_frame.m_callFrame->rawReturnPC();
    m_frame.m_callFrame = callFrame;
    m_frame.m_returnPC = m_previousReturnPC;
}

ALWAYS_INLINE void StackVisitor::readCallerFrame(CallFrame* callFrame)
{
    EntryFrame* entryFrame = m_frame.m_entryFrame;
    void* callerFrame = callFrame->callerFrameOrEntryFrame();
    m_frame.m_callerEntryFrame = entryFrame;
    if (callerFrame == entryFrame) [[unlikely]] {
        m_frame.m_callerFrame = callFrame->callerFrame(m_frame.m_callerEntryFrame);
        m_frame.m_callerIsEntryFrame = m_frame.m_callerEntryFrame != entryFrame;
        return;
    }
    m_frame.m_callerFrame = static_cast<CallFrame*>(callerFrame);
    m_frame.m_callerIsEntryFrame = false;
}

ALWAYS_INLINE void StackVisitor::readMachineFrame(CallFrame* callFrame, CalleeBits callee, CodeBlock* codeBlock, BytecodeIndex bytecodeIndex)
{
    ASSERT(!callee.isNativeCallee());
    updatePreviousReturnPC(callFrame);
    m_frame.m_callee = callee;
    m_frame.m_codeBlock = codeBlock;
    m_frame.m_bytecodeIndex = bytecodeIndex;
#if ENABLE(DFG_JIT)
    m_frame.m_inlineDFGCallFrame = nullptr;
#endif
    m_frame.m_isWasmFrame = false;
    m_frame.m_wasmDistanceFromDeepestInlineFrame = 0;
    readCallerFrame(callFrame);
}

ALWAYS_INLINE void StackVisitor::unwindToMachineCodeBlockFrame()
{
#if ENABLE(DFG_JIT)
    if (m_frame.isInlinedDFGFrame()) [[unlikely]]
        unwindToMachineCodeBlockFrameSlow();
#endif
}

inline CallSiteIndex StackVisitor::Frame::wasmCallSiteIndex() const
{
    ASSERT(m_isWasmFrame);
    if (!m_hasWasmCallSiteIndex) {
        m_wasmCallSiteIndexBits = computeWasmCallSiteIndex().bits();
        m_hasWasmCallSiteIndex = true;
    }
    return CallSiteIndex::fromBits(m_wasmCallSiteIndexBits);
}

} // namespace JSC
