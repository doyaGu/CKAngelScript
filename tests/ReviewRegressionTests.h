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

    return error.empty();
}
