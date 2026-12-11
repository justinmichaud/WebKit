/*
 * Copyright (C) 2013-2025 Apple Inc. All rights reserved.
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
#include "StackVisitor.h"
#include "StackVisitorInlines.h"

#include "ClonedArguments.h"
#include "DFGCodeOriginPool.h"
#include "DebuggerPrimitives.h"
#include "ExecutableBaseInlines.h"
#include "InlineCallFrame.h"
#include "JSCInlines.h"
#include "NativeCallee.h"
#include "RegisterAtOffsetList.h"
#include "WasmCallee.h"
#include "WasmIndexOrName.h"
#include "WebAssemblyFunction.h"
#include <wtf/text/MakeString.h>

namespace JSC {

StackVisitor::StackVisitor(CallFrame* startFrame, VM& vm, bool skipFirstFrame)
    : StackVisitor(InlineTag::Inline, startFrame, vm, skipFirstFrame)
{
}

void StackVisitor::gotoNextFrame()
{
    gotoNextFrameInline();
}

#if ENABLE(DFG_JIT)
void StackVisitor::gotoNextFrameFromInlinedDFGFrame()
{
    InlineCallFrame* inlineCallFrame = m_frame.inlineCallFrame();
    CodeOrigin* callerCodeOrigin = inlineCallFrame->getCallerSkippingTailCalls();
    if (callerCodeOrigin) {
        readInlinedFrame(m_frame.callFrame(), callerCodeOrigin);
        return;
    }

    while (inlineCallFrame) {
        readInlinedFrame(m_frame.callFrame(), &inlineCallFrame->directCaller);
        inlineCallFrame = m_frame.inlineCallFrame();
    }
    m_frame.m_entryFrame = m_frame.m_callerEntryFrame;
    readFrame(m_frame.callerFrame());
}

void StackVisitor::unwindToMachineCodeBlockFrameSlow()
{
    CodeOrigin codeOrigin = m_frame.inlineCallFrame()->directCaller;
    while (codeOrigin.inlineCallFrame())
        codeOrigin = codeOrigin.inlineCallFrame()->directCaller;
    CallFrame* callFrame = m_frame.callFrame();
    readMachineFrame(callFrame, callFrame->callee(), callFrame->codeBlock(), codeOrigin.bytecodeIndex());
}

void StackVisitor::readOptimizedFrame(CallFrame* callFrame, CodeBlock* codeBlock)
{
    ASSERT(codeBlock->inherits<CodeBlock>());
    // This is CodeBlock::canGetCodeOrigin() and CodeBlock::codeOrigin() with one lookup of the code origins.
    auto& codeOrigins = codeBlock->codeOrigins();
    unsigned index = callFrame->callSiteIndex().bits();
    ASSERT(index < codeOrigins.size());
    if (index >= codeOrigins.size()) [[unlikely]] {
        // See assertion above. In release builds, we try to protect ourselves
        // from crashing even though stack walking will be goofed up.
        m_frame.setToEnd();
        return;
    }

    CodeOrigin codeOrigin = codeOrigins.get(index);
    readInlinedFrame(callFrame, &codeOrigin);
}

void StackVisitor::readInlinedFrame(CallFrame* callFrame, CodeOrigin* codeOrigin)
{
    ASSERT(codeOrigin);
    InlineCallFrame* inlineCallFrame = codeOrigin->inlineCallFrame();
    if (!inlineCallFrame || !inlineCallFrame->stackOffset) {
        readMachineFrame(callFrame, callFrame->callee(), callFrame->codeBlock(), codeOrigin->bytecodeIndex());
        return;
    }

    updatePreviousReturnPC(callFrame);
    m_frame.m_isWasmFrame = false;
    m_frame.m_wasmDistanceFromDeepestInlineFrame = 0;
    m_frame.m_inlineDFGCallFrame = inlineCallFrame;
    m_frame.m_codeBlock = inlineCallFrame->baselineCodeBlock.get();
    m_frame.m_bytecodeIndex = codeOrigin->bytecodeIndex();
    m_frame.m_callee = inlineCallFrame->calleeForCallFrame(callFrame);
    ASSERT(!!m_frame.callee().rawPtr());

    // The callerFrame just needs to be non-null to indicate that we
    // haven't reached the last frame yet. Setting it to the root
    // frame (i.e. the callFrame that this inlined frame is called from)
    // would work just fine.
    m_frame.m_callerFrame = callFrame;
    m_frame.m_callerEntryFrame = m_frame.m_entryFrame;
    m_frame.m_callerIsEntryFrame = false;
}
#endif // ENABLE(DFG_JIT)

void StackVisitor::readNativeCalleeFrame(CallFrame* callFrame)
{
    // Stepping from a frame OMG inlined to its caller reads the same machine frame again, one
    // inlined frame further out.
    unsigned depth = m_frame.m_callFrame == callFrame ? m_frame.m_wasmDistanceFromDeepestInlineFrame : 0;
#if ENABLE(WEBASSEMBLY_OMGJIT)
    const Wasm::WasmCodeOrigin* previousCodeOrigin = depth ? m_frame.m_wasmCodeOrigin : nullptr;
#endif

    updatePreviousReturnPC(callFrame);
    m_frame.m_callee = callFrame->callee();
    m_frame.m_codeBlock = nullptr;
    m_frame.m_bytecodeIndex = BytecodeIndex(0);
#if ENABLE(DFG_JIT)
    m_frame.m_inlineDFGCallFrame = nullptr;
#endif
    m_frame.m_wasmDistanceFromDeepestInlineFrame = 0;
    m_frame.m_wasmCodeOrigin = nullptr;
    readCallerFrame(callFrame);

    auto& callee = *m_frame.m_callee.asNativeCallee();
    switch (callee.category()) {
    case NativeCallee::Category::Wasm: {
        m_frame.m_isWasmFrame = true;
        if (!depth)
            m_frame.m_hasWasmCallSiteIndex = false;
#if ENABLE(WEBASSEMBLY_OMGJIT)
        auto& wasmCallee = uncheckedDowncast<Wasm::Callee>(callee);
        if (!isAnyOMG(wasmCallee.compilationMode()))
            return;

        const auto& omgCallee = uncheckedDowncast<const Wasm::OptimizingJITCallee>(wasmCallee);
        if (!omgCallee.hasInlinedFunctions())
            return;

        // The frame one further out is the next code origin of the same call site, so continue the search from
        // the previous frame's rather than counting the matches from the start again.
        unsigned callSiteIndex = m_frame.wasmCallSiteIndex().bits();
        const Wasm::WasmCodeOrigin* codeOrigin;
        if (previousCodeOrigin)
            codeOrigin = omgCallee.nextCodeOrigin(callSiteIndex, previousCodeOrigin);
        else {
            bool isInlined = false;
            codeOrigin = omgCallee.getCodeOrigin(callSiteIndex, depth, isInlined);
            if (!isInlined)
                codeOrigin = nullptr;
        }
        if (!codeOrigin)
            return;

        // The callerFrame just needs to be non-null to indicate that we
        // haven't reached the last frame yet.
        m_frame.m_callerFrame = callFrame;
        m_frame.m_callerEntryFrame = m_frame.m_entryFrame;
        m_frame.m_callerIsEntryFrame = false;
        m_frame.m_wasmDistanceFromDeepestInlineFrame = depth + 1;
        m_frame.m_wasmCodeOrigin = codeOrigin;
#else
        UNUSED_VARIABLE(depth);
#endif
        return;
    }
    case NativeCallee::Category::InlineCache:
        m_frame.m_isWasmFrame = false;
        return;
    }
}

CallSiteIndex StackVisitor::Frame::computeWasmCallSiteIndex() const
{
    ASSERT(m_isWasmFrame);
#if ENABLE(WEBASSEMBLY_OMGJIT)
    auto& wasmCallee = uncheckedDowncast<Wasm::Callee>(*m_callee.asNativeCallee());
    if (isAnyOMG(wasmCallee.compilationMode())) {
        // OMG does not store the call site index in the frame. Because PC is just after the call instruction, to
        // query to the origin for the call instruction, we decrease it by 1. While it can be pointing at the broken
        // offset (e.g. all ARM64 instructions are 4-byte aligned), it is still fine since map is controlling pc with range.
        const auto& omgCallee = uncheckedDowncast<const Wasm::OptimizingJITCallee>(wasmCallee);
        auto callSiteIndex = omgCallee.tryGetCallSiteIndex(std::bit_cast<void*>(std::bit_cast<uintptr_t>(removeCodePtrTag<void*>(m_returnPC)) - 1));
        RELEASE_ASSERT(callSiteIndex);
        return *callSiteIndex;
    }
#endif
    return m_callFrame->callSiteIndex();
}

size_t StackVisitor::Frame::argumentCountIncludingThis() const
{
#if ENABLE(DFG_JIT)
    if (InlineCallFrame* inlineCallFrame = m_inlineDFGCallFrame) {
        if (inlineCallFrame->argumentCountRegister.isValid())
            return m_callFrame->r(inlineCallFrame->argumentCountRegister).unboxedInt32();
        return inlineCallFrame->argumentCountIncludingThis;
    }
#endif
    return m_callFrame->argumentCountIncludingThis();
}

Wasm::IndexOrName StackVisitor::Frame::wasmFunctionIndexOrName() const
{
    ASSERT(m_isWasmFrame);
#if ENABLE(WEBASSEMBLY)
    auto& wasmCallee = uncheckedDowncast<Wasm::Callee>(*m_callee.asNativeCallee());
#if ENABLE(WEBASSEMBLY_OMGJIT)
    if (m_wasmCodeOrigin)
        return uncheckedDowncast<const Wasm::OptimizingJITCallee>(wasmCallee).getIndexOrName(m_wasmCodeOrigin);
#endif
    return wasmCallee.indexOrName();
#else
    return { };
#endif
}

StackVisitor::Frame::CodeType StackVisitor::Frame::codeType() const
{
    if (isNativeCalleeFrame()) {
        auto* nativeCallee = callee().asNativeCallee();
        switch (nativeCallee->category()) {
        case NativeCallee::Category::Wasm:
            return CodeType::Wasm;
        case NativeCallee::Category::InlineCache:
            return CodeType::Native;
        }
        return CodeType::Native;
    }

    if (!codeBlock())
        return CodeType::Native;

    switch (codeBlock()->codeType()) {
    case EvalCode:
        return CodeType::Eval;
    case ModuleCode:
        return CodeType::Module;
    case FunctionCode:
        return CodeType::Function;
    case GlobalCode:
        return CodeType::Global;
    }
    RELEASE_ASSERT_NOT_REACHED();
    return CodeType::Global;
}

#if ENABLE(ASSEMBLER)
const RegisterAtOffsetList* StackVisitor::Frame::nativeCalleeSaveRegistersForUnwinding() const
{
    auto* nativeCallee = callee().asNativeCallee();
    switch (nativeCallee->category()) {
    case NativeCallee::Category::Wasm:
#if ENABLE(WEBASSEMBLY)
        return uncheckedDowncast<Wasm::Callee>(nativeCallee)->calleeSaveRegisters();
#else
        return nullptr;
#endif
    case NativeCallee::Category::InlineCache:
        return nullptr;
    }
    return nullptr;
}
#endif // ENABLE(ASSEMBLER)

String StackVisitor::Frame::functionName() const
{
    String traceLine;

    switch (codeType()) {
    case CodeType::Wasm:
        traceLine = makeString(wasmFunctionIndexOrName());
        break;
    case CodeType::Eval:
        traceLine = "eval code"_s;
        break;
    case CodeType::Module:
        traceLine = "module code"_s;
        break;
    case CodeType::Native: {
        JSCell* callee = this->callee().asCell();
        if (callee)
            traceLine = getCalculatedDisplayName(callFrame()->deprecatedVM(), uncheckedDowncast<JSObject>(callee)).impl();
        break;
    }
    case CodeType::Function: 
        traceLine = getCalculatedDisplayName(callFrame()->deprecatedVM(), uncheckedDowncast<JSObject>(this->callee().asCell())).impl();
        break;
    case CodeType::Global:
        traceLine = "global code"_s;
        break;
    }
    return traceLine.isNull() ? emptyString() : traceLine;
}

String StackVisitor::Frame::sourceURL() const
{
    String traceLine;

    switch (codeType()) {
    case CodeType::Eval:
    case CodeType::Module:
    case CodeType::Function:
    case CodeType::Global: {
        String sourceURL = codeBlock()->ownerExecutable()->sourceURL();
        if (!sourceURL.isEmpty())
            traceLine = sourceURL.impl();
        break;
    }
    case CodeType::Native:
        traceLine = "[native code]"_s;
        break;
    case CodeType::Wasm:
        traceLine = "[wasm code]"_s;
        break;
    }
    return traceLine.isNull() ? emptyString() : traceLine;
}

String StackVisitor::Frame::preRedirectURL() const
{
    String traceLine;

    switch (codeType()) {
    case CodeType::Eval:
    case CodeType::Module:
    case CodeType::Function:
    case CodeType::Global: {
        String preRedirectURL = codeBlock()->ownerExecutable()->preRedirectURL();
        if (!preRedirectURL.isEmpty())
            traceLine = preRedirectURL.impl();
        break;
    }
    case CodeType::Native:
    case CodeType::Wasm:
        break;
    }

    return traceLine.isNull() ? emptyString() : traceLine;
}

String StackVisitor::Frame::toString() const
{
    String functionName = this->functionName();
    String sourceURL = this->sourceURL();
    auto separator = !sourceURL.isEmpty() && !functionName.isEmpty() ? "@"_s : ""_s;

    if (sourceURL.isEmpty() || !hasLineAndColumnInfo())
        return makeString(functionName, separator, sourceURL);

    auto lineColumn = computeLineAndColumn();
    return makeString(functionName, separator, sourceURL, ':', lineColumn.line, ':', lineColumn.column);
}

SourceID StackVisitor::Frame::sourceID()
{
    if (CodeBlock* codeBlock = this->codeBlock())
        return codeBlock->ownerExecutable()->sourceID();
    return noSourceID;
}

ClonedArguments* StackVisitor::Frame::createArguments(VM& vm)
{
    ASSERT(m_callFrame);
    CallFrame* physicalFrame = m_callFrame;
    // FIXME: Revisit JSGlobalObject.
    // https://bugs.webkit.org/show_bug.cgi?id=203204
    JSGlobalObject* globalObject = physicalFrame->lexicalGlobalObject(vm);
    ClonedArguments* arguments;
    ArgumentsMode mode;
    if (Options::useFunctionDotArguments())
        mode = ArgumentsMode::Cloned;
    else
        mode = ArgumentsMode::FakeValues;
#if ENABLE(DFG_JIT)
    if (isInlinedDFGFrame()) {
        ASSERT(m_inlineDFGCallFrame);
        arguments = ClonedArguments::createWithInlineFrame(globalObject, physicalFrame, m_inlineDFGCallFrame, mode);
    } else 
#endif
        arguments = ClonedArguments::createWithMachineFrame(globalObject, physicalFrame, mode);
    return arguments;
}

bool StackVisitor::Frame::hasLineAndColumnInfo() const
{
    return !!codeBlock();
}

LineColumn StackVisitor::Frame::computeLineAndColumn() const
{
    CodeBlock* codeBlock = this->codeBlock();
    if (!codeBlock)
        return { };

    auto lineColumn = codeBlock->lineColumnForBytecodeIndex(bytecodeIndex());

    if (std::optional<int> overrideLineNumber = codeBlock->ownerExecutable()->overrideLineNumber(codeBlock->vm()))
        lineColumn.line = overrideLineNumber.value();

    return lineColumn;
}

bool StackVisitor::Frame::isImplementationVisibilityPrivate() const
{
    ImplementationVisibility implementationVisibility = [&] () -> ImplementationVisibility {
        if (auto* codeBlock = this->codeBlock()) {
            if (auto* executable = codeBlock->ownerExecutable())
                return executable->implementationVisibility();
            return ImplementationVisibility::Public;
        }

#if ENABLE(WEBASSEMBLY)
        if (isNativeCalleeFrame())
            return callee().asNativeCallee()->implementationVisibility();
#endif

        if (callee().isCell()) {
            if (auto* callee = this->callee().asCell()) {
                if (auto* jsFunction = dynamicDowncast<JSFunction>(callee)) {
                    if (auto* executable = jsFunction->executable())
                        return executable->implementationVisibility();
                    return ImplementationVisibility::Public;
                }
            }
        }

        return ImplementationVisibility::Public;
    }();
    switch (implementationVisibility) {
    case ImplementationVisibility::Public:
        return false;

    case ImplementationVisibility::Private:
    case ImplementationVisibility::PrivateRecursive:
        return true;
    }

    ASSERT_NOT_REACHED();
    return false;
}

size_t StackVisitor::Frame::wasmFunctionIndex() const
{
    ASSERT(isNativeCalleeFrame());
    ASSERT(m_isWasmFrame);
#if ENABLE(WEBASSEMBLY)
#if ENABLE(WEBASSEMBLY_OMGJIT)
    if (m_wasmCodeOrigin)
        return m_wasmCodeOrigin->functionIndex;
#endif
    return uncheckedDowncast<Wasm::Callee>(*m_callee.asNativeCallee()).index();
#else
    return 0;
#endif
}

void StackVisitor::Frame::dump(PrintStream& out, Indenter indent) const
{
    dump(out, indent, [] (PrintStream&) { });
}

void StackVisitor::Frame::dump(PrintStream& out, Indenter indent, WTF::Function<void(PrintStream&)> prefix) const
{
    if (!this->callFrame()) {
        out.print(indent, "frame 0x0\n");
        return;
    }

    CodeBlock* codeBlock = this->codeBlock();
    out.print(indent);
    prefix(out);
    out.print("frame ", RawPointer(this->callFrame()), " {\n");

    {
        indent++;

        CallFrame* callFrame = m_callFrame;
        CallFrame* callerFrame = this->callerFrame();
        const void* returnPC = callFrame->hasReturnPC() ? callFrame->returnPCForInspection() : nullptr;

        out.print(indent, "name: ", functionName(), "\n");
        out.print(indent, "sourceURL: ", sourceURL(), "\n");

        bool isInlined = false;
#if ENABLE(DFG_JIT)
        isInlined = isInlinedDFGFrame();
        out.print(indent, "isInlinedDFGFrame: ", isInlinedDFGFrame(), "\n");
        if (isInlinedDFGFrame())
            out.print(indent, "InlineCallFrame: ", RawPointer(m_inlineDFGCallFrame), "\n");
#endif

        out.print(indent, "callee: ", RawPointer(callee().rawPtr()), "\n");
        out.print(indent, "returnPC: ", RawPointer(returnPC), "\n");
        out.print(indent, "callerFrame: ", RawPointer(callerFrame), "\n");
        uintptr_t locationRawBits = callFrame->callSiteAsRawBits();
        out.print(indent, "rawLocationBits: ", locationRawBits,
            " ", RawHex(locationRawBits), "\n");
        out.print(indent, "codeBlock: ", RawPointer(codeBlock));
        if (codeBlock)
            out.print(" ", *codeBlock);
        out.print("\n");
        if (codeBlock && !isInlined) {
            indent++;

            if (callFrame->callSiteBitsAreBytecodeOffset()) {
                BytecodeIndex bytecodeIndex = callFrame->bytecodeIndex();
                out.print(indent, bytecodeIndex, " of ", codeBlock->instructions().size(), "\n");
#if ENABLE(DFG_JIT)
            } else {
                out.print(indent, "hasCodeOrigins: ", codeBlock->hasCodeOrigins(), "\n");
                if (codeBlock->hasCodeOrigins()) {
                    CallSiteIndex callSiteIndex = callFrame->callSiteIndex();
                    out.print(indent, "callSiteIndex: ", callSiteIndex.bits(), " of ", codeBlock->codeOrigins().size(), "\n");

                    JITType jitType = codeBlock->jitType();
                    if (jitType != JITType::FTLJIT) {
                        RefPtr jitCode = codeBlock->jitCode();
                        out.print(indent, "jitCode: ", RawPointer(jitCode.get()),
                            " start ", RawPointer(jitCode->start()),
                            " end ", RawPointer(jitCode->end()), "\n");
                    }
                }
#endif
            }
            auto lineColumn = computeLineAndColumn();
            out.print(indent, "line: ", lineColumn.line, "\n");
            out.print(indent, "column: ", lineColumn.column, "\n");

            indent--;
        }
        out.print(indent, "EntryFrame: ", RawPointer(m_entryFrame), "\n");
        indent--;
    }
    out.print(indent, "}\n");
}

} // namespace JSC
