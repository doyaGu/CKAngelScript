#pragma once

// Included after PublicApiSymbols in the engine integration test. These checks
// run against the loaded plugin, so both supported Windows runtimes exercise
// the actual registrations and VM ownership conventions.
bool RunReviewRegressions(CKContext *context, PublicApiSymbols &api,
                          CKAngelScript *manager, asIScriptEngine *engine,
                          std::string &error) {
    auto require = [&](bool ok, const char *message) {
        if (!ok) error += std::string(message) + "\n";
        return ok;
    };
    auto load = [&](const char *name, const char *code, CKDWORD flags = CKAS_LOAD_DEFAULT) {
        CKAngelScriptLoadOptions options{};
        api.InitLoadOptions(&options);
        options.ModuleName = name;
        options.Code = code;
        options.Flags = flags;
        CKAngelScriptResult detail{};
        api.InitResult(&detail);
        auto status = api.LoadModule(manager, &options, &detail);
        if (status != CKAS_OK && detail.ErrorMessage) error += detail.ErrorMessage;
        return status == CKAS_OK;
    };
    auto execute = [&](asIScriptModule *module, const char *function, int *value = nullptr, void *arg = nullptr) {
        auto *vm = engine->CreateContext();
        if (!vm || !module) { if (vm) vm->Release(); return false; }
        int rc = vm->Prepare(module->GetFunctionByName(function));
        if (rc >= 0 && arg) rc = vm->SetArgObject(0, arg);
        if (rc >= 0) rc = vm->Execute();
        if (rc == asEXECUTION_FINISHED && value) *value = static_cast<int>(vm->GetReturnDWord());
        if (rc == asEXECUTION_EXCEPTION) error += vm->GetExceptionString();
        vm->Release();
        return rc == asEXECUTION_FINISHED;
    };
    auto global = [](asIScriptModule *module, const char *name) -> void * {
        if (!module) return nullptr;
        int index = module->GetGlobalVarIndexByName(name);
        return index < 0 ? nullptr : module->GetAddressOfGlobalVar(index);
    };
    auto *host = context->GetManagerByGuid(kScriptManagerGuid);
    auto tick = [&] { return host->PreProcess() == CK_OK && host->PostProcess() == CK_OK; };

    static int initializations = 0;
    initializations = 0;
    if (!require(engine->RegisterGlobalProperty("int regressionInitializations", &initializations) >= 0,
                 "Could not register initializer counter.")) return false;
    const char *initializer = "int Init(){ return ++regressionInitializations; } int value = Init();";
    if (!require(load("RegressionInit", initializer) && initializations == 1 &&
                 load("RegressionInit", initializer, CKAS_LOAD_REPLACEEXISTING) && initializations == 2,
                 "Source replacement ran initializers more than once.")) return false;
    struct Stream : asIBinaryStream {
        std::vector<unsigned char> data;
        size_t offset = 0;
        int Write(const void *address, asUINT size) override {
            auto *bytes = static_cast<const unsigned char *>(address);
            data.insert(data.end(), bytes, bytes + size);
            return 0;
        }
        int Read(void *address, asUINT size) override {
            if (size > data.size() - offset) return -1;
            std::memcpy(address, data.data() + offset, size);
            offset += size;
            return 0;
        }
    } stream;
    if (!require(engine->GetModule("RegressionInit")->SaveByteCode(&stream) >= 0, "Bytecode save failed.")) return false;
    CKAngelScriptBytecodeLoadOptions bytecode{};
    bytecode.Size = sizeof(bytecode);
    bytecode.ModuleName = "RegressionBytecode";
    bytecode.UserData = &stream;
    bytecode.Read = [](void *dst, size_t size, void *user) {
        return static_cast<Stream *>(user)->Read(dst, static_cast<asUINT>(size)) == 0 ? CKAS_OK : CKAS_INVALIDARGUMENT;
    };
    if (!require(api.LoadBytecode(manager, &bytecode, nullptr) == CKAS_OK && initializations == 3,
                 "Bytecode staging ran initializers more than once.")) return false;
    const auto policy = engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
    engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, false);
    bool preserved = load("RegressionInit", initializer, CKAS_LOAD_REPLACEEXISTING) && initializations == 3 &&
                     !engine->GetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD);
    stream.offset = 0;
    bytecode.Flags = CKAS_BYTECODE_REPLACEEXISTING;
    preserved = api.LoadBytecode(manager, &bytecode, nullptr) == CKAS_OK && initializations == 3 && preserved;
    engine->SetEngineProperty(asEP_INIT_GLOBAL_VARS_AFTER_BUILD, policy);
    if (!require(preserved, "Staging changed the host initialization policy.")) return false;
    api.UnloadModule(manager, "RegressionInit", nullptr);
    api.UnloadModule(manager, "RegressionBytecode", nullptr);

    if (!load("RegressionBindings", R"AS(
        array<int>@ probe = array<int>();
        ObjectRef@ object;
        void Payload() { dictionary data; data.set("probe", @probe); BehaviorFrame@ frame; Message::Publish(frame,"unused",data); }
        void Init() { @object = Scene::Find(GetCKContext(0), "__CKAS_EngineIntegrationLevel", CKCID_LEVEL); }
        void Query() { Scene::IsInCurrentScene(GetCKContext(0), object); }
        int Buffer() {
            NativeBuffer@ data = NativeBuffer(16);
            weakref<NativeBuffer> observed(data);
            InterpolateFloatArray(data, data, data, 0.5f, 1);
            @data = null;
            return observed.get() is null ? 1 : 0;
        }
        int Descriptor() {
            NativeBuffer@ data = NativeBuffer(16);
            weakref<NativeBuffer> observed(data);
            {
                VxImageDescEx desc;
                desc.Width = 1; desc.Height = 1; desc.BitsPerPixel = 32; desc.BytesPerLine = 4;
                desc.SetImageBuffer(data);
            }
            @data = null;
            return observed.get() is null ? 1 : 0;
        }
    )AS")) return false;
    auto *bindings = engine->GetModule("RegressionBindings");
    if (!execute(bindings, "Init")) return false;
    auto *object = *static_cast<ObjectRef **>(global(bindings, "object"));
    const int objectRefs = object ? object->GetRefCount() : 0;
    engine->GarbageCollect(asGC_FULL_CYCLE);
    auto *probe = *static_cast<void **>(global(bindings, "probe"));
    int arrayRefs = 0;
    api.ArrayRefs(probe, &arrayRefs);
    for (int i = 0; i < 3; ++i) {
        int expired = 0, refs = 0;
        if (!require(execute(bindings, "Payload") && execute(bindings, "Query") &&
                     execute(bindings, "Buffer", &expired) && expired == 1 &&
                     execute(bindings, "Descriptor", &expired) && expired == 1,
                     "Borrowed NativeBuffer was retained.")) return false;
        engine->GarbageCollect(asGC_FULL_CYCLE);
        api.ArrayRefs(probe, &refs);
        if (!require(refs == arrayRefs && object && object->GetRefCount() == objectRefs,
                     "Message payload or Scene query leaked an input reference.")) return false;
    }
    api.UnloadModule(manager, "RegressionBindings", nullptr);

    // A dedicated, temporary scan root keeps this test independent of user data.
    struct Fixture {
        std::filesystem::path root = std::filesystem::current_path() /
            ("runtime-regression-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::string previous;
        bool hadPrevious = false;
        static void Set(const char *value) {
#ifdef _WIN32
            _putenv_s("CKAS_SCRIPT_ROOTS", value ? value : "");
#else
            if (value) setenv("CKAS_SCRIPT_ROOTS", value, 1); else unsetenv("CKAS_SCRIPT_ROOTS");
#endif
        }
        Fixture() {
            if (const char *old = std::getenv("CKAS_SCRIPT_ROOTS")) { previous = old; hadPrevious = true; }
            std::filesystem::create_directories(root / "Scripts");
            Set(root.string().c_str());
        }
        ~Fixture() {
            Set(hadPrevious ? previous.c_str() : nullptr);
            std::error_code ignored;
            std::filesystem::remove_all(root, ignored);
        }
        void Write(const std::string &id, const char *code) {
            auto folder = root / "Scripts" / id;
            std::filesystem::create_directories(folder);
            std::ofstream(folder / "script.as") << "[runtime id=\"" << id << "\" entry=\"runtime.as\"]";
            std::ofstream(folder / "runtime.as") << code;
        }
    } fixture;
    static int disabled = 0, reloaded = 0, reloadAll = 0, awakeUpdates = 0;
    disabled = reloaded = reloadAll = awakeUpdates = 0;
    engine->RegisterGlobalProperty("int regressionDisabled", &disabled);
    engine->RegisterGlobalProperty("int regressionReloaded", &reloaded);
    engine->RegisterGlobalProperty("int regressionReloadAll", &reloadAll);
    engine->RegisterGlobalProperty("int regressionAwakeUpdates", &awakeUpdates);
    fixture.Write("reg.a", R"AS(
        ScriptContext stored;
        ScriptMessage request;
        bool pending;
        int seen;
        void OnMessage(const ScriptMessage &in msg, const ScriptContext &in ctx) { request = msg; pending = true; }
        void Update(const ScriptContext &in ctx) {
            stored = ctx;
            if (pending) { pending = false; seen = Message::Reply(ctx, request, null) ? 2 : 3; }
            if (regressionReloadAll == 1) { regressionReloadAll = 2; Runtime::ReloadAll(ctx); }
        }
    )AS");
    fixture.Write("reg.b", R"AS(
        AsyncTask<dictionary@>@ request;
        int seen;
        void Update(const ScriptContext &in ctx) {
            if (request is null) {
                @request = Message::Request(ctx, Message::Runtime("reg.a"), "request", null, 0);
                seen = request.Cancel() ? 1 : -1;
            } else if (!request.IsCancelled()) seen = -2;
        }
    )AS");
    const char *worker = R"AS(
        int seen;
        void Work() { seen = 2; Await(Async::Delay(4)); seen = 3; }
        void Update(const ScriptContext &in ctx) {
            if (seen == 0) { seen = 1; Async::Spawn(AsyncVoidFunc(Work)); }
        }
    )AS";
    fixture.Write("reg.pass", worker);
    fixture.Write("reg.payload", R"AS(
        array<int>@ probe = array<int>();
        int seen;
        void Update(const ScriptContext &in ctx) {
            if (seen++ < 2) {
                dictionary payload;
                payload.set("probe", @probe);
                Message::Publish(ctx, "no-subscribers", payload);
            }
        }
    )AS");
    fixture.Write("reg.fail", R"AS(
        int seen;
        void Work() { seen = 2; Await(Async::Delay(4)); seen = 3; }
        void Update(const ScriptContext &in ctx) {
            if (seen == 0) { seen = 1; Async::Spawn(AsyncVoidFunc(Work)); throw("fault"); }
        }
    )AS");
    fixture.Write("reg.disable", R"AS(
        void Update(const ScriptContext &in ctx) { ++regressionDisabled; Runtime::Enable(ctx, ctx.Id(), false); }
    )AS");
    fixture.Write("reg.disableawake", R"AS(
        void Awake(const ScriptContext &in ctx) { Runtime::Enable(ctx, ctx.Id(), false); }
        void Update(const ScriptContext &in ctx) { ++regressionAwakeUpdates; }
    )AS");
    fixture.Write("reg.reload", R"AS(
        void Update(const ScriptContext &in ctx) { if (regressionReloaded++ == 0) Runtime::Reload(ctx, ctx.Id()); }
    )AS");
    auto runtime = [&](const char *id) -> asIScriptModule * {
        const std::string prefix = std::string("__CKASRuntime_") + id + "_";
        for (asUINT i = 0; i < engine->GetModuleCount(); ++i) {
            auto *module = engine->GetModuleByIndex(i);
            if (std::string(module->GetName()).find(prefix) == 0) return module;
        }
        return nullptr;
    };
    auto seen = [&](const char *id) {
        auto *value = static_cast<int *>(global(runtime(id), "seen"));
        return value ? *value : -100;
    };
    if (!require(tick() && tick() && disabled == 1 && reloaded == 2 && awakeUpdates == 0 &&
                 seen("reg.a") == 3 && seen("reg.b") == 1 && seen("reg.fail") == 2,
                 "Self mutation, late reply, or initial runtime fixture failed.")) {
        error += "disable=" + std::to_string(disabled) + " reload=" + std::to_string(reloaded) +
                 " awakeUpdates=" + std::to_string(awakeUpdates) + " reply=" + std::to_string(seen("reg.a")) +
                 " request=" + std::to_string(seen("reg.b")) + " work=" + std::to_string(seen("reg.fail"));
        return false;
    }
    host->OnCKReset();
    host->OnCKPostReset();
    for (int i = 0; i < 8; ++i) tick();
    if (!require(seen("reg.fail") == 2 && seen("reg.pass") == 2,
                 "Reset left failed-owner async work alive.")) return false;
    engine->GarbageCollect(asGC_FULL_CYCLE);
    auto *payloadSlot = static_cast<void **>(global(runtime("reg.payload"), "probe"));
    int payloadRefs = 0;
    if (!require(payloadSlot && api.ArrayRefs(*payloadSlot, &payloadRefs) == CKAS_OK && payloadRefs == 1,
                 "Successful Publish retained the original payload after delivery.")) return false;
    if (!load("RegressionController", R"AS(
        ScriptContext saved;
        void Set(const ScriptContext &in value) { saved = value; }
        int Reload() { return Runtime::ReloadAll(saved) ? 1 : 0; }
        int Snapshot() { return saved.Id() == "reg.a" && saved.Phase() == "Update" ? 1 : 0; }
    )AS")) return false;
    auto *controller = engine->GetModule("RegressionController");
    if (!execute(controller, "Set", nullptr, global(runtime("reg.a"), "stored"))) return false;
    const std::string previousModule = runtime("reg.pass")->GetName();
    fixture.Write("reg.pass", "int incomplete = ;");
    int result = -1;
    if (!require(execute(controller, "Reload", &result) && result == 0 && runtime("reg.pass") &&
                 previousModule == runtime("reg.pass")->GetName() &&
                 execute(controller, "Snapshot", &result) && result == 1,
                 "Failed ReloadAll retired a live generation or invalidated a copied context.")) return false;
    fixture.Write("reg.pass", worker);
    reloadAll = 1;
    if (!require(tick() && tick() && reloadAll == 2 &&
                 execute(controller, "Snapshot", &result) && result == 1,
                 "Callback ReloadAll or retained context failed.")) return false;
    api.UnloadModule(manager, "RegressionController", nullptr);
    return error.empty();
}
