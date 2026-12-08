/*
 * Copyright (C) 2015-2025 Apple Inc. All rights reserved.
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
#include "JSModuleRecord.h"

#include "BuiltinNames.h"
#include "Interpreter.h"
#include "JSAsyncFunction.h"
#include "JSAsyncGeneratorFunction.h"
#include "JSCInlines.h"
#include "JSGeneratorFunction.h"
#include "JSMicrotask.h"
#include "JSModuleEnvironment.h"
#include "JSModuleLoader.h"
#include "JSModuleNamespaceObject.h"
#include "JSPromise.h"
#include "ModuleProgramExecutable.h"
#include "SourceProfiler.h"
#include "UnlinkedModuleProgramCodeBlock.h"
#include <wtf/text/MakeString.h>

namespace JSC {

const ClassInfo JSModuleRecord::s_info = { "ModuleRecord"_s, &Base::s_info, nullptr, nullptr, CREATE_METHOD_TABLE(JSModuleRecord) };

JSModuleRecord* JSModuleRecord::create(JSGlobalObject* globalObject, VM& vm, Structure* structure, const Identifier& moduleKey, const SourceCode& sourceCode, CodeFeatures features)
{
    JSModuleRecord* instance = new (NotNull, allocateCell<JSModuleRecord>(vm)) JSModuleRecord(vm, structure, moduleKey, sourceCode, features);
    instance->finishCreation(globalObject, vm);
    return instance;
}

JSModuleRecord::JSModuleRecord(VM& vm, Structure* structure, const Identifier& moduleKey, const SourceCode& sourceCode, CodeFeatures features)
    : Base(vm, structure, moduleKey, SourceProviderSourceType::Module)
    , m_sourceCode(sourceCode)
    , m_features(features)
{
}

void JSModuleRecord::destroy(JSCell* cell)
{
    JSModuleRecord* thisObject = static_cast<JSModuleRecord*>(cell);
    thisObject->JSModuleRecord::~JSModuleRecord();
}

void JSModuleRecord::finishCreation(JSGlobalObject* globalObject, VM& vm)
{
    Base::finishCreation(globalObject, vm);
    ASSERT(inherits(info()));
}

template<typename Visitor>
void JSModuleRecord::visitChildrenImpl(JSCell* cell, Visitor& visitor)
{
    JSModuleRecord* thisObject = uncheckedDowncast<JSModuleRecord>(cell);
    ASSERT_GC_OBJECT_INHERITS(thisObject, info());
    Base::visitChildren(thisObject, visitor);
    visitor.append(thisObject->m_moduleProgramExecutable);
}

DEFINE_VISIT_CHILDREN(JSModuleRecord);

bool JSModuleRecord::isTopLevelExecutionFinished() const
{
    JSValue state = internalField(Field::State).get();
    return !state.isNumber() || state.asInt32AsAnyInt() == std::to_underlying(State::Executing);
}

JSValue JSModuleRecord::evaluate(JSGlobalObject* globalObject, JSValue sentValue, JSValue resumeMode)
{
    if (!m_moduleProgramExecutable) {
        ASSERT_NOT_REACHED_WITH_MESSAGE("Can't evaluate a JSModuleRecord that has no executable");
        return jsUndefined();
    }

    VM& vm = globalObject->vm();
    auto scope = DECLARE_THROW_SCOPE(vm);

    if (JSValue error = evaluationError()) {
        scope.throwException(globalObject, error);
        return { };
    }

    ModuleProgramExecutable* executable = m_moduleProgramExecutable.get();
    JSValue resultOrAwaitedValue = vm.interpreter.executeModuleProgram(this, executable, globalObject, moduleEnvironment(), sentValue, resumeMode);
    RETURN_IF_EXCEPTION(scope, { });

    if (isTopLevelExecutionFinished())
        m_moduleProgramExecutable.clear();

    RELEASE_AND_RETURN(scope, resultOrAwaitedValue);
}

void JSModuleRecord::execute(JSGlobalObject* globalObject, JSPromise* capability)
{
    // ExecuteModule([capability])
    // https://tc39.es/ecma262/#sec-source-text-module-record-execute-module

    VM& vm = globalObject->vm();
    auto scope = DECLARE_THROW_SCOPE(vm);

    // 1. Let moduleContext be a new ECMAScript code execution context.
    // 2. Set the Function of moduleContext to null.
    // 3. Set the Realm of moduleContext to module.[[Realm]].
    // 4. Set the ScriptOrModule of moduleContext to module.
    // 5. Assert: module has been linked and declarations in its module environment have been instantiated.
    ASSERT(static_cast<int>(status()) >= static_cast<int>(Status::Linked));
    // 6. Set the VariableEnvironment of moduleContext to module.[[Environment]].
    // 7. Set the LexicalEnvironment of moduleContext to module.[[Environment]].
    // 8. Suspend the running execution context.
    // 9. If module.[[HasTLA]] is false, then
    if (!hasTLA()) {
        // 9.a. Assert: capability is not present.
        ASSERT(capability == nullptr);
        // 9.b. Push moduleContext onto the execution context stack; moduleContext is now the running execution context.
        // 9.c. Let result be Completion(Evaluation of module.[[ECMAScriptCode]]).
        globalObject->moduleLoader()->evaluate(globalObject, identifierToJSValue(vm, moduleKey()), this, nullptr, jsUndefined(), jsNumber(static_cast<int32_t>(ResumeMode::NormalMode)));
        // 9.d. Suspend moduleContext and remove it from the execution context stack.
        // 9.e. Resume the context that is now on the top of the execution context stack as the running execution context.
        // 9.f. If result is an abrupt completion, then
        // 9.f.i. Return ? result.
        RETURN_IF_EXCEPTION(scope, void());
    // 10. Else,
    } else {
        // 10.a. Assert: capability is a PromiseCapability Record.
        ASSERT(capability != nullptr);
        // 10.b. Perform AsyncBlockStart(capability, module.[[ECMAScriptCode]], moduleContext).
        asyncCapability(vm, capability);
        JSValue result = globalObject->moduleLoader()->evaluate(globalObject, identifierToJSValue(vm, moduleKey()), this, nullptr, jsUndefined(), jsNumber(static_cast<int32_t>(ResumeMode::NormalMode)));
        asyncModuleResolveEvaluation(globalObject, vm, scope, this, result);
    }
    // 11. Return unused.
}

ModuleProgramExecutable* JSModuleRecord::getOrMakeExecutable(JSGlobalObject* globalObject)
{
    ModuleProgramExecutable* executable = m_moduleProgramExecutable.get();
    if (executable)
        return executable;

    VM& vm = globalObject->vm();
    auto scope = DECLARE_THROW_SCOPE(vm);

    if (SourceProfiler::g_profilerHook) [[unlikely]]
        SourceProfiler::profile(SourceProfiler::Type::Module, sourceCode());

    executable = ModuleProgramExecutable::tryCreate(globalObject, sourceCode());
    RETURN_IF_EXCEPTION(scope, nullptr);
    m_moduleProgramExecutable.set(vm, this, executable);

    RELEASE_AND_RETURN(scope, executable);
}

// The serialized record: the requests, import, export and star export entries in the order the analyzer added them, so
// that a record made from it links and evaluates as the parsed one does. A string is a tag, then for a string its
// length and characters; the one symbol a record holds is the local name of `export default <expression>`.
static constexpr uint32_t serializedModuleRecordVersion = 1;

namespace {

enum class SerializedString : uint8_t { Null, Latin1, Char16, StarDefault };

class ModuleRecordEncoder {
public:
    template<typename T> void encode(T value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        m_buffer.append(asByteSpan(value));
    }

    void encode(UniquedStringImpl* string)
    {
        if (!string) {
            encode(SerializedString::Null);
            return;
        }
        if (string->isSymbol()) {
            if (string != Identifiers::starDefaultPrivateName().impl())
                m_failed = true;
            encode(SerializedString::StarDefault);
            return;
        }
        encode(string->is8Bit() ? SerializedString::Latin1 : SerializedString::Char16);
        encode(string->length());
        if (string->is8Bit())
            m_buffer.append(asBytes(string->span8()));
        else
            m_buffer.append(asBytes(string->span16()));
    }

    void encode(const Identifier& identifier) { encode(identifier.impl()); }

    Vector<uint8_t> take() { return m_failed ? Vector<uint8_t> { } : WTF::move(m_buffer); }

private:
    Vector<uint8_t> m_buffer;
    bool m_failed { false };
};

class ModuleRecordDecoder {
public:
    ModuleRecordDecoder(VM& vm, std::span<const uint8_t> data)
        : m_vm(vm)
        , m_data(data)
    {
    }

    template<typename T> bool decode(T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (m_data.size() < sizeof(T))
            return false;
        memcpySpan(asMutableByteSpan(value), consumeSpan(m_data, sizeof(T)));
        return true;
    }

    bool decode(Identifier& identifier)
    {
        SerializedString tag;
        if (!decode(tag))
            return false;
        switch (tag) {
        case SerializedString::Null:
            identifier = Identifier();
            return true;
        case SerializedString::StarDefault:
            identifier = Identifiers::starDefaultPrivateName();
            return true;
        case SerializedString::Latin1:
        case SerializedString::Char16: {
            unsigned length;
            if (!decode(length))
                return false;
            size_t size = tag == SerializedString::Latin1 ? length : length * sizeof(char16_t);
            if (m_data.size() < size)
                return false;
            auto bytes = consumeSpan(m_data, size);
            if (tag == SerializedString::Latin1)
                identifier = Identifier::fromString(m_vm, spanReinterpretCast<const Latin1Character>(bytes));
            else
                identifier = Identifier::fromString(m_vm, spanReinterpretCast<const char16_t>(bytes));
            return true;
        }
        }
        return false;
    }

    bool atEnd() const { return m_data.empty(); }

private:
    VM& m_vm;
    std::span<const uint8_t> m_data;
};

}

Vector<uint8_t> JSModuleRecord::serialize() const
{
    ModuleRecordEncoder encoder;
    encoder.encode(serializedModuleRecordVersion);
    encoder.encode(m_features);
    encoder.encode(hasTLA());

    encoder.encode(static_cast<uint32_t>(requestedModules().size()));
    for (auto& request : requestedModules()) {
        encoder.encode(request.m_specifier);
        encoder.encode(!!request.m_attributes);
        if (request.m_attributes)
            encoder.encode(request.m_attributes->type());
        encoder.encode(request.m_phase);
    }

    encoder.encode(static_cast<uint32_t>(importEntries().size()));
    for (auto& [localName, entry] : importEntries()) {
        encoder.encode(entry.type);
        encoder.encode(entry.phase);
        encoder.encode(entry.moduleRequestType);
        encoder.encode(entry.moduleRequest);
        encoder.encode(entry.importName);
        encoder.encode(entry.localName);
    }

    encoder.encode(static_cast<uint32_t>(exportEntries().size()));
    for (auto& [exportName, entry] : exportEntries()) {
        encoder.encode(entry.type);
        encoder.encode(entry.moduleRequestType);
        encoder.encode(entry.exportName);
        encoder.encode(entry.moduleName);
        encoder.encode(entry.importName);
        encoder.encode(entry.localName);
    }

    encoder.encode(static_cast<uint32_t>(starExportEntries().size()));
    for (auto& [moduleName, type] : starExportEntries()) {
        encoder.encode(moduleName.get());
        encoder.encode(type);
    }
    return encoder.take();
}

JSModuleRecord* JSModuleRecord::tryCreateFromSerialized(JSGlobalObject* globalObject, const Identifier& moduleKey, const SourceCode& sourceCode, std::span<const uint8_t> data)
{
    VM& vm = globalObject->vm();
    ModuleRecordDecoder decoder(vm, data);

    uint32_t version;
    CodeFeatures features;
    bool hasTLA;
    if (!decoder.decode(version) || version != serializedModuleRecordVersion || !decoder.decode(features) || !decoder.decode(hasTLA))
        return nullptr;

    JSModuleRecord* moduleRecord = create(globalObject, vm, globalObject->moduleRecordStructure(), moduleKey, sourceCode, features);
    moduleRecord->setHasTLA(hasTLA);

    uint32_t count;
    if (!decoder.decode(count))
        return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        Identifier specifier;
        bool hasAttributes;
        ScriptFetchParameters::Type type = ScriptFetchParameters::Type::None;
        ModulePhase phase;
        if (!decoder.decode(specifier) || !decoder.decode(hasAttributes) || (hasAttributes && !decoder.decode(type)) || !decoder.decode(phase))
            return nullptr;
        moduleRecord->appendRequestedModule(specifier, hasAttributes ? RefPtr { ScriptFetchParameters::create(type) } : nullptr, phase);
    }

    if (!decoder.decode(count))
        return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        ImportEntry entry;
        if (!decoder.decode(entry.type) || !decoder.decode(entry.phase) || !decoder.decode(entry.moduleRequestType)
            || !decoder.decode(entry.moduleRequest) || !decoder.decode(entry.importName) || !decoder.decode(entry.localName))
            return nullptr;
        moduleRecord->addImportEntry(entry);
    }

    if (!decoder.decode(count))
        return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        ExportEntry entry;
        if (!decoder.decode(entry.type) || !decoder.decode(entry.moduleRequestType) || !decoder.decode(entry.exportName)
            || !decoder.decode(entry.moduleName) || !decoder.decode(entry.importName) || !decoder.decode(entry.localName))
            return nullptr;
        moduleRecord->addExportEntry(entry);
    }

    if (!decoder.decode(count))
        return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        Identifier moduleName;
        ScriptFetchParameters::Type type;
        if (!decoder.decode(moduleName) || !decoder.decode(type))
            return nullptr;
        moduleRecord->addStarExportEntry(moduleName, type);
    }

    if (!decoder.atEnd())
        return nullptr;

    if (Options::dumpModuleRecord()) [[unlikely]]
        moduleRecord->dump();

    return moduleRecord;
}

} // namespace JSC
