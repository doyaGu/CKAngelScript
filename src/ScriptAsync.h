#ifndef CK_SCRIPTASYNC_H
#define CK_SCRIPTASYNC_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <angelscript.h>

#include "CKAll.h"
#include "ScriptBehaviorBridge.h"
#include "ScriptRefCounted.h"

class BBTask;
class GraphTask;
class ScriptManager;

using ScriptAsyncOwnerId = std::uint64_t;

bool ScriptAsyncBBTaskWaitComplete(bool outputActive, int returnCode);

enum class ScriptAsyncTaskState {
    Pending,
    Running,
    Completed,
    Failed,
    Cancelled
};

enum class ScriptAsyncTaskKind {
    Manual,
    Delay,
    Script,
    All,
    Race,
    Any,
    BBTask,
    GraphTask,
    MessageWait
};

class ScriptAsyncScheduler;

class ScriptAsyncStoredValue final {
public:
    ScriptAsyncStoredValue() = default;
    ~ScriptAsyncStoredValue();

    ScriptAsyncStoredValue(const ScriptAsyncStoredValue &) = delete;
    ScriptAsyncStoredValue &operator=(const ScriptAsyncStoredValue &) = delete;

    bool HasValue() const { return m_HasValue; }
    int TypeId() const { return m_TypeId; }

    void Clear();
    void EnumReferences(asIScriptEngine *engine) const;
    void ReleaseReferences();
    bool UsesModule(const char *moduleName) const;
    void Store(asIScriptEngine *engine, void *address, int typeId);
    bool CopyTo(void *address, int typeId, std::string &error) const;
    bool CopyFrom(const ScriptAsyncStoredValue &other, std::string &error);

private:
    asIScriptEngine *m_Engine = nullptr;
    int m_TypeId = asTYPEID_VOID;
    bool m_HasValue = false;
    std::vector<unsigned char> m_Primitive;
    void *m_Object = nullptr;
};

class ScriptAsyncTaskBase final : public RefCounted {
public:
    ScriptAsyncTaskBase(ScriptAsyncScheduler *scheduler,
                        asIScriptEngine *engine,
                        ScriptAsyncTaskKind kind,
                        int subtypeId);
    ~ScriptAsyncTaskBase() override;

    ScriptAsyncTaskBase(const ScriptAsyncTaskBase &) = delete;
    ScriptAsyncTaskBase &operator=(const ScriptAsyncTaskBase &) = delete;

    bool IsPending() const;
    bool IsRunning() const;
    bool IsCompleted() const;
    bool IsFailed() const;
    bool IsCancelled() const;
    bool IsDone() const;
    std::string Error() const;
    bool Cancel();
    bool FailOwner();
    bool m_Critical = false;
    bool CancelWithReason(const std::string &reason);
    bool UsesModule(const char *moduleName) const;
    void EnumReferences(asIScriptEngine *engine);
    void ReleaseAllReferences(asIScriptEngine *engine);

    ScriptAsyncTaskState State() const { return m_State; }
    ScriptAsyncTaskKind Kind() const { return m_Kind; }
    int SubTypeId() const { return m_SubTypeId; }
    ScriptAsyncOwnerId OwnerId() const { return m_OwnerId; }
    void SetOwnerId(ScriptAsyncOwnerId ownerId) { m_OwnerId = ownerId; }
    void NotifyGarbageCollector();

    void SetDelayFrames(int frames);
    void SetFunction(asIScriptFunction *function);
    void SetChildren(const std::vector<ScriptAsyncTaskBase *> &children);
    void SetBBTask(BBTask *task, const CKBehaviorContext *context = nullptr, int inputIndex = -1);
    void SetGraphTask(GraphTask *task, const CKBehaviorContext *context = nullptr);
    bool SetMessageWait(CKContext *context, const std::string &message, CKBeObject *object = nullptr, std::string *error = nullptr);
    bool SetMessageWait(CKContext *context, CKMessageType messageType, CKBeObject *object = nullptr, std::string *error = nullptr);

    void Advance();
    bool CopyResultTo(void *address, int typeId, std::string &error) const;
    bool CopyResultFrom(const ScriptAsyncTaskBase *other, std::string &error);
    void CompleteVoid();
    void CompleteFromAddress(void *address, int typeId);
    void CompleteWithArray(int arrayTypeId, void *arrayHandle);
    void Fail(const std::string &error);
    // Host notification only; must not release the task or reenter script.
    void SetTerminalCallback(std::function<void()> callback) { m_TerminalCallback = std::move(callback); }

private:
    friend class ScriptAsyncScheduler;

    bool CancelVisited(std::unordered_set<ScriptAsyncTaskBase *> &visited,
                       const std::string &reason);
    bool CancelOwnedVisited(std::unordered_set<ScriptAsyncTaskBase *> &visited,
                            ScriptAsyncOwnerId ownerId,
                            const std::string &reason);
    bool UsesModule(const char *moduleName,
                    std::unordered_set<const ScriptAsyncTaskBase *> &visited) const;
    void SetState(ScriptAsyncTaskState state);
    void ReleaseExecutionReferences();
    void ReleaseResult();
    void ReleaseContext();
    void ReleaseChildren();
    void ReleaseBridgeTasks();
    void ReleaseMessageWait();
    void AdvanceDelay();
    void AdvanceScript();
    void AdvanceAll();
    // True only when a provisional winner needs a round-end tie break.
    bool AdvanceFirst(bool successOnly, bool deferTies = false);
    void AdvanceBBTask();
    void AdvanceGraphTask();
    void AdvanceMessageWait();
    bool CompleteAllArray(std::string &error);
    std::string TaskErrorForAwait() const;

    ScriptAsyncScheduler *m_Scheduler = nullptr;
    asIScriptEngine *m_Engine = nullptr;
    ScriptAsyncTaskKind m_Kind = ScriptAsyncTaskKind::Delay;
    ScriptAsyncTaskState m_State = ScriptAsyncTaskState::Pending;
    ScriptAsyncOwnerId m_OwnerId = 0;
    int m_SubTypeId = asTYPEID_VOID;
    ScriptAsyncStoredValue m_Result;
    std::string m_Error;
    std::function<void()> m_TerminalCallback;

    unsigned long long m_TaskNumber = 0;
    unsigned long long m_CompletionRound = 0;
    std::string m_Origin;
    int m_DelayFrames = 0;
    asIScriptFunction *m_Function = nullptr;
    asIScriptContext *m_Context = nullptr;
    bool m_Started = false;
    bool m_Executing = false;
    std::vector<std::string> m_ModuleNames;
    std::vector<ScriptAsyncTaskBase *> m_Children;
    BBTask *m_BBTask = nullptr;
    GraphTask *m_GraphTask = nullptr;
    bool m_DriveBridgeTask = false;
    CKBehaviorContext m_BridgeTaskContext;
    int m_BBTaskInputIndex = -1;
    CKContext *m_MessageContext = nullptr;
    CK_ID m_MessageBehaviorId = 0;
    ScriptBridgeObjectStamp m_MessageBehaviorStamp;
    std::unique_ptr<unsigned char> m_MessageIdentity;
    CKMessageType m_MessageType = -1;
    std::string m_MessageName;
    bool m_MessageRegistered = false;
};

class ScriptAsyncScheduler final {
public:
    enum class ResumeState {
        Ready,
        Pending,
        Cancelled,
        Failed
    };

    explicit ScriptAsyncScheduler(ScriptManager *manager);
    ~ScriptAsyncScheduler();

    ScriptAsyncScheduler(const ScriptAsyncScheduler &) = delete;
    ScriptAsyncScheduler &operator=(const ScriptAsyncScheduler &) = delete;

    ScriptManager *GetManager() const { return m_Manager; }
    asIScriptEngine *GetEngine() const;
    ScriptAsyncOwnerId CreateOwner();
    unsigned long long ManagedRound() const { return m_ManagedRound; }
    void ConfigureManaged(unsigned total, unsigned perOwner, double ms, double slowMs);
    bool OwnerStatus(ScriptAsyncOwnerId id, bool &failed, unsigned &slow) const;
    bool CanControl(ScriptAsyncOwnerId target) const;
    ScriptAsyncOwnerId BindManagedOwner();
    bool Gate(ScriptAsyncOwnerId, unsigned long long, bool);
    const char *Diagnostic(ScriptAsyncOwnerId) const;
    bool CloseManagedOwner(ScriptAsyncOwnerId id);
    bool DrainManagedOwner(ScriptAsyncOwnerId id);
    bool HasManagedOwner(ScriptAsyncOwnerId id) const { return m_ManagedOwners.count(id) != 0; }
    bool CanAwait(asIScriptContext *, ScriptAsyncOwnerId) const;
    void BeginOwnerExecution(asIScriptContext *context, ScriptAsyncOwnerId ownerId);
    void EndOwnerExecution(asIScriptContext *context);
    bool CancelOwner(ScriptAsyncOwnerId ownerId, const std::string &reason);
    bool CancelOrphaned(const std::unordered_set<ScriptAsyncOwnerId> &liveOwnerIds,
                        const std::string &reason);

    ScriptAsyncTaskBase *CreateDelay(int frames);
    ScriptAsyncTaskBase *CreateManualTask(int subtypeId);
    ScriptAsyncTaskBase *CreateScriptTask(asIScriptFunction *function, int subtypeId);
    ScriptAsyncTaskBase *CreateAggregate(ScriptAsyncTaskKind kind,
                                         int subtypeId,
                                         const std::vector<ScriptAsyncTaskBase *> &children);
    ScriptAsyncTaskBase *CreateBBTask(BBTask *task, const CKBehaviorContext *context = nullptr, int inputIndex = -1);
    ScriptAsyncTaskBase *CreateGraphTask(GraphTask *task, const CKBehaviorContext *context = nullptr);
    ScriptAsyncTaskBase *CreateMessageWait(CKContext *context, const std::string &message, CKBeObject *object = nullptr, std::string *error = nullptr);
    ScriptAsyncTaskBase *CreateMessageWait(CKContext *context, CKMessageType messageType, CKBeObject *object = nullptr, std::string *error = nullptr);

    void Track(ScriptAsyncTaskBase *task);
    void Tick();
    void PauseProcessing();
    void ResumeProcessing();
    bool WaitForTask(asIScriptContext *context,
                     ScriptAsyncTaskBase *task,
                     void *outAddress,
                     int outTypeId,
                     std::string &error);
    ResumeState PrepareContextResume(asIScriptContext *context, std::string &error);
    void ForgetContext(asIScriptContext *context);
    bool HasTaskForModule(const char *moduleName) const;
    void CancelAll(const std::string &reason);
    void Shutdown(const std::string &reason);
    void Clear();
    void Clear(const std::string &reason);

private:
    struct WaitRecord {
        ScriptAsyncTaskBase *Task = nullptr;
        void *OutAddress = nullptr;
        int OutTypeId = asTYPEID_VOID;
        std::vector<std::string> ContextModuleNames;
    };

    void ReleaseWaitRecord(WaitRecord &record);
    void RemoveFinishedTrackedTasks();

    ScriptManager *m_Manager = nullptr;
    bool CanProgress(asIScriptContext *, ScriptAsyncTaskBase *) const;
    std::string WaitPath(asIScriptContext *, ScriptAsyncTaskBase *) const;
    unsigned long long m_NextTask = 0;
    unsigned long long m_ManagedRound = 0;
    struct ManagedStatus {
        unsigned long long group = 0;
        // Binding alone must not allow work outside the shared generation quota.
        bool enabled = false;
        std::string diagnostic;
        bool failed = false;
        unsigned slow = 0;
        size_t cursor = 0;
    };
    unsigned m_Total = 4096, m_PerOwner = 512;
    double m_ResumeMs = 2, m_SlowMs = 5;
    ScriptAsyncOwnerId m_LastOwner = 0;
    std::unordered_map<ScriptAsyncOwnerId, ManagedStatus> m_Status;
    std::unordered_map<ScriptAsyncOwnerId, bool> m_ManagedOwners;
    bool m_ProcessingPaused = false;
    std::vector<ScriptAsyncTaskBase *> m_Tasks;
    std::unordered_map<asIScriptContext *, WaitRecord> m_Waits;
    std::unordered_set<asIScriptContext *> m_RejectedResumes;
    std::unordered_map<asIScriptContext *, ScriptAsyncOwnerId> m_ActiveOwners;
};

void RegisterScriptAsync(asIScriptEngine *engine);

#endif // CK_SCRIPTASYNC_H
