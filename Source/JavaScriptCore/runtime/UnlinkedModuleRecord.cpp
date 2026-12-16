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

#include "config.h"
#include "UnlinkedModuleRecord.h"

#include "JSCInlines.h"
#include "JSModuleRecord.h"
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/MakeString.h>

namespace JSC {

WTF_MAKE_TZONE_ALLOCATED_IMPL(UnlinkedModuleRecord);

Ref<UnlinkedModuleRecord> UnlinkedModuleRecord::create(VM& vm, const JSModuleRecord& moduleRecord)
{
    Ref result = adoptRef(*new UnlinkedModuleRecord);
    result->m_features = moduleRecord.features();
    result->m_hasTLA = moduleRecord.hasTLA();
    result->m_requestedModules = moduleRecord.requestedModules();
    result->m_importEntries = WTF::map(moduleRecord.importEntries(), [](const auto& pair) {
        return pair.value;
    });
    result->m_exportEntries = WTF::map(moduleRecord.exportEntries(), [](const auto& pair) {
        return pair.value;
    });
    result->m_starExportEntries = WTF::map(moduleRecord.starExportEntries(), [&](const auto& entry) {
        return StarExportEntry { Identifier::fromUid(vm, entry.first.get()), entry.second };
    });
    return result;
}

JSModuleRecord* UnlinkedModuleRecord::link(JSGlobalObject* globalObject, const Identifier& moduleKey, const SourceCode& sourceCode) const
{
    VM& vm = globalObject->vm();
    JSModuleRecord* moduleRecord = JSModuleRecord::create(globalObject, vm, globalObject->moduleRecordStructure(), moduleKey, sourceCode, m_features);
    for (const auto& request : m_requestedModules)
        moduleRecord->appendRequestedModule(request.m_specifier, RefPtr { request.m_attributes }, request.m_phase);
    for (const auto& entry : m_importEntries)
        moduleRecord->addImportEntry(entry);
    for (const auto& entry : m_exportEntries)
        moduleRecord->addExportEntry(entry);
    for (const auto& [moduleName, moduleRequestType] : m_starExportEntries)
        moduleRecord->addStarExportEntry(moduleName, moduleRequestType);
    moduleRecord->setHasTLA(m_hasTLA);
    return moduleRecord;
}

static String printableName(const Identifier& identifier)
{
    if (identifier.isNull())
        return "<null>"_s;
    if (identifier.isSymbol())
        return identifier.string();
    return makeString('\'', identifier.string(), '\'');
}

static ASCIILiteral typeName(ScriptFetchParameters::Type type)
{
    switch (type) {
    case ScriptFetchParameters::Type::None: return "none"_s;
    case ScriptFetchParameters::Type::JavaScript: return "javascript"_s;
    case ScriptFetchParameters::Type::WebAssembly: return "webassembly"_s;
    case ScriptFetchParameters::Type::JSON: return "json"_s;
    case ScriptFetchParameters::Type::Text: return "text"_s;
    case ScriptFetchParameters::Type::CSS: return "css"_s;
    }
    return "<invalid>"_s;
}

static ASCIILiteral phaseName(AbstractModuleRecord::ModulePhase phase)
{
    return phase == AbstractModuleRecord::ModulePhase::Defer ? "defer"_s : "evaluation"_s;
}

void UnlinkedModuleRecord::dump(PrintStream& out) const
{
    out.println("UnlinkedModuleRecord features(", RawHex(m_features), "), hasTLA(", m_hasTLA, ")");

    out.println("    Dependencies: ", m_requestedModules.size(), " modules");
    for (const auto& request : m_requestedModules)
        out.println("      module(", printableName(request.m_specifier), "), type(", request.m_attributes ? typeName(request.m_attributes->type()) : "<no attributes>"_s, "), phase(", phaseName(request.m_phase), ")");

    out.println("    Import: ", m_importEntries.size(), " entries");
    for (const auto& entry : m_importEntries) {
        out.println("      [", entry.type == AbstractModuleRecord::ImportEntryType::Namespace ? "Namespace"_s : "Single"_s, "] import(", printableName(entry.importName), "), local(", printableName(entry.localName), "), module(", printableName(entry.moduleRequest), "), type(", typeName(entry.moduleRequestType), "), phase(", phaseName(entry.phase), ")");
    }

    out.println("    Export: ", m_exportEntries.size() + m_starExportEntries.size(), " entries");
    for (const auto& entry : m_exportEntries) {
        switch (entry.type) {
        case ExportEntry::Type::Local:
            out.println("      [Local] export(", printableName(entry.exportName), "), local(", printableName(entry.localName), ")");
            break;
        case ExportEntry::Type::Indirect:
            out.println("      [Indirect] export(", printableName(entry.exportName), "), import(", printableName(entry.importName), "), module(", printableName(entry.moduleName), "), type(", typeName(entry.moduleRequestType), ")");
            break;
        case ExportEntry::Type::Namespace:
            out.println("      [Namespace] export(", printableName(entry.exportName), "), module(", printableName(entry.moduleName), "), type(", typeName(entry.moduleRequestType), ")");
            break;
        }
    }
    for (const auto& [moduleName, moduleRequestType] : m_starExportEntries)
        out.println("      [Star] module(", printableName(moduleName), "), type(", typeName(moduleRequestType), ")");
}

} // namespace JSC
