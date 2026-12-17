#include "CKAll.h"

#if CKAS_RUNTIME_SDL
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>
#else
#include <windows.h>
#endif

#include "ScriptEnvironment.h"
#include <filesystem>
#include <memory>
#include <new>
#include <string>

#include "Logger.h"
#include "AngelScriptExecutor.h"
#include "AngelScriptEventHook.h"
#include "ScriptCKPrototypeHook.h"
#include "ScriptManager.h"
#include "Version.h"

#define ANGELSCRIPT_BEHAVIOR CKGUID(0x2d9c2922,0x29a5c30)
#define CKAS_PLUGIN_VERSION ((CKDWORD) ((CKAS_VERSION_MAJOR << 24) | (CKAS_VERSION_MINOR << 16) | (CKAS_VERSION_PATCH << 8) | CKAS_VERSION_TWEAK))

CKObjectDeclaration *FillBehaviorAngelScriptComponentDecl();

static std::string GetDefaultLogBaseDirectory() {
#if CKAS_RUNTIME_SDL
    const char *basePath = SDL_GetBasePath();
    if (basePath && basePath[0] != '\0') {
        const std::string base(basePath);
#if defined(__APPLE__)
        // Writing into an app bundle breaks its signature; log to the
        // per-user fallback instead.
        if (base.find(".app/Contents/") != std::string::npos) {
            return {};
        }
#endif
        return base;
    }
    return {};
#elif defined(_WIN32)
    std::wstring modulePath(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, modulePath.data(), static_cast<DWORD>(modulePath.size()));
        if (len == 0) {
            return {};
        }
        if (len < modulePath.size()) {
            modulePath.resize(len);
            break;
        }
        modulePath.resize(modulePath.size() * 2);
    }
    const std::filesystem::path parent = std::filesystem::path(modulePath).parent_path();
    const std::u8string u8 = parent.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
#else
    return {};
#endif
}

static bool InitAngelScriptLogger() noexcept try {
    static bool initialized = false;
    if (initialized) {
        return true;
    }

#ifndef NDEBUG
    constexpr LogLevel level = LOG_LEVEL_DEBUG;
#else
    constexpr LogLevel level = LOG_LEVEL_INFO;
#endif

    const auto envPath = ScriptEnvironmentUtf8("CKAS_LOG_PATH");
    if (!envPath.empty()) {
        initialized = Logger::Get().Init(envPath.c_str(), level);
        return initialized;
    }

    const std::string baseDir = GetDefaultLogBaseDirectory();
    if (!baseDir.empty()) {
        const std::string candidate = Logger::ResolvePath(nullptr, baseDir.c_str(), "AngelScript.log");
        initialized = Logger::Get().Init(candidate.c_str(), level);
        if (initialized) {
            return true;
        }
    }

#if CKAS_RUNTIME_SDL
    if (char *prefPath = SDL_GetPrefPath("Ballance", "CKAngelScript")) {
        const std::string fallback = Logger::ResolvePath(nullptr, prefPath, "AngelScript.log");
        SDL_free(prefPath);
        initialized = Logger::Get().Init(fallback.c_str(), level);
        if (initialized) {
            return true;
        }
    }
#endif

    return false;
} catch (...) {
    // Logging is optional. Never propagate a path conversion failure into CK2.
    return false;
}

static void EnsurePrototypeHook() {
    std::string error;
    if (!InstallCKBehaviorPrototypeRuntimeHook(&error) && !error.empty()) {
        LOG_WARN("Failed to install CreateCKBehaviorPrototypeRunTime hook: %s", error.c_str());
    }
}

#if !CKAS_RUNTIME_SDL
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

#endif

CKERROR InitInstance(CKContext *context) {
    InitAngelScriptLogger();
    EnsurePrototypeHook();

    if (!context) {
        LOG_ERROR("Cannot initialize AngelScript Manager without a CKContext.");
        return CKERR_INVALIDPARAMETER;
    }

    std::unique_ptr<ScriptManager> manager(new (std::nothrow) ScriptManager(context));
    if (!manager) {
        LOG_ERROR("Failed to allocate AngelScript Manager.");
        return CKERR_OUTOFMEMORY;
    }

    const CKERROR error = manager->GetInitializationError();
    if (error != CK_OK) {
        LOG_ERROR("Failed to initialize AngelScript Manager (CKERROR %d).", error);
        return error;
    }

    manager.release();
    return CK_OK;
}

CKERROR ExitInstance(CKContext *context) {
    ScriptManager *man = ScriptManager::GetManager(context);
    delete man;

    return CK_OK;
}

CKPluginInfo g_PluginInfo[2];

PLUGIN_EXPORT int CKGetPluginInfoCount() { return 2; }

PLUGIN_EXPORT CKPluginInfo *CKGetPluginInfo(int Index) {
    g_PluginInfo[0].m_Author = "Kakuty";
    g_PluginInfo[0].m_Description = "AngelScript Building Blocks";
    g_PluginInfo[0].m_Extension = "";
    g_PluginInfo[0].m_Type = CKPLUGIN_BEHAVIOR_DLL;
    // Packed as major.minor.patch.tweak across four bytes, sourced from CMake project(VERSION).
    g_PluginInfo[0].m_Version = CKAS_PLUGIN_VERSION;
    g_PluginInfo[0].m_InitInstanceFct = NULL;
    g_PluginInfo[0].m_ExitInstanceFct = NULL;
    g_PluginInfo[0].m_GUID = ANGELSCRIPT_BEHAVIOR;
    g_PluginInfo[0].m_Summary = "AngelScript Building Blocks";

    g_PluginInfo[1].m_Author = "Kakuty";
    g_PluginInfo[1].m_Description = "AngelScript Manager";
    g_PluginInfo[1].m_Extension = "";
    g_PluginInfo[1].m_Type = CKPLUGIN_MANAGER_DLL;
    g_PluginInfo[1].m_Version = CKAS_PLUGIN_VERSION;
    g_PluginInfo[1].m_InitInstanceFct = InitInstance;
    g_PluginInfo[1].m_ExitInstanceFct = ExitInstance;
    g_PluginInfo[1].m_GUID = SCRIPT_MANAGER_GUID;
    g_PluginInfo[1].m_Summary = "AngelScript Manager";
    return &g_PluginInfo[Index];
}

//	This function should be present and exported for Nemo
//	to be able to retrieve objects declarations.
//	Nemo will call this function at initialization
PLUGIN_EXPORT void RegisterBehaviorDeclarations(XObjectDeclarationArray *reg);

void RegisterBehaviorDeclarations(XObjectDeclarationArray *reg) {
    InitAngelScriptLogger();
    EnsurePrototypeHook();
    RegisterBehavior(reg, FillBehaviorAngelScriptComponentDecl);
    RegisterBehavior(reg, FillBehaviorAngelScriptExecutorDecl);
    RegisterBehavior(reg, FillBehaviorAngelScriptEventHookDecl);
}
