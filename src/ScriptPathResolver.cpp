#include "ScriptPathResolver.h"

#include <filesystem>

#include "CKContext.h"
#include "CKPathManager.h"
#include "ScriptRuntimeMetadata.h"

void ScriptPathResolver::SetupScriptPathCategory(CKContext *context) {
    if (!context || m_ScriptPathCategoryIndex != -1) {
        return;
    }

    XString category = "Script Paths";
    CKPathManager *pathManager = context->GetPathManager();
    m_ScriptPathCategoryIndex = pathManager->GetCategoryIndex(category);
    if (m_ScriptPathCategoryIndex == -1) {
        m_ScriptPathCategoryIndex = pathManager->AddCategory(category);
    }
}

CKERROR ScriptPathResolver::ResolveScriptFileName(CKContext *context, XString &filename) {
    if (!context) {
        return CKERR_INVALIDPARAMETER;
    }

    std::filesystem::path utf8Path;
    try {
        utf8Path = std::filesystem::u8path(filename.CStr());
        std::error_code error;
        if (utf8Path.is_absolute() && std::filesystem::is_regular_file(utf8Path, error))
            return CK_OK;

        const std::string nativePath = utf8Path.string();
        XString native = nativePath.c_str();
        SetupScriptPathCategory(context);
        CKPathManager *pathManager = context->GetPathManager();
        const CKERROR status = pathManager->ResolveFileName(native, m_ScriptPathCategoryIndex);
        if (status == CK_OK) {
            const auto resolved = ScriptRuntimeMetadata::PathString(std::filesystem::path(native.CStr()));
            filename = resolved.c_str();
        }
        return status;
    } catch (const std::filesystem::filesystem_error &) {
        return CKERR_INVALIDFILE;
    }
}
