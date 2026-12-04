#ifndef CK_SCRIPT_ENGINE_HOST_H
#define CK_SCRIPT_ENGINE_HOST_H

#include <string>
#include <thread>
#include <vector>

#include <angelscript.h>

#include "CKAngelScript.h"

class CKContext;
class ScriptManager;

class ScriptEngineHost {
public:
    asIScriptEngine *Engine() const;
    bool HasEngine() const;
    int Setup(ScriptManager &manager, CKContext *context);
    void ShutdownAndReleaseEngine();
    CKAS_STATUS SetGarbageCollectionSuppression(bool begin, CKAngelScriptResult *result);

    asIScriptContext *RequestContext(ScriptManager &manager);
    void ReturnContext(ScriptManager &manager, asIScriptContext *context);
    void ReleaseContextPool();

    CKAS_STATUS RegisterExtension(ScriptManager &manager,
                                  const CKAngelScriptEngineExtension &extension,
                                  CKAngelScriptResult *result);
    CKAS_STATUS UnregisterExtension(ScriptManager &manager,
                                    const char *name,
                                    CKAngelScriptResult *result);
    void MarkExtensionsInactive();

private:
    struct EngineExtensionRegistration {
        std::string Name;
        std::string ConfigGroupName;
        CKAngelScriptEngineExtensionCallback Register = nullptr;
        void *UserData = nullptr;
        CKDWORD Flags = CKAS_ENGINEEXTENSION_DEFAULT;
        bool ActiveInCurrentEngine = false;
    };

    int RegisterExtensionGroup(ScriptManager &manager,
                               asIScriptEngine *engine,
                               EngineExtensionRegistration &extension,
                               std::string &message);
    int RemoveExtensionGroup(asIScriptEngine *engine,
                             EngineExtensionRegistration &extension,
                             std::string &message);
    int RegisterExtensions(ScriptManager &manager, asIScriptEngine *engine);

    void RegisterStdTypes(asIScriptEngine *engine);
    void RegisterStdAddons(asIScriptEngine *engine);
    void RegisterVirtools(asIScriptEngine *engine);

    const std::thread::id m_HostThread = std::this_thread::get_id();
    unsigned int m_GarbageCollectionSuppressionDepth = 0;
    asPWORD m_PreviousAutomaticGarbageCollection = 0;
    asIScriptEngine *m_Engine = nullptr;
    std::vector<asIScriptContext *> m_ContextPool;
    std::vector<EngineExtensionRegistration> m_EngineExtensions;
};

#endif // CK_SCRIPT_ENGINE_HOST_H
