#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

// CKAS environment names are ASCII. Windows' narrow CRT values use the
// process code page, while script and logger paths are UTF-8.
inline std::string ScriptEnvironmentUtf8(const char *name) {
#ifdef _WIN32
    const std::string_view key(name);
    const wchar_t *value = _wgetenv(std::wstring(key.begin(), key.end()).c_str());
    if (!value)
        return {};
    const auto utf8 = std::filesystem::path(value).u8string();
    return std::string(reinterpret_cast<const char *>(utf8.data()), utf8.size());
#else
    const char *value = std::getenv(name);
    return value ? value : "";
#endif
}
