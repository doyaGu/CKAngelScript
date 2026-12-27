#include "ScriptAsync.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <atomic>
#include <cassert>
#include <cstring>
#include <new>
#include <sstream>

#include <fmt/format.h>

#include "CKAll.h"
#include "ScriptBehaviorFrame.h"
#include "ScriptBehaviorBridge.h"
#include "ScriptBridgeCommon.h"
#include "ScriptBridgeHandles.h"
#include "ScriptManager.h"
#include "add_on/scriptarray/scriptarray.h"
#include "ScriptRegistration.h"

namespace {

CKBehavior *ResolveMessageWaitBehavior(CKContext *context,
                                       CK_ID behaviorId,
                                       const ScriptBridgeObjectStamp &stamp,
                                       const void *identity) {
    CKBehavior *behavior = CKBehavior::Cast(GetStampedCKObjectById(context, behaviorId, stamp));
    return behavior && behavior->GetAppData() == identity ? behavior : nullptr;
}

std::vector<ScriptAsyncTaskBase *> ReadTaskArray(CScriptArray *tasks);

ScriptAsyncScheduler *SchedulerFromEngine(asIScriptEngine *engine) {
    ScriptManager *manager = engine ? ScriptManager::GetManager(engine) : nullptr;
    return manager ? manager->GetAsyncScheduler() : nullptr;
}

ScriptAsyncScheduler *SchedulerFromActiveContext() {
    asIScriptContext *ctx = asGetActiveContext();
    return ctx ? SchedulerFromEngine(ctx->GetEngine()) : nullptr;
}

void AppendUniqueModuleName(std::vector<std::string> &moduleNames, const char *moduleName) {
    if (!moduleName || moduleName[0] == '\0') {
        return;
    }
    if (std::find(moduleNames.begin(), moduleNames.end(), moduleName) == moduleNames.end()) {
        moduleNames.emplace_back(moduleName);
    }
}

void CollectFunctionModuleNames(asIScriptFunction *function,
                                std::vector<std::string> &moduleNames,
                                std::unordered_set<asIScriptFunction *> &visited) {
    if (!function || visited.find(function) != visited.end()) {
        return;
    }
    visited.insert(function);

    AppendUniqueModuleName(moduleNames, function->GetModuleName());
    if (function->GetFuncType() == asFUNC_DELEGATE) {
        CollectFunctionModuleNames(function->GetDelegateFunction(), moduleNames, visited);
    }
}

std::vector<std::string> CollectFunctionModuleNames(asIScriptFunction *function) {
    std::vector<std::string> moduleNames;
    std::unordered_set<asIScriptFunction *> visited;
    CollectFunctionModuleNames(function, moduleNames, visited);
    return moduleNames;
}

std::vector<std::string> CollectContextModuleNames(asIScriptContext *context) {
    std::vector<std::string> moduleNames;
    if (!context) {
        return moduleNames;
    }
    const asUINT callstackSize = context->GetCallstackSize();
    if (callstackSize == 0) {
        return CollectFunctionModuleNames(context->GetFunction());
    }
    std::unordered_set<asIScriptFunction *> visited;
    for (asUINT i = 0; i < callstackSize; ++i) {
        CollectFunctionModuleNames(context->GetFunction(i), moduleNames, visited);
    }
    return moduleNames;
}

void ReleaseContextExecutionState(asIScriptContext *context) {
    if (!context) {
        return;
    }
    const int state = context->GetState();
    if (state == asEXECUTION_ACTIVE || state == asEXECUTION_SUSPENDED || state == asEXECUTION_PREPARED) {
        context->Abort();
    }
    context->Unprepare();
}

bool ModuleNamesContain(const std::vector<std::string> &moduleNames, const char *moduleName) {
    if (!moduleName || moduleName[0] == '\0') {
        return false;
    }
    for (const std::string &name : moduleNames) {
        if (name == moduleName) {
            return true;
        }
    }
    return false;
}

std::string TypeName(asIScriptEngine *engine, int typeId) {
    if (!engine) {
        return "<no engine>";
    }
    const char *decl = engine->GetTypeDeclaration(typeId, true);
    return decl ? decl : fmt::format("#{}", typeId);
}

asITypeInfo *TypeInfoById(asIScriptEngine *engine, int typeId) {
    if (!engine || typeId == asTYPEID_VOID) {
        return nullptr;
    }
    asITypeInfo *type = engine->GetTypeInfoById(typeId);
    if (!type && (typeId & asTYPEID_OBJHANDLE)) {
        static constexpr int kHandleTypeFlags = asTYPEID_OBJHANDLE | asTYPEID_HANDLETOCONST;
        type = engine->GetTypeInfoById(typeId & ~kHandleTypeFlags);
    }
    return type;
}

bool TypeUsesModule(asITypeInfo *type,
                    const char *moduleName,
                    std::unordered_set<asITypeInfo *> &visited) {
    if (!type || !moduleName || moduleName[0] == '\0' || visited.find(type) != visited.end()) {
        return false;
    }
    visited.insert(type);

    asIScriptModule *module = type->GetModule();
    const char *typeModuleName = module ? module->GetName() : nullptr;
    if (typeModuleName && std::strcmp(typeModuleName, moduleName) == 0) {
        return true;
    }

    const asUINT subtypeCount = type->GetSubTypeCount();
    for (asUINT i = 0; i < subtypeCount; ++i) {
        if (TypeUsesModule(type->GetSubType(i), moduleName, visited)) {
            return true;
        }
    }
    return false;
}

bool TypeIdUsesModule(asIScriptEngine *engine, int typeId, const char *moduleName) {
    asITypeInfo *type = TypeInfoById(engine, typeId);
    std::unordered_set<asITypeInfo *> visited;
    return TypeUsesModule(type, moduleName, visited);
}

bool IsAsyncTaskType(asIScriptEngine *engine, int typeId, int &subtypeId, std::string &error) {
    if (!(typeId & asTYPEID_OBJHANDLE)) {
        error = fmt::format("Expected AsyncTask<T>@ handle, got {}.", TypeName(engine, typeId));
        return false;
    }
    asITypeInfo *type = TypeInfoById(engine, typeId);
    if (!type || !type->GetName() || std::string(type->GetName()) != "AsyncTask") {
        error = fmt::format("Expected AsyncTask<T>@ handle, got {}.", TypeName(engine, typeId));
        return false;
    }
    subtypeId = type->GetSubTypeId();
    return true;
}

ScriptAsyncTaskBase *TaskFromGenericArg(asIScriptGeneric *gen, asUINT arg, int *subtypeId, std::string &error) {
    asIScriptEngine *engine = gen ? gen->GetEngine() : nullptr;
    int subtype = asTYPEID_VOID;
    if (!gen || !IsAsyncTaskType(engine, gen->GetArgTypeId(arg), subtype, error)) {
        return nullptr;
    }
    void *address = gen->GetArgAddress(arg);
    ScriptAsyncTaskBase *task = address ? *static_cast<ScriptAsyncTaskBase **>(address) : nullptr;
    if (!task) {
        error = "AsyncTask argument is null.";
        return nullptr;
    }
    if (subtypeId) {
        *subtypeId = subtype;
    }
    return task;
}

bool TaskOutFromGenericArg(asIScriptGeneric *gen,
                           asUINT arg,
                           int &subtypeId,
                           ScriptAsyncTaskBase ***slot,
                           std::string &error) {
    asIScriptEngine *engine = gen ? gen->GetEngine() : nullptr;
    if (!gen || !IsAsyncTaskType(engine, gen->GetArgTypeId(arg), subtypeId, error)) {
        return false;
    }
    void *address = gen->GetArgAddress(arg);
    if (!address) {
        error = "AsyncTask output argument address is null.";
        return false;
    }
    *slot = static_cast<ScriptAsyncTaskBase **>(address);
    return true;
}

bool AssignTaskOut(asIScriptGeneric *gen, asUINT arg, ScriptAsyncTaskBase *task, std::string &error) {
    int outputSubtype = asTYPEID_VOID;
    ScriptAsyncTaskBase **slot = nullptr;
    if (!TaskOutFromGenericArg(gen, arg, outputSubtype, &slot, error)) {
        return false;
    }
    if (!task) {
        error = "Async API produced a null task.";
        return false;
    }
    if (outputSubtype != task->SubTypeId()) {
        error = fmt::format("AsyncTask output type mismatch: task is AsyncTask<{}>, output is AsyncTask<{}>.",
                            TypeName(gen->GetEngine(), task->SubTypeId()),
                            TypeName(gen->GetEngine(), outputSubtype));
        return false;
    }
    *slot = task;
    return true;
}

asIScriptFunction *FunctionFromGenericArg(asIScriptGeneric *gen, asUINT arg, std::string &error) {
    asIScriptEngine *engine = gen ? gen->GetEngine() : nullptr;
    if (!gen || !engine) {
        error = "Async generic API requires an AngelScript engine.";
        return nullptr;
    }
    const int typeId = gen->GetArgTypeId(arg);
    asITypeInfo *type = TypeInfoById(engine, typeId);
    if (!type || (type->GetFlags() & asOBJ_FUNCDEF) == 0) {
        error = fmt::format("Async::Spawn requires a function handle, got {}.", TypeName(engine, typeId));
        return nullptr;
    }
    void *address = gen->GetArgAddress(arg);
    asIScriptFunction *function = address ? *static_cast<asIScriptFunction **>(address) : nullptr;
    if (!function) {
        error = "Async::Spawn requires a non-null function handle.";
        return nullptr;
    }
    return function;
}

bool ValidateFunctionReturn(asIScriptEngine *engine, asIScriptFunction *function, int subtypeId, std::string &error) {
    const int returnTypeId = function ? function->GetReturnTypeId() : asTYPEID_VOID;
    if (returnTypeId == subtypeId) {
        return true;
    }
    error = fmt::format("Async::Spawn return type mismatch: function returns {}, task expects {}.",
                        TypeName(engine, returnTypeId),
                        TypeName(engine, subtypeId));
    return false;
}

int ArrayHandleTypeForElement(asIScriptEngine *engine, int elementTypeId) {
    if (!engine || elementTypeId == asTYPEID_VOID) {
        return asTYPEID_VOID;
    }
    const char *elementDecl = engine->GetTypeDeclaration(elementTypeId, true);
    if (!elementDecl) {
        return asTYPEID_VOID;
    }
    const std::string decl = fmt::format("array<{}>@", elementDecl);
    return engine->GetTypeIdByDecl(decl.c_str());
}

bool ReadGenericTaskArray(asIScriptGeneric *gen,
                          asUINT arg,
                          std::vector<ScriptAsyncTaskBase *> &children,
                          int &elementSubtypeId,
                          std::string &error) {
    asIScriptEngine *engine = gen ? gen->GetEngine() : nullptr;
    const int tasksTypeId = gen ? gen->GetArgTypeId(arg) : asTYPEID_VOID;
    asITypeInfo *arrayType = TypeInfoById(engine, tasksTypeId);
    if (!arrayType || std::string(arrayType->GetName() ? arrayType->GetName() : "") != "array") {
        error = fmt::format("Async aggregate requires array<AsyncTask<T>@>@, got {}.", TypeName(engine, tasksTypeId));
        return false;
    }
    CScriptArray *tasks = nullptr;
    void *address = gen->GetArgAddress(arg);
    if (tasksTypeId & asTYPEID_OBJHANDLE) {
        tasks = address ? *static_cast<CScriptArray **>(address) : nullptr;
    } else {
        tasks = static_cast<CScriptArray *>(address);
    }
    if (!tasks) {
        error = "Async aggregate task array is null.";
        return false;
    }
    const int taskElementTypeId = tasks->GetElementTypeId();
    if (!IsAsyncTaskType(engine, taskElementTypeId, elementSubtypeId, error)) {
        return false;
    }
    children = ReadTaskArray(tasks);
    return true;
}

std::string ContextExceptionMessage(asIScriptContext *ctx, const char *label) {
    if (!ctx) {
        return "AngelScript context is not available.";
    }

    const char *section = nullptr;
    int col = 0;
    const int row = ctx->GetExceptionLineNumber(&col, &section);
    asIScriptFunction *exFunc = ctx->GetExceptionFunction();
    return fmt::format("{} threw in {} at {}({},{}): {}",
                       label ? label : "Async task",
                       exFunc ? exFunc->GetDeclaration() : "<unknown>",
                       section ? section : "<unknown>",
                       row,
                       col,
                       ctx->GetExceptionString() ? ctx->GetExceptionString() : "");
}

bool ScriptAsyncTemplateCallback(asITypeInfo *type, bool &dontGarbageCollect) {
    dontGarbageCollect = false;
    return type != nullptr;
}

ScriptAsyncTaskBase *TaskFromArray(CScriptArray *tasks, asUINT index) {
    if (!tasks || index >= tasks->GetSize()) {
        return nullptr;
    }
    void *slot = tasks->At(index);
    return slot ? *static_cast<ScriptAsyncTaskBase **>(slot) : nullptr;
}

std::vector<ScriptAsyncTaskBase *> ReadTaskArray(CScriptArray *tasks) {
    std::vector<ScriptAsyncTaskBase *> result;
    if (!tasks) {
        return result;
    }
    result.reserve(tasks->GetSize());
    for (asUINT i = 0; i < tasks->GetSize(); ++i) {
        result.push_back(TaskFromArray(tasks, i));
    }
    return result;
}

int ArrayHandleType(asIScriptEngine *engine, const char *elementDecl) {
    if (!engine || !elementDecl) {
        return asTYPEID_VOID;
    }
    const std::string decl = fmt::format("array<{}>@", elementDecl);
    return engine->GetTypeIdByDecl(decl.c_str());
}

ScriptAsyncTaskBase *CreateAggregateFromArray(CScriptArray *tasks,
                                              ScriptAsyncTaskKind kind,
                                              int subtypeId) {
    ScriptAsyncScheduler *scheduler = SchedulerFromActiveContext();
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return nullptr;
    }
    return scheduler->CreateAggregate(kind, subtypeId, ReadTaskArray(tasks));
}

ScriptAsyncTaskBase *AsyncDelay(int frames) {
    ScriptAsyncScheduler *scheduler = SchedulerFromActiveContext();
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return nullptr;
    }
    return scheduler->CreateDelay(frames);
}

ScriptAsyncTaskBase *AsyncSpawn(asIScriptFunction *function, const char *typeDecl) {
    ScriptAsyncScheduler *scheduler = SchedulerFromActiveContext();
    asIScriptEngine *engine = scheduler ? scheduler->GetEngine() : nullptr;
    if (!scheduler || !engine) {
        SetScriptException("Async scheduler is not available.");
        return nullptr;
    }
    if (!function) {
        SetScriptException("Async::Spawn requires a function.");
        return nullptr;
    }

    const bool isVoidResult = !typeDecl || typeDecl[0] == '\0' || std::strcmp(typeDecl, "void") == 0;
    const int typeId = isVoidResult ? asTYPEID_VOID : engine->GetTypeIdByDecl(typeDecl);
    if (!isVoidResult && typeId == 0) {
        SetScriptException(fmt::format("Async::Spawn result type '{}' is not registered.", typeDecl ? typeDecl : "void"));
        return nullptr;
    }
    return scheduler->CreateScriptTask(function, typeId);
}

ScriptAsyncTaskBase *AsyncSpawnVoid(asIScriptFunction *function) { return AsyncSpawn(function, "void"); }
ScriptAsyncTaskBase *AsyncSpawnInt(asIScriptFunction *function) { return AsyncSpawn(function, "int"); }
ScriptAsyncTaskBase *AsyncSpawnFloat(asIScriptFunction *function) { return AsyncSpawn(function, "float"); }
ScriptAsyncTaskBase *AsyncSpawnString(asIScriptFunction *function) { return AsyncSpawn(function, "string"); }
ScriptAsyncTaskBase *AsyncSpawnObject(asIScriptFunction *function) { return AsyncSpawn(function, "CKObject@"); }

void AwaitTask(ScriptAsyncTaskBase *task, void *outAddress, int outTypeId) {
    asIScriptContext *ctx = asGetActiveContext();
    ScriptAsyncScheduler *scheduler = ctx ? SchedulerFromEngine(ctx->GetEngine()) : nullptr;
    if (!ctx || !scheduler) {
        SetScriptException("Await requires an active AngelScript context and async scheduler.");
        return;
    }
    if (!task) {
        ctx->SetException("Await requires a valid AsyncTask.", scheduler->CanAwait(ctx, 0));
        return;
    }

    if (!scheduler->CanAwait(ctx, task->OwnerId())) {
        ctx->SetException("Await requires an async task of the same managed owner.", scheduler->CanAwait(ctx, 0));
        return;
    }
    if (task->IsCompleted()) {
        if (outTypeId != asTYPEID_VOID) {
            std::string error;
            if (!task->CopyResultTo(outAddress, outTypeId, error)) {
                ctx->SetException(error.c_str());
            }
        }
        return;
    }
    const bool managed = scheduler->HasManagedOwner(task->OwnerId());
    // Match PrepareContextResume: managed failures cannot be caught and
    // converted into success. Cancellation takes the normal resume path.
    if (task->IsFailed() || (!managed && task->IsCancelled())) {
        const auto reason = task->Error();
        ctx->SetException(reason.empty() ? "Async task failed." : reason.c_str(), !managed);
        return;
    }

    std::string error;
    if (!scheduler->WaitForTask(ctx, task, outAddress, outTypeId, error)) {
        ctx->SetException(error.c_str(), !managed);
        return;
    }
    ctx->Suspend();
}

void AwaitVoid(ScriptAsyncTaskBase *task) {
    AwaitTask(task, nullptr, asTYPEID_VOID);
}

void AwaitInt(ScriptAsyncTaskBase *task, int &out) {
    asIScriptContext *ctx = asGetActiveContext();
    int typeId = ctx && ctx->GetEngine() ? ctx->GetEngine()->GetTypeIdByDecl("int") : asTYPEID_INT32;
    AwaitTask(task, &out, typeId);
}

void AwaitFloat(ScriptAsyncTaskBase *task, float &out) {
    asIScriptContext *ctx = asGetActiveContext();
    int typeId = ctx && ctx->GetEngine() ? ctx->GetEngine()->GetTypeIdByDecl("float") : asTYPEID_FLOAT;
    AwaitTask(task, &out, typeId);
}

void AwaitString(ScriptAsyncTaskBase *task, std::string &out) {
    asIScriptContext *ctx = asGetActiveContext();
    int typeId = ctx && ctx->GetEngine() ? ctx->GetEngine()->GetTypeIdByDecl("string") : 0;
    AwaitTask(task, &out, typeId);
}

void AwaitObject(ScriptAsyncTaskBase *task, CKObject *&out) {
    asIScriptContext *ctx = asGetActiveContext();
    int typeId = ctx && ctx->GetEngine() ? ctx->GetEngine()->GetTypeIdByDecl("CKObject@") : 0;
    AwaitTask(task, &out, typeId);
}

void AwaitGeneric(asIScriptGeneric *gen) {
    std::string error;
    int declaredSubtype = asTYPEID_VOID;
    ScriptAsyncTaskBase *task = TaskFromGenericArg(gen, 0, &declaredSubtype, error);
    if (!task) {
        SetScriptException(error);
        return;
    }
    if (declaredSubtype != task->SubTypeId()) {
        SetScriptException(fmt::format("Await task type mismatch: handle is AsyncTask<{}>, task stores AsyncTask<{}>.",
                                       TypeName(gen->GetEngine(), declaredSubtype),
                                       TypeName(gen->GetEngine(), task->SubTypeId())));
        return;
    }
    AwaitTask(task, gen->GetArgAddress(1), gen->GetArgTypeId(1));
}

ScriptAsyncTaskBase *AsyncAllVoid(CScriptArray *tasks) {
    return CreateAggregateFromArray(tasks, ScriptAsyncTaskKind::All, asTYPEID_VOID);
}

ScriptAsyncTaskBase *AsyncRaceVoid(CScriptArray *tasks) {
    return CreateAggregateFromArray(tasks, ScriptAsyncTaskKind::Race, asTYPEID_VOID);
}

ScriptAsyncTaskBase *AsyncAnyVoid(CScriptArray *tasks) {
    return CreateAggregateFromArray(tasks, ScriptAsyncTaskKind::Any, asTYPEID_VOID);
}

ScriptAsyncTaskBase *AsyncWaitBBTask(BBTask *task) {
    ScriptAsyncScheduler *scheduler = SchedulerFromActiveContext();
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return nullptr;
    }
    return scheduler->CreateBBTask(task);
}

ScriptAsyncTaskBase *AsyncWaitGraphTask(GraphTask *task) {
    ScriptAsyncScheduler *scheduler = SchedulerFromActiveContext();
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return nullptr;
    }
    return scheduler->CreateGraphTask(task);
}

void AsyncSpawnGeneric(asIScriptGeneric *gen) {
    std::string error;
    asIScriptFunction *function = FunctionFromGenericArg(gen, 0, error);
    int subtypeId = asTYPEID_VOID;
    ScriptAsyncTaskBase **slot = nullptr;
    if (!function ||
        !TaskOutFromGenericArg(gen, 1, subtypeId, &slot, error) ||
        !ValidateFunctionReturn(gen->GetEngine(), function, subtypeId, error)) {
        SetScriptException(error);
        return;
    }

    ScriptAsyncScheduler *scheduler = SchedulerFromEngine(gen->GetEngine());
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return;
    }
    ScriptAsyncTaskBase *task = scheduler->CreateScriptTask(function, subtypeId);
    if (!AssignTaskOut(gen, 1, task, error)) {
        task->Release();
        SetScriptException(error);
    }
}

void AsyncAggregateGeneric(asIScriptGeneric *gen, ScriptAsyncTaskKind kind, const char *name) {
    std::string error;
    std::vector<ScriptAsyncTaskBase *> children;
    int childSubtypeId = asTYPEID_VOID;
    int outputSubtypeId = asTYPEID_VOID;
    ScriptAsyncTaskBase **slot = nullptr;
    asIScriptEngine *engine = gen ? gen->GetEngine() : nullptr;

    if (!ReadGenericTaskArray(gen, 0, children, childSubtypeId, error) ||
        !TaskOutFromGenericArg(gen, 1, outputSubtypeId, &slot, error)) {
        SetScriptException(error);
        return;
    }

    int expectedOutputSubtype = childSubtypeId;
    if (kind == ScriptAsyncTaskKind::All) {
        expectedOutputSubtype = childSubtypeId == asTYPEID_VOID
            ? asTYPEID_VOID
            : ArrayHandleTypeForElement(engine, childSubtypeId);
    }
    if (expectedOutputSubtype == asTYPEID_VOID && childSubtypeId != asTYPEID_VOID && kind == ScriptAsyncTaskKind::All) {
        SetScriptException(fmt::format("Async::{} could not resolve array result type for {}.",
                                       name,
                                       TypeName(engine, childSubtypeId)));
        return;
    }
    if (outputSubtypeId != expectedOutputSubtype) {
        SetScriptException(fmt::format("Async::{} output type mismatch: expected AsyncTask<{}>, got AsyncTask<{}>.",
                                       name,
                                       TypeName(engine, expectedOutputSubtype),
                                       TypeName(engine, outputSubtypeId)));
        return;
    }

    ScriptAsyncScheduler *scheduler = SchedulerFromEngine(engine);
    if (!scheduler) {
        SetScriptException("Async scheduler is not available.");
        return;
    }
    ScriptAsyncTaskBase *task = scheduler->CreateAggregate(kind, outputSubtypeId, children);
    if (!AssignTaskOut(gen, 1, task, error)) {
        task->Release();
        SetScriptException(error);
    }
}

void AsyncAllGeneric(asIScriptGeneric *gen) { AsyncAggregateGeneric(gen, ScriptAsyncTaskKind::All, "All"); }
void AsyncRaceGeneric(asIScriptGeneric *gen) { AsyncAggregateGeneric(gen, ScriptAsyncTaskKind::Race, "Race"); }
void AsyncAnyGeneric(asIScriptGeneric *gen) { AsyncAggregateGeneric(gen, ScriptAsyncTaskKind::Any, "Any"); }

} // namespace

bool ScriptAsyncBBTaskWaitComplete(bool outputActive, int returnCode) {
    return outputActive || (returnCode & CKBR_ACTIVATENEXTFRAME) == 0;
}

ScriptAsyncStoredValue::~ScriptAsyncStoredValue() {
    Clear();
}

void ScriptAsyncStoredValue::Clear() {
    if (m_HasValue && m_Object && m_Engine && (m_TypeId & asTYPEID_MASK_OBJECT)) {
        m_Engine->ReleaseScriptObject(m_Object, TypeInfoById(m_Engine, m_TypeId));
    }
    m_Engine = nullptr;
    m_TypeId = asTYPEID_VOID;
    m_HasValue = false;
    m_Primitive.clear();
    m_Object = nullptr;
}

void ScriptAsyncStoredValue::EnumReferences(asIScriptEngine *engine) const {
    if (!engine || !m_HasValue || !m_Object || !m_Engine || !(m_TypeId & asTYPEID_MASK_OBJECT)) {
        return;
    }

    asITypeInfo *type = TypeInfoById(m_Engine, m_TypeId);
    if (!type) {
        return;
    }

    const asQWORD flags = type->GetFlags();
    if ((m_TypeId & asTYPEID_OBJHANDLE) != 0) {
        engine->GCEnumCallback(m_Object);
    } else if ((flags & asOBJ_VALUE) != 0 && (flags & asOBJ_GC) != 0) {
        engine->ForwardGCEnumReferences(m_Object, type);
    }

    if (asITypeInfo *heldType = TypeInfoById(engine, m_TypeId)) {
        engine->GCEnumCallback(heldType);
    }
}

void ScriptAsyncStoredValue::ReleaseReferences() {
    Clear();
}

bool ScriptAsyncStoredValue::UsesModule(const char *moduleName) const {
    if (!m_HasValue || !m_Engine || !(m_TypeId & asTYPEID_MASK_OBJECT)) {
        return false;
    }
    if (TypeIdUsesModule(m_Engine, m_TypeId, moduleName)) {
        return true;
    }

    asITypeInfo *declaredType = TypeInfoById(m_Engine, m_TypeId);
    if (!declaredType || !m_Object || (declaredType->GetFlags() & asOBJ_SCRIPT_OBJECT) == 0) {
        return false;
    }
    auto *scriptObject = static_cast<asIScriptObject *>(m_Object);
    std::unordered_set<asITypeInfo *> visited;
    return TypeUsesModule(scriptObject->GetObjectType(), moduleName, visited);
}

void ScriptAsyncStoredValue::Store(asIScriptEngine *engine, void *address, int typeId) {
    Clear();
    m_Engine = engine;
    m_TypeId = typeId;
    m_HasValue = true;

    if (!m_Engine || typeId == asTYPEID_VOID) {
        return;
    }

    if (typeId & asTYPEID_OBJHANDLE) {
        m_Object = address ? *static_cast<void **>(address) : nullptr;
        if (m_Object) {
            m_Engine->AddRefScriptObject(m_Object, TypeInfoById(m_Engine, typeId));
        }
        return;
    }

    if (typeId & asTYPEID_MASK_OBJECT) {
        m_Object = address ? m_Engine->CreateScriptObjectCopy(address, TypeInfoById(m_Engine, typeId)) : nullptr;
        return;
    }

    const int size = m_Engine->GetSizeOfPrimitiveType(typeId);
    if (size > 0 && address) {
        m_Primitive.resize(static_cast<size_t>(size));
        std::memcpy(m_Primitive.data(), address, m_Primitive.size());
    }
}

bool ScriptAsyncStoredValue::CopyTo(void *address, int typeId, std::string &error) const {
    if (typeId == asTYPEID_VOID) {
        return true;
    }
    if (!address) {
        error = "Async task result output address is null.";
        return false;
    }
    if (!m_HasValue) {
        error = "Async task has no result value.";
        return false;
    }
    if (!m_Engine) {
        error = "Async task result storage has no AngelScript engine.";
        return false;
    }

    if (typeId & asTYPEID_OBJHANDLE) {
        void **out = static_cast<void **>(address);
        *out = nullptr;
        asITypeInfo *fromType = TypeInfoById(m_Engine, m_TypeId);
        asITypeInfo *toType = TypeInfoById(m_Engine, typeId);
        if (!fromType || !toType) {
            error = fmt::format("Async task result type mismatch: stored {}, requested {}.",
                                TypeName(m_Engine, m_TypeId),
                                TypeName(m_Engine, typeId));
            return false;
        }

        if (fromType == toType || m_TypeId == typeId) {
            *out = m_Object;
            if (*out) m_Engine->AddRefScriptObject(*out, toType);
            return true;
        }

        if (!m_Object && (m_TypeId & asTYPEID_OBJHANDLE) &&
            (fromType->DerivesFrom(toType) || fromType->Implements(toType))) {
            return true;
        }

        const int r = m_Engine->RefCastObject(m_Object, fromType, toType, out);
        if (r < 0 || !*out) {
            error = fmt::format("Async task result type mismatch: stored {}, requested {}.",
                                TypeName(m_Engine, m_TypeId),
                                TypeName(m_Engine, typeId));
            return false;
        }
        return true;
    }

    if (typeId & asTYPEID_MASK_OBJECT) {
        if (!(m_TypeId & asTYPEID_MASK_OBJECT) || (m_TypeId & asTYPEID_OBJHANDLE) || m_TypeId != typeId || !m_Object) {
            error = fmt::format("Async task result type mismatch: stored {}, requested {}.",
                                TypeName(m_Engine, m_TypeId),
                                TypeName(m_Engine, typeId));
            return false;
        }
        if (m_Engine->AssignScriptObject(address, m_Object, TypeInfoById(m_Engine, typeId)) < 0) {
            error = fmt::format("Async task failed to assign result of type {}.", TypeName(m_Engine, typeId));
            return false;
        }
        return true;
    }

    const int size = m_Engine->GetSizeOfPrimitiveType(typeId);
    if (m_TypeId != typeId || size <= 0 || m_Primitive.size() != static_cast<size_t>(size)) {
        error = fmt::format("Async task result type mismatch: stored {}, requested {}.",
                            TypeName(m_Engine, m_TypeId),
                            TypeName(m_Engine, typeId));
        return false;
    }
    std::memcpy(address, m_Primitive.data(), m_Primitive.size());
    return true;
}

bool ScriptAsyncStoredValue::CopyFrom(const ScriptAsyncStoredValue &other, std::string &error) {
    Clear();
    if (!other.m_HasValue) {
        return true;
    }

    m_Engine = other.m_Engine;
    m_TypeId = other.m_TypeId;
    m_HasValue = true;
    m_Primitive = other.m_Primitive;

    if (!m_Engine || !(m_TypeId & asTYPEID_MASK_OBJECT) || !other.m_Object) {
        return true;
    }

    asITypeInfo *type = TypeInfoById(m_Engine, m_TypeId);
    if (!type) {
        error = fmt::format("Async task result type '{}' is not registered.", TypeName(m_Engine, m_TypeId));
        Clear();
        return false;
    }

    if (m_TypeId & asTYPEID_OBJHANDLE) {
        m_Object = other.m_Object;
        m_Engine->AddRefScriptObject(m_Object, type);
    } else {
        m_Object = m_Engine->CreateScriptObjectCopy(other.m_Object, type);
        if (!m_Object) {
            error = fmt::format("Async task failed to copy result of type {}.", TypeName(m_Engine, m_TypeId));
            Clear();
            return false;
        }
    }
    return true;
}

ScriptAsyncTaskBase::ScriptAsyncTaskBase(ScriptAsyncScheduler *scheduler,
                                         asIScriptEngine *engine,
                                         ScriptAsyncTaskKind kind,
                                         int subtypeId)
    : m_Scheduler(scheduler), m_Engine(engine), m_Kind(kind), m_SubTypeId(subtypeId) {}

ScriptAsyncTaskBase::~ScriptAsyncTaskBase() {
    ReleaseExecutionReferences();
    ReleaseResult();
}

bool ScriptAsyncTaskBase::IsPending() const { return m_State == ScriptAsyncTaskState::Pending; }
bool ScriptAsyncTaskBase::IsRunning() const { return m_State == ScriptAsyncTaskState::Running; }
bool ScriptAsyncTaskBase::IsCompleted() const { return m_State == ScriptAsyncTaskState::Completed; }
bool ScriptAsyncTaskBase::IsFailed() const { return m_State == ScriptAsyncTaskState::Failed; }
bool ScriptAsyncTaskBase::IsCancelled() const { return m_State == ScriptAsyncTaskState::Cancelled; }
bool ScriptAsyncTaskBase::IsDone() const { return IsCompleted() || IsFailed() || IsCancelled(); }

bool ScriptAsyncTaskBase::UsesModule(const char *moduleName) const {
    std::unordered_set<const ScriptAsyncTaskBase *> visited;
    return UsesModule(moduleName, visited);
}

bool ScriptAsyncTaskBase::UsesModule(
    const char *moduleName,
    std::unordered_set<const ScriptAsyncTaskBase *> &visited) const {
    if (visited.find(this) != visited.end()) {
        return false;
    }
    visited.insert(this);

    if (ModuleNamesContain(m_ModuleNames, moduleName) || m_Result.UsesModule(moduleName)) {
        return true;
    }
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child && child->UsesModule(moduleName, visited)) {
            return true;
        }
    }
    return false;
}

std::string ScriptAsyncTaskBase::Error() const {
    if (m_State == ScriptAsyncTaskState::Cancelled && m_Error.empty()) {
        return "Async task was cancelled.";
    }
    return m_Error;
}

bool ScriptAsyncTaskBase::FailOwner() {
    if (!m_Scheduler || !m_Scheduler->HasManagedOwner(m_OwnerId) ||
        !m_Scheduler->CanControl(m_OwnerId) || IsDone()) return false;
    m_Critical = true;
    return true;
}

bool ScriptAsyncTaskBase::Cancel() {
    if (m_Scheduler && !m_Scheduler->CanControl(m_OwnerId)) return false;
    return CancelWithReason("Async task was cancelled.");
}

bool ScriptAsyncTaskBase::CancelWithReason(const std::string &reason) {
    std::unordered_set<ScriptAsyncTaskBase *> visited;
    return CancelVisited(visited, reason.empty() ? "Async task was cancelled." : reason);
}

bool ScriptAsyncTaskBase::CancelVisited(std::unordered_set<ScriptAsyncTaskBase *> &visited,
                                        const std::string &reason) {
    if (visited.find(this) != visited.end()) {
        return false;
    }
    visited.insert(this);

    if (IsDone()) {
        return false;
    }
    if (m_Context) {
        m_Context->Abort();
    }
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))) {
            child->CancelVisited(visited, reason);
        }
    }
    if (m_BBTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))) {
        m_BBTask->Destroy();
    }
    if (m_GraphTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))) {
        m_GraphTask->Cancel();
    }
    m_Error = reason;
    SetState(ScriptAsyncTaskState::Cancelled);
    return true;
}

void ScriptAsyncTaskBase::EnumReferences(asIScriptEngine *engine) {
    if (!engine) {
        return;
    }

    if (m_Function) {
        engine->GCEnumCallback(m_Function);
    }
    m_Result.EnumReferences(engine);
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child) {
            engine->GCEnumCallback(child);
        }
    }
}

void ScriptAsyncTaskBase::ReleaseAllReferences(asIScriptEngine *) {
    ReleaseExecutionReferences();
    m_Result.ReleaseReferences();
}

void ScriptAsyncTaskBase::NotifyGarbageCollector() {
    if (!m_Engine) {
        return;
    }
    const char *subtypeDecl = m_SubTypeId == asTYPEID_VOID ? "void" : m_Engine->GetTypeDeclaration(m_SubTypeId, true);
    if (!subtypeDecl || subtypeDecl[0] == '\0') {
        return;
    }
    const std::string taskDecl = fmt::format("AsyncTask<{}>", subtypeDecl);
    asITypeInfo *type = m_Engine->GetTypeInfoByDecl(taskDecl.c_str());
    if (!type) {
        asITypeInfo *subtype = TypeInfoById(m_Engine, m_SubTypeId);
        asIScriptModule *module = subtype ? subtype->GetModule() : nullptr;
        type = module ? module->GetTypeInfoByDecl(taskDecl.c_str()) : nullptr;
    }
    if (type && (type->GetFlags() & asOBJ_GC) != 0) {
        m_Engine->NotifyGarbageCollectorOfNewObject(this, type);
    }
}

void ScriptAsyncTaskBase::SetDelayFrames(int frames) {
    m_DelayFrames = XMax(0, frames);
}

void ScriptAsyncTaskBase::SetFunction(asIScriptFunction *function) {
    if (m_Function == function) {
        return;
    }
    if (m_Function) {
        m_Function->Release();
    }
    m_Function = function;
    if (m_Function) {
        m_Function->AddRef();
    }
    m_ModuleNames = CollectFunctionModuleNames(m_Function);
}

void ScriptAsyncTaskBase::SetChildren(const std::vector<ScriptAsyncTaskBase *> &children) {
    ReleaseChildren();
    m_Children = children;
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child) {
            child->AddRef();
        }
    }
}

void ScriptAsyncTaskBase::SetBBTask(BBTask *task, const CKBehaviorContext *context, int inputIndex) {
    if (m_BBTask == task) {
        m_DriveBridgeTask = context != nullptr;
        m_BridgeTaskContext = context ? *context : CKBehaviorContext();
        m_BBTaskInputIndex = inputIndex;
        return;
    }
    if (m_BBTask) {
        m_BBTask->Release();
    }
    m_BBTask = task;
    if (m_BBTask) {
        m_BBTask->AddRef();
    }
    m_DriveBridgeTask = context != nullptr;
    m_BridgeTaskContext = context ? *context : CKBehaviorContext();
    m_BBTaskInputIndex = inputIndex;
}

void ScriptAsyncTaskBase::SetGraphTask(GraphTask *task, const CKBehaviorContext *context) {
    if (m_GraphTask == task) {
        m_DriveBridgeTask = context != nullptr;
        m_BridgeTaskContext = context ? *context : CKBehaviorContext();
        return;
    }
    if (m_GraphTask) {
        m_GraphTask->Release();
    }
    m_GraphTask = task;
    if (m_GraphTask) {
        m_GraphTask->AddRef();
    }
    m_DriveBridgeTask = context != nullptr;
    m_BridgeTaskContext = context ? *context : CKBehaviorContext();
}

bool ScriptAsyncTaskBase::SetMessageWait(CKContext *context,
                                         const std::string &message,
                                         CKBeObject *object,
                                         std::string *error) {
    ReleaseMessageWait();

    auto fail = [&](const std::string &messageText) {
        if (error) {
            *error = messageText;
        }
        ReleaseMessageWait();
        return false;
    };

    if (!context) {
        return fail("Async::WaitMessage requires a CKContext.");
    }
    if (message.empty()) {
        return fail("Async::WaitMessage requires a non-empty message name.");
    }
    CKMessageManager *messages = context->GetMessageManager();
    if (!messages) {
        return fail("Async::WaitMessage requires a CKMessageManager.");
    }
    const CKMessageType messageType = messages->AddMessageType(const_cast<CKSTRING>(message.c_str()));
    if (messageType < 0) {
        return fail(fmt::format("Async::WaitMessage could not resolve message '{}'.", message));
    }
    return SetMessageWait(context, messageType, object, error);
}

bool ScriptAsyncTaskBase::SetMessageWait(CKContext *context,
                                         CKMessageType messageType,
                                         CKBeObject *object,
                                         std::string *error) {
    ReleaseMessageWait();

    auto fail = [&](const std::string &messageText) {
        if (error) {
            *error = messageText;
        }
        ReleaseMessageWait();
        return false;
    };

    if (!context) {
        return fail("Async::WaitMessage requires a CKContext.");
    }
    if (messageType < 0) {
        return fail("Async::WaitMessage requires a valid message type.");
    }
    if (!object) {
        return fail("Async::WaitMessage requires a non-null object.");
    }

    CKMessageManager *messages = context->GetMessageManager();
    if (!messages) {
        return fail("Async::WaitMessage requires a CKMessageManager.");
    }

    CKBehavior *behavior = CKBehavior::Cast(context->CreateObject(CKCID_BEHAVIOR,
                                                                  const_cast<CKSTRING>("__CKAS_MessageWait"),
                                                                  CK_OBJECTCREATION_DYNAMIC));
    if (!behavior) {
        return fail("Async::WaitMessage failed to create an internal behavior.");
    }
    if (behavior->GetAppData()) {
        context->DestroyObject(behavior);
        return fail("Async::WaitMessage internal behavior already has application data.");
    }

    std::unique_ptr<unsigned char> identity(new (std::nothrow) unsigned char(0));
    if (!identity) {
        context->DestroyObject(behavior);
        return fail("Async::WaitMessage failed to allocate an identity token.");
    }
    m_MessageContext = context;
    m_MessageBehaviorId = behavior->GetID();
    m_MessageIdentity = std::move(identity);
    m_MessageType = messageType;
    const char *messageName = messages->GetMessageTypeName(messageType);
    m_MessageName = messageName && messageName[0] != '\0'
        ? messageName
        : fmt::format("#{}", messageType);

    behavior->UseFunction();
    behavior->SetOwner(object, FALSE);
    behavior->SetAppData(m_MessageIdentity.get());
    m_MessageBehaviorStamp = CaptureBridgeObjectStamp(behavior);
    if (!behavior->CreateOutput(const_cast<CKSTRING>("Out"))) {
        return fail("Async::WaitMessage failed to create an internal output.");
    }

    const CKERROR err = messages->RegisterWait(messageType, behavior, 0, object);
    if (err != CK_OK) {
        return fail(fmt::format("Async::WaitMessage RegisterWait failed with CKERROR {}.", err));
    }

    m_MessageRegistered = true;
    if (error) {
        error->clear();
    }
    return true;
}

bool ScriptAsyncTaskBase::CancelOwnedVisited(
    std::unordered_set<ScriptAsyncTaskBase *> &visited,
    ScriptAsyncOwnerId ownerId,
    const std::string &reason) {
    if (m_OwnerId != ownerId || visited.find(this) != visited.end()) {
        return false;
    }
    visited.insert(this);

    if (IsDone()) {
        return false;
    }
    if (m_Context) {
        m_Context->Abort();
    }
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child) {
            child->CancelOwnedVisited(visited, ownerId, reason);
        }
    }
    if (m_BBTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))) {
        m_BBTask->Destroy();
    }
    if (m_GraphTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))) {
        m_GraphTask->Cancel();
    }
    m_Error = reason;
    SetState(ScriptAsyncTaskState::Cancelled);
    return true;
}

void ScriptAsyncTaskBase::Advance() {
    if (IsDone()) {
        return;
    }

    switch (m_Kind) {
        case ScriptAsyncTaskKind::Manual:
            break;
        case ScriptAsyncTaskKind::Delay:
            AdvanceDelay();
            break;
        case ScriptAsyncTaskKind::Script:
            AdvanceScript();
            break;
        case ScriptAsyncTaskKind::All:
            AdvanceAll();
            break;
        case ScriptAsyncTaskKind::Race:
            AdvanceFirst(false);
            break;
        case ScriptAsyncTaskKind::Any:
            AdvanceFirst(true);
            break;
        case ScriptAsyncTaskKind::BBTask:
            AdvanceBBTask();
            break;
        case ScriptAsyncTaskKind::GraphTask:
            AdvanceGraphTask();
            break;
        case ScriptAsyncTaskKind::MessageWait:
            AdvanceMessageWait();
            break;
    }
}

bool ScriptAsyncTaskBase::CopyResultTo(void *address, int typeId, std::string &error) const {
    if (typeId == asTYPEID_VOID) {
        return true;
    }
    if (!IsCompleted()) {
        error = TaskErrorForAwait();
        return false;
    }
    return m_Result.CopyTo(address, typeId, error);
}

bool ScriptAsyncTaskBase::CopyResultFrom(const ScriptAsyncTaskBase *other, std::string &error) {
    if (IsDone()) {
        error = "Async task is already terminal.";
        return false;
    }
    if (!other || !other->IsCompleted()) {
        error = "Async task result source is not completed.";
        return false;
    }
    ReleaseResult();
    if (!m_Result.CopyFrom(other->m_Result, error)) {
        return false;
    }
    SetState(ScriptAsyncTaskState::Completed);
    return true;
}

void ScriptAsyncTaskBase::CompleteVoid() {
    if (IsDone()) return;
    ReleaseResult();
    m_Result.Store(m_Engine, nullptr, asTYPEID_VOID);
    SetState(ScriptAsyncTaskState::Completed);
}

void ScriptAsyncTaskBase::CompleteFromAddress(void *address, int typeId) {
    if (IsDone()) return;
    ReleaseResult();
    m_Result.Store(m_Engine, address, typeId);
    SetState(ScriptAsyncTaskState::Completed);
}

void ScriptAsyncTaskBase::CompleteWithArray(int arrayTypeId, void *arrayHandle) {
    void *handle = arrayHandle;
    CompleteFromAddress(&handle, arrayTypeId);
}

void ScriptAsyncTaskBase::Fail(const std::string &error) {
    if (IsDone()) {
        return;
    }
    m_Error = error.empty() ? "Async task failed." : error;
    SetState(ScriptAsyncTaskState::Failed);
}

void ScriptAsyncTaskBase::SetState(ScriptAsyncTaskState state) {
    if (IsDone()) return;
    m_State = state;
    if (IsDone()) {
        auto callback = std::move(m_TerminalCallback);
        m_TerminalCallback = {};
        if (callback) callback();
        if (m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId))
            m_CompletionRound = m_Scheduler->ManagedRound();
        // Cancel() can run on this task's own VM stack. Keep its context and
        // delegate alive until Execute unwinds and the owner binding is removed.
        if (!m_Executing) ReleaseExecutionReferences();
    }
}

void ScriptAsyncTaskBase::ReleaseExecutionReferences() {
    ReleaseContext();
    if (m_Function) {
        m_Function->Release();
        m_Function = nullptr;
    }
    m_ModuleNames.clear();
    ReleaseChildren();
    ReleaseBridgeTasks();
    ReleaseMessageWait();
}

void ScriptAsyncTaskBase::ReleaseResult() {
    m_Result.Clear();
}

void ScriptAsyncTaskBase::ReleaseContext() {
    if (!m_Context) {
        return;
    }
    asIScriptContext *ctx = m_Context;
    m_Context = nullptr;
    if (m_Scheduler) {
        m_Scheduler->ForgetContext(ctx);
    }
    ReleaseContextExecutionState(ctx);
    if (m_Engine) {
        m_Engine->ReturnContext(ctx);
    } else {
        ctx->Release();
    }
}

void ScriptAsyncTaskBase::ReleaseChildren() {
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (child) {
            child->Release();
        }
    }
    m_Children.clear();
}

void ScriptAsyncTaskBase::ReleaseBridgeTasks() {
    if (m_BBTask) {
        m_BBTask->Release();
        m_BBTask = nullptr;
    }
    if (m_GraphTask) {
        m_GraphTask->Release();
        m_GraphTask = nullptr;
    }
}

void ScriptAsyncTaskBase::ReleaseMessageWait() {
    if (!m_MessageContext || !m_MessageBehaviorId) {
        m_MessageContext = nullptr;
        m_MessageBehaviorId = 0;
        m_MessageBehaviorStamp = ScriptBridgeObjectStamp();
        m_MessageIdentity.reset();
        m_MessageType = -1;
        m_MessageName.clear();
        m_MessageRegistered = false;
        return;
    }

    CKBehavior *behavior = ResolveMessageWaitBehavior(m_MessageContext,
                                                      m_MessageBehaviorId,
                                                      m_MessageBehaviorStamp,
                                                      m_MessageIdentity.get());
    if (behavior) {
        if (m_MessageRegistered) {
            if (CKMessageManager *messages = m_MessageContext->GetMessageManager()) {
                messages->UnRegisterWait(m_MessageType, behavior, 0);
            }
        }
        behavior->Activate(FALSE, TRUE);
        behavior->SetAppData(nullptr);
        if (!behavior->IsToBeDeleted()) {
            m_MessageContext->DestroyObject(behavior);
        }
    }

    m_MessageContext = nullptr;
    m_MessageBehaviorId = 0;
    m_MessageBehaviorStamp = ScriptBridgeObjectStamp();
    m_MessageIdentity.reset();
    m_MessageType = -1;
    m_MessageName.clear();
    m_MessageRegistered = false;
}

void ScriptAsyncTaskBase::AdvanceDelay() {
    SetState(ScriptAsyncTaskState::Running);
    if (m_DelayFrames > 0) {
        --m_DelayFrames;
    }
    if (m_DelayFrames <= 0) {
        CompleteVoid();
    }
}

void ScriptAsyncTaskBase::AdvanceScript() {
    if (!m_Function || !m_Engine) {
        Fail("Async script task has no function.");
        return;
    }

    if (!m_Context) {
        m_Context = m_Engine->RequestContext();
        if (!m_Context) {
            Fail("Async script task failed to request AngelScript context.");
            return;
        }
    }

    int r = 0;
    if (!m_Started) {
        if (m_Function->GetFuncType() == asFUNC_DELEGATE) {
            asIScriptFunction *delegate = m_Function->GetDelegateFunction();
            if (!delegate) {
                r = asNO_FUNCTION;
            } else {
                void *delegateObject = m_Function->GetDelegateObject();
                r = m_Context->Prepare(delegate);
                if (r >= 0) {
                    r = m_Context->SetObject(delegateObject);
                }
            }
        } else {
            r = m_Context->Prepare(m_Function);
        }
        if (r < 0) {
            Fail("Async script task failed to prepare function.");
            ReleaseContext();
            return;
        }
        m_Started = true;
    } else if (m_Context->GetState() == asEXECUTION_SUSPENDED && m_Scheduler) {
        std::string waitError;
        const ScriptAsyncScheduler::ResumeState resume = m_Scheduler->PrepareContextResume(m_Context, waitError);
        if (resume == ScriptAsyncScheduler::ResumeState::Pending) {
            return;
        }
        if (resume == ScriptAsyncScheduler::ResumeState::Cancelled) {
            CancelWithReason(waitError);
            ReleaseContext();
            return;
        }
        if (resume == ScriptAsyncScheduler::ResumeState::Failed) {
            Fail(waitError);
            ReleaseContext();
            return;
        }
    }

    SetState(ScriptAsyncTaskState::Running);
    auto *const executing = m_Context;
    m_Executing = true;
    if (m_Scheduler) m_Scheduler->BeginOwnerExecution(executing, m_OwnerId);
    r = executing->Execute();
    if (m_Scheduler) m_Scheduler->EndOwnerExecution(executing);
    m_Executing = false;
    if (IsDone()) {
        ReleaseExecutionReferences();
        return;
    }
    if (r == asEXECUTION_FINISHED) {
        const int returnTypeId = m_Function->GetReturnTypeId();
        if (returnTypeId == asTYPEID_VOID) {
            CompleteVoid();
        } else {
            CompleteFromAddress(m_Context->GetAddressOfReturnValue(), returnTypeId);
        }
        ReleaseContext();
    } else if (r == asEXECUTION_SUSPENDED) {
        SetState(ScriptAsyncTaskState::Running);
    } else {
        Fail(r == asEXECUTION_EXCEPTION
             ? ContextExceptionMessage(m_Context, "Async::Spawn")
             : fmt::format("Async::Spawn failed with AngelScript result {}.", r));
        ReleaseContext();
    }
}

void ScriptAsyncTaskBase::AdvanceAll() {
    if (m_Children.empty()) {
        if (m_SubTypeId == asTYPEID_VOID) {
            CompleteVoid();
        } else {
            std::string error;
            if (!CompleteAllArray(error)) {
                Fail(error);
            }
        }
        return;
    }

    bool allComplete = true;
    const bool managed = m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId);
    const ScriptAsyncTaskBase *cancelled = nullptr;
    for (ScriptAsyncTaskBase *child : m_Children) {
        if (!child) {
            Fail("Async::All received a null task.");
            return;
        }
        if (managed && child->IsCancelled()) {
            if (!cancelled) cancelled = child;
            continue;
        }
        if (child->IsFailed() || child->IsCancelled()) {
            Fail(child->Error());
            return;
        }
        if (!child->IsCompleted()) {
            allComplete = false;
        }
    }
    if (!allComplete) {
        SetState(ScriptAsyncTaskState::Running);
        return;
    }
    if (cancelled) {
        CancelWithReason(cancelled->Error());
        return;
    }
    if (m_SubTypeId == asTYPEID_VOID) {
        CompleteVoid();
        return;
    }
    std::string error;
    if (!CompleteAllArray(error)) {
        Fail(error);
    }
}

bool ScriptAsyncTaskBase::AdvanceFirst(bool successOnly, bool deferTies) {
    if (m_Children.empty()) {
        Fail(successOnly ? "Async::Any requires at least one task."
                         : "Async::Race requires at least one task.");
        return false;
    }

    // A managed aggregate can miss a scheduling round. Input order is a
    // tie-breaker only within the same round. DEFAULT keeps its first match.
    const bool managed = m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId);
    ScriptAsyncTaskBase *winner = nullptr;
    bool pending = false;
    bool earlierPending = false;
    for (auto *child : m_Children) {
        if (!child) continue;
        if (!child->IsDone()) {
            pending = true;
            continue;
        }
        if (successOnly && !child->IsCompleted()) continue;
        if (!winner || child->m_CompletionRound < winner->m_CompletionRound) {
            winner = child;
            earlierPending = pending;
        }
        if (!managed) break;
    }
    if (!winner) {
        if (pending) {
            SetState(ScriptAsyncTaskState::Running);
        } else if (managed && std::all_of(m_Children.begin(), m_Children.end(),
                                         [](auto *child) { return child && child->IsCancelled(); })) {
            CancelWithReason("All observed tasks were cancelled.");
        } else {
            std::ostringstream errors;
            for (auto *child : m_Children)
                errors << (child ? child->Error() : "Null async task.") << " ";
            Fail(errors.str());
        }
        return false;
    }

    // Only an earlier input finishing later this round can displace this winner.
    // Never publish a provisional result to a waiter or to FailOwner.
    if (deferTies && managed && earlierPending && winner->m_CompletionRound == m_Scheduler->ManagedRound())
        return true;

    if (!managed) {
        for (auto *other : m_Children)
            if (other && other != winner && !other->IsDone()) other->Cancel();
    }
    if (!winner->IsCompleted()) {
        if (managed && winner->IsCancelled()) CancelWithReason(winner->Error());
        else Fail(winner->Error());
    } else if (m_SubTypeId == asTYPEID_VOID) {
        CompleteVoid();
    } else {
        std::string error;
        if (!CopyResultFrom(winner, error)) Fail(error);
    }
    return false;
}

void ScriptAsyncTaskBase::AdvanceBBTask() {
    if (!m_BBTask || !m_BBTask->IsValid()) {
        Fail("BBTask is not valid.");
        return;
    }
    const std::string initialError = m_BBTask->Error();
    if (!initialError.empty()) {
        Fail(initialError);
        return;
    }
    if (m_BBTask->OutputActive(-1)) {
        CompleteVoid();
        return;
    }
    if (m_DriveBridgeTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId)) && m_BBTask->IsAlive() && !m_BBTask->Step(m_BridgeTaskContext, m_BBTaskInputIndex)) {
        Fail(m_BBTask->Error().empty() ? "BBTask.Step failed while awaiting task." : m_BBTask->Error());
        return;
    }
    const std::string taskError = m_BBTask->Error();
    const int returnCode = m_BBTask->ReturnCode();
    if (!taskError.empty()) {
        Fail(taskError);
        return;
    }
    if (!ScriptAsyncBBTaskWaitComplete(m_BBTask->OutputActive(-1), returnCode)) {
        SetState(ScriptAsyncTaskState::Running);
        return;
    }
    CompleteVoid();
}

void ScriptAsyncTaskBase::AdvanceGraphTask() {
    if (!m_GraphTask || !m_GraphTask->IsValid()) {
        Fail("GraphTask is not valid.");
        return;
    }
    if (m_GraphTask->TimedOut()) {
        Fail(m_GraphTask->Error());
        return;
    }
    if (!m_GraphTask->IsAlive() && !m_GraphTask->Done(-1)) {
        Fail(m_GraphTask->Error().empty() ? "GraphTask stopped before completion." : m_GraphTask->Error());
        return;
    }
    if (m_GraphTask->Done(-1)) {
        CompleteVoid();
        return;
    }
    if (m_DriveBridgeTask && !(m_Scheduler && m_Scheduler->HasManagedOwner(m_OwnerId)) && !m_GraphTask->Step(m_BridgeTaskContext)) {
        Fail(m_GraphTask->Error().empty() ? "GraphTask.Step failed while awaiting task." : m_GraphTask->Error());
        return;
    }
    if (m_GraphTask->TimedOut()) {
        Fail(m_GraphTask->Error());
        return;
    }
    if (m_GraphTask->Done(-1)) {
        CompleteVoid();
        return;
    }
    if (!m_GraphTask->IsAlive()) {
        Fail(m_GraphTask->Error().empty() ? "GraphTask stopped before completion." : m_GraphTask->Error());
        return;
    }
    SetState(ScriptAsyncTaskState::Running);
}

void ScriptAsyncTaskBase::AdvanceMessageWait() {
    if (!m_MessageContext || !m_MessageBehaviorId || m_MessageName.empty()) {
        Fail("Async::WaitMessage task is not initialized.");
        return;
    }

    CKBehavior *behavior = ResolveMessageWaitBehavior(m_MessageContext,
                                                      m_MessageBehaviorId,
                                                      m_MessageBehaviorStamp,
                                                      m_MessageIdentity.get());
    if (!behavior) {
        Fail("Async::WaitMessage internal behavior no longer exists.");
        return;
    }

    if (behavior->GetOutputCount() <= 0) {
        Fail("Async::WaitMessage internal behavior has no output.");
        return;
    }

    if (behavior->IsOutputActive(0)) {
        CompleteVoid();
        return;
    }

    SetState(ScriptAsyncTaskState::Running);
}

bool ScriptAsyncTaskBase::CompleteAllArray(std::string &error) {
    if (!m_Engine || m_SubTypeId == asTYPEID_VOID) {
        error = "Async::All array result type is not available.";
        return false;
    }

    asITypeInfo *arrayType = TypeInfoById(m_Engine, m_SubTypeId);
    if (!arrayType || !arrayType->GetName() || std::strcmp(arrayType->GetName(), "array") != 0) {
        error = fmt::format("Async::All result type '{}' is not registered.", TypeName(m_Engine, m_SubTypeId));
        return false;
    }
    CScriptArray *array = CScriptArray::Create(arrayType, static_cast<asUINT>(m_Children.size()));
    if (!array) {
        error = "Async::All failed to create result array.";
        return false;
    }

    const int elementTypeId = array->GetElementTypeId();
    for (asUINT i = 0; i < static_cast<asUINT>(m_Children.size()); ++i) {
        ScriptAsyncTaskBase *child = m_Children[i];
        if (!child || !child->CopyResultTo(array->At(i), elementTypeId, error)) {
            array->Release();
            return false;
        }
    }

    CompleteWithArray(m_SubTypeId, array);
    array->Release();
    return true;
}

std::string ScriptAsyncTaskBase::TaskErrorForAwait() const {
    if (IsCancelled()) {
        return Error();
    }
    if (IsFailed()) {
        return Error();
    }
    return "Async task is not completed.";
}

ScriptAsyncScheduler::ScriptAsyncScheduler(ScriptManager *manager) : m_Manager(manager) {}

ScriptAsyncScheduler::~ScriptAsyncScheduler() {
    Clear();
}

asIScriptEngine *ScriptAsyncScheduler::GetEngine() const {
    return m_Manager ? m_Manager->GetScriptEngine() : nullptr;
}

ScriptAsyncOwnerId ScriptAsyncScheduler::CreateOwner() {
    static std::atomic<ScriptAsyncOwnerId> next{1};
    auto owner = next.load();
    while (owner && !next.compare_exchange_weak(owner, owner + 1)) {}
    return owner;
}

ScriptAsyncOwnerId ScriptAsyncScheduler::BindManagedOwner() {
    const auto id = CreateOwner();
    if (id) {
        m_ManagedOwners.emplace(id, true);
        m_Status.emplace(id, ManagedStatus{});
    }
    return id;
}

bool ScriptAsyncScheduler::Gate(ScriptAsyncOwnerId owner, unsigned long long group, bool enabled) {
    auto entry = m_Status.find(owner);
    if (!group || entry == m_Status.end() || !m_ManagedOwners.at(owner)) return false;
    auto &status = entry->second;
    if (status.group && status.group != group) return false;
    for (auto &active : m_ActiveOwners)
        if (active.second == owner) return false;
    status.group = group;
    status.enabled = enabled;
    return true;
}

const char *ScriptAsyncScheduler::Diagnostic(ScriptAsyncOwnerId owner) const {
    auto it = m_Status.find(owner);
    return it == m_Status.end() ? nullptr : it->second.diagnostic.c_str();
}

bool ScriptAsyncScheduler::CloseManagedOwner(ScriptAsyncOwnerId id) {
    auto it = m_ManagedOwners.find(id);
    if (it == m_ManagedOwners.end()) return false;
    it->second = false;
    return true;
}

bool ScriptAsyncScheduler::DrainManagedOwner(ScriptAsyncOwnerId id) {
    auto it = m_ManagedOwners.find(id);
    if (it == m_ManagedOwners.end() || it->second || asGetActiveContext()) return false;
    for (const auto &entry : m_ActiveOwners)
        if (entry.second == id) return false;
    CancelOwner(id, "Managed owner stopped.");
    m_ManagedOwners.erase(id);
    m_Status.erase(id);
    return true;
}

void ScriptAsyncScheduler::ConfigureManaged(unsigned total, unsigned perOwner, double ms, double slowMs) {
    m_Total = total;
    m_PerOwner = perOwner;
    m_ResumeMs = ms;
    m_SlowMs = slowMs;
}

bool ScriptAsyncScheduler::OwnerStatus(ScriptAsyncOwnerId id, bool &failed, unsigned &slow) const {
    auto it = m_Status.find(id);
    if (it == m_Status.end()) return false;
    failed = it->second.failed;
    slow = it->second.slow;
    return true;
}

bool ScriptAsyncScheduler::CanControl(ScriptAsyncOwnerId target) const {
    auto *ctx = asGetActiveContext();
    if (!ctx) return true;
    auto *fn = ctx->GetFunction();
    auto *module = fn ? fn->GetModule() : nullptr;
    auto script = module && m_Manager ? m_Manager->GetCachedScript(module->GetName()) : nullptr;
    if (!script || !script->managedFiles) return !HasManagedOwner(target);
    auto bound = m_ManagedOwners.find(target);
    return bound != m_ManagedOwners.end() && bound->second && m_Status.at(target).enabled && script->asyncOwner == target;
}

// Compute the least set of tasks with an independent way to make progress.
// All requires every pending member. Any/Race can escape via one live alternative.
bool ScriptAsyncScheduler::CanProgress(asIScriptContext *caller, ScriptAsyncTaskBase *target) const {
    if (!HasManagedOwner(target->OwnerId()) || target->IsDone()) return true;
    using Task = ScriptAsyncTaskBase;
    std::unordered_map<Task *, std::vector<Task *>> parents;
    std::unordered_map<Task *, size_t> remaining;
    std::vector<Task *> frontier, visit{target};
    while (!visit.empty()) {
        Task *t = visit.back();
        visit.pop_back();
        if (!remaining.emplace(t, 0).second) continue;
        bool progress = t->IsDone();
        if (!progress && t->m_Context) {
            auto wait = m_Waits.find(t->m_Context);
            Task *next = t->m_Context == caller ? target :
                         wait == m_Waits.end() ? nullptr : wait->second.Task;
            if (!next || next->IsDone()) progress = true;
            else {
                parents[next].push_back(t);
                remaining[t] = 1;
                visit.push_back(next);
            }
        } else if (!progress && !t->m_Children.empty()) {
            bool all = t->Kind() == ScriptAsyncTaskKind::All;
            size_t count = 0;
            for (auto *child : t->m_Children) {
                if (!child) continue;
                if (child->IsDone()) {
                    if (all ? child->IsFailed() :
                        (t->Kind() == ScriptAsyncTaskKind::Race || child->IsCompleted())) progress = true;
                    continue;
                }
                ++count;
                parents[child].push_back(t);
                visit.push_back(child);
            }
            remaining[t] = all ? count : 1;
            if (!count) progress = true;
        } else progress = true;
        if (progress) frontier.push_back(t);
    }
    while (!frontier.empty()) {
        auto *t = frontier.back();
        frontier.pop_back();
        if (t == target) return true;
        for (auto *parent : parents[t]) {
            auto &n = remaining[parent];
            if (n && !--n) frontier.push_back(parent);
        }
    }
    return false;
}

std::string ScriptAsyncScheduler::WaitPath(asIScriptContext *caller, ScriptAsyncTaskBase *target) const {
    using Task = ScriptAsyncTaskBase;
    std::vector<Task *> queue{target};
    std::unordered_map<Task *, Task *> from{{target,nullptr}};
    auto describe = [](Task *task) {
        auto where = task->m_Origin;
        if (task->m_Context) {
            const char *section = nullptr;
            int col = 0, row = task->m_Context->GetLineNumber(0, &col, &section);
            if (section) where = fmt::format("{}:{}:{}", section, row, col);
        }
        return fmt::format("task {} ({})", task->m_TaskNumber, where);
    };
    for (size_t i=0; i<queue.size(); ++i) {
        auto *task = queue[i];
        if (task->m_Context == caller) {
            std::vector<Task *> path;
            for (auto *p=task; p; p=from.at(p)) path.push_back(p);
            std::string line = describe(task);
            for (auto it=path.rbegin(); it!=path.rend(); ++it) line += " -> " + describe(*it);
            return line;
        }
        auto add = [&](Task *next) {
            if (next && !next->IsDone() && from.emplace(next,task).second) queue.push_back(next);
        };
        auto wait = m_Waits.find(task->m_Context);
        if (wait != m_Waits.end()) add(wait->second.Task);
        for (auto *child : task->m_Children) add(child);
    }
    return describe(target);
}

bool ScriptAsyncScheduler::CanAwait(asIScriptContext *ctx, ScriptAsyncOwnerId target) const {
    auto *fn = ctx->GetFunction();
    auto *module = fn ? fn->GetModule() : nullptr;
    auto script = module && m_Manager ? m_Manager->GetCachedScript(module->GetName()) : nullptr;
    if (!HasManagedOwner(target) && !(script && script->managedFiles)) return true;
    auto it = m_ActiveOwners.find(ctx);
    return it != m_ActiveOwners.end() && it->second == target && HasManagedOwner(target) &&
           m_ManagedOwners.at(target);
}

void ScriptAsyncScheduler::BeginOwnerExecution(asIScriptContext *context,
                                               ScriptAsyncOwnerId ownerId) {
    if (!context) {
        return;
    }
    if (ownerId == 0) {
        m_ActiveOwners.erase(context);
        return;
    }
    m_ActiveOwners[context] = ownerId;
}

void ScriptAsyncScheduler::EndOwnerExecution(asIScriptContext *context) {
    if (context) {
        m_ActiveOwners.erase(context);
    }
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateDelay(int frames) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::Delay, asTYPEID_VOID);
    task->NotifyGarbageCollector();
    task->SetDelayFrames(frames);
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateManualTask(int subtypeId) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::Manual, subtypeId);
    task->NotifyGarbageCollector();
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateScriptTask(asIScriptFunction *function, int subtypeId) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::Script, subtypeId);
    task->NotifyGarbageCollector();
    task->SetFunction(function);
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateAggregate(ScriptAsyncTaskKind kind,
                                                           int subtypeId,
                                                           const std::vector<ScriptAsyncTaskBase *> &children) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), kind, subtypeId);
    task->NotifyGarbageCollector();
    Track(task);
    if (!task->IsDone()) {
        bool valid = true;
        for (auto *child : children) {
            if (!child || (!HasManagedOwner(task->OwnerId()) && !HasManagedOwner(child->OwnerId()))) continue;
            if (task->OwnerId() != child->OwnerId() || !CanControl(child->OwnerId())) valid = false;
        }
        if (valid) task->SetChildren(children);
        else task->Fail("Managed aggregate requires tasks of the same owner.");
    }
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateBBTask(BBTask *taskHandle, const CKBehaviorContext *context, int inputIndex) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::BBTask, asTYPEID_VOID);
    task->NotifyGarbageCollector();
    task->SetBBTask(taskHandle, context, inputIndex);
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateGraphTask(GraphTask *taskHandle, const CKBehaviorContext *context) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::GraphTask, asTYPEID_VOID);
    task->NotifyGarbageCollector();
    task->SetGraphTask(taskHandle, context);
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateMessageWait(CKContext *context,
                                                             const std::string &message,
                                                             CKBeObject *object,
                                                             std::string *error) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::MessageWait, asTYPEID_VOID);
    task->NotifyGarbageCollector();
    if (!task->SetMessageWait(context, message, object, error)) {
        task->Release();
        return nullptr;
    }
    Track(task);
    return task;
}

ScriptAsyncTaskBase *ScriptAsyncScheduler::CreateMessageWait(CKContext *context,
                                                             CKMessageType messageType,
                                                             CKBeObject *object,
                                                             std::string *error) {
    ScriptAsyncTaskBase *task = new ScriptAsyncTaskBase(this, GetEngine(), ScriptAsyncTaskKind::MessageWait, asTYPEID_VOID);
    task->NotifyGarbageCollector();
    if (!task->SetMessageWait(context, messageType, object, error)) {
        task->Release();
        return nullptr;
    }
    Track(task);
    return task;
}

void ScriptAsyncScheduler::Track(ScriptAsyncTaskBase *task) {
    if (!task) {
        return;
    }
    asIScriptContext *activeContext = asGetActiveContext();
    const auto owner = activeContext ? m_ActiveOwners.find(activeContext) : m_ActiveOwners.end();
    if (owner != m_ActiveOwners.end()) {
        task->SetOwnerId(owner->second);
    }
    if (activeContext && m_Manager) {
        auto *fn = activeContext->GetFunction();
        auto *module = fn ? fn->GetModule() : nullptr;
        auto cached = module ? m_Manager->GetCachedScript(module->GetName()) : nullptr;
        if (cached && cached->managedFiles) {
            const auto bound = m_ManagedOwners.find(cached->asyncOwner);
            if (bound == m_ManagedOwners.end() || !bound->second || !m_Status.at(cached->asyncOwner).enabled ||
                (task->OwnerId() && task->OwnerId() != cached->asyncOwner)) {
                // A lifecycle violation must survive script try/catch. The invocation's
                // exception state is observed by the host even before an owner is bound.
                activeContext->SetException("Managed async owner is unavailable.", false);
                task->Fail("Missing or stopped managed owner.");
                return;
            }
            task->SetOwnerId(cached->asyncOwner);
            const char *section = nullptr;
            int column = 0;
            int line = activeContext->GetLineNumber(0, &column, &section);
            task->m_TaskNumber = ++m_NextTask;
            task->m_Origin = fmt::format("{}:{}:{}", section ? section : module->GetName(), line, column);
            const auto group = m_Status.at(task->OwnerId()).group;
            unsigned total = 0, own = 0;
            for (auto *live : m_Tasks) {
                if (!live || !HasManagedOwner(live->OwnerId())) continue;
                ++total;
                own += group ? m_Status.at(live->OwnerId()).group == group : live->OwnerId() == task->OwnerId();
            }
            if (total >= m_Total || own >= m_PerOwner) {
                task->Fail("Managed async quota exceeded.");
                activeContext->SetException("Managed async quota exceeded.");
                return;
            }
        }
    }
    task->AddRef();
    m_Tasks.push_back(task);
}

void ScriptAsyncScheduler::Tick() {
    if (m_ProcessingPaused) {
        return;
    }

    using Clock = std::chrono::steady_clock;
    using Queue = std::vector<ScriptAsyncTaskBase *>;
    ++m_ManagedRound;
    Queue tasks = m_Tasks;
    struct Snapshot {
        Queue &tasks;
        ~Snapshot() { for (auto *task : tasks) if (task) task->Release(); }
    };
    for (auto *task : tasks) if (task) task->AddRef();
    Snapshot snapshot{tasks};
    struct Round {
        Queue tasks;
        size_t dispatched = 0;
    };
    std::map<ScriptAsyncOwnerId, Round> queues;
    for (auto *task : tasks) {
        if (!task) continue;
        const auto owner = task->OwnerId();
        if (!HasManagedOwner(owner)) {
            task->Advance();
        } else if (task->Kind() == ScriptAsyncTaskKind::Delay) {
            // A timer consumes one eligible frame, never a script dispatch.
            if (m_ManagedOwners.at(owner) && m_Status.at(owner).enabled) task->Advance();
        } else {
            queues[owner].tasks.push_back(task);
        }
    }
    // DEFAULT work consumes no managed budget. Rotate both the first owner and
    // the first task per owner, even when one resume consumes the whole frame.
    auto next = queues.upper_bound(m_LastOwner);
    double elapsed = 0;
    Queue pendingTies;
    auto dispatch = [&](ScriptAsyncTaskBase *task, bool deferTies) {
        const auto start = Clock::now();
        const auto owner = task->OwnerId();
        const auto kind = task->Kind();
        if (!task->IsDone() && (kind == ScriptAsyncTaskKind::Race || kind == ScriptAsyncTaskKind::Any)) {
            if (task->AdvanceFirst(kind == ScriptAsyncTaskKind::Any, deferTies))
                pendingTies.push_back(task);
        } else {
            task->Advance();
        }
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        elapsed += ms;
        auto &result = m_Status.at(owner);
        if (ms >= m_SlowMs) ++result.slow;
        if (ms >= m_SlowMs || task->IsFailed())
            result.diagnostic = fmt::format("owner {} task {} at {} took {:.3f} ms {}", owner,
                task->m_TaskNumber, task->m_Origin, ms, task->Error());
        if (task->m_Critical && task->IsFailed()) result.failed = true;
    };
    std::map<std::pair<bool, unsigned long long>, unsigned> dispatches;
    for (unsigned n = 0; !queues.empty() && n < 256 && elapsed < m_ResumeMs;) {
        if (next == queues.end()) next = queues.begin();
        auto current = next++;
        auto owner = current->first;
        auto &queue = current->second.tasks;
        auto status = m_Status.find(owner);
        if (status == m_Status.end() || !m_ManagedOwners.at(owner) || !status->second.enabled) {
            queues.erase(current);
            continue;
        }
        auto group = status->second.group;
        auto &used = dispatches[{group != 0, group ? group : owner}];
        if (used >= 64) {
            queues.erase(current);
            continue;
        }
        ++used;
        ++n;
        auto &cursor = status->second.cursor;
        if (cursor >= queue.size()) cursor = 0;
        auto *task = queue[cursor++];
        m_LastOwner = owner;
        dispatch(task, true);
        if (++current->second.dispatched >= queue.size())
            queues.erase(current);
    }
    // Settle only already-budgeted aggregates. Creation order puts nested
    // aggregates before their observers, independent of the dispatch cursor.
    std::sort(pendingTies.begin(), pendingTies.end(), [](auto *a, auto *b) {
        return a->m_TaskNumber < b->m_TaskNumber;
    });
    for (auto *task : pendingTies)
        if (!task->IsDone()) dispatch(task, false);
    // Distinguish synchronous completions between two scheduler rounds.
    ++m_ManagedRound;
    RemoveFinishedTrackedTasks();
}

void ScriptAsyncScheduler::PauseProcessing() {
    m_ProcessingPaused = true;
}

void ScriptAsyncScheduler::ResumeProcessing() {
    m_ProcessingPaused = false;
}

bool ScriptAsyncScheduler::WaitForTask(asIScriptContext *context,
                                       ScriptAsyncTaskBase *task,
                                       void *outAddress,
                                       int outTypeId,
                                       std::string &error) {
    if (!context || !task) {
        error = "Await requires a valid context and task.";
        return false;
    }
    if (!CanProgress(context, task)) {
        error = "Managed wait cycle: " + WaitPath(context, task);
        return false;
    }
    ForgetContext(context);
    WaitRecord record;
    record.Task = task;
    record.OutAddress = outAddress;
    record.OutTypeId = outTypeId;
    record.ContextModuleNames = CollectContextModuleNames(context);
    record.Task->AddRef();
    m_Waits[context] = record;
    return true;
}

ScriptAsyncScheduler::ResumeState ScriptAsyncScheduler::PrepareContextResume(asIScriptContext *context, std::string &error) {
    auto it = m_Waits.find(context);
    if (it == m_Waits.end()) {
        if (context && m_RejectedResumes.erase(context)) {
            error = "Awaited async task was cancelled because the scheduler shut down.";
            return ResumeState::Failed;
        }
        if (context && context->GetState() == asEXECUTION_ABORTED) {
            error = "Awaited async task was cancelled because the scheduler shut down.";
            return ResumeState::Failed;
        }
        return ResumeState::Ready;
    }
    m_RejectedResumes.erase(context);

    WaitRecord &record = it->second;
    ScriptAsyncTaskBase *task = record.Task;
    if (!task) {
        error = "Awaited async task is no longer available.";
        m_Waits.erase(it);
        return ResumeState::Failed;
    }
    if (!task->IsDone()) {
        if (!CanProgress(context, task)) {
            error = "Managed wait lost its final exit: " + WaitPath(context, task);
            ReleaseWaitRecord(record);
            m_Waits.erase(it);
            return ResumeState::Failed;
        }
        return ResumeState::Pending;
    }
    if (task->IsFailed() || task->IsCancelled()) {
        const bool cancelled = task->IsCancelled() && HasManagedOwner(task->OwnerId());
        error = task->Error();
        ReleaseWaitRecord(record);
        m_Waits.erase(it);
        return cancelled ? ResumeState::Cancelled : ResumeState::Failed;
    }
    if (record.OutTypeId != asTYPEID_VOID &&
        !task->CopyResultTo(record.OutAddress, record.OutTypeId, error)) {
        ReleaseWaitRecord(record);
        m_Waits.erase(it);
        return ResumeState::Failed;
    }

    ReleaseWaitRecord(record);
    m_Waits.erase(it);
    return ResumeState::Ready;
}

void ScriptAsyncScheduler::ForgetContext(asIScriptContext *context) {
    if (context) {
        m_RejectedResumes.erase(context);
    }
    auto it = m_Waits.find(context);
    if (it == m_Waits.end()) {
        return;
    }
    ReleaseWaitRecord(it->second);
    m_Waits.erase(it);
}

bool ScriptAsyncScheduler::HasTaskForModule(const char *moduleName) const {
    if (!moduleName || moduleName[0] == '\0') {
        return false;
    }
    for (ScriptAsyncTaskBase *task : m_Tasks) {
        if (task && task->UsesModule(moduleName)) {
            return true;
        }
    }
    for (const auto &entry : m_Waits) {
        if (ModuleNamesContain(entry.second.ContextModuleNames, moduleName) ||
            (entry.second.Task && entry.second.Task->UsesModule(moduleName))) {
            return true;
        }
    }
    return false;
}

bool ScriptAsyncScheduler::CancelOwner(ScriptAsyncOwnerId ownerId, const std::string &reason) {
    if (ownerId == 0) {
        return false;
    }
    bool cancelled = false;
    std::unordered_set<ScriptAsyncTaskBase *> visited;
    asIScriptEngine *engine = GetEngine();
    auto it = m_Tasks.begin();
    while (it != m_Tasks.end()) {
        ScriptAsyncTaskBase *task = *it;
        if (!task || task->OwnerId() != ownerId) {
            ++it;
            continue;
        }
        task->CancelOwnedVisited(visited,
                                 ownerId,
                                 reason.empty()
                                     ? "Async task was cancelled by its script host."
                                     : reason);
        task->ReleaseAllReferences(engine);
        task->Release();
        it = m_Tasks.erase(it);
        cancelled = true;
    }
    return cancelled;
}

bool ScriptAsyncScheduler::CancelOrphaned(
    const std::unordered_set<ScriptAsyncOwnerId> &liveOwnerIds,
    const std::string &reason) {
    bool cancelled = false;
    std::unordered_set<ScriptAsyncTaskBase *> visited;
    asIScriptEngine *engine = GetEngine();
    auto it = m_Tasks.begin();
    while (it != m_Tasks.end()) {
        ScriptAsyncTaskBase *task = *it;
        const ScriptAsyncOwnerId ownerId = task ? task->OwnerId() : 0;
        if (task && ownerId != 0 && (HasManagedOwner(ownerId) || liveOwnerIds.find(ownerId) != liveOwnerIds.end())) {
            ++it;
            continue;
        }
        if (task) {
            task->CancelOwnedVisited(
                visited,
                ownerId,
                reason.empty()
                    ? "Async task was cancelled because its script host no longer exists."
                    : reason);
            task->ReleaseAllReferences(engine);
            task->Release();
        }
        it = m_Tasks.erase(it);
        cancelled = true;
    }

    for (auto active = m_ActiveOwners.begin(); active != m_ActiveOwners.end();) {
        if (active->second == 0 || liveOwnerIds.find(active->second) == liveOwnerIds.end()) {
            active = m_ActiveOwners.erase(active);
        } else {
            ++active;
        }
    }
    return cancelled;
}

void ScriptAsyncScheduler::CancelAll(const std::string &reason) {
    asIScriptEngine *engine = GetEngine();
    std::vector<ScriptAsyncTaskBase *> tasks;
    tasks.swap(m_Tasks);
    for (ScriptAsyncTaskBase *task : tasks) {
        if (task) {
            task->CancelWithReason(reason);
            task->ReleaseAllReferences(engine);
            task->Release();
        }
    }
}

void ScriptAsyncScheduler::Shutdown(const std::string &reason) {
    const std::string shutdownReason = reason.empty()
        ? "Async task was cancelled because the scheduler shut down."
        : reason;
    CancelAll(shutdownReason);
    for (auto &entry : m_Waits) {
        if (!entry.first) {
            continue;
        }
        const int state = entry.first->GetState();
        if (state == asEXECUTION_ACTIVE ||
            state == asEXECUTION_SUSPENDED ||
            state == asEXECUTION_PREPARED) {
            entry.first->Abort();
        }
        m_RejectedResumes.insert(entry.first);
    }
    m_ActiveOwners.clear();
}

void ScriptAsyncScheduler::Clear() {
    Clear("Async scheduler was cleared.");
}

void ScriptAsyncScheduler::Clear(const std::string &reason) {
    Shutdown(reason);
    std::unordered_map<asIScriptContext *, WaitRecord> waits;
    waits.swap(m_Waits);
    for (auto &entry : waits) {
        ReleaseWaitRecord(entry.second);
    }
}

void ScriptAsyncScheduler::ReleaseWaitRecord(WaitRecord &record) {
    if (record.Task) {
        record.Task->Release();
        record.Task = nullptr;
    }
    record.OutAddress = nullptr;
    record.OutTypeId = asTYPEID_VOID;
    record.ContextModuleNames.clear();
}

void ScriptAsyncScheduler::RemoveFinishedTrackedTasks() {
    auto it = m_Tasks.begin();
    while (it != m_Tasks.end()) {
        ScriptAsyncTaskBase *task = *it;
        if (task && task->IsDone()) {
            task->Release();
            it = m_Tasks.erase(it);
        } else {
            ++it;
        }
    }
}

void RegisterScriptAsync(asIScriptEngine *engine) {
    assert(engine != nullptr);
    int r = 0;

    const auto originalMask = engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterObjectType("AsyncTask<class T>", 0, asOBJ_REF | asOBJ_GC | asOBJ_TEMPLATE); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_TEMPLATE_CALLBACK, "bool f(int&in, bool&out)", asFUNCTION(ScriptAsyncTemplateCallback), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_ADDREF, "void f()", asMETHOD(ScriptAsyncTaskBase, AddRef), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_RELEASE, "void f()", asMETHOD(ScriptAsyncTaskBase, Release), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_GETREFCOUNT, "int f()", asMETHOD(ScriptAsyncTaskBase, GetRefCount), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_SETGCFLAG, "void f()", asMETHOD(ScriptAsyncTaskBase, SetGCFlag), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_GETGCFLAG, "bool f()", asMETHOD(ScriptAsyncTaskBase, GetGCFlag), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_ENUMREFS, "void f(int&in)", asMETHOD(ScriptAsyncTaskBase, EnumReferences), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectBehaviour("AsyncTask<T>", asBEHAVE_RELEASEREFS, "void f(int&in)", asMETHOD(ScriptAsyncTaskBase, ReleaseAllReferences), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsPending() const", asMETHOD(ScriptAsyncTaskBase, IsPending), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsRunning() const", asMETHOD(ScriptAsyncTaskBase, IsRunning), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsCompleted() const", asMETHOD(ScriptAsyncTaskBase, IsCompleted), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsFailed() const", asMETHOD(ScriptAsyncTaskBase, IsFailed), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsCancelled() const", asMETHOD(ScriptAsyncTaskBase, IsCancelled), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool IsDone() const", asMETHOD(ScriptAsyncTaskBase, IsDone), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "string Error() const", asMETHOD(ScriptAsyncTaskBase, Error), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool Cancel()", asMETHOD(ScriptAsyncTaskBase, Cancel), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);

    engine->SetDefaultAccessMask(CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterObjectMethod("AsyncTask<T>", "bool FailOwner()", asMETHOD(ScriptAsyncTaskBase, FailOwner), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterFuncdef("void AsyncVoidFunc()"); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterFuncdef("int AsyncIntFunc()"); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterFuncdef("float AsyncFloatFunc()"); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterFuncdef("string AsyncStringFunc()"); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(originalMask);
    r = engine->RegisterFuncdef("CKObject@ AsyncObjectFunc()"); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);

    r = engine->RegisterGlobalFunction("void Await(AsyncTask<void>@+ task)", asFUNCTION(AwaitVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("void Await(AsyncTask<int>@+ task, int &out result)", asFUNCTION(AwaitInt), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("void Await(AsyncTask<float>@+ task, float &out result)", asFUNCTION(AwaitFloat), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("void Await(AsyncTask<string>@+ task, string &out result)", asFUNCTION(AwaitString), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(originalMask);
    r = engine->RegisterGlobalFunction("void Await(AsyncTask<CKObject@>@+ task, CKObject@ &out result)", asFUNCTION(AwaitObject), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterGlobalFunction("void Await(?&in task, ?&out result)", asFUNCTION(AwaitGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);

    const char *previousNamespace = engine->GetDefaultNamespace();
    const std::string previous = previousNamespace ? previousNamespace : "";
    r = engine->SetDefaultNamespace("Async"); CKAS_CHECK_REGISTER(r);

    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Delay(int frames)", asFUNCTION(AsyncDelay), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Spawn(AsyncVoidFunc@+ fn)", asFUNCTION(AsyncSpawnVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<int>@ Spawn(AsyncIntFunc@+ fn)", asFUNCTION(AsyncSpawnInt), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<float>@ Spawn(AsyncFloatFunc@+ fn)", asFUNCTION(AsyncSpawnFloat), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<string>@ Spawn(AsyncStringFunc@+ fn)", asFUNCTION(AsyncSpawnString), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(originalMask);
    r = engine->RegisterGlobalFunction("AsyncTask<CKObject@>@ Spawn(AsyncObjectFunc@+ fn)", asFUNCTION(AsyncSpawnObject), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterGlobalFunction("void Spawn(?&in fn, ?&out task)", asFUNCTION(AsyncSpawnGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Create(AsyncVoidFunc@+ fn)", asFUNCTION(AsyncSpawnVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<int>@ Create(AsyncIntFunc@+ fn)", asFUNCTION(AsyncSpawnInt), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<float>@ Create(AsyncFloatFunc@+ fn)", asFUNCTION(AsyncSpawnFloat), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<string>@ Create(AsyncStringFunc@+ fn)", asFUNCTION(AsyncSpawnString), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(originalMask);
    r = engine->RegisterGlobalFunction("AsyncTask<CKObject@>@ Create(AsyncObjectFunc@+ fn)", asFUNCTION(AsyncSpawnObject), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(1u | CKAS_MANAGED_ACCESS_MASK);
    r = engine->RegisterGlobalFunction("void Create(?&in fn, ?&out task)", asFUNCTION(AsyncSpawnGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);

    // The aggregate retains the child tasks. Return the input array reference to the VM.
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ All(array<AsyncTask<void>@>@+ tasks)", asFUNCTION(AsyncAllVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    // Use the out-parameter aggregate overloads for typed results. The direct typed-return
    // overloads can make AngelScript's overload resolver hang in the Virtools Player host.
    r = engine->RegisterGlobalFunction("void All(?&in tasks, ?&out task)", asFUNCTION(AsyncAllGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Race(array<AsyncTask<void>@>@+ tasks)", asFUNCTION(AsyncRaceVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("void Race(?&in tasks, ?&out task)", asFUNCTION(AsyncRaceGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Any(array<AsyncTask<void>@>@+ tasks)", asFUNCTION(AsyncAnyVoid), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("void Any(?&in tasks, ?&out task)", asFUNCTION(AsyncAnyGeneric), asCALL_GENERIC); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Wait(BBTask@+ task)", asFUNCTION(AsyncWaitBBTask), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterGlobalFunction("AsyncTask<void>@ Wait(GraphTask@+ task)", asFUNCTION(AsyncWaitGraphTask), asCALL_CDECL); CKAS_CHECK_REGISTER(r);
    engine->SetDefaultAccessMask(originalMask);

    r = engine->SetDefaultNamespace(previous.c_str()); CKAS_CHECK_REGISTER(r);

    r = engine->RegisterObjectMethod("BehaviorFrame", "AsyncTask<void>@ LinkDelay(int frames) const", asMETHOD(BehaviorFrame, LinkDelay), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("BehaviorFrame", "AsyncTask<void>@ Wait(BBTask@+ task, int inputIndex = -1) const", asMETHOD(BehaviorFrame, WaitBBTask), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("BehaviorFrame", "AsyncTask<void>@ Wait(GraphTask@+ task) const", asMETHOD(BehaviorFrame, WaitGraphTask), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("BehaviorFrame", "AsyncTask<void>@ WaitMessage(const string &in message, CKBeObject@ object = null) const", asMETHOD(BehaviorFrame, WaitMessageName), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
    r = engine->RegisterObjectMethod("BehaviorFrame", "AsyncTask<void>@ WaitMessage(CKMessageType messageType, CKBeObject@ object = null) const", asMETHOD(BehaviorFrame, WaitMessageType), asCALL_THISCALL); CKAS_CHECK_REGISTER(r);
}
