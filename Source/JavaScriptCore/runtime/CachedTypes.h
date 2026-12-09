/*
 * Copyright (C) 2018-2025 Apple Inc. All rights reserved.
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

#include <JavaScriptCore/JSCast.h>
#include <JavaScriptCore/ParserModes.h>
#include <JavaScriptCore/VariableEnvironment.h>
#include <wtf/Condition.h>
#include <wtf/FileSystem.h>
#include <wtf/HashMap.h>
#include <wtf/Lock.h>
#include <memory>
#include <wtf/ThreadSafeRefCounted.h>
#include <wtf/TZoneMalloc.h>

namespace JSC {

class BytecodeCacheError;
class BytecodePredecodeState;
class CachedBytecode;
class Predecoder;
class SourceCodeKey;
class SourceProvider;
class UnlinkedCodeBlock;
class UnlinkedFunctionCodeBlock;
class UnlinkedFunctionExecutable;

enum class SourceCodeType;

// This struct has to be updated when incrementally writing to the bytecode
// cache, since this will only be filled in when we parse the function
struct CachedFunctionExecutableMetadata {
    CodeFeatures m_features;
    LexicallyScopedFeatures m_lexicallyScopedFeatures;
    bool m_hasCapturedVariables;
};

struct CachedFunctionExecutableOffsets {
    NODELETE static ptrdiff_t codeBlockForCallOffset();
    NODELETE static ptrdiff_t codeBlockForConstructOffset();
    NODELETE static ptrdiff_t metadataOffset();
};

struct CachedWriteBarrierOffsets {
    NODELETE static ptrdiff_t ptrOffset();
};

struct CachedPtrOffsets {
    static ptrdiff_t offsetOffset();
};

class VariableLengthObjectBase {
    friend class CachedBytecode;

protected:
    VariableLengthObjectBase(ptrdiff_t offset)
        : m_offset(offset)
    {
    }

    ptrdiff_t m_offset;
};

class Decoder : public RefCounted<Decoder> {
    WTF_MAKE_NONCOPYABLE(Decoder);

public:
    static Ref<Decoder> create(VM&, Ref<CachedBytecode>, RefPtr<SourceProvider> = nullptr);

    ~Decoder();

    NODELETE VM& vm() { return m_vm; }
    size_t size() const;

    ptrdiff_t offsetOf(const void*);
    void cacheOffset(ptrdiff_t, void*);
    std::optional<void*> cachedPtrForOffset(ptrdiff_t);
    const void* ptrForOffsetFromBase(ptrdiff_t);
    CompactTDZEnvironmentMap::Handle handleForTDZEnvironment(CompactTDZEnvironment*) const;
    void setHandleForTDZEnvironment(CompactTDZEnvironment*, const CompactTDZEnvironmentMap::Handle&);
    void addLeafExecutable(const UnlinkedFunctionExecutable*, ptrdiff_t);
    NODELETE RefPtr<SourceProvider> provider() const;

    // Prototype (useOffThreadBytecodeDecode): the strings and TDZ environments a helper thread decoded ahead of
    // time, keyed by the offset of their cached object. Each one taken is handed over as if decoded here.
    void setPredecodeState(RefPtr<BytecodePredecodeState>&&);
    UniquedStringImpl* takePredecodedString(ptrdiff_t);
    CompactTDZEnvironment* takePredecodedEnvironment(ptrdiff_t);

    template<typename Functor>
    void addFinalizer(const Functor&);

private:
    Decoder(VM&, Ref<CachedBytecode>, RefPtr<SourceProvider>);

    VM& m_vm;
    const Ref<CachedBytecode> m_cachedBytecode;
    HashMap<ptrdiff_t, void*> m_offsetToPtrMap;
    Vector<std::function<void()>> m_finalizers;
    HashMap<CompactTDZEnvironment*, CompactTDZEnvironmentMap::Handle> m_environmentToHandleMap;
    const RefPtr<SourceProvider> m_provider;
    RefPtr<BytecodePredecodeState> m_predecodeState;
};

// Prototype (useOffThreadBytecodeDecode): a helper thread decodes the parts of a bytecode cache file that need no VM
// (strings, atomized into the atom string table all threads share, and TDZ environments), so that the main thread's
// decode of the file's code blocks only picks them up. The cells are still made on the main thread.
class BytecodePredecodeState : public ThreadSafeRefCounted<BytecodePredecodeState> {
    WTF_MAKE_NONCOPYABLE(BytecodePredecodeState);
    WTF_MAKE_TZONE_ALLOCATED(BytecodePredecodeState);

public:
    // The data must outlive the helper's work: its owner calls cancelAndWait() before releasing it.
    static Ref<BytecodePredecodeState> start(std::span<const uint8_t>);
    ~BytecodePredecodeState();

    void cancelAndWait();

    UniquedStringImpl* takeString(ptrdiff_t) WTF_IGNORES_THREAD_SAFETY_ANALYSIS;
    CompactTDZEnvironment* takeEnvironment(ptrdiff_t) WTF_IGNORES_THREAD_SAFETY_ANALYSIS;

    // Helper thread.
    void run();
    std::span<const uint8_t> data() const { return m_data; }
    bool isCancelled() const { return m_cancelled.load(std::memory_order_relaxed); }
    void publish(Vector<std::pair<ptrdiff_t, UniquedStringImpl*>>&, Vector<std::pair<ptrdiff_t, CompactTDZEnvironment*>>&);

private:
    explicit BytecodePredecodeState(std::span<const uint8_t>);

    void clear() WTF_REQUIRES_LOCK(m_lock);

    const std::span<const uint8_t> m_data;
    Lock m_lock;
    Condition m_condition;
    std::atomic<bool> m_cancelled { false };
    // Set once the helper is done: from then on the main thread takes without the lock.
    std::atomic<bool> m_finished { false };
    bool m_running WTF_GUARDED_BY_LOCK(m_lock) { false };
    // Between the two stages of run(), what the helper has walked. Used by the helper thread only.
    std::unique_ptr<Predecoder> m_predecoder;
    // Each value holds a reference (a string) or is owned (an environment) until taken; taken ones are set to null.
    HashMap<ptrdiff_t, UniquedStringImpl*> m_strings WTF_GUARDED_BY_LOCK(m_lock);
    HashMap<ptrdiff_t, CompactTDZEnvironment*> m_environments WTF_GUARDED_BY_LOCK(m_lock);
};

JS_EXPORT_PRIVATE RefPtr<CachedBytecode> encodeCodeBlock(VM&, const SourceCodeKey&, const UnlinkedCodeBlock*);
JS_EXPORT_PRIVATE RefPtr<CachedBytecode> encodeCodeBlock(VM&, const SourceCodeKey&, const UnlinkedCodeBlock*, FileSystem::FileHandle&, BytecodeCacheError&);

UnlinkedCodeBlock* decodeCodeBlockImpl(VM&, const SourceCodeKey&, Ref<CachedBytecode>);

template<typename UnlinkedCodeBlockType>
UnlinkedCodeBlockType* decodeCodeBlock(VM& vm, const SourceCodeKey& key, Ref<CachedBytecode> cachedBytecode)
{
    return uncheckedDowncast<UnlinkedCodeBlockType>(decodeCodeBlockImpl(vm, key, WTF::move(cachedBytecode)));
}

JS_EXPORT_PRIVATE RefPtr<CachedBytecode> encodeFunctionCodeBlock(VM&, const UnlinkedFunctionCodeBlock*, BytecodeCacheError&);

JS_EXPORT_PRIVATE void decodeFunctionCodeBlock(Decoder&, int32_t cachedFunctionCodeBlockOffset, WriteBarrier<UnlinkedFunctionCodeBlock>&, const JSCell*);

bool isCachedBytecodeStillValid(VM&, Ref<CachedBytecode>, const SourceCodeKey&, SourceCodeType);

} // namespace JSC
