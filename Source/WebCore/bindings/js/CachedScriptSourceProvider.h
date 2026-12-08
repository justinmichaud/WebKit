/*
 * Copyright (C) 2008-2018 Apple Inc. All rights reserved.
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

#include "CachedResourceClient.h"
#include "CachedResourceHandle.h"
#include "CachedScript.h"
#include "CachedScriptFetcher.h"
#include <JavaScriptCore/SourceProvider.h>
#include <wtf/FileSystem.h>

namespace WebCore {

// Prototype: WEBKIT_MODULE_CACHE (passed to the web process as __XPC_WEBKIT_MODULE_CACHE) caches module scripts on
// disk, in WEBKIT_MODULE_CACHE_DIR or the web process's temporary directory: "bytecode" their bytecode,
// "graph" their bytecode and module record, "nosource" both and then loads a cached module without the network.
enum class ModuleCacheMode : uint8_t { Off, Bytecode, Graph, NoSource };
ModuleCacheMode moduleCacheMode();
String moduleCacheFilePath(const URL&, std::optional<unsigned> hash, ASCIILiteral suffix);
bool moduleCacheCanSkipFetch(const URL&);

// The disk state of one module script's cached bytecode and record, shared by the providers of a fetched module and of
// one loaded without its source.
class ModuleCacheState {
public:
    void initialize(const JSC::SourceProvider&, bool isModule);
    RefPtr<JSC::CachedBytecode> cachedBytecode(const JSC::SourceProvider&) const;
    void cacheBytecode(const JSC::SourceProvider&, const JSC::BytecodeCacheGenerator&) const;
    void updateCache(const JSC::SourceProvider&, const JSC::UnlinkedFunctionExecutable*, JSC::CodeSpecializationKind, const JSC::UnlinkedFunctionCodeBlock*) const;
    void commitCachedBytecode(const JSC::SourceProvider&) const;
    std::span<const uint8_t> cachedModuleRecord(const JSC::SourceProvider&) const;
    void cacheModuleRecord(const JSC::SourceProvider&, Vector<uint8_t>&&) const;
    bool enabled() const { return m_enabled; }

private:
    String path(const JSC::SourceProvider&, ASCIILiteral suffix) const;

    mutable RefPtr<JSC::CachedBytecode> m_cachedBytecode;
    mutable std::optional<FileSystem::MappedFileData> m_cachedModuleRecord;
    mutable bool m_commitScheduled { false };
    bool m_enabled { false };
};

class CachedScriptSourceProvider final : public JSC::SourceProvider, public CachedResourceClient {
    WTF_MAKE_TZONE_ALLOCATED(CachedScriptSourceProvider);
public:
    static Ref<CachedScriptSourceProvider> create(CachedScript* cachedScript, JSC::SourceProviderSourceType sourceType, Ref<CachedScriptFetcher>&& scriptFetcher) { return adoptRef(*new CachedScriptSourceProvider(cachedScript, sourceType, WTF::move(scriptFetcher))); }

    virtual ~CachedScriptSourceProvider()
    {
        protect(m_cachedScript)->removeClient(*this);
    }

    // CachedResourceClient.
    void ref() const final { JSC::SourceProvider::ref(); }
    void deref() const final { JSC::SourceProvider::deref(); }

    unsigned hash() const final;
    StringView source() const final;

    RefPtr<JSC::CachedBytecode> cachedBytecode() const final { return m_moduleCache.cachedBytecode(*this); }
    void cacheBytecode(const JSC::BytecodeCacheGenerator& generator) const final { m_moduleCache.cacheBytecode(*this, generator); }
    void updateCache(const JSC::UnlinkedFunctionExecutable* executable, const JSC::SourceCode&, JSC::CodeSpecializationKind kind, const JSC::UnlinkedFunctionCodeBlock* codeBlock) const final { m_moduleCache.updateCache(*this, executable, kind, codeBlock); }
    void commitCachedBytecode() const final { m_moduleCache.commitCachedBytecode(*this); }
    std::span<const uint8_t> cachedModuleRecord() const final { return m_moduleCache.cachedModuleRecord(*this); }
    void cacheModuleRecord(Vector<uint8_t>&& data) const final { m_moduleCache.cacheModuleRecord(*this, WTF::move(data)); }

    void withSourceConcurrently(const ScopedLambda<void(StringView)>& function) const final
    {
        // This can be called on any thread, including GC threads, so m_cachedScript cannot be protected here.
        SUPPRESS_UNCOUNTED_ARG m_cachedScript->withScriptConcurrently(isModuleType() ? CachedScript::ShouldDecodeAsUTF8Only::Yes : CachedScript::ShouldDecodeAsUTF8Only::No, function);
    }

private:
    CachedScriptSourceProvider(CachedScript* cachedScript, JSC::SourceProviderSourceType sourceType, Ref<CachedScriptFetcher>&& scriptFetcher)
        : SourceProvider(JSC::SourceOrigin { cachedScript->response().url(), WTF::move(scriptFetcher) }, String(cachedScript->response().url().string()), cachedScript->response().isRedirected() ? String(cachedScript->url().string()) : String(), cachedScript->requiresPrivacyProtections() ? JSC::SourceTaintedOrigin::KnownTainted : JSC::SourceTaintedOrigin::Untainted, TextPosition(), sourceType)
        , m_cachedScript(cachedScript)
    {
        cachedScript->addClient(*this);
        m_moduleCache.initialize(*this, sourceType == JSC::SourceProviderSourceType::Module);
    }

    const CachedResourceHandle<CachedScript> m_cachedScript;
    ModuleCacheState m_moduleCache;
};

inline unsigned CachedScriptSourceProvider::hash() const
{
    // Modules should always be decoded as UTF-8.
    // https://html.spec.whatwg.org/multipage/webappapis.html#fetch-a-single-module-script
    return protect(m_cachedScript)->scriptHash(isModuleType() ? CachedScript::ShouldDecodeAsUTF8Only::Yes : CachedScript::ShouldDecodeAsUTF8Only::No);
}

inline StringView CachedScriptSourceProvider::source() const
{
    // Modules should always be decoded as UTF-8.
    // https://html.spec.whatwg.org/multipage/webappapis.html#fetch-a-single-module-script
    return protect(m_cachedScript)->script(isModuleType() ? CachedScript::ShouldDecodeAsUTF8Only::Yes : CachedScript::ShouldDecodeAsUTF8Only::No);
}

} // namespace WebCore
