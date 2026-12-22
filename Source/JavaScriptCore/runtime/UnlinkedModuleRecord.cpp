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

namespace JSC {

WTF_MAKE_TZONE_ALLOCATED_IMPL(UnlinkedModuleRecord);

Ref<UnlinkedModuleRecord> UnlinkedModuleRecord::create(VM& vm, const JSModuleRecord& moduleRecord)
{
    Ref result = adoptRef(*new UnlinkedModuleRecord);
    result->m_features = moduleRecord.features();
    result->m_hasTLA = moduleRecord.hasTLA();
    result->m_requestedModules = moduleRecord.requestedModules();
    result->m_importEntries = copyToVector(moduleRecord.importEntries().values());
    result->m_exportEntries = copyToVector(moduleRecord.exportEntries().values());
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

} // namespace JSC
