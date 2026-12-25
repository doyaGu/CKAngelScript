#include "ScriptCache.h"
#include "CKAngelScript.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "ScriptAngelScriptGc.h"
#include "ScriptApiSupport.h"
#include "ScriptBuilder.h"
#include "ScriptManager.h"
#include "ScriptSourcePaths.h"

static std::vector<std::string> g_EmptyMetadata;

static const std::vector<std::string> &GetVectorMetadata(const std::map<int, std::vector<std::string> > &m, int key) {
    auto it = m.find(key);
    if (it != m.end()) {
        return it->second;
    }
    return g_EmptyMetadata;
}

namespace {

void DiscardCachedScript(const std::shared_ptr<CachedScript> &script) {
    if (script) {
        script->Discard();
    }
}

void DiscardCachedScripts(const std::vector<std::shared_ptr<CachedScript>> &scripts) {
    for (const std::shared_ptr<CachedScript> &script : scripts) {
        DiscardCachedScript(script);
    }
}

bool SourceStateHasCode(const CachedScriptSourceState &state, size_t index) {
    return index < state.SectionHasCode.size() && state.SectionHasCode[index] != 0;
}

bool HasValidSourceState(const CachedScriptSourceState &state) {
    if (state.SectionHasCode.size() != state.Sections.size()) {
        return false;
    }

    std::unordered_set<std::string> sectionNames;
    std::unordered_set<std::string> snapshotNames;
    for (size_t i = 0; i < state.Sections.size(); ++i) {
        const std::string &sectionName = std::get<0>(state.Sections[i]);
        if (sectionName.empty() || !sectionNames.insert(sectionName).second) {
            return false;
        }

        if (state.SourceSnapshotSections) {
            const std::string normalized = ScriptSourcePaths::NormalizeSectionName(sectionName);
            if (normalized.empty() || !snapshotNames.insert(normalized).second) {
                return false;
            }
        }
    }

    if (state.SourceSnapshotSections) {
        for (size_t i = 0; i < state.Sections.size(); ++i) {
            if (!SourceStateHasCode(state, i)) {
                return false;
            }
        }
    }

    return true;
}

bool HasValidSectionLayout(const CachedScript &script) {
    return HasValidSourceState(script.CaptureSourceState());
}

bool HasSnapshotSectionNameConflict(const std::vector<std::tuple<std::string, std::string>> &sections,
                                    const std::string &name) {
    const std::string normalizedName = ScriptSourcePaths::NormalizeSectionName(name);
    for (const auto &section : sections) {
        const std::string &existingName = std::get<0>(section);
        if (existingName != name &&
            ScriptSourcePaths::NormalizeSectionName(existingName) == normalizedName) {
            return true;
        }
    }
    return false;
}

} // namespace

static int PragmaCallback(const std::string &pragmaText, ScriptBuilder &builder, void * /*userParam*/) {
    asIScriptEngine *engine = builder.GetEngine();

    // Filter the pragmaText so only what is of interest remains
    // With this the user can add comments and use different whitespaces without affecting the result
    asUINT pos = 0;
    asUINT length = 0;
    std::string cleanText;
    while (pos < pragmaText.size()) {
        asETokenClass tokenClass = engine->ParseToken(pragmaText.c_str() + pos, 0, &length);
        if (tokenClass == asTC_IDENTIFIER || tokenClass == asTC_KEYWORD || tokenClass == asTC_VALUE) {
            std::string token = pragmaText.substr(pos, length);
            cleanText += " " + token;
        }
        if (tokenClass == asTC_UNKNOWN)
            return -1;
        pos += length;
    }

    // The #pragma directive was not accepted
    return -1;
}

namespace {

struct SnapshotSection {
    std::string Name;
    std::string Code;
};

struct BuildIncludeContext {
    std::unordered_map<std::string, SnapshotSection> Sections;
    std::vector<ScriptIncludeEdge> *IncludeEdges = nullptr;
    std::string PackageRoot;
    const CachedScript *Managed = nullptr;
    bool UseSnapshotSections = false;
};

void RecordIncludeEdge(std::vector<ScriptIncludeEdge> *includeEdges,
                       const char *from,
                       const std::string &to,
                       bool resolvedFromSnapshot) {
    if (!includeEdges) {
        return;
    }
    ScriptIncludeEdge edge;
    edge.FromSection = from ? from : "";
    edge.ToSection = to;
    edge.ResolvedFromSnapshot = resolvedFromSnapshot;
    includeEdges->push_back(std::move(edge));
}

int RecordingIncludeCallback(const char *include,
                             const char *from,
                             ScriptBuilder *builder,
                             void *userParam) {
    auto *context = static_cast<BuildIncludeContext *>(userParam);
    if (!context || !builder)
        return -1;

    if (!context->UseSnapshotSections) {
        if (context->PackageRoot.empty()) {
            context->PackageRoot = ScriptSourcePaths::DetectPackageRoot(from);
        }
        const std::string resolved = ScriptSourcePaths::ResolveFileIncludeName(
            include,
            from,
            context->PackageRoot.c_str());
        const int r = builder->AddSectionFromFile(resolved.c_str());
        if (r < 0) {
            return r;
        }
        RecordIncludeEdge(context->IncludeEdges, from, resolved, false);
        return r;
    }

    std::string key;
    if (!context->Managed) {
        key = ScriptSourcePaths::ResolveSnapshotIncludeName(include, from);
    } else if (!context->Managed->mappedIncludes) {
        key = include ? include : "";
    } else {
        const auto &mapping = context->Managed->managedIncludes;
        const auto alias = mapping.find(include ? include : "");
        if (alias != mapping.end())
            key = alias->second;
    }
    const auto it = context->Sections.find(key);
    if (it == context->Sections.end()) {
        asIScriptEngine *engine = builder->GetEngine();
        if (engine) {
            const std::string message = "Failed to resolve snapshot include '" +
                                        std::string(include ? include : "") + "'";
            engine->WriteMessage(from ? from : "", 0, 0, asMSGTYPE_ERROR, message.c_str());
        }
        return -1;
    }

    const SnapshotSection &section = it->second;
    RecordIncludeEdge(context->IncludeEdges, from, section.Name, true);
    return builder->AddSectionFromMemory(section.Name.c_str(),
                                         section.Code.c_str(),
                                         static_cast<unsigned int>(section.Code.size()),
                                         0);
}

} // namespace

std::vector<std::string> &ScriptMetadata::GetMetadataForType(int typeId) {
    auto it = typeMetadataMap.find(typeId);
    if (it != typeMetadataMap.end())
        return it->second;

    return g_EmptyMetadata;
}

std::vector<std::string> &ScriptMetadata::GetMetadataForFunc(asIScriptFunction *func) {
    if (func) {
        auto it = funcMetadataMap.find(func->GetId());
        if (it != funcMetadataMap.end())
            return it->second;
    }

    return g_EmptyMetadata;
}

std::vector<std::string> &ScriptMetadata::GetMetadataForVar(int varIdx) {
    auto it = varMetadataMap.find(varIdx);
    if (it != varMetadataMap.end())
        return it->second;

    return g_EmptyMetadata;
}

std::vector<std::string> &ScriptMetadata::GetMetadataForTypeProperty(int typeId, int varIdx) {
    auto typeIt = classMetadataMap.find(typeId);
    if (typeIt == classMetadataMap.end()) return g_EmptyMetadata;

    auto propIt = typeIt->second.varMetadataMap.find(varIdx);
    if (propIt == typeIt->second.varMetadataMap.end()) return g_EmptyMetadata;

    return propIt->second;
}

std::vector<std::string> &ScriptMetadata::GetMetadataForTypeMethod(int typeId, asIScriptFunction *method) {
    if (method) {
        auto typeIt = classMetadataMap.find(typeId);
        if (typeIt == classMetadataMap.end()) return g_EmptyMetadata;

        auto methodIt = typeIt->second.funcMetadataMap.find(method->GetId());
        if (methodIt == typeIt->second.funcMetadataMap.end()) return g_EmptyMetadata;

        return methodIt->second;
    }

    return g_EmptyMetadata;
}

void ScriptMetadata::Extract(ScriptBuilder &builder, ScriptMetadata &outMetadata) {
#if AS_PROCESS_METADATA == 1
    // For each global type
    {
        // We can query the engine for the number of types, or we can query
        // the builder’s maps if it exposes them publicly. We'll do something
        // simplistic: we’ll look at the builder's typeMetadataMap, etc.

        // The builder in the snippet has internal maps.
        // We can get them by calling the builder’s "GetMetadataForType(typeId)"
        // for each known type ID in the module, etc.

        asIScriptModule *module = builder.GetModule();
        if (!module) return;

        // Extract global variables
        int varCount = module->GetGlobalVarCount();
        for (int i = 0; i < varCount; ++i) {
            std::vector<std::string> meta = builder.GetMetadataForVar(i);
            if (!meta.empty()) {
                outMetadata.varMetadataMap[i] = meta;
            }
        }

        // Extract global functions
        int funcCount = module->GetFunctionCount();
        for (int f = 0; f < funcCount; ++f) {
            asIScriptFunction *func = module->GetFunctionByIndex(f);
            if (!func) continue;

            std::vector<std::string> meta = builder.GetMetadataForFunc(func);
            if (!meta.empty()) {
                // store by function Id
                outMetadata.funcMetadataMap[func->GetId()] = meta;
            }
        }

        // Extract object types
        int typeCount = module->GetObjectTypeCount();
        for (int t = 0; t < typeCount; ++t) {
            asITypeInfo *typeInfo = module->GetObjectTypeByIndex(t);
            if (!typeInfo) continue;

            int typeId = typeInfo->GetTypeId();
            std::vector<std::string> meta = builder.GetMetadataForType(typeId);
            if (!meta.empty()) {
                outMetadata.typeMetadataMap[typeId] = meta;
            }

            // Now for each property in the type
            int propCount = typeInfo->GetPropertyCount();
            for (int p = 0; p < propCount; ++p) {
                std::vector<std::string> propMeta = builder.GetMetadataForTypeProperty(typeId, p);
                if (!propMeta.empty()) {
                    // If we haven't created a class metadata yet, do so
                    auto itClass = outMetadata.classMetadataMap.find(typeId);
                    if (itClass == outMetadata.classMetadataMap.end()) {
                        // Use the type name
                        ScriptMetadata::ClassMetadata cm(typeInfo->GetName());
                        outMetadata.classMetadataMap[typeId] = cm;
                    }
                    outMetadata.classMetadataMap[typeId].varMetadataMap[p] = propMeta;
                }
            }

            // And each method
            int methCount = typeInfo->GetMethodCount();
            for (int m = 0; m < methCount; ++m) {
                asIScriptFunction *method = typeInfo->GetMethodByIndex(m, false);
                asIScriptFunction *virtualMethod = typeInfo->GetMethodByIndex(m, true);
                if (!method && !virtualMethod) continue;

                std::vector<std::string> methodMeta = builder.GetMetadataForTypeMethod(typeId, method);
                if (methodMeta.empty() && virtualMethod && virtualMethod != method) {
                    methodMeta = builder.GetMetadataForTypeMethod(typeId, virtualMethod);
                }
                if (!methodMeta.empty()) {
                    auto itClass = outMetadata.classMetadataMap.find(typeId);
                    if (itClass == outMetadata.classMetadataMap.end()) {
                        ScriptMetadata::ClassMetadata cm(typeInfo->GetName());
                        outMetadata.classMetadataMap[typeId] = cm;
                    }
                    if (method) {
                        outMetadata.classMetadataMap[typeId].funcMetadataMap[method->GetId()] = methodMeta;
                    }
                    if (virtualMethod && virtualMethod != method) {
                        outMetadata.classMetadataMap[typeId].funcMetadataMap[virtualMethod->GetId()] = methodMeta;
                    }
                }
            }
        }
    }
#else
    (void)builder;
    (void)outMetadata;
    // If metadata processing is disabled, do nothing.
#endif
}

namespace {

static std::string QualifiedName(const char *nameSpace, const char *name) {
    std::string result;
    if (nameSpace && nameSpace[0] != '\0') {
        result += nameSpace;
        result += "::";
    }
    result += name ? name : "";
    return result;
}

static asITypeInfo *FindMatchingType(asIScriptModule *module, asITypeInfo *sourceType) {
    if (!module || !sourceType)
        return nullptr;

    const std::string qualified = QualifiedName(sourceType->GetNamespace(), sourceType->GetName());
    asITypeInfo *target = module->GetTypeInfoByDecl(qualified.c_str());
    if (target)
        return target;

    const char *sourceName = sourceType->GetName();
    const char *sourceNamespace = sourceType->GetNamespace();
    for (asUINT i = 0; i < module->GetObjectTypeCount(); ++i) {
        asITypeInfo *candidate = module->GetObjectTypeByIndex(i);
        if (!candidate)
            continue;
        const char *candidateName = candidate->GetName();
        const char *candidateNamespace = candidate->GetNamespace();
        if (std::strcmp(candidateName ? candidateName : "", sourceName ? sourceName : "") == 0 &&
            std::strcmp(candidateNamespace ? candidateNamespace : "", sourceNamespace ? sourceNamespace : "") == 0) {
            return candidate;
        }
    }
    return nullptr;
}

static asIScriptFunction *FindMatchingGlobalFunction(asIScriptModule *module, asIScriptFunction *sourceFunction) {
    if (!module || !sourceFunction)
        return nullptr;

    const char *declView = sourceFunction->GetDeclaration(false, true, false);
    const std::string decl = declView ? declView : "";
    if (!decl.empty()) {
        for (asUINT i = 0; i < module->GetFunctionCount(); ++i) {
            asIScriptFunction *candidate = module->GetFunctionByIndex(i);
            const char *candidateDecl = candidate ? candidate->GetDeclaration(false, true, false) : nullptr;
            if (candidateDecl && decl == candidateDecl)
                return candidate;
        }
    }
    return nullptr;
}

static asIScriptFunction *FindMatchingMethod(asITypeInfo *type, const char *declaration) {
    if (!type || !declaration || declaration[0] == '\0')
        return nullptr;

    const std::string requestedDeclaration = declaration;
    for (asUINT i = 0; i < type->GetMethodCount(); ++i) {
        asIScriptFunction *candidate = type->GetMethodByIndex(i, false);
        const char *candidateDecl = candidate ? candidate->GetDeclaration(false, true, false) : nullptr;
        if (candidateDecl && requestedDeclaration == candidateDecl)
            return candidate;
    }

    return nullptr;
}

static int FindMatchingGlobalVar(asIScriptModule *module, const char *declaration) {
    if (!module || !declaration || declaration[0] == '\0')
        return -1;
    const int index = module->GetGlobalVarIndexByDecl(declaration);
    if (index >= 0)
        return index;

    for (asUINT i = 0; i < module->GetGlobalVarCount(); ++i) {
        const char *candidateDecl = module->GetGlobalVarDeclaration(i, true);
        if (candidateDecl && std::strcmp(candidateDecl, declaration) == 0)
            return static_cast<int>(i);
    }
    return -1;
}

static int FindMatchingProperty(asITypeInfo *type, const char *declaration) {
    if (!type || !declaration || declaration[0] == '\0')
        return -1;
    const std::string requestedDeclaration = declaration;
    for (asUINT i = 0; i < type->GetPropertyCount(); ++i) {
        const char *candidateDecl = type->GetPropertyDeclaration(i, true);
        if (candidateDecl && requestedDeclaration == candidateDecl)
            return static_cast<int>(i);
    }
    return -1;
}

} // namespace

bool ScriptMetadata::RemapForModule(asIScriptModule *fromModule,
                                    asIScriptModule *toModule,
                                    const ScriptMetadata &fromMetadata,
                                    ScriptMetadata &outMetadata) {
    outMetadata.Clear();
    if (!fromModule || !toModule)
        return false;

    asIScriptEngine *engine = fromModule->GetEngine();
    if (!engine)
        return false;

    bool complete = true;
    for (const auto &entry : fromMetadata.typeMetadataMap) {
        asITypeInfo *sourceType = ScriptApiSupport::FindModuleObjectTypeById(fromModule, entry.first);
        if (!sourceType)
            sourceType = engine->GetTypeInfoById(entry.first);
        asITypeInfo *targetType = FindMatchingType(toModule, sourceType);
        if (targetType) {
            outMetadata.typeMetadataMap[targetType->GetTypeId()] = entry.second;
        } else {
            complete = false;
        }
    }

    for (const auto &entry : fromMetadata.funcMetadataMap) {
        asIScriptFunction *sourceFunction = ScriptApiSupport::FindModuleFunctionById(fromModule, entry.first);
        if (!sourceFunction)
            sourceFunction = engine->GetFunctionById(entry.first);
        asIScriptFunction *targetFunction = FindMatchingGlobalFunction(toModule, sourceFunction);
        if (targetFunction) {
            outMetadata.funcMetadataMap[targetFunction->GetId()] = entry.second;
        } else {
            complete = false;
        }
    }

    for (const auto &entry : fromMetadata.varMetadataMap) {
        const char *declarationView = fromModule->GetGlobalVarDeclaration(static_cast<asUINT>(entry.first), true);
        const std::string declaration = declarationView ? declarationView : "";
        const int targetIndex = FindMatchingGlobalVar(toModule, declaration.c_str());
        if (targetIndex >= 0) {
            outMetadata.varMetadataMap[targetIndex] = entry.second;
        } else {
            complete = false;
        }
    }

    for (const auto &entry : fromMetadata.classMetadataMap) {
        asITypeInfo *sourceType = ScriptApiSupport::FindModuleObjectTypeById(fromModule, entry.first);
        if (!sourceType)
            sourceType = engine->GetTypeInfoById(entry.first);
        asITypeInfo *targetType = FindMatchingType(toModule, sourceType);
        if (!sourceType || !targetType) {
            complete = false;
            continue;
        }

        ScriptMetadata::ClassMetadata classMetadata(targetType->GetName() ? targetType->GetName() : "");
        for (const auto &methodEntry : entry.second.funcMetadataMap) {
            asIScriptFunction *sourceMethod = ScriptApiSupport::FindTypeMethodById(sourceType, methodEntry.first, false);
            if (!sourceMethod)
                sourceMethod = engine->GetFunctionById(methodEntry.first);
            const char *declarationView = sourceMethod ? sourceMethod->GetDeclaration(false, true, false) : nullptr;
            const std::string declaration = declarationView ? declarationView : "";
            asIScriptFunction *targetMethod = FindMatchingMethod(targetType, declaration.c_str());
            if (targetMethod) {
                classMetadata.funcMetadataMap[targetMethod->GetId()] = methodEntry.second;
            } else {
                complete = false;
            }
        }

        for (const auto &propertyEntry : entry.second.varMetadataMap) {
            const char *declarationView =
                sourceType->GetPropertyDeclaration(static_cast<asUINT>(propertyEntry.first), true);
            const std::string declaration = declarationView ? declarationView : "";
            const int targetIndex = FindMatchingProperty(targetType, declaration.c_str());
            if (targetIndex >= 0) {
                classMetadata.varMetadataMap[targetIndex] = propertyEntry.second;
            } else {
                complete = false;
            }
        }

        outMetadata.classMetadataMap[targetType->GetTypeId()] = std::move(classMetadata);
    }

    return complete;
}

CachedScript::~CachedScript() {
    if (module) {
        ScriptDiscardModuleWithGarbageCollection(module);
        module = nullptr;
    }
}

asIScriptModule *CachedScript::GetScriptModule() const { return module; }

bool CachedScript::Build(asIScriptEngine *engine) {
    if (module)
        return true;

    if (!engine) {
        return false;
    }

    if (!HasValidSectionLayout(*this)) {
        engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Invalid section cache layout");
        return false;
    }

    // Prepare the script builder
    ScriptBuilder builder;
    includeEdges.clear();
    BuildIncludeContext includeContext;
    includeContext.IncludeEdges = &includeEdges;
    includeContext.Managed = managedFiles ? this : nullptr;
    includeContext.UseSnapshotSections = sourceSnapshotSections;
    if (sourceSnapshotSections) {
        for (const auto &section : sections) {
            SnapshotSection snapshotSection;
            snapshotSection.Name = std::get<0>(section);
            snapshotSection.Code = std::get<1>(section);
            includeContext.Sections[managedFiles ? snapshotSection.Name : ScriptSourcePaths::NormalizeSectionName(snapshotSection.Name)] =
                std::move(snapshotSection);
        }
    }
    builder.SetIncludeCallback(RecordingIncludeCallback, &includeContext);
    builder.SetPragmaCallback(PragmaCallback, nullptr);

#if CKVERSION == 0x13022002
    builder.DefineWord("VT21");
#elif CKVERSION == 0x05082002
    builder.DefineWord("VT25");
#elif CKVERSION == 0x26052005
    builder.DefineWord("VT35");
#endif

    // Start a new module
    int r = builder.StartNewModule(engine, name.c_str());
    auto discardBuilderModule = [&builder]() {
        asIScriptModule *builderModule = builder.GetModule();
        if (builderModule) {
            ScriptDiscardModuleWithGarbageCollection(builderModule);
        }
    };
    if (r < 0) {
        engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Failed to create module");
        return false;
    }

    if (managedFiles) {
        if (!sourceSnapshotSections || !builder.GetModule()) {
            discardBuilderModule();
            return false;
        }
        builder.GetModule()->SetAccessMask(CKAS_MANAGED_ACCESS_MASK);
    }

    // Add the script file. Snapshot sections use section[0] as the entry and
    // resolve any included sections from the in-memory map above.
    const size_t sectionCount = sourceSnapshotSections && !sections.empty() ? 1 : sections.size();
    for (size_t i = 0; i < sectionCount; ++i) {
        auto &section = sections[i];
        std::string &filename = std::get<0>(section);
        std::string &code = std::get<1>(section);
        const bool hasCode = HasSectionCode(i);

        if (hasCode) {
            if (code.size() > static_cast<size_t>(UINT_MAX)) {
                discardBuilderModule();
                engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Memory section is too large");
                return false;
            }
            const char *sectionCode = code.empty() ? "\n" : code.c_str();
            const unsigned int sectionSize = code.empty() ? 1u : static_cast<unsigned int>(code.size());
            r = builder.AddSectionFromMemory(filename.c_str(),
                                             sectionCode,
                                             sectionSize,
                                             0);
            if (r < 0) {
                discardBuilderModule();
                engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Failed to load section from memory");
                return false;
            }
        } else {
            auto *man = ScriptManager::GetManager(engine);
            if (!man) {
                discardBuilderModule();
                engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Script manager is unavailable");
                return false;
            }
            XString resolvedFilename = filename.c_str();
            man->ResolveScriptFileName(resolvedFilename);

            r = builder.AddSectionFromFile(resolvedFilename.CStr());
            if (r < 0) {
                discardBuilderModule();
                engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Failed to load section from file");
                return false;
            }
        }
    }

    // Build the module
    if (managedFiles) {
        // The engine property is shared with ordinary hosts. Limit the scope
        // to the build and restore it even on compiler or callback failure.
        constexpr auto prop = asEP_INIT_GLOBAL_VARS_AFTER_BUILD;
        struct RestoreInit {
            asIScriptEngine *engine;
            asPWORD previous;
            bool active = true;
            bool Restore() {
                active = engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, previous) < 0;
                return !active;
            }
            ~RestoreInit() { if (active) Restore(); }
        } restore{engine, engine->GetEngineProperty(prop)};
        if (engine->SetEngineProperty(prop, false) < 0) {
            discardBuilderModule();
            return false;
        }
        r = builder.BuildModule();
        if (!restore.Restore())
            r = asERROR;
    } else {
        r = builder.BuildModule();
    }
    if (r < 0) {
        discardBuilderModule();
        engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Failed to build module");
        return false;
    }

    // Retrieve the compiled module
    module = builder.GetModule();
    if (!module) {
        discardBuilderModule();
        engine->WriteMessage(name.c_str(), 0, 0, asMSGTYPE_ERROR, "[CachedScript] Failed to retrieve module");
        return false;
    }

    // Extract metadata from the builder
#if AS_PROCESS_METADATA == 1
    ScriptMetadata::Extract(builder, metadata);
#endif

    return true;
}

bool CachedScript::Discard() {
    if (module) {
        ScriptDiscardModuleWithGarbageCollection(module);
        module = nullptr;
        ClearMetadata();
        return true;
    }
    return false;
}

const char *CachedScript::GetName() const {
    return name.c_str();
}

int CachedScript::GetSectionCount() const {
    return static_cast<int>(sections.size());
}

const char *CachedScript::GetSectionFilename(int index) const {
    if (index < 0 || index >= (int) sections.size())
        return nullptr;
    return std::get<0>(sections[index]).c_str();
}

const char *CachedScript::GetSectionCode(int index) const {
    if (index < 0 || index >= (int) sections.size())
        return nullptr;
    return std::get<1>(sections[index]).c_str();
}

CachedScriptSourceState CachedScript::CaptureSourceState() const {
    CachedScriptSourceState state;
    state.Sections = sections;
    state.SectionHasCode = sectionHasCode;
    state.IncludeEdges = includeEdges;
    state.Metadata = metadata;
    state.SourceSnapshotSections = sourceSnapshotSections;
    return state;
}

bool CachedScript::RestoreSourceState(const CachedScriptSourceState &state) {
    if (module || !HasValidSourceState(state)) {
        return false;
    }

    sections = state.Sections;
    sectionHasCode = state.SectionHasCode;
    includeEdges = state.IncludeEdges;
    metadata = state.Metadata;
    sourceSnapshotSections = state.SourceSnapshotSections;
    return true;
}

bool CachedScript::SetSourceSnapshotSections(bool enabled) {
    if (module || sectionHasCode.size() != sections.size()) {
        return false;
    }

    if (enabled) {
        for (size_t i = 0; i < sections.size(); ++i) {
            if (!HasSectionCode(i)) {
                return false;
            }
        }
    }

    sourceSnapshotSections = enabled;
    return true;
}

bool CachedScript::IsSourceSnapshotSections() const {
    return sourceSnapshotSections;
}

const std::vector<std::tuple<std::string, std::string>> &CachedScript::GetSections() const {
    return sections;
}

const std::vector<ScriptIncludeEdge> &CachedScript::GetIncludeEdges() const {
    return includeEdges;
}

bool CachedScript::AddFileSection(const std::string &name) {
    if (module || sourceSnapshotSections || name.empty() || sectionHasCode.size() != sections.size()) {
        return false;
    }

    auto it = std::find_if(sections.begin(), sections.end(),
                           [&name](const std::tuple<std::string, std::string> &section) {
                               return std::get<0>(section) == name;
                           });
    if (it != sections.end()) {
        return false;
    }

    sections.emplace_back(name, std::string());
    sectionHasCode.push_back(0);
    return true;
}

bool CachedScript::AddMemorySection(const std::string &name, const std::string &code) {
    if (module || name.empty() || sectionHasCode.size() != sections.size()) {
        return false;
    }

    if (sourceSnapshotSections && HasSnapshotSectionNameConflict(sections, name)) {
        return false;
    }

    auto it = std::find_if(sections.begin(), sections.end(),
                           [&name](const std::tuple<std::string, std::string> &section) {
                               return std::get<0>(section) == name;
                           });
    if (it != sections.end()) {
        const size_t index = static_cast<size_t>(it - sections.begin());
        std::get<1>(*it) = code;
        sectionHasCode[index] = 1;
        return true;
    }

    sections.emplace_back(name, code);
    sectionHasCode.push_back(1);
    return true;
}

bool CachedScript::HasSectionCode(size_t index) const {
    return index < sectionHasCode.size() && sectionHasCode[index] != 0;
}

bool CachedScript::LoadFromChunk(CKStateChunk *chunk) {
    if (!chunk) {
        return false;
    }

    chunk->StartRead();
    const int chunkDataSize = chunk->GetDataSize();
    auto fail = [chunk]() {
        chunk->CloseChunk();
        return false;
    };

    if (!chunk->SeekIdentifier(SCRIPTCACHE_IDENTIFIER)) {
        return fail();
    }

    const int version = chunk->ReadInt();
    if (version != SCRIPTCACHE_VERSION) {
        return fail();
    }

    // Read the script name
    char *str = nullptr;
    chunk->ReadString(&str);
    if (!str) {
        return fail();
    }
    std::string loadedName = str;
    CKDeletePointer(str);
    str = nullptr;

    const bool loadedSourceSnapshotSections = chunk->ReadInt() != 0;

    const int numSections = chunk->ReadInt();
    if (chunkDataSize <= 0 || numSections < 0 || numSections > chunkDataSize) {
        return fail();
    }

    std::vector<std::tuple<std::string, std::string>> loadedSections;
    std::vector<unsigned char> loadedSectionHasCode;
    loadedSections.reserve(static_cast<size_t>(numSections));
    loadedSectionHasCode.reserve(static_cast<size_t>(numSections));
    size_t declaredCodeBytes = 0;
    const size_t maxDeclaredCodeBytes = static_cast<size_t>(chunkDataSize);
    for (int i = 0; i < numSections; ++i) {
        chunk->ReadString(&str);
        if (!str) {
            return fail();
        }
        std::string filename = str;
        CKDeletePointer(str);
        str = nullptr;

        const bool hasCode = chunk->ReadInt() != 0;
        std::string buffer;
        CKDWORD size = chunk->ReadDword();
        const size_t codeSize = static_cast<size_t>(size);
        if (loadedSourceSnapshotSections && !hasCode) {
            return fail();
        }
        if (!hasCode && size != 0) {
            return fail();
        }
        if (size > static_cast<CKDWORD>(INT_MAX) ||
            codeSize > maxDeclaredCodeBytes ||
            declaredCodeBytes > maxDeclaredCodeBytes - codeSize) {
            return fail();
        }
        declaredCodeBytes += codeSize;
        if (size != 0) {
            buffer.resize(size);
            chunk->ReadAndFillBuffer(static_cast<int>(size), buffer.data());
        }

        loadedSections.emplace_back(std::move(filename), std::move(buffer));
        loadedSectionHasCode.push_back(hasCode ? 1 : 0);
    }

    CachedScriptSourceState loadedState;
    loadedState.Sections = loadedSections;
    loadedState.SectionHasCode = loadedSectionHasCode;
    loadedState.SourceSnapshotSections = loadedSourceSnapshotSections;
    if (!HasValidSourceState(loadedState)) {
        return fail();
    }

    Discard();
    name = std::move(loadedName);
    sections = std::move(loadedSections);
    sectionHasCode = std::move(loadedSectionHasCode);
    sourceSnapshotSections = loadedSourceSnapshotSections;
    includeEdges.clear();
    ClearMetadata();
    chunk->CloseChunk();
    return true;
}

bool CachedScript::SaveToChunk(CKStateChunk *chunk) {
    if (!chunk || !HasValidSectionLayout(*this) || sections.size() > static_cast<size_t>(INT_MAX)) {
        return false;
    }

    for (size_t index = 0; index < sections.size(); ++index) {
        const std::string &code = std::get<1>(sections[index]);
        if (HasSectionCode(index) && code.size() > static_cast<size_t>(INT_MAX)) {
            return false;
        }
    }

    chunk->StartWrite();
    // start identifier
    chunk->WriteIdentifier(SCRIPTCACHE_IDENTIFIER);
    // version
    chunk->WriteInt(SCRIPTCACHE_VERSION);

    // Write the script name
    chunk->WriteString(const_cast<char *>(name.c_str()));

    chunk->WriteInt(sourceSnapshotSections ? 1 : 0);

    // Write the number of sections
    chunk->WriteInt((int) sections.size());

    for (size_t index = 0; index < sections.size(); ++index) {
        const auto &section = sections[index];
        const std::string &filename = std::get<0>(section);
        chunk->WriteString(const_cast<char *>(filename.c_str()));

        const std::string &code = std::get<1>(section);
        const bool hasCode = HasSectionCode(index);

        chunk->WriteInt(hasCode ? 1 : 0);
        chunk->WriteDword(hasCode ? static_cast<CKDWORD>(code.size()) : 0);
        if (hasCode && code.size() != 0) {
            chunk->WriteBufferNoSize(static_cast<int>(code.size()),
                                     const_cast<char *>(code.data()));
        }
    }

    chunk->CloseChunk();
    return true;
}

int CachedScript::GetTypeMetadataCount(int typeId) const {
    const auto &vec = GetVectorMetadata(metadata.typeMetadataMap, typeId);
    return static_cast<int>(vec.size());
}

const char *CachedScript::GetTypeMetadata(int typeId, int metaIndex) const {
    const auto &vec = GetVectorMetadata(metadata.typeMetadataMap, typeId);
    if (metaIndex < 0 || metaIndex >= static_cast<int>(vec.size())) {
        return nullptr;
    }
    return vec[metaIndex].c_str();
}

int CachedScript::GetFuncMetadataCount(asIScriptFunction *func) const {
    if (!func) return 0;
    int funcId = func->GetId();
    const auto &vec = GetVectorMetadata(metadata.funcMetadataMap, funcId);
    return static_cast<int>(vec.size());
}

const char *CachedScript::GetFuncMetadata(asIScriptFunction *func, int metaIndex) const {
    if (!func) return nullptr;
    int funcId = func->GetId();
    const auto &vec = GetVectorMetadata(metadata.funcMetadataMap, funcId);
    if (metaIndex < 0 || metaIndex >= static_cast<int>(vec.size())) {
        return nullptr;
    }

    return vec[metaIndex].c_str();
}

int CachedScript::GetVarMetadataCount(int varIdx) const {
    const auto &vec = GetVectorMetadata(metadata.varMetadataMap, varIdx);
    return static_cast<int>(vec.size());
}

const char *CachedScript::GetVarMetadata(int varIdx, int metaIndex) const {
    const auto &vec = GetVectorMetadata(metadata.varMetadataMap, varIdx);
    if (metaIndex < 0 || metaIndex >= static_cast<int>(vec.size())) {
        return nullptr;
    }
    return vec[metaIndex].c_str();
}

const char *CachedScript::GetNameOfClass(int typeId) const {
    const auto it = metadata.classMetadataMap.find(typeId);
    if (it == metadata.classMetadataMap.end())
        return nullptr;

    return it->second.className.c_str();
}

int CachedScript::GetClassMethodMetadataCount(int typeId, asIScriptFunction *method) const {
    if (!method) return 0;

    auto it = metadata.classMetadataMap.find(typeId);
    if (it == metadata.classMetadataMap.end())
        return 0;

    int methodId = method->GetId();
    const auto &vec = GetVectorMetadata(it->second.funcMetadataMap, methodId);
    return static_cast<int>(vec.size());
}

const char *CachedScript::GetClassMethodMetadata(int typeId, asIScriptFunction *method, int metaIndex) const {
    if (!method) return nullptr;
    const auto it = metadata.classMetadataMap.find(typeId);
    if (it == metadata.classMetadataMap.end())
        return nullptr;

    int methodId = method->GetId();
    const auto &vec = GetVectorMetadata(it->second.funcMetadataMap, methodId);
    if (metaIndex < 0 || metaIndex >= static_cast<int>(vec.size())) {
        return nullptr;
    }

    return vec[metaIndex].c_str();
}

int CachedScript::GetClassVarMetadataCount(int typeId, int varIdx) const {
    auto it = metadata.classMetadataMap.find(typeId);
    if (it == metadata.classMetadataMap.end())
        return 0;

    const auto &vec = GetVectorMetadata(it->second.varMetadataMap, varIdx);
    return static_cast<int>(vec.size());
}

const char *CachedScript::GetClassVarMetadata(int typeId, int varIdx, int metaIndex) const {
    auto it = metadata.classMetadataMap.find(typeId);
    if (it == metadata.classMetadataMap.end())
        return nullptr;

    const auto &vec = GetVectorMetadata(it->second.varMetadataMap, varIdx);
    if (metaIndex < 0 || metaIndex >= static_cast<int>(vec.size()))
        return nullptr;

    return vec[metaIndex].c_str();
}

void CachedScript::ClearMetadata() {
    metadata.Clear();
}

ScriptCache::ScriptCache() = default;

ScriptCache::~ScriptCache() {
    Clear();
}

std::shared_ptr<CachedScript> ScriptCache::NewCachedScript(const std::string &scriptName) {
    if (scriptName.empty()) {
        return nullptr;
    }

    auto script = GetCachedScript(scriptName);
    if (!script) {
        script = std::make_shared<CachedScript>();
        script->name = scriptName;
        CacheScript(scriptName, script);
    }
    return script;
}

std::shared_ptr<CachedScript> ScriptCache::GetCachedScript(const std::string &scriptName) {
    if (scriptName.empty()) {
        return nullptr;
    }

    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_CachedScripts.find(scriptName);
    if (it != m_CachedScripts.end()) {
        return it->second;
    }
    return nullptr;
}

void ScriptCache::CacheScript(const std::string &scriptName, std::shared_ptr<CachedScript> script) {
    if (scriptName.empty()) {
        DiscardCachedScript(script);
        return;
    }
    if (!script) {
        Invalidate(scriptName);
        return;
    }

    std::shared_ptr<CachedScript> previous;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_CachedScripts.find(scriptName);
        if (it != m_CachedScripts.end() && it->second != script) {
            previous = it->second;
        }
        m_CachedScripts[scriptName] = std::move(script);
    }
    DiscardCachedScript(previous);
}

void ScriptCache::Invalidate(const std::string &scriptName) {
    if (scriptName.empty()) {
        return;
    }

    std::shared_ptr<CachedScript> removed;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_CachedScripts.find(scriptName);
        if (it != m_CachedScripts.end()) {
            removed = it->second;
            m_CachedScripts.erase(it);
        }
    }
    DiscardCachedScript(removed);
}

void ScriptCache::Clear() {
    std::vector<std::shared_ptr<CachedScript>> scripts;
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        scripts.reserve(m_CachedScripts.size());
        for (const auto &entry : m_CachedScripts) {
            scripts.push_back(entry.second);
        }
        m_CachedScripts.clear();
    }
    DiscardCachedScripts(scripts);
}

std::shared_ptr<CachedScript> ScriptCache::LoadScript(asIScriptEngine *engine,
    const std::string &scriptName, const std::string &filename) {
    if (!engine || scriptName.empty() || filename.empty()) {
        return nullptr;
    }

    if (auto cached = GetCachedScript(scriptName)) {
        if (!cached->module) {
            if (!cached->Build(engine)) {
                return nullptr;
            }
        }
        return cached; // Return existing
    }

    auto newScript = std::make_shared<CachedScript>();
    newScript->name = scriptName;
    newScript->AddFileSection(filename);

    if (!newScript->Build(engine)) {
        return nullptr;
    }

    // Store in cache
    CacheScript(scriptName, newScript);

    return newScript;
}

std::shared_ptr<CachedScript> ScriptCache::LoadScript(asIScriptEngine *engine,
    const std::string &scriptName, const std::vector<std::string> &filenames) {
    if (!engine || scriptName.empty() || filenames.empty()) {
        return nullptr;
    }

    if (auto cached = GetCachedScript(scriptName)) {
        if (!cached->module) {
            if (!cached->Build(engine)) {
                return nullptr;
            }
        }
        return cached; // Return existing
    }

    auto newScript = std::make_shared<CachedScript>();
    newScript->name = scriptName;
    for (auto &filename: filenames) {
        newScript->AddFileSection(filename);
    }

    if (!newScript->Build(engine)) {
        return nullptr;
    }

    // Store in cache
    CacheScript(scriptName, newScript);

    return newScript;
}

std::shared_ptr<CachedScript> ScriptCache::CompileScript(asIScriptEngine *engine,
    const std::string &scriptName, const std::string &scriptCode) {
    if (!engine || scriptName.empty()) {
        return nullptr;
    }

    if (auto cached = GetCachedScript(scriptName)) {
        if (!cached->module) {
            if (!cached->Build(engine)) {
                return nullptr;
            }
        }
        return cached; // Return existing
    }

    auto newScript = std::make_shared<CachedScript>();
    newScript->name = scriptName;
    newScript->AddMemorySection(scriptName, scriptCode);

    if (!newScript->Build(engine)) {
        return nullptr;
    }

    // Store in cache
    CacheScript(scriptName, newScript);

    return newScript;
}

bool ScriptCache::UnloadScript(const std::string &scriptName) {
    if (scriptName.empty()) {
        return false;
    }

    std::shared_ptr<CachedScript> cached;

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_CachedScripts.find(scriptName);
        if (it == m_CachedScripts.end()) {
            return false;
        }
        cached = it->second;
    }

    if (cached) {
        cached->Discard();
    }

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        auto it = m_CachedScripts.find(scriptName);
        if (it != m_CachedScripts.end() && it->second == cached) {
            m_CachedScripts.erase(it);
        }
    }

    return true;
}
