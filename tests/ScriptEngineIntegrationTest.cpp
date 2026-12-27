#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#if !CKAS_RUNTIME_SDL
#include <windows.h>
#endif

#include "CKAll.h"
#include "CKAngelScript.h"
#include "CKPluginManager.h"
#include "ScriptObjectIdentity.h"
#include "ScriptObjectRef.h"
#include "ManagedAsyncCases.h"

namespace {

const CKGUID kScriptManagerGuid(0x70955bd2, 0x30684456);
const CKGUID kLifecycleProbeManagerGuid(0x6b845a4d, 0x4dca61ab);
constexpr const char *kResetWaitModuleName = "__CKAS_EngineResetWaitIntegration";
constexpr const char *kComponentMutationModuleName = "__CKAS_EngineComponentMutationIntegration";
constexpr int kComponentScriptParameter = 0;
constexpr int kComponentClassParameter = 1;
constexpr int kComponentSourceParameter = 2;
constexpr int kComponentFileParameter = 3;
constexpr int kComponentManifestParameter = 4;

struct PublicApiSymbols {
    decltype(&CKAngelScriptCreateObject) CreateObject = nullptr;
    decltype(&CKAngelScriptReleaseObject) ReleaseObject = nullptr;
    decltype(&CKAngelScriptFindObjectMethod) FindObjectMethod = nullptr;
    decltype(&CKAngelScriptReleaseMethod) ReleaseMethod = nullptr;
    decltype(&CKAngelScriptArgSetInt) ArgSetInt = nullptr;
    decltype(&CKAngelScriptResultGetInt) ResultGetInt = nullptr;
    decltype(&CKAngelScriptCallObjectMethod) CallObjectMethod = nullptr;
    decltype(&CKAngelScriptGetApiVersion) GetApiVersion = nullptr;
    decltype(&CKGetAngelScript) GetAngelScript = nullptr;
    decltype(&CKAngelScriptLoadManagedModule) LoadManaged = nullptr;
    decltype(&CKAngelScriptLoadMappedManagedModule) LoadMapped = nullptr;
    decltype(&CKAngelScriptArrayGetRefCount) ArrayRefs = nullptr;
    decltype(&CKAngelScriptConfigureManagedAsync) ConfigureManaged = nullptr;
    decltype(&CKAngelScriptReadAsyncOwner) OwnerStatus = nullptr;
    decltype(&CKAngelScriptBindAsyncOwner) BindOwner = nullptr;
    decltype(&CKAngelScriptGateAsyncOwner) Gate = nullptr;
    decltype(&CKAngelScriptAsyncOwnerDiagnostic) Diagnostic = nullptr;
    decltype(&CKAngelScriptStopAsyncOwner) StopOwner = nullptr;
    decltype(&CKAngelScriptDrainAsyncOwner) DrainOwner = nullptr;
    decltype(&CKAngelScriptInitializeManagedModule) Initialize = nullptr;
    decltype(&CKAngelScriptHasFeature) HasFeature = nullptr;
    decltype(&CKAngelScriptBorrowEngine) BorrowEngine = nullptr;
    decltype(&CKAngelScriptBeginGarbageCollectionSuppression) BeginGcSuppression = nullptr;
    decltype(&CKAngelScriptEndGarbageCollectionSuppression) EndGcSuppression = nullptr;
    decltype(&CKAngelScriptInitResult) InitResult = nullptr;
    decltype(&CKAngelScriptInitLoadOptions) InitLoadOptions = nullptr;
    decltype(&CKAngelScriptInitFunctionOptions) InitFunctionOptions = nullptr;
    decltype(&CKAngelScriptInitFunctionExecutionOptions) InitFunctionExecutionOptions = nullptr;
    decltype(&CKAngelScriptInitExecutionStepOptions) InitExecutionStepOptions = nullptr;
    decltype(&CKAngelScriptLoadModuleBytecode) LoadBytecode = nullptr;
    decltype(&CKAngelScriptCompileModule) Compile = nullptr;
    decltype(&CKAngelScriptLoadModule) LoadModule = nullptr;
    decltype(&CKAngelScriptUnloadModule) UnloadModule = nullptr;
    decltype(&CKAngelScriptGetModuleGeneration) GetModuleGeneration = nullptr;
    decltype(&CKAngelScriptFindFunction) FindFunction = nullptr;
    decltype(&CKAngelScriptReleaseFunction) ReleaseFunction = nullptr;
    decltype(&CKAngelScriptCreateFunctionExecution) CreateFunctionExecution = nullptr;
    decltype(&CKAngelScriptStartExecution) StartExecution = nullptr;
    decltype(&CKAngelScriptResumeExecution) ResumeExecution = nullptr;
    decltype(&CKAngelScriptReleaseExecution) ReleaseExecution = nullptr;
    decltype(&CKAngelScriptGetExecutionState) GetExecutionState = nullptr;
    decltype(&CKAngelScriptBorrowExecutionResult) BorrowExecutionResult = nullptr;

    bool Resolve(const char *pluginPath, std::string &error) {
#if CKAS_RUNTIME_SDL
        auto *plugins = CKGetPluginManager();
        auto *module = plugins ? plugins->GetPluginDllInfo(pluginPath) : nullptr;
#else
        const std::string path = pluginPath ? pluginPath : "";
        const auto separator = path.find_last_of("\\/");
        const auto name = path.substr(separator == std::string::npos ? 0 : separator + 1);
        const auto module = name.empty() ? nullptr : GetModuleHandleA(name.c_str());
#endif
        if (!module) {
            error = "Could not find the CKAngelScript module loaded by CKPluginManager.";
            return false;
        }

#if CKAS_RUNTIME_SDL
#define CKAS_FIND_SYMBOL(module, name) (module)->GetFunctionPtr(name)
#else
#define CKAS_FIND_SYMBOL(module, name) GetProcAddress(module, name)
#endif
#define CKAS_RESOLVE_SYMBOL(Member, Symbol)                                                        \
    Member = reinterpret_cast<decltype(Member)>(CKAS_FIND_SYMBOL(module, #Symbol));                  \
    if (!Member) {                                                                                 \
        error = "CKAngelScript plugin is missing public ABI symbol " #Symbol ".";                 \
        return false;                                                                              \
    }

        CKAS_RESOLVE_SYMBOL(GetApiVersion, CKAngelScriptGetApiVersion)
        static_assert(CKAS_API_VERSION == 9 && ANGELSCRIPT_VERSION == 23900);
        if (GetApiVersion() != CKAS_API_VERSION) {
            error = "CKAngelScript ABI mismatch before borrowing AngelScript interfaces.";
            return false;
        }
        CKAS_RESOLVE_SYMBOL(CreateObject, CKAngelScriptCreateObject)
        CKAS_RESOLVE_SYMBOL(ReleaseObject, CKAngelScriptReleaseObject)
        CKAS_RESOLVE_SYMBOL(FindObjectMethod, CKAngelScriptFindObjectMethod)
        CKAS_RESOLVE_SYMBOL(ReleaseMethod, CKAngelScriptReleaseMethod)
        CKAS_RESOLVE_SYMBOL(ArgSetInt, CKAngelScriptArgSetInt)
        CKAS_RESOLVE_SYMBOL(ResultGetInt, CKAngelScriptResultGetInt)
        CKAS_RESOLVE_SYMBOL(CallObjectMethod, CKAngelScriptCallObjectMethod)
        CKAS_RESOLVE_SYMBOL(GetAngelScript, CKGetAngelScript)
        CKAS_RESOLVE_SYMBOL(HasFeature, CKAngelScriptHasFeature)
        CKAS_RESOLVE_SYMBOL(BorrowEngine, CKAngelScriptBorrowEngine)
        CKAS_RESOLVE_SYMBOL(BeginGcSuppression, CKAngelScriptBeginGarbageCollectionSuppression)
        CKAS_RESOLVE_SYMBOL(EndGcSuppression, CKAngelScriptEndGarbageCollectionSuppression)
        CKAS_RESOLVE_SYMBOL(InitResult, CKAngelScriptInitResult)
        CKAS_RESOLVE_SYMBOL(InitLoadOptions, CKAngelScriptInitLoadOptions)
        CKAS_RESOLVE_SYMBOL(InitFunctionOptions, CKAngelScriptInitFunctionOptions)
        CKAS_RESOLVE_SYMBOL(InitFunctionExecutionOptions, CKAngelScriptInitFunctionExecutionOptions)
        CKAS_RESOLVE_SYMBOL(InitExecutionStepOptions, CKAngelScriptInitExecutionStepOptions)
        CKAS_RESOLVE_SYMBOL(LoadManaged, CKAngelScriptLoadManagedModule)
        CKAS_RESOLVE_SYMBOL(LoadMapped, CKAngelScriptLoadMappedManagedModule)
        CKAS_RESOLVE_SYMBOL(ArrayRefs, CKAngelScriptArrayGetRefCount)
        CKAS_RESOLVE_SYMBOL(ConfigureManaged, CKAngelScriptConfigureManagedAsync)
        CKAS_RESOLVE_SYMBOL(OwnerStatus, CKAngelScriptReadAsyncOwner)
        CKAS_RESOLVE_SYMBOL(BindOwner, CKAngelScriptBindAsyncOwner)
        CKAS_RESOLVE_SYMBOL(Gate, CKAngelScriptGateAsyncOwner)
        CKAS_RESOLVE_SYMBOL(Diagnostic, CKAngelScriptAsyncOwnerDiagnostic)
        CKAS_RESOLVE_SYMBOL(StopOwner, CKAngelScriptStopAsyncOwner)
        CKAS_RESOLVE_SYMBOL(DrainOwner, CKAngelScriptDrainAsyncOwner)
        CKAS_RESOLVE_SYMBOL(Initialize, CKAngelScriptInitializeManagedModule)
        CKAS_RESOLVE_SYMBOL(LoadBytecode, CKAngelScriptLoadModuleBytecode)
        CKAS_RESOLVE_SYMBOL(Compile, CKAngelScriptCompileModule)
        CKAS_RESOLVE_SYMBOL(LoadModule, CKAngelScriptLoadModule)
        CKAS_RESOLVE_SYMBOL(UnloadModule, CKAngelScriptUnloadModule)
        CKAS_RESOLVE_SYMBOL(GetModuleGeneration, CKAngelScriptGetModuleGeneration)
        CKAS_RESOLVE_SYMBOL(FindFunction, CKAngelScriptFindFunction)
        CKAS_RESOLVE_SYMBOL(ReleaseFunction, CKAngelScriptReleaseFunction)
        CKAS_RESOLVE_SYMBOL(CreateFunctionExecution, CKAngelScriptCreateFunctionExecution)
        CKAS_RESOLVE_SYMBOL(StartExecution, CKAngelScriptStartExecution)
        CKAS_RESOLVE_SYMBOL(ResumeExecution, CKAngelScriptResumeExecution)
        CKAS_RESOLVE_SYMBOL(ReleaseExecution, CKAngelScriptReleaseExecution)
        CKAS_RESOLVE_SYMBOL(GetExecutionState, CKAngelScriptGetExecutionState)
        CKAS_RESOLVE_SYMBOL(BorrowExecutionResult, CKAngelScriptBorrowExecutionResult)

#undef CKAS_RESOLVE_SYMBOL
#undef CKAS_FIND_SYMBOL
        return true;
    }
};

#include "ReviewRegressionTests.h"

CKBehaviorContext MakeBehaviorContext(CKContext *, CKBehavior *);
bool SetComponentStringInput(CKBehavior *, int, const char *, std::string &);
int ExecuteBehavior(CKContext *, CKBehavior *, const CKBehaviorContext &);

bool RunManagedAsyncCases(CKContext *context, PublicApiSymbols &api, CKAngelScript *manager,
                          asIScriptEngine *engine, std::string &error) {
    CKAngelScriptAsyncLimits limits{sizeof(limits), 4096, 512, 1000, 500};
    if (api.ConfigureManaged(manager, &limits) != CKAS_OK) return false;
    auto execute = [&](const char *name, const char *function, int *value = nullptr) {
        auto *ctx = engine->CreateContext();
        if (!ctx) return -1;
        int rc = ctx->Prepare(engine->GetModule(name)->GetFunctionByName(function));
        if (rc >= 0) rc = ctx->Execute();
        if (value && rc == asEXECUTION_FINISHED) *value = static_cast<int>(ctx->GetReturnDWord());
        ctx->Release();
        return rc;
    };
    auto bind = [&](const char *name, const char *source, CKAS_AsyncOwnerHandle &owner) {
        CKAngelScriptLoadOptions load{};
        api.InitLoadOptions(&load);
        load.ModuleName = name;
        load.Code = source;
        CKAngelScriptResult detail{};
        api.InitResult(&detail);
        if (api.LoadManaged(manager, &load, &detail) != CKAS_OK) {
            if (detail.ErrorMessage) std::cerr << detail.ErrorMessage << '\n';
            return false;
        }
        auto generation = api.GetModuleGeneration(manager, name);
        return api.Initialize(manager, name, generation, nullptr) == CKAS_OK &&
               api.BindOwner(manager, name, generation, &owner) == CKAS_OK && owner;
    };
    auto release = [&](const char *name, CKAS_AsyncOwnerHandle owner) {
        return api.StopOwner(manager, owner) == CKAS_OK &&
               api.DrainOwner(manager, owner) == CKAS_OK &&
               api.UnloadModule(manager, name, nullptr) == CKAS_OK;
    };
    auto check = [&](const ManagedAsyncCase &test) {
        CKAS_AsyncOwnerHandle owner = 0;
        const auto *name = test.name;
        if (!bind(name, test.code, owner)) return false;
        if (std::strcmp(name, "BeforeGate") && api.Gate(manager, owner, 123, TRUE) != CKAS_OK)
            return false;
        bool ok = execute(name, "Begin") == (test.rejectBegin ? asEXECUTION_EXCEPTION : asEXECUTION_FINISHED);
        if (!std::strcmp(name, "ReplaceBound")) {
            auto generation = api.GetModuleGeneration(manager, name);
            CKAngelScriptLoadOptions replacement{};
            api.InitLoadOptions(&replacement);
            replacement.ModuleName = name;
            replacement.Code = "int Replacement(){ return 2; }";
            replacement.Flags = CKAS_LOAD_REPLACEEXISTING;
            bool read = false;
            CKAngelScriptBytecodeLoadOptions bytecode{};
            bytecode.Size = sizeof(bytecode);
            bytecode.ModuleName = name;
            bytecode.Flags = CKAS_BYTECODE_REPLACEEXISTING;
            bytecode.UserData = &read;
            bytecode.Read = [](void *, size_t, void *data) {
                *static_cast<bool *>(data) = true;
                return CKAS_INVALIDARGUMENT;
            };
            ok = ok && api.UnloadModule(manager, name, nullptr) == CKAS_INVALIDSTATE &&
                 api.LoadModule(manager, &replacement, nullptr) == CKAS_INVALIDSTATE &&
                 api.Compile(manager, name, replacement.Code, CKAS_COMPILE_REPLACEEXISTING, nullptr) == CKAS_INVALIDSTATE &&
                 api.LoadBytecode(manager, &bytecode, nullptr) == CKAS_INVALIDSTATE && !read &&
                 api.GetModuleGeneration(manager, name) == generation;
        }
        for (int i = 0; ok && i < test.ticks; ++i) {
            int result = 0;
            ok = context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() == CK_OK &&
                 execute(name, "Result", &result) == asEXECUTION_FINISHED && result >= 0 &&
                 (i + 1 < test.ticks || result == 1);
        }
        CKBOOL failed = FALSE;
        CKDWORD slow = 0;
        ok = ok && api.OwnerStatus(manager, owner, &failed, &slow) == CKAS_OK &&
             (failed != FALSE) == test.ownerFailed;
        if (!std::strcmp(name, "CatchSelf")) {
            const auto *message = api.Diagnostic(manager, owner);
            ok = ok && message && std::strstr(message, "cycle") && std::strstr(message, " -> ");
        }
        if (std::strcmp(name, "BeforeGate"))
            ok = api.Gate(manager, owner, 123, FALSE) == CKAS_OK && ok;
        return release(name, owner) && ok;
    };
    for (const auto &test : kManagedCases) {
        if (!check(test)) error += std::string(" Managed case failed: ") + test.name;
    }

    // The aggregate observes tasks, never the caller's array. Check the VM's
    // reference immediately, including empty inputs and a pending shared child.
    auto checkArray = [&] {
        const char *name = "AggregateArray";
        CKAS_AsyncOwnerHandle owner = 0;
        if (!bind(name, R"(
            array<AsyncTask<void>@>@ items = array<AsyncTask<void>@>();
            void Populate() {
                AsyncTask<void>@ child = Async::Delay(100);
                items.insertLast(child);
                items.insertLast(child);
            }
            void All() { Async::All(items); }
            void Any() { Async::Any(items); }
            void Race() { Async::Race(items); }
        )", owner)) return false;
        auto *mod = engine->GetModule(name);
        int index = mod->GetGlobalVarIndexByName("items");
        auto **slot = index < 0 ? nullptr : static_cast<void **>(mod->GetAddressOfGlobalVar(index));
        // Complete any GC pass that temporarily holds an extra reference.
        engine->GarbageCollect(asGC_FULL_CYCLE);
        int expected = 0;
        bool ok = slot && *slot && api.ArrayRefs(*slot, &expected) == CKAS_OK &&
                  api.Gate(manager, owner, 123, TRUE) == CKAS_OK;
        for (const char *op : {"All", "Any", "Race", "Populate", "All", "Any", "Race"}) {
            int refs = 0;
            if (!ok || execute(name, op) != asEXECUTION_FINISHED ||
                engine->GarbageCollect(asGC_FULL_CYCLE) < 0 ||
                api.ArrayRefs(*slot, &refs) != CKAS_OK || refs != expected) {
                error += std::string(" Aggregate array reference mismatch after ") + op +
                         ": expected " + std::to_string(expected) + ", got " + std::to_string(refs);
                ok = false;
                break;
            }
        }
        ok = api.Gate(manager, owner, 123, FALSE) == CKAS_OK && ok;
        return release(name, owner) && ok;
    };
    if (!checkArray()) return false;

    // X9: pass actual engine handles into a second module through the VM.
    // The host stays alive across both explicit cancellation and owner drain.
    auto observe = [&](const char *name, bool cancel) {
        CKAS_AsyncOwnerHandle owner = 0;
        if (!bind(name, kObserverSource, owner)) return false;
        auto *host = engine->GetModule("TaskHost");
        auto handle = [&](const char *var) -> void * {
            int index = host->GetGlobalVarIndexByName(var);
            if (index < 0) return nullptr;
            auto **slot = static_cast<void **>(host->GetAddressOfGlobalVar(index));
            return slot ? *slot : nullptr;
        };
        auto *bb = handle("bb");
        auto *graph = handle("graph");
        auto *ctx = engine->CreateContext();
        int value = 0;
        bool ok = bb && graph && ctx && api.Gate(manager, owner, 123, TRUE) == CKAS_OK &&
                  ctx->Prepare(engine->GetModule(name)->GetFunctionByName("Observe")) >= 0 &&
                  ctx->SetArgObject(0, bb) >= 0 && ctx->SetArgObject(1, graph) >= 0 &&
                  ctx->Execute() == asEXECUTION_FINISHED;
        if (ctx) ctx->Release();
        ok = ok && context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() == CK_OK &&
             execute(name, "Observing", &value) == asEXECUTION_FINISHED && value == 1 &&
             execute("TaskHost", "Intact", &value) == asEXECUTION_FINISHED && value == 1;
        if (cancel)
            ok = ok && execute(name, "CancelBoth", &value) == asEXECUTION_FINISHED && value == 1 &&
                 execute("TaskHost", "Intact", &value) == asEXECUTION_FINISHED && value == 1;
        ok = api.Gate(manager, owner, 123, FALSE) == CKAS_OK && ok;
        return release(name, owner) && ok;
    };
    for (const char *name : {"ObserveCancel", "ObserveUnload", "DefaultCancel"}) {
        CKAngelScriptLoadOptions host{};
        api.InitLoadOptions(&host);
        host.ModuleName = "TaskHost";
        host.Code = kTaskHostSource;
        CKAngelScriptResult result{};
        api.InitResult(&result);
        if (api.LoadModule(manager, &host, &result) != CKAS_OK) {
            error += result.ErrorMessage ? result.ErrorMessage : "TaskHost load failed";
            return false;
        }
        auto *behavior = CKBehavior::Cast(context->CreateObject(CKCID_BEHAVIOR,
            const_cast<CKSTRING>("TaskHost"), CK_OBJECTCREATION_DYNAMIC));
        const char *stage = "create host component";
        auto run = [&]() {
            if (!behavior) return false;
            behavior->UseFunction();
            if (behavior->InitFromGuid(CKGUID(0x5f5d4a84, 0x3dfd4d19)) != CK_OK) return false;
            int index = 0;
            for (const char *input : {"TaskHost", "Host", "", "", ""})
                if (!SetComponentStringInput(behavior, index++, input, error)) return false;
            if (behavior->CallCallbackFunction(CKM_BEHAVIORCREATE) != CK_OK) return false;
            auto frame = MakeBehaviorContext(context, behavior);
            frame.DeltaTime = 16.0f;
            behavior->ActivateInput(0, TRUE);
            int value = 0;
            stage = "start live BB and graph watch";
            if (ExecuteBehavior(context, behavior, frame) != CKBR_ACTIVATENEXTFRAME ||
                execute("TaskHost", "Intact", &value) != asEXECUTION_FINISHED || value != 1) return false;
            stage = "cancel through DEFAULT";
            if (!std::strcmp(name, "DefaultCancel"))
                return execute("TaskHost", "LegacyCancel", &value) == asEXECUTION_FINISHED && value == 1;
            stage = "observe and retire MANAGED module";
            if (!observe(name, !std::strcmp(name, "ObserveCancel"))) return false;
            stage = "advance and release through original host";
            return ExecuteBehavior(context, behavior, frame) == CKBR_ACTIVATENEXTFRAME &&
                   execute("TaskHost", "Finished", &value) == asEXECUTION_FINISHED && value == 1;
        };
        const bool ok = run();
        if (behavior) context->DestroyObject(behavior);
        if (ok) stage = "unload host";
        if (api.UnloadModule(manager, "TaskHost", nullptr) != CKAS_OK || !ok) {
            error += std::string(" Engine observer case failed: ") + name + " / " + stage;
            return false;
        }
    }

    // GroupLate: neither generation may queue work before joining its shared budget.
    limits.PerOwner = 1;
    CKAS_AsyncOwnerHandle a = 0, b = 0;
    const char *code = "void Begin() { Async::Delay(60); }";
    if (api.ConfigureManaged(manager, &limits) != CKAS_OK ||
        !bind("Earlier", code, a) || !bind("Later", code, b) ||
        execute("Earlier", "Begin") != asEXECUTION_EXCEPTION ||
        execute("Later", "Begin") != asEXECUTION_EXCEPTION ||
        api.Gate(manager, a, 311, TRUE) != CKAS_OK || api.Gate(manager, b, 311, TRUE) != CKAS_OK ||
        execute("Earlier", "Begin") != asEXECUTION_FINISHED ||
        execute("Later", "Begin") != asEXECUTION_EXCEPTION ||
        !release("Earlier", a) || execute("Later", "Begin") != asEXECUTION_FINISHED ||
        !release("Later", b)) {
        error += " Managed case failed: GroupLate";
    }
    // API 8 DEFAULT keeps its eager child cancellation and catchable failures.
    CKAngelScriptLoadOptions legacy{};
    api.InitLoadOptions(&legacy);
    legacy.ModuleName = "DefaultAsyncControl";
    legacy.Code = R"(
        AsyncTask<void>@ failed;
        void Begin() {
            array<AsyncTask<void>@> empty;
            @failed = Async::Any(empty);
        }
        int Result() {
            AsyncTask<void>@ child = Async::Delay(60);
            array<AsyncTask<void>@> group = {child};
            Async::All(group).Cancel();
            try { Await(failed); }
            catch { return child.IsCancelled() ? 1 : 0; }
            return 0;
        }
    )";
    int result = 0;
    if (api.LoadModule(manager, &legacy, nullptr) != CKAS_OK ||
        execute(legacy.ModuleName, "Begin") != asEXECUTION_FINISHED ||
        context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() != CK_OK ||
        execute(legacy.ModuleName, "Result", &result) != asEXECUTION_FINISHED || result != 1 ||
        context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() != CK_OK ||
        api.UnloadModule(manager, legacy.ModuleName, nullptr) != CKAS_OK)
        error += " DEFAULT async behavior changed.";
    return error.empty();
}

bool RunEnumProbe(CKContext *context, const char *pluginPath, std::string &error) {
    PublicApiSymbols api;
    if (!api.Resolve(pluginPath, error))
        return false;
    auto *manager = api.GetAngelScript(context);
    CKAngelScriptLoadOptions load{};
    api.InitLoadOptions(&load);
    if (!api.HasFeature(CKAS_FEATURE_MANAGED_FILES)) return false;
    load.ModuleName = "__CKAS_ManagedFiles";
    for (const char *code : {"void Probe() { file f; }", "void Probe() { filesystem fs; }",
                              "void Probe(BBTask@ t) { t.Destroy(); }",
                              "void Probe(BBTask@ t) { t.Reset(); }",
                              "void Probe(GraphTask@ t) { t.Cancel(); }",
                              "void Probe(CKContext@ c) {}", "void Probe(CKFile@ f) {}",
                              "void Probe(CKPathManager@ p) {}", "#include \"absent.as\"\nvoid Probe() {}"}) {
        load.Code = code;
        if (api.LoadManaged(manager, &load, nullptr) != CKAS_COMPILEERROR) {
            error = "Managed module accepted a restricted capability.";
            return false;
        }
    }
    load.Code = "void Probe() { file f; }";
    if (api.LoadModule(manager, &load, nullptr) != CKAS_OK ||
        api.UnloadModule(manager, load.ModuleName, nullptr) != CKAS_OK) {
        error = "Ordinary module lost file access.";
        return false;
    }
    asIScriptEngine *engine = nullptr;
    if (api.BorrowEngine(manager, &engine, nullptr) != CKAS_OK || !engine)
        return false;
    const auto originalInit = engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
    load.ModuleName = "__CKAS_ManagedProbe";
    load.Code = "int Init() { return 42; } int started = Init();";
    if (api.LoadManaged(manager, &load, nullptr) != CKAS_OK)
        return false;
    auto *pending = engine->GetModule(load.ModuleName, asGM_ONLY_IF_EXISTS);
    auto *started = pending ? static_cast<int *>(pending->GetAddressOfGlobalVar(
        pending->GetGlobalVarIndexByName("started"))) : nullptr;
    if (!started || *started == 42) {
        error = "Managed globals ran before host reflection.";
        return false;
    }
    if (api.UnloadModule(manager, load.ModuleName, nullptr) != CKAS_OK ||
        engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD) != originalInit)
        return false;
    if (!api.HasFeature(CKAS_FEATURE_MANAGED_INITIALIZATION) ||
        !api.HasFeature(CKAS_FEATURE_MANAGED_INCLUDES))
        return false;
    // A rejected reflection result can discard a generation without running globals.
    CKAngelScriptResult detail{};
    api.InitResult(&detail);
    load.Code = "import void Imported() from \"unbound\"; int x = 1;";
    if (api.LoadManaged(manager, &load, &detail) != CKAS_COMPILEERROR ||
        !detail.ErrorMessage || std::string(detail.ErrorMessage).find("Imported") == std::string::npos ||
        engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD) != originalInit) {
        error = "Managed import diagnostic or build property mismatch.";
        return false;
    }
    const char *spelling = "Cafe\xcc\x81.as";
    const char *canonical = "scripts/Caf\xc3\xa9.as";
    CKAngelScriptSourceSection units[] = {
        {sizeof(CKAngelScriptSourceSection), "scripts/main.as",
         "#include \"Cafe\xcc\x81.as\"\nint started = Init();", 0},
        {sizeof(CKAngelScriptSourceSection), canonical, "int Init(){return 42;}", 0}};
    CKAngelScriptManagedInclude map{sizeof(CKAngelScriptManagedInclude), spelling, canonical};
    load.Code = nullptr;
    load.Sections = units;
    load.SectionCount = 2;
    if (api.LoadMapped(manager, &load, nullptr, 0, nullptr) != CKAS_COMPILEERROR) {
        error = "Missing host mapping was ignored.";
        return false;
    }
    map.Spelling = "cafe\xcc\x81.as";
    if (api.LoadMapped(manager, &load, &map, 1, nullptr) != CKAS_COMPILEERROR) {
        error = "Managed include silently changed case.";
        return false;
    }
    map.Spelling = spelling;
    if (api.LoadMapped(manager, &load, &map, 1, nullptr) != CKAS_OK) {
        error = "Exact host include mapping failed.";
        return false;
    }
    auto generation = api.GetModuleGeneration(manager, load.ModuleName);
    pending = engine->GetModule(load.ModuleName, asGM_ONLY_IF_EXISTS);
    started = pending ? static_cast<int *>(pending->GetAddressOfGlobalVar(
        pending->GetGlobalVarIndexByName("started"))) : nullptr;
    if (!started || api.Initialize(manager, load.ModuleName, generation + 1, nullptr) != CKAS_INVALIDSTATE ||
        *started == 42 || api.Initialize(manager, load.ModuleName, generation, nullptr) != CKAS_OK ||
        *started != 42 || api.Initialize(manager, load.ModuleName, generation, nullptr) != CKAS_INVALIDSTATE ||
        api.UnloadModule(manager, load.ModuleName, nullptr) != CKAS_OK) {
        error = "Managed initialization was not generation-bound and single-shot.";
        return false;
    }
    api.InitLoadOptions(&load);
    load.ModuleName = "__CKAS_InitFailure";
    load.Code = "int Init(){throw(\"initializer\"); return 0;} int started = Init();";
    if (api.LoadManaged(manager, &load, nullptr) != CKAS_OK)
        return false;
    generation = api.GetModuleGeneration(manager, load.ModuleName);
    if (api.Initialize(manager, load.ModuleName, generation, nullptr) != CKAS_EXECUTIONFAILED ||
        api.Initialize(manager, load.ModuleName, generation, nullptr) != CKAS_INVALIDSTATE ||
        api.UnloadModule(manager, load.ModuleName, nullptr) != CKAS_OK) {
        error = "Failed initialization was retried or could not unload.";
        return false;
    }
    if (engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, false) < 0)
        return false;
    load.Code = "int incomplete = ;";
    const bool preserved = api.LoadManaged(manager, &load, nullptr) == CKAS_COMPILEERROR &&
        !engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
    if (engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, originalInit) < 0 || !preserved) {
        error = "Failed managed build changed the host initialization policy.";
        return false;
    }
    load.ModuleName = "__CKAS_OrdinaryInit";
    load.Code = "int Init(){return 42;} int started = Init();";
    if (api.LoadModule(manager, &load, nullptr) != CKAS_OK) return false;
    auto *ordinary = engine->GetModule(load.ModuleName, asGM_ONLY_IF_EXISTS);
    if (!ordinary || *static_cast<int *>(ordinary->GetAddressOfGlobalVar(
            ordinary->GetGlobalVarIndexByName("started"))) != 42 ||
        api.UnloadModule(manager, load.ModuleName, nullptr) != CKAS_OK) {
        error = "Ordinary initialization changed.";
        return false;
    }
    if (!api.HasFeature(CKAS_FEATURE_MANAGED_ASYNC)) return false;
    if (!RunManagedAsyncCases(context, api, manager, engine, error)) return false;
    CKAngelScriptAsyncLimits managed{sizeof(managed), 2, 1, 1.0, 5.0};
    CKBOOL fault = FALSE;
    CKDWORD slow = 0;
    if (api.ConfigureManaged(manager, &managed) != CKAS_OK) return false;
    load.ModuleName = "__CKAS_AsyncOwner";
    load.Code = R"AS(
        void Start() {
            AsyncTask<void>@ t = Async::Delay(20);
            t.FailOwner();
        }
        void TryStart() {
            try { Async::Delay(1); } catch { return; }
        }
        AsyncTask<void>@ cycle;
        void Loop() { Await(cycle); }
        void BeginCycle() { @cycle = Async::Spawn(AsyncVoidFunc(Loop)); }
        AsyncTask<void>@ waiting;
        AsyncTask<void>@ failed;
        void Groups() {
            AsyncTask<void>@ cancelled = Async::Delay(100);
            cancelled.Cancel();
            AsyncTask<void>@ pending = Async::Delay(10);
            array<AsyncTask<void>@> empty;
            AsyncTask<void>@ bad = Async::Any(empty);
            array<AsyncTask<void>@> a = {cancelled,pending};
            array<AsyncTask<void>@> b = {cancelled,bad};
            @waiting = Async::All(a);
            @failed = Async::All(b);
        }
        void Verify() {
            if (!waiting.IsRunning() || !failed.IsFailed()) { int zero=0; int bad=5/zero; }
        }
        void Observe() {
            AsyncTask<void>@ child = Async::Delay(100);
            array<AsyncTask<void>@> tasks = {child, child};
            AsyncTask<void>@ combined = Async::All(tasks);
            combined.Cancel();
            if (child.IsCancelled()) { int zero = 0; int bad = 5 / zero; }
        }
    )AS";
    if (api.LoadManaged(manager, &load, &detail) != CKAS_OK) {
        error = detail.ErrorMessage ? detail.ErrorMessage : "Managed async probe did not compile.";
        return false;
    }
    const auto epoch = api.GetModuleGeneration(manager, load.ModuleName);
    CKAS_AsyncOwnerHandle owner = 0, other = 0;
    auto start = [&](const char *function = "Start") {
        auto *ctx = engine->CreateContext();
        if (!ctx) return -1;
        int rc = ctx->Prepare(engine->GetModule(load.ModuleName)->GetFunctionByName(function));
        if (rc >= 0) rc = ctx->Execute();
        ctx->Release();
        return rc;
    };
    auto sharedQuota = [&] {
        auto peer = load;
        peer.ModuleName = "__CKAS_AsyncPeer";
        if (api.LoadManaged(manager, &peer, &detail) != CKAS_OK) return false;
        const auto gen = api.GetModuleGeneration(manager, peer.ModuleName);
        CKAS_AsyncOwnerHandle handle = 0;
        if (api.Initialize(manager, peer.ModuleName, gen, nullptr) != CKAS_OK ||
            api.BindOwner(manager, peer.ModuleName, gen, &handle) != CKAS_OK ||
            api.Gate(manager, handle, 73, TRUE) != CKAS_OK) return false;
        auto *ctx = engine->CreateContext();
        if (!ctx) return false;
        auto *fn = engine->GetModule(peer.ModuleName)->GetFunctionByName("Start");
        const bool rejected = ctx->Prepare(fn) >= 0 && ctx->Execute() == asEXECUTION_EXCEPTION &&
            ctx->GetExceptionString() && std::string(ctx->GetExceptionString()).find("quota") != std::string::npos;
        ctx->Release();
        return rejected && api.StopOwner(manager, handle) == CKAS_OK &&
               api.DrainOwner(manager, handle) == CKAS_OK &&
               api.UnloadModule(manager, peer.ModuleName, nullptr) == CKAS_OK;
    };
    auto cycleReported = [&] {
        if (start("BeginCycle") != asEXECUTION_FINISHED ||
            context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() != CK_OK) return false;
        auto text = api.Diagnostic(manager, owner);
        return text && std::string(text).find("cycle") != std::string::npos &&
               std::string(text).find(" -> ") != std::string::npos;
    };
    if (api.BindOwner(manager,load.ModuleName,epoch,&owner) == CKAS_OK ||
        api.Initialize(manager,load.ModuleName,epoch,nullptr) != CKAS_OK ||
        start("TryStart") != asEXECUTION_EXCEPTION ||
        start() != asEXECUTION_EXCEPTION ||
        api.BindOwner(manager,load.ModuleName,epoch+1,&owner) == CKAS_OK ||
        api.BindOwner(manager,load.ModuleName,epoch,&owner) != CKAS_OK || !owner ||
        api.BindOwner(manager,load.ModuleName,epoch,&other) == CKAS_OK || other ||
        api.Gate(manager,owner,73,TRUE) != CKAS_OK ||
        start() != asEXECUTION_FINISHED ||
        start() != asEXECUTION_EXCEPTION || !sharedQuota() ||
        api.OwnerStatus(manager,owner,&fault,&slow) != CKAS_OK || fault || slow ||
        (managed.Outstanding = managed.PerOwner = 4, api.ConfigureManaged(manager,&managed)) != CKAS_OK ||
        start("Observe") != asEXECUTION_FINISHED ||
        api.Gate(manager,owner,73,FALSE) != CKAS_OK || start() != asEXECUTION_EXCEPTION ||
        api.Gate(manager,owner,74,TRUE) == CKAS_OK || api.Gate(manager,owner,73,TRUE) != CKAS_OK ||
        (managed.Outstanding = managed.PerOwner = 16, managed.ResumeBudgetMs=100, api.ConfigureManaged(manager,&managed)) != CKAS_OK ||
        start("Groups") != asEXECUTION_FINISHED ||
        context->GetManagerByGuid(kScriptManagerGuid)->PreProcess() != CK_OK ||
        start("Verify") != asEXECUTION_FINISHED || !cycleReported() ||
        api.DrainOwner(manager,owner) == CKAS_OK ||
        api.UnloadModule(manager,load.ModuleName,nullptr) == CKAS_OK ||
        api.StopOwner(manager,owner) != CKAS_OK || start() != asEXECUTION_EXCEPTION ||
        api.DrainOwner(manager,owner) != CKAS_OK || api.StopOwner(manager,owner) == CKAS_OK ||
        api.UnloadModule(manager,load.ModuleName,nullptr) != CKAS_OK) {
        error = "Managed owner admission, cancellation or drain failed.";
        return false;
    }
    load.ModuleName = "__CKAS_EnumWidths";
    load.Code = R"AS(
        enum Tiny : int8 { Small = -2 }
        enum Wide : uint64 { Large = 4294967303 }
        enum Normal { Value = 32 }
        class Probe {
            Tiny GetTiny() { return Small; }
            Wide GetWide() { return Large; }
            int TakeWide(Wide v) { return 1; }
            Normal Echo(Normal v) { return v; }
        }
    )AS";
    if (api.LoadManaged(manager, &load, nullptr) != CKAS_OK ||
        api.Initialize(manager, load.ModuleName, api.GetModuleGeneration(manager, load.ModuleName), nullptr) != CKAS_OK) {
        error = "Could not compile enum width probe.";
        return false;
    }
    CKAngelScriptObjectOptions options{};
    options.Size = sizeof(options);
    options.ModuleName = load.ModuleName;
    options.ClassName = "Probe";
    CKAngelScriptObject *object = nullptr;
    bool ok = api.CreateObject(manager, &options, &object, nullptr) == CKAS_OK;
    const auto check = [&](const char *name, bool hasInput, CKAS_STATUS expected, int output) {
        CKAngelScriptMethodOptions find{};
        find.Size = sizeof(find);
        find.Object = object;
        find.MethodName = name;
        CKAngelScriptObjectMethodExecuteOptions call{};
        call.Size = sizeof(call);
        call.Object = object;
        call.Flags = CKAS_CALL_NO_SUSPEND;
        if (api.FindObjectMethod(manager, &find, &call.Method, nullptr) != CKAS_OK)
            return false;
        struct Data {
            PublicApiSymbols &Api;
            int Output;
        } data{api, -1};
        call.UserData = &data;
        if (hasInput) {
            call.WriteArgs = [](CKAngelScriptArgWriter *writer, void *ptr) {
                return static_cast<Data *>(ptr)->Api.ArgSetInt(writer, 0, 32);
            };
        }
        call.ReadResult = [](CKAngelScriptResultReader *reader, void *ptr) {
            auto &data = *static_cast<Data *>(ptr);
            return data.Api.ResultGetInt(reader, &data.Output);
        };
        const auto status = api.CallObjectMethod(manager, &call, nullptr);
        api.ReleaseMethod(manager, call.Method, nullptr);
        return status == expected && data.Output == output;
    };
    ok = ok && check("GetTiny", false, CKAS_TYPEMISMATCH, 0) &&
         check("GetWide", false, CKAS_TYPEMISMATCH, 0) &&
         check("TakeWide", true, CKAS_TYPEMISMATCH, -1) &&
         check("Echo", true, CKAS_OK, 32);
    api.ReleaseObject(manager, object, nullptr);
    api.UnloadModule(manager, load.ModuleName, nullptr);
    if (!ok)
        error = "Typed int helpers must reject non-DWORD enums without truncation.";
    return ok;
}

bool RunGarbageCollectionSuppressionProbe(CKContext *context, const char *pluginPath,
                                         std::string &error) {
    PublicApiSymbols api;
    if (!api.Resolve(pluginPath, error))
        return false;
    auto fail = [&error](const char *message) {
        error = message;
        return false;
    };
    auto *manager = api.GetAngelScript(context);
    asIScriptEngine *engine = nullptr;
    if (!api.HasFeature(CKAS_FEATURE_GC_SUPPRESSION) ||
        api.BorrowEngine(manager, &engine, nullptr) != CKAS_OK || !engine)
        return fail("GC suppression feature failed to expose an engine.");

    constexpr const char *liveSource = R"AS(
class Cycle {
    Cycle@ Link;
    ~Cycle() { ++destroyed; }
}
int destroyed = 0;
void MakeCycle() {
    Cycle@ a = Cycle();
    @a.Link = a;
}
)AS";
    auto *live = engine->GetModule("__CKAS_LiveGcIntegration", asGM_ALWAYS_CREATE);
    if (!live || live->AddScriptSection("live", liveSource) < 0 || live->Build() < 0)
        return fail("Could not compile the live GC probe.");
    auto *makeCycle = live->GetFunctionByDecl("void MakeCycle()");
    auto *destroyed = static_cast<int *>(live->GetAddressOfGlobalVar(
        live->GetGlobalVarIndexByName("destroyed")));
    if (!makeCycle || !destroyed)
        return fail("Could not reflect the live GC probe.");
    const auto previousAuto = engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT);
    const auto previousInit = engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
    engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, false);
    auto *call = engine->RequestContext();
    if (!call)
        return fail("Could not request a context for the GC probe.");
    const bool madeCycle = call->Prepare(makeCycle) >= 0 && call->Execute() == asEXECUTION_FINISHED;
    call->Unprepare();
    engine->ReturnContext(call);
    engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, true);
    if (!madeCycle || *destroyed != 0)
        return fail("Could not leave a pending garbage cycle in the live module.");

    CKContext *peer = nullptr;
    if (CKCreateContext(&peer, nullptr, 0, 0) != CK_OK || !peer)
        return fail("Could not create a second engine for GC isolation.");
    struct PeerContext {
        CKContext *Context;
        ~PeerContext() { CKCloseContext(Context); }
    } closePeer{peer};
    auto *peerManager = api.GetAngelScript(peer);
    asIScriptEngine *peerEngine = nullptr;
    if (api.BorrowEngine(peerManager, &peerEngine, nullptr) != CKAS_OK ||
        !peerEngine || peerEngine == engine)
        return fail("CKAS did not provide a distinct second engine.");

    engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, false);
    if (api.BeginGcSuppression(manager, nullptr) != CKAS_OK ||
        api.BeginGcSuppression(manager, nullptr) != CKAS_OK ||
        engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) != 0)
        return fail("Nested GC suppression failed to disable automatic collection.");
    peerEngine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, true);
    if (api.EndGcSuppression(peerManager, nullptr) != CKAS_INVALIDSTATE ||
        peerEngine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) == 0)
        return fail("GC suppression leaked across engines.");
    peerEngine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, false);
    if (api.BeginGcSuppression(peerManager, nullptr) != CKAS_OK ||
        api.EndGcSuppression(peerManager, nullptr) != CKAS_OK ||
        peerEngine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) != 0 ||
        engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) != 0)
        return fail("The peer scope changed the previous GC setting or the first engine.");
    CKAS_STATUS wrongThreadBegin = CKAS_OK;
    CKAS_STATUS wrongThreadEnd = CKAS_OK;
    std::thread worker([&] {
        wrongThreadBegin = api.BeginGcSuppression(manager, nullptr);
        wrongThreadEnd = api.EndGcSuppression(manager, nullptr);
    });
    worker.join();
    if (wrongThreadBegin != CKAS_INVALIDSTATE || wrongThreadEnd != CKAS_INVALIDSTATE)
        return fail("GC suppression accepted a wrong-thread operation.");

    CKAngelScriptSourceSection section{};
    section.Size = sizeof(section);
    section.SectionName = "gc-preflight";
    CKAngelScriptLoadOptions options{};
    api.InitLoadOptions(&options);
    options.ModuleName = "__CKAS_PreflightGcIntegration";
    options.Sections = &section;
    options.SectionCount = 1;
    section.Code = "class Prepared {}";
    section.CodeSize = std::strlen(section.Code);
    if (api.LoadModule(manager, &options, nullptr) != CKAS_OK ||
        api.UnloadModule(manager, options.ModuleName, nullptr) != CKAS_OK ||
        *destroyed != 0)
        return fail("Successful preflight load/unload collected unrelated garbage.");

    if (api.EndGcSuppression(manager, nullptr) != CKAS_OK ||
        engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) != 0)
        return fail("Inner GC scope end restored automatic collection too early.");
    section.Code = "class Incomplete {";
    section.CodeSize = std::strlen(section.Code);
    if (api.LoadModule(manager, &options, nullptr) != CKAS_COMPILEERROR || *destroyed != 0)
        return fail("Failed preflight compilation collected unrelated garbage.");

    if (api.EndGcSuppression(manager, nullptr) != CKAS_OK ||
        engine->GetEngineProperty(asEP_AUTO_GARBAGE_COLLECT) == 0 ||
        api.EndGcSuppression(manager, nullptr) != CKAS_INVALIDSTATE || *destroyed != 0)
        return fail("Outer GC scope end failed to restore automatic GC without collecting.");
    engine->GarbageCollect(asGC_FULL_CYCLE | asGC_DETECT_GARBAGE | asGC_DESTROY_GARBAGE);
    if (*destroyed != 1)
        return fail("The pending script destructor did not run after normal GC resumed.");
    engine->SetEngineProperty(asEP_AUTO_GARBAGE_COLLECT, previousAuto);
    engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, previousInit);
    live->Discard();
    return true;
}

enum class ProbeEvent {
    Reset,
    PostReset,
    SequenceToBeDeleted,
    PreClearAll,
    PostClearAll,
};

class LifecycleProbeManager final : public CKBaseManager {
public:
    explicit LifecycleProbeManager(CKContext *context)
        : CKBaseManager(context,
                        kLifecycleProbeManagerGuid,
                        const_cast<CKSTRING>("CKAngelScript Lifecycle Probe")) {
        RegistrationError = context ? context->RegisterNewManager(this) : CKERR_INVALIDPARAMETER;
    }

    CKDWORD GetValidFunctionsMask() override {
        return CKMANAGER_FUNC_OnCKReset |
               CKMANAGER_FUNC_OnCKPostReset |
               CKMANAGER_FUNC_OnSequenceToBeDeleted |
               CKMANAGER_FUNC_PreClearAll |
               CKMANAGER_FUNC_PostClearAll;
    }

    CKERROR OnCKReset() override {
        Events.push_back(ProbeEvent::Reset);
        ResetProbeWasLive = m_Context && m_Context->GetObject(ResetProbeId) != nullptr;
        CKLevel *currentLevel = m_Context ? m_Context->GetCurrentLevel() : nullptr;
        ResetCurrentLevelMatched = currentLevel && currentLevel->GetID() == ResetProbeId;
        return CK_OK;
    }

    CKERROR OnCKPostReset() override {
        Events.push_back(ProbeEvent::PostReset);
        return CK_OK;
    }

    CKERROR SequenceToBeDeleted(CK_ID *objids, int count) override {
        Events.push_back(ProbeEvent::SequenceToBeDeleted);
        for (int i = 0; objids && i < count; ++i) {
            if (objids[i] == DeleteProbeId) {
                SawDeleteProbe = true;
                CKObject *object = m_Context ? m_Context->GetObject(objids[i]) : nullptr;
                DeleteProbeWasLive = object != nullptr;
                DeleteProbeWasPendingDeletion = object && object->IsToBeDeleted();
                DefaultIdentityRejectedPendingDeletion =
                    GetStampedCKObjectById(m_Context, objids[i], DeleteProbeStamp) == nullptr;
                TerminalIdentityResolvedPendingDeletion =
                    GetStampedCKObjectById(
                        m_Context,
                        objids[i],
                        DeleteProbeStamp,
                        ScriptBridgeObjectResolvePolicy::IncludePendingDeletion) == object;
            }
        }
        return CK_OK;
    }

    CKERROR PreClearAll() override {
        Events.push_back(ProbeEvent::PreClearAll);
        ClearProbeWasLive = m_Context && m_Context->GetObject(ClearProbeId) != nullptr;
        return CK_OK;
    }

    CKERROR PostClearAll() override {
        Events.push_back(ProbeEvent::PostClearAll);
        ClearProbeWasGone = !m_Context || m_Context->GetObject(ClearProbeId) == nullptr;
        return CK_OK;
    }

    CKERROR RegistrationError = CKERR_NOTINITIALIZED;
    CK_ID DeleteProbeId = 0;
    ScriptBridgeObjectStamp DeleteProbeStamp;
    CK_ID ResetProbeId = 0;
    CK_ID ClearProbeId = 0;
    bool SawDeleteProbe = false;
    bool DeleteProbeWasLive = false;
    bool DeleteProbeWasPendingDeletion = false;
    bool DefaultIdentityRejectedPendingDeletion = false;
    bool TerminalIdentityResolvedPendingDeletion = false;
    bool ResetProbeWasLive = false;
    bool ResetCurrentLevelMatched = false;
    bool ClearProbeWasLive = false;
    bool ClearProbeWasGone = false;
    std::vector<ProbeEvent> Events;
};

bool SawOrderedPair(const std::vector<ProbeEvent> &events,
                    ProbeEvent first,
                    ProbeEvent second) {
    bool sawFirst = false;
    for (ProbeEvent event : events) {
        if (event == first) {
            sawFirst = true;
        } else if (event == second) {
            return sawFirst;
        }
    }
    return false;
}

std::string ResultError(const CKAngelScriptResult &result) {
    return result.ErrorMessage && result.ErrorMessage[0]
               ? result.ErrorMessage
               : "no CKAngelScript error detail";
}

bool ResultContains(const CKAngelScriptResult &result, const char *needle) {
    return result.ErrorMessage && needle && std::strstr(result.ErrorMessage, needle) != nullptr;
}

CKBehaviorContext MakeBehaviorContext(CKContext *context, CKBehavior *behavior) {
    CKBehaviorContext behaviorContext = {};
    behaviorContext.Behavior = behavior;
    behaviorContext.Context = context;
    behaviorContext.ParameterManager = context ? context->GetParameterManager() : nullptr;
    behaviorContext.MessageManager = context ? context->GetMessageManager() : nullptr;
    behaviorContext.AttributeManager = context ? context->GetAttributeManager() : nullptr;
    behaviorContext.TimeManager = context ? context->GetTimeManager() : nullptr;
    return behaviorContext;
}

bool SetComponentStringInput(CKBehavior *behavior,
                             int index,
                             const char *value,
                             std::string &error) {
    if (!behavior || index < 0 || index >= behavior->GetInputParameterCount()) {
        error = "Original CK2 Component behavior is missing a fixed string input.";
        return false;
    }

    CKParameterIn *input = behavior->GetInputParameter(index);
    const std::string localName = "__CKAS_EngineComponentInput_" +
                                  std::to_string(behavior->GetID()) + "_" +
                                  std::to_string(index);
    CKParameterLocal *local = behavior->CreateLocalParameter(
        const_cast<CKSTRING>(localName.c_str()),
        CKPGUID_STRING);
    if (!input || !local ||
        local->SetStringValue(const_cast<CKSTRING>(value ? value : "")) != CK_OK) {
        error = "Could not create an original CK2 Component input source.";
        return false;
    }

    behavior->SetInputParameterDefaultValue(input, local);
    if (input->SetDirectSource(local) != CK_OK) {
        error = "Could not connect an original CK2 Component input source.";
        return false;
    }
    return true;
}

int ExecuteBehavior(CKContext *context,
                    CKBehavior *behavior,
                    const CKBehaviorContext &behaviorContext) {
    if (!context || !behavior) {
        return CKBR_BEHAVIORERROR;
    }

#if CKVERSION == 0x13022002
    const CKBehaviorContext savedContext = context->m_BehaviorContext;
    CKBehaviorManager *behaviorManager = context->GetBehaviorManager();
    CKBehavior *savedCurrent = behaviorManager ? behaviorManager->m_CurrentBehavior : nullptr;

    context->m_BehaviorContext = behaviorContext;
    const int returnCode = behavior->Execute(behaviorContext.DeltaTime);

    context->m_BehaviorContext = savedContext;
    if (behaviorManager) {
        behaviorManager->m_CurrentBehavior = savedCurrent;
    }
    return returnCode;
#else
    return behavior->Execute(behaviorContext.DeltaTime);
#endif
}

CKAS_STATUS ReadIntReturn(asIScriptContext *context, void *userData) {
    if (!context || !userData) {
        return CKAS_INVALIDARGUMENT;
    }
    *static_cast<int *>(userData) = static_cast<int>(context->GetReturnDWord());
    return CKAS_OK;
}

bool ExecuteIntFunction(PublicApiSymbols &api,
                        CKAngelScript *angelScript,
                        const char *moduleName,
                        const char *functionDecl,
                        int &value,
                        std::string &error) {
    CKAngelScriptResult result;
    api.InitResult(&result);
    CKAngelScriptFunctionOptions functionOptions;
    api.InitFunctionOptions(&functionOptions);
    functionOptions.ModuleName = moduleName;
    functionOptions.FunctionDecl = functionDecl;

    CKAngelScriptFunction *function = nullptr;
    CKAngelScriptExecution *execution = nullptr;
    auto cleanup = [&]() {
        if (execution) {
            api.ReleaseExecution(angelScript, execution, nullptr);
            execution = nullptr;
        }
        if (function) {
            api.ReleaseFunction(angelScript, function, nullptr);
            function = nullptr;
        }
    };

    if (api.FindFunction(angelScript, &functionOptions, &function, &result) != CKAS_OK || !function) {
        error = "Could not resolve module-mutation value probe: " + ResultError(result);
        cleanup();
        return false;
    }

    CKAngelScriptFunctionExecutionOptions executionOptions;
    api.InitFunctionExecutionOptions(&executionOptions);
    executionOptions.Function = function;
    if (api.CreateFunctionExecution(angelScript, &executionOptions, &execution, &result) != CKAS_OK ||
        !execution) {
        error = "Could not create module-mutation value execution: " + ResultError(result);
        cleanup();
        return false;
    }

    CKAngelScriptExecutionStepOptions stepOptions;
    api.InitExecutionStepOptions(&stepOptions);
    stepOptions.ReadResult = ReadIntReturn;
    stepOptions.UserData = &value;
    if (api.StartExecution(angelScript, execution, &stepOptions, &result) != CKAS_OK) {
        error = "Could not run module-mutation value probe: " + ResultError(result);
        cleanup();
        return false;
    }

    cleanup();
    return true;
}

bool RunSuspendedWaitResetProbe(CKContext *context,
                                const char *pluginPath,
                                CKERROR &resetError,
                                std::string &error) {
    PublicApiSymbols api;
    if (!api.Resolve(pluginPath, error)) {
        return false;
    }

    CKAngelScript *angelScript = api.GetAngelScript(context);
    if (!angelScript) {
        error = "CKGetAngelScript did not expose the manager initialized by original CK2.";
        return false;
    }

    CKAngelScriptFunction *function = nullptr;
    CKAngelScriptExecution *execution = nullptr;
    bool moduleLoaded = false;

    auto cleanup = [&]() {
        if (execution) {
            api.ReleaseExecution(angelScript, execution, nullptr);
            execution = nullptr;
        }
        if (function) {
            api.ReleaseFunction(angelScript, function, nullptr);
            function = nullptr;
        }
        if (moduleLoaded) {
            api.UnloadModule(angelScript, kResetWaitModuleName, nullptr);
            moduleLoaded = false;
        }
    };
    auto fail = [&](const std::string &message) {
        error = message;
        cleanup();
        return false;
    };

    CKAngelScriptResult result;
    api.InitResult(&result);
    CKAngelScriptLoadOptions loadOptions;
    api.InitLoadOptions(&loadOptions);
    loadOptions.ModuleName = kResetWaitModuleName;
    loadOptions.Code =
        "void __ckas_wait_for_original_reset() {\n"
        "  AsyncTask<void>@ delay = Async::Delay(100);\n"
        "  Await(delay);\n"
        "}\n";
    if (api.LoadModule(angelScript, &loadOptions, &result) != CKAS_OK) {
        return fail("Could not load the suspended-wait reset probe: " + ResultError(result));
    }
    moduleLoaded = true;

    CKAngelScriptFunctionOptions functionOptions;
    api.InitFunctionOptions(&functionOptions);
    functionOptions.ModuleName = kResetWaitModuleName;
    functionOptions.FunctionDecl = "void __ckas_wait_for_original_reset()";
    if (api.FindFunction(angelScript, &functionOptions, &function, &result) != CKAS_OK || !function) {
        return fail("Could not resolve the suspended-wait reset probe: " + ResultError(result));
    }

    CKAngelScriptFunctionExecutionOptions executionOptions;
    api.InitFunctionExecutionOptions(&executionOptions);
    executionOptions.Function = function;
    if (api.CreateFunctionExecution(angelScript, &executionOptions, &execution, &result) != CKAS_OK ||
        !execution) {
        return fail("Could not create the suspended-wait execution handle: " + ResultError(result));
    }
    if (api.StartExecution(angelScript, execution, nullptr, &result) != CKAS_SUSPENDED) {
        return fail("The original-engine wait probe did not suspend: " + ResultError(result));
    }

    CKAS_EXECUTIONSTATE state = CKAS_EXECUTION_READY;
    if (api.GetExecutionState(angelScript, execution, &state, &result) != CKAS_OK ||
        state != CKAS_EXECUTION_SUSPENDED) {
        return fail("The public execution handle did not retain its suspended state before reset.");
    }

    resetError = context->Reset();
    if (resetError != CK_OK) {
        return fail("Original CK2 Reset failed while cancelling a suspended public execution.");
    }

    if (api.GetExecutionState(angelScript, execution, &state, &result) != CKAS_OK ||
        state != CKAS_EXECUTION_CANCELLED) {
        return fail("Original CK2 Reset did not move the suspended public execution to CANCELLED.");
    }

    const CKAngelScriptResult *storedResult = nullptr;
    if (api.BorrowExecutionResult(angelScript, execution, &storedResult, &result) != CKAS_OK ||
        !storedResult ||
        storedResult->Status != CKAS_CANCELLED ||
        !storedResult->ErrorMessage ||
        std::strcmp(storedResult->ErrorMessage,
                    "Execution was cancelled because CK is resetting.") != 0) {
        return fail("Original CK2 Reset did not preserve the public cancellation result and reason.");
    }

    api.InitResult(&result);
    if (api.ResumeExecution(angelScript, execution, nullptr, &result) != CKAS_INVALIDSTATE ||
        result.Status != CKAS_INVALIDSTATE) {
        return fail("A public execution cancelled by original CK2 Reset could still be resumed.");
    }

    storedResult = nullptr;
    if (api.BorrowExecutionResult(angelScript, execution, &storedResult, &result) != CKAS_OK ||
        !storedResult ||
        storedResult->Status != CKAS_CANCELLED ||
        !storedResult->ErrorMessage ||
        std::strcmp(storedResult->ErrorMessage,
                    "Execution was cancelled because CK is resetting.") != 0) {
        return fail("Rejected resume erased the stored reset cancellation result.");
    }

    cleanup();
    return true;
}

bool RunComponentModuleMutationProbe(CKContext *context,
                                     const char *pluginPath,
                                     std::string &error) {
    PublicApiSymbols api;
    if (!api.Resolve(pluginPath, error)) {
        return false;
    }

    CKAngelScript *angelScript = api.GetAngelScript(context);
    if (!angelScript) {
        error = "CKGetAngelScript did not expose the manager initialized by original CK2.";
        return false;
    }

    CKBehavior *behavior = nullptr;
    bool moduleLoaded = false;
    auto cleanup = [&]() {
        if (behavior && !behavior->IsToBeDeleted()) {
            context->DestroyObject(behavior);
        }
        behavior = nullptr;
        if (moduleLoaded) {
            api.UnloadModule(angelScript, kComponentMutationModuleName, nullptr);
            moduleLoaded = false;
        }
    };
    auto fail = [&](const std::string &message) {
        error = message;
        cleanup();
        return false;
    };

    constexpr const char *initialSource =
        "int __ckas_engine_component_updates = 0;\n"
        "int __ckas_engine_component_value() { return __ckas_engine_component_updates; }\n"
        "class EngineMutationComponent {\n"
        "  void Update(BehaviorFrame@ frame) { __ckas_engine_component_updates++; }\n"
        "}\n";
    constexpr const char *replacementSource =
        "int __ckas_engine_component_value() { return 1000; }\n"
        "class EngineMutationComponent {\n"
        "  void Update(BehaviorFrame@ frame) {}\n"
        "}\n";

    CKAngelScriptResult result;
    api.InitResult(&result);
    CKAngelScriptLoadOptions loadOptions;
    api.InitLoadOptions(&loadOptions);
    loadOptions.ModuleName = kComponentMutationModuleName;
    loadOptions.Code = initialSource;
    if (api.LoadModule(angelScript, &loadOptions, &result) != CKAS_OK) {
        return fail("Could not load the shared Component module: " + ResultError(result));
    }
    moduleLoaded = true;

    const CKDWORD initialGeneration =
        api.GetModuleGeneration(angelScript, kComponentMutationModuleName);
    if (initialGeneration == 0) {
        return fail("The shared Component module did not receive a generation.");
    }

    behavior = CKBehavior::Cast(context->CreateObject(
        CKCID_BEHAVIOR,
        const_cast<CKSTRING>("__CKAS_EngineComponentMutationBehavior"),
        CK_OBJECTCREATION_DYNAMIC));
    if (!behavior) {
        return fail("Could not create the original CK2 Component behavior.");
    }
    behavior->UseFunction();
    const CKERROR initError =
        behavior->InitFromGuid(CKGUID(0x5f5d4a84, 0x3dfd4d19));
    if (initError != CK_OK) {
        return fail("Original CK2 could not initialize the AngelScript Component prototype.");
    }

    if (!SetComponentStringInput(behavior,
                                 kComponentScriptParameter,
                                 kComponentMutationModuleName,
                                 error) ||
        !SetComponentStringInput(behavior,
                                 kComponentClassParameter,
                                 "EngineMutationComponent",
                                 error) ||
        !SetComponentStringInput(behavior, kComponentSourceParameter, "", error) ||
        !SetComponentStringInput(behavior, kComponentFileParameter, "", error) ||
        !SetComponentStringInput(behavior, kComponentManifestParameter, "", error)) {
        cleanup();
        return false;
    }

    if (behavior->CallCallbackFunction(CKM_BEHAVIORCREATE) != CK_OK) {
        return fail("Original CK2 could not deliver CKM_BEHAVIORCREATE to the Component.");
    }
    const CKBehaviorContext behaviorContext = MakeBehaviorContext(context, behavior);
    behavior->ActivateInput(0, TRUE);
    if (ExecuteBehavior(context, behavior, behaviorContext) != CKBR_ACTIVATENEXTFRAME) {
        return fail("The shared-module Component did not enter its running state.");
    }

    int componentValue = -1;
    if (!ExecuteIntFunction(api,
                            angelScript,
                            kComponentMutationModuleName,
                            "int __ckas_engine_component_value()",
                            componentValue,
                            error) ||
        componentValue != 1) {
        if (error.empty()) {
            error = "The shared-module Component did not execute its original generation.";
        }
        cleanup();
        return false;
    }

    if (api.UnloadModule(angelScript, kComponentMutationModuleName, &result) != CKAS_INUSE ||
        !ResultContains(result, "component or executor") ||
        api.GetModuleGeneration(angelScript, kComponentMutationModuleName) != initialGeneration) {
        return fail("A live shared-module Component did not reject public unload without mutation.");
    }

    api.InitLoadOptions(&loadOptions);
    loadOptions.ModuleName = kComponentMutationModuleName;
    loadOptions.Code = replacementSource;
    loadOptions.Flags = CKAS_LOAD_REPLACEEXISTING;
    if (api.LoadModule(angelScript, &loadOptions, &result) != CKAS_INUSE ||
        !ResultContains(result, "component or executor") ||
        api.GetModuleGeneration(angelScript, kComponentMutationModuleName) != initialGeneration) {
        return fail("A live shared-module Component did not reject same-name replacement without mutation.");
    }

    if (ExecuteBehavior(context, behavior, behaviorContext) != CKBR_ACTIVATENEXTFRAME) {
        return fail("Rejected module mutation disturbed the attached Component consumer.");
    }
    componentValue = -1;
    if (!ExecuteIntFunction(api,
                            angelScript,
                            kComponentMutationModuleName,
                            "int __ckas_engine_component_value()",
                            componentValue,
                            error) ||
        componentValue != 2) {
        if (error.empty()) {
            error = "Rejected module mutation changed the original Component generation.";
        }
        cleanup();
        return false;
    }

    const CKERROR destroyError = context->DestroyObject(behavior);
    behavior = nullptr;
    if (destroyError != CK_OK) {
        return fail("Original CK2 could not release the shared-module Component consumer.");
    }

    if (api.LoadModule(angelScript, &loadOptions, &result) != CKAS_OK) {
        return fail("Replacement remained blocked after the Component was released: " +
                    ResultError(result));
    }
    const CKDWORD replacementGeneration =
        api.GetModuleGeneration(angelScript, kComponentMutationModuleName);
    if (replacementGeneration != initialGeneration + 1) {
        return fail("Successful Component module replacement did not increment generation exactly once.");
    }

    componentValue = -1;
    if (!ExecuteIntFunction(api,
                            angelScript,
                            kComponentMutationModuleName,
                            "int __ckas_engine_component_value()",
                            componentValue,
                            error) ||
        componentValue != 1000) {
        if (error.empty()) {
            error = "Successful replacement did not publish the new Component module generation.";
        }
        cleanup();
        return false;
    }

    if (api.UnloadModule(angelScript, kComponentMutationModuleName, &result) != CKAS_OK) {
        return fail("Shared Component module did not unload after its consumer was released: " +
                    ResultError(result));
    }
    moduleLoaded = false;
    return true;
}

int Fail(const char *message, CKERROR error = CK_OK) {
    std::cerr << message;
    if (error != CK_OK) {
        std::cerr << " (CKERROR " << error << ")";
    }
    std::cerr << std::endl;
    return 1;
}

} // namespace

int main(int argc, char **argv) {
    const bool regressions = argc == 3 && std::strcmp(argv[2], "--regressions") == 0;
    if (regressions) --argc;
#ifdef _WIN32
    const bool checkLog = argc == 3 && std::strcmp(argv[2], "--unicode-log") == 0;
    std::filesystem::path logPath;
    if (checkLog) {
        logPath = std::filesystem::current_path() /
                  (L"CKAS-\u65e5\u5fd7-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()) + L".log");
        if (std::filesystem::exists(logPath) || _wputenv_s(L"CKAS_LOG_PATH", logPath.c_str()) != 0)
            return Fail("Could not prepare a Unicode log path.");
        --argc;
    }
#endif
    if (argc != 2 || !argv[1] || argv[1][0] == '\0') {
        return Fail("Expected the CKAngelScript plugin path.");
    }

    CKERROR error = CKStartUp();
    if (error != CK_OK) {
        return Fail("CKStartUp failed.", error);
    }

    CKPluginManager *pluginManager = CKGetPluginManager();
    if (!pluginManager) {
        CKShutdown();
        return Fail("CKGetPluginManager returned null.");
    }
    error = pluginManager->RegisterPlugin(argv[1]);
    if (error != CK_OK && error != CKERR_ALREADYPRESENT) {
        CKShutdown();
        return Fail("CKAngelScript plugin registration failed.", error);
    }

    CKContext *context = nullptr;
    error = CKCreateContext(&context, nullptr, 0, 0);
    if (error != CK_OK || !context) {
        CKShutdown();
        return Fail("CKCreateContext failed.", error);
    }

    CKBaseManager *manager = context->GetManagerByGuid(kScriptManagerGuid);
    if (!manager) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("CKAngelScript manager was not initialized by CK2.");
    }
    const CKDWORD requiredFunctions = CKMANAGER_FUNC_PreClearAll |
                                      CKMANAGER_FUNC_OnCKPostReset |
                                      CKMANAGER_FUNC_OnSequenceToBeDeleted;
    if ((manager->GetValidFunctionsMask() & requiredFunctions) != requiredFunctions) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("CKAngelScript manager did not register the required CK2 lifecycle hooks.");
    }

    auto *probe = new LifecycleProbeManager(context);
    if (probe->RegistrationError != CK_OK) {
        const CKERROR registrationError = probe->RegistrationError;
        CKCloseContext(context);
        CKShutdown();
        return Fail("Could not register the CK2 lifecycle probe manager.", registrationError);
    }

    CKObject *deleteProbe = context->CreateObject(
        CKCID_BEHAVIOR,
        const_cast<CKSTRING>("__CKAS_SequenceDeleteProbe"),
        CK_OBJECTCREATION_DYNAMIC);
    if (!deleteProbe) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Could not create the sequence-deletion probe behavior.");
    }
    probe->DeleteProbeId = deleteProbe->GetID();
    probe->DeleteProbeStamp = CaptureBridgeObjectStamp(deleteProbe);
    error = context->DestroyObject(deleteProbe);
    if (error != CK_OK || !probe->SawDeleteProbe || !probe->DeleteProbeWasLive ||
        !probe->DeleteProbeWasPendingDeletion ||
        !probe->DefaultIdentityRejectedPendingDeletion ||
        !probe->TerminalIdentityResolvedPendingDeletion) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Original CK2 pending-deletion identity semantics did not match the terminal-frame contract.", error);
    }

    CKLevel *level = CKLevel::Cast(context->CreateObject(
        CKCID_LEVEL,
        const_cast<CKSTRING>("__CKAS_EngineIntegrationLevel"),
        CK_OBJECTCREATION_NONAMECHECK));
    if (!level) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Could not create the reset probe level.");
    }
    context->SetCurrentLevel(level);
    if (regressions) {
        PublicApiSymbols api;
        std::string detail;
        bool ok = api.Resolve(argv[1], detail);
        auto *scriptManager = ok ? api.GetAngelScript(context) : nullptr;
        asIScriptEngine *engine = nullptr;
        if (scriptManager) api.BorrowEngine(scriptManager, &engine, nullptr);
        ok = engine && RunReviewRegressions(context, api, scriptManager, engine, detail);
        CKCloseContext(context);
        CKShutdown();
        return ok ? 0 : Fail(detail.empty() ? "Regression setup failed." : detail.c_str());
    }
    probe->ResetProbeId = level->GetID();
    if (context->GetCurrentLevel() != level) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Original CK2 did not retain the newly assigned current level.");
    }
    std::string apiProbeError;
    if (!RunEnumProbe(context, argv[1], apiProbeError) ||
        !RunGarbageCollectionSuppressionProbe(context, argv[1], apiProbeError)) {
        CKCloseContext(context);
        CKShutdown();
        return Fail(apiProbeError.c_str());
    }
    std::string resetProbeError;
    if (!RunSuspendedWaitResetProbe(context, argv[1], error, resetProbeError)) {
        CKCloseContext(context);
        CKShutdown();
        return Fail(resetProbeError.c_str(), error);
    }
    if (!probe->ResetProbeWasLive || !probe->ResetCurrentLevelMatched) {
        const char *resetFailure = probe->ResetProbeWasLive
                                       ? "CK2 reset probe did not see the assigned current level in OnCKReset."
                                       : "CK2 reset probe level was already invalid in OnCKReset.";
        CKCloseContext(context);
        CKShutdown();
        return Fail(resetFailure);
    }
    if (!SawOrderedPair(probe->Events, ProbeEvent::Reset, ProbeEvent::PostReset)) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Original CK2 did not deliver OnCKReset before OnCKPostReset.");
    }

    std::string mutationProbeError;
    if (!RunComponentModuleMutationProbe(context, argv[1], mutationProbeError)) {
        CKCloseContext(context);
        CKShutdown();
        return Fail(mutationProbeError.c_str());
    }

    CKObject *clearProbe = context->CreateObject(
        CKCID_BEHAVIOR,
        const_cast<CKSTRING>("__CKAS_ClearAllProbe"),
        CK_OBJECTCREATION_DYNAMIC);
    if (!clearProbe) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Could not create the clear-all probe behavior.");
    }
    probe->ClearProbeId = clearProbe->GetID();

    error = context->ClearAll();
    if (error != CK_OK) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("CK2 clear-all lifecycle failed.", error);
    }
    if (!probe->ClearProbeWasLive || !probe->ClearProbeWasGone ||
        !SawOrderedPair(probe->Events, ProbeEvent::PreClearAll, ProbeEvent::PostClearAll)) {
        CKCloseContext(context);
        CKShutdown();
        return Fail("Original CK2 did not bracket object clearing with live PreClearAll and final PostClearAll callbacks.");
    }

    error = CKCloseContext(context);
    const CKERROR shutdownError = CKShutdown();
    if (error != CK_OK) {
        return Fail("CKCloseContext failed.", error);
    }
    if (shutdownError != CK_OK) {
        return Fail("CKShutdown failed.", shutdownError);
    }
#ifdef _WIN32
    if (checkLog && !std::filesystem::is_regular_file(logPath))
        return Fail("CKAngelScript did not create the requested Unicode log file.");
#endif
    return 0;
}
