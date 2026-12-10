/*
 * Copyright (C) 2013-2024 Apple Inc. All rights reserved.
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

#include <JavaScriptCore/BytecodeIndex.h>
#include <JavaScriptCore/CalleeBits.h>
#include <JavaScriptCore/LineColumn.h>
#include <JavaScriptCore/SourceID.h>
#include <JavaScriptCore/WasmIndexOrName.h>
#include <wtf/Function.h>
#include <wtf/Indenter.h>
#include <wtf/IterationStatus.h>
#include <wtf/text/WTFString.h>

namespace JSC {

struct EntryFrame;
struct InlineCallFrame;

class CallFrame;
class CallSiteIndex;
class CodeBlock;
class CodeOrigin;
class JSCell;
class JSFunction;
class ClonedArguments;
class Register;
class RegisterAtOffsetList;
class StackVisitor;

template<typename T>
concept StackVisitorFunctor = requires(const T t, StackVisitor& visitor) {
    { t.operator()(visitor) } -> std::same_as<IterationStatus>;
    // in other words, requires a method:
    //     IterationStatus operator()(StackVisitor&) const;
};

namespace Wasm {
struct WasmCodeOrigin;
}

// StackVisitor walks the stack one logical frame at a time: a machine frame, or a frame that
// DFG, FTL or OMG inlined into one. Stepping reads only what every walk needs (the frame, its
// caller, its callee and its CodeBlock); what only some walks need is computed when asked for.
//
// StackVisitor::visit() steps through out-of-line calls and suits walks that are rare. A walk on
// a hot path (unwinding, capturing a stack trace) uses StackVisitor::visitInline() from
// StackVisitorInlines.h, which inlines the step for machine frames of the LLInt, baseline and
// host functions; optimized, inlined and Wasm frames take an out-of-line slow path.
class StackVisitor {
public:
    class Frame {
    public:
        enum CodeType {
            Global,
            Eval,
            Function,
            Module,
            Native,
            Wasm
        };

        size_t index() const { return m_index; }
        NODELETE size_t argumentCountIncludingThis() const;
        bool callerIsEntryFrame() const { return m_callerIsEntryFrame; }
        bool isWasmFrame() const { return m_isWasmFrame; }
        CallFrame* callerFrame() const { return m_callerFrame; }
        EntryFrame* entryFrame() const { return m_entryFrame; }
        CalleeBits callee() const { return m_callee; }
        CodeBlock* codeBlock() const { return m_codeBlock; }
        BytecodeIndex bytecodeIndex() const { return m_bytecodeIndex; }
        InlineCallFrame* inlineCallFrame() const {
#if ENABLE(DFG_JIT)
            return m_inlineDFGCallFrame;
#else
            return nullptr;
#endif
        }
        void* returnPC() const { return m_returnPC; }

        bool isNativeFrame() const { return !codeBlock() && !isNativeCalleeFrame(); }
        bool isInlinedDFGFrame() const { return !!inlineCallFrame(); }
        bool isNativeCalleeFrame() const { return m_callee.isNativeCallee(); }
        JS_EXPORT_PRIVATE Wasm::IndexOrName wasmFunctionIndexOrName() const;
        NODELETE size_t wasmFunctionIndex() const;

        inline CallSiteIndex wasmCallSiteIndex() const;

        JS_EXPORT_PRIVATE String functionName() const;
        JS_EXPORT_PRIVATE String sourceURL() const;
        JS_EXPORT_PRIVATE String preRedirectURL() const;
        JS_EXPORT_PRIVATE String toString() const;

        JS_EXPORT_PRIVATE SourceID sourceID();

        NODELETE CodeType codeType() const;
        NODELETE bool hasLineAndColumnInfo() const;
        JS_EXPORT_PRIVATE LineColumn computeLineAndColumn() const;

#if ENABLE(ASSEMBLER)
        NODELETE const RegisterAtOffsetList* nativeCalleeSaveRegistersForUnwinding() const;
#endif

        ClonedArguments* createArguments(VM&);
        CallFrame* callFrame() const { return m_callFrame; }

        JS_EXPORT_PRIVATE bool isImplementationVisibilityPrivate() const;

        void dump(PrintStream&, Indenter = Indenter()) const;
        void dump(PrintStream&, Indenter, WTF::Function<void(PrintStream&)> prefix) const;

    private:
        Frame() { }
        ~Frame() { }

        void setToEnd()
        {
            m_callFrame = nullptr;
#if ENABLE(DFG_JIT)
            m_inlineDFGCallFrame = nullptr;
#endif
            m_isWasmFrame = false;
        }

        bool isInlinedWasmFrame() const { return m_wasmDistanceFromDeepestInlineFrame; }
        NODELETE CallSiteIndex computeWasmCallSiteIndex() const;

        CallFrame* m_callFrame { nullptr };
        CallFrame* m_callerFrame { nullptr };
        EntryFrame* m_entryFrame { nullptr };
        EntryFrame* m_callerEntryFrame { nullptr };
        CalleeBits m_callee { };
        CodeBlock* m_codeBlock { nullptr };
        void* m_returnPC { nullptr };
        size_t m_index { 0 };
#if ENABLE(DFG_JIT)
        InlineCallFrame* m_inlineDFGCallFrame { nullptr };
#endif
        BytecodeIndex m_bytecodeIndex { };
        bool m_callerIsEntryFrame : 1 { false };
        bool m_isWasmFrame : 1 { false };
        mutable bool m_hasWasmCallSiteIndex : 1 { false };

        // Only Wasm frames use these. A frame OMG inlined is at a non-zero distance from the
        // deepest frame inlined at its machine frame's call site, and has the code origin of
        // its function. Every frame of one machine frame shares the call site index, which the
        // first to need it looks up from the return PC.
        unsigned m_wasmDistanceFromDeepestInlineFrame { 0 };
        mutable uint32_t m_wasmCallSiteIndexBits { 0 };
        const Wasm::WasmCodeOrigin* m_wasmCodeOrigin { nullptr };

        friend class StackVisitor;
    };

    enum EmptyEntryFrameAction {
        ContinueIfTopEntryFrameIsEmpty,
        TerminateIfTopEntryFrameIsEmpty,
    };

    template <EmptyEntryFrameAction action = ContinueIfTopEntryFrameIsEmpty, StackVisitorFunctor Functor>
    static void visit(CallFrame* startFrame, VM& vm, NOESCAPE const Functor& functor, bool skipFirstFrame = false)
    {
        StackVisitor visitor(startFrame, vm, skipFirstFrame);
        if (action == TerminateIfTopEntryFrameIsEmpty && visitor.topEntryFrameIsEmpty())
            return;
        while (visitor->callFrame()) {
            IterationStatus status = functor(visitor);
            if (status != IterationStatus::Continue)
                break;
            visitor.gotoNextFrame();
        }
    }

    // Defined in StackVisitorInlines.h.
    template <EmptyEntryFrameAction action = ContinueIfTopEntryFrameIsEmpty, StackVisitorFunctor Functor>
    static void visitInline(CallFrame* startFrame, VM&, NOESCAPE const Functor&, bool skipFirstFrame = false);

    Frame& operator*() { return m_frame; }
    ALWAYS_INLINE Frame* operator->() { return &m_frame; }
    inline void unwindToMachineCodeBlockFrame();

    bool topEntryFrameIsEmpty() const { return m_topEntryFrameIsEmpty; }

private:
    enum class InlineTag { Inline };
    JS_EXPORT_PRIVATE StackVisitor(CallFrame* startFrame, VM&, bool skipFirstFrame);
    inline StackVisitor(InlineTag, CallFrame* startFrame, VM&, bool skipFirstFrame);

    JS_EXPORT_PRIVATE void gotoNextFrame();
    inline void gotoNextFrameInline();

    inline void readFrame(CallFrame*);
    inline void updatePreviousReturnPC(CallFrame*);
    inline void readCallerFrame(CallFrame*);
    inline void readMachineFrame(CallFrame*, CalleeBits, CodeBlock*, BytecodeIndex);
    NEVER_INLINE void readNativeCalleeFrame(CallFrame*);
#if ENABLE(DFG_JIT)
    NEVER_INLINE void readOptimizedFrame(CallFrame*, CodeBlock*);
    NEVER_INLINE void gotoNextFrameFromInlinedDFGFrame();
    NEVER_INLINE void unwindToMachineCodeBlockFrameSlow();
    void readInlinedFrame(CallFrame*, CodeOrigin*);
#endif

    Frame m_frame;
    void* m_previousReturnPC { nullptr };
    bool m_topEntryFrameIsEmpty { false };
};

class CallerFunctor {
public:
    CallerFunctor()
        : m_hasSkippedFirstFrame(false)
        , m_callerFrame(nullptr)
    {
    }

    CallFrame* callerFrame() const { return m_callerFrame; }

    IterationStatus operator()(StackVisitor& visitor) const
    {
        if (!m_hasSkippedFirstFrame) {
            m_hasSkippedFirstFrame = true;
            return IterationStatus::Continue;
        }

        m_callerFrame = visitor->callFrame();
        return IterationStatus::Done;
    }

private:
    mutable bool m_hasSkippedFirstFrame;
    mutable CallFrame* m_callerFrame;
};

} // namespace JSC
