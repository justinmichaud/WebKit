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

#include <JavaScriptCore/AbstractModuleRecord.h>
#include <JavaScriptCore/ParserModes.h>
#include <wtf/RefCounted.h>
#include <wtf/Vector.h>

namespace JSC {

class CachedUnlinkedModuleRecord;
class JSModuleRecord;
class SourceCode;

// The result of analyzing a module's imports and exports, without any of the per-realm state of a
// JSModuleRecord. The code cache saves it with the module's bytecode so that the module does not need
// to be parsed for analysis again; link() turns it back into a JSModuleRecord.
class UnlinkedModuleRecord : public RefCounted<UnlinkedModuleRecord> {
    WTF_MAKE_TZONE_ALLOCATED(UnlinkedModuleRecord);
    friend class CachedUnlinkedModuleRecord;

public:
    using ModuleRequest = AbstractModuleRecord::ModuleRequest;
    using ImportEntry = AbstractModuleRecord::ImportEntry;
    using ExportEntry = AbstractModuleRecord::ExportEntry;
    using StarExportEntry = std::pair<Identifier, ScriptFetchParameters::Type>;

    static Ref<UnlinkedModuleRecord> create(VM&, const JSModuleRecord&);

    JSModuleRecord* link(JSGlobalObject*, const Identifier& moduleKey, const SourceCode&) const;

    CodeFeatures features() const { return m_features; }
    bool hasTLA() const { return m_hasTLA; }
    const Vector<ModuleRequest>& requestedModules() const LIFETIME_BOUND { return m_requestedModules; }
    const Vector<ImportEntry>& importEntries() const LIFETIME_BOUND { return m_importEntries; }
    const Vector<ExportEntry>& exportEntries() const LIFETIME_BOUND { return m_exportEntries; }
    const Vector<StarExportEntry>& starExportEntries() const LIFETIME_BOUND { return m_starExportEntries; }

    JS_EXPORT_PRIVATE void dump(PrintStream&) const;

private:
    UnlinkedModuleRecord() = default;

    CodeFeatures m_features { NoFeatures };
    bool m_hasTLA { false };
    // These are all kept in the order the analyzer found them, since linking and evaluation depend on it.
    Vector<ModuleRequest> m_requestedModules;
    Vector<ImportEntry> m_importEntries;
    Vector<ExportEntry> m_exportEntries;
    Vector<StarExportEntry> m_starExportEntries;
};

} // namespace JSC
