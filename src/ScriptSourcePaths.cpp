#include "ScriptSourcePaths.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>

namespace ScriptSourcePaths {

namespace {

bool IsBuilderAbsolutePath(const std::string &path) {
    return !path.empty() &&
           (path[0] == '/' || path[0] == '\\' || path.find(':') != std::string::npos);
}

bool IsPackageRelativeInclude(const std::string &path) {
    return !path.empty() &&
           !IsBuilderAbsolutePath(path) &&
           path[0] != '.';
}

std::string GenericPathUtf8(const std::filesystem::path &path) {
    const auto utf8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char *>(utf8.data()), utf8.size());
}

bool IsRegularFile(const std::filesystem::path &path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

bool EqualsIgnoreCase(const std::string &left, const char *right) {
    if (!right || left.size() != std::strlen(right)) {
        return false;
    }
    for (size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

std::string MakeBuilderAbsolutePath(std::string path) {
    if (!IsBuilderAbsolutePath(path)) {
        std::error_code ec;
        std::filesystem::path currentPath = std::filesystem::current_path(ec);
        if (!ec) {
            path = GenericPathUtf8(currentPath / std::filesystem::u8path(path));
        }
    }

    std::replace(path.begin(), path.end(), '\\', '/');

    size_t pos = 0;
    while ((pos = path.find("/./", pos)) != std::string::npos) {
        path.erase(pos + 1, 2);
    }

    while ((pos = path.find("/../")) != std::string::npos) {
        const size_t parent = path.rfind('/', pos - 1);
        if (parent == std::string::npos) {
            break;
        }
        path.erase(parent, pos + 3 - parent);
    }

    return path;
}

std::string ResolveAncestorIncludeName(const std::string &includeName,
                                       const char *from,
                                       const char *packageRoot) {
    if (!IsPackageRelativeInclude(includeName) || !packageRoot || packageRoot[0] == '\0') {
        return std::string();
    }

    std::string base = from ? from : "";
    std::replace(base.begin(), base.end(), '\\', '/');
    std::filesystem::path basePath = std::filesystem::u8path(base);
    if (!IsBuilderAbsolutePath(base)) {
        std::error_code ec;
        const std::filesystem::path currentPath = std::filesystem::current_path(ec);
        if (!ec) {
            basePath = currentPath / basePath;
        }
    }

    std::filesystem::path directory = basePath.has_filename() ? basePath.parent_path() : basePath;
    const std::string normalizedRoot = NormalizeSectionName(MakeBuilderAbsolutePath(packageRoot));
    std::string rootPrefix = normalizedRoot;
    if (!rootPrefix.empty() && rootPrefix.back() != '/') {
        rootPrefix.push_back('/');
    }
    const auto isInsidePackage = [&normalizedRoot, &rootPrefix](const std::filesystem::path &path) {
        const std::string normalizedPath = NormalizeSectionName(MakeBuilderAbsolutePath(GenericPathUtf8(path)));
        return normalizedPath == normalizedRoot ||
               (!rootPrefix.empty() && normalizedPath.compare(0, rootPrefix.size(), rootPrefix) == 0);
    };
    if (!isInsidePackage(directory)) {
        return std::string();
    }

    const std::filesystem::path includePath = std::filesystem::u8path(includeName);
    while (!directory.empty()) {
        const std::filesystem::path candidate = directory / includePath;
        if (IsRegularFile(candidate)) {
            return MakeBuilderAbsolutePath(GenericPathUtf8(candidate));
        }

        if (NormalizeSectionName(MakeBuilderAbsolutePath(GenericPathUtf8(directory))) == normalizedRoot) {
            break;
        }
        const std::filesystem::path parent = directory.parent_path();
        if (parent == directory) {
            break;
        }
        directory = parent;
    }
    return std::string();
}

} // namespace

std::string NormalizeSectionName(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');

    std::string prefix;
    size_t start = 0;
    if (path.size() >= 2 && path[1] == ':') {
        prefix = path.substr(0, 2);
        start = 2;
        if (start < path.size() && path[start] == '/') {
            ++start;
        }
    } else if (!path.empty() && path[0] == '/') {
        prefix = "/";
        start = 1;
    }

    std::vector<std::string> parts;
    while (start <= path.size()) {
        const size_t end = path.find('/', start);
        const std::string part = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == ".") {
            // skip
        } else if (part == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else {
            parts.push_back(part);
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }

    std::string normalized = prefix;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (!normalized.empty() && normalized.back() != '/') {
            normalized.push_back('/');
        }
        normalized += parts[i];
    }
    if (normalized.empty()) {
        normalized = ".";
    }

#ifdef _WIN32
    std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
#endif
    return normalized;
}

std::string ResolveSnapshotIncludeName(const char *include, const char *from) {
    std::string includeName = include ? include : "";
    std::replace(includeName.begin(), includeName.end(), '\\', '/');
    const bool includeAbsolute = !includeName.empty() &&
                                 (includeName[0] == '/' ||
                                  (includeName.size() >= 2 && includeName[1] == ':'));
    if (includeAbsolute) {
        return NormalizeSectionName(includeName);
    }

    std::string base = from ? from : "";
    std::replace(base.begin(), base.end(), '\\', '/');
    const size_t slash = base.find_last_of('/');
    if (slash != std::string::npos) {
        includeName = base.substr(0, slash + 1) + includeName;
    }
    return NormalizeSectionName(includeName);
}

std::string DetectPackageRoot(const char *from) {
    if (!from || from[0] == '\0') {
        return std::string();
    }

    const auto sourcePath = std::filesystem::u8path(MakeBuilderAbsolutePath(from));
    std::filesystem::path directory = sourcePath.has_filename() ? sourcePath.parent_path() : sourcePath;
    while (!directory.empty()) {
        if (EqualsIgnoreCase(GenericPathUtf8(directory.filename()), "Scripts")) {
            return MakeBuilderAbsolutePath(GenericPathUtf8(directory.parent_path()));
        }
        const std::filesystem::path parent = directory.parent_path();
        if (parent == directory) {
            break;
        }
        directory = parent;
    }
    return std::string();
}

std::string ResolveFileIncludeName(const char *include, const char *from, const char *packageRoot) {
    std::string includeName = include ? include : "";
    std::replace(includeName.begin(), includeName.end(), '\\', '/');

    if (!IsBuilderAbsolutePath(includeName)) {
        std::string base = from ? from : "";
        std::replace(base.begin(), base.end(), '\\', '/');
        const size_t slash = base.find_last_of('/');
        if (slash != std::string::npos) {
            const std::string relativeName = base.substr(0, slash + 1) + includeName;
            const std::string resolvedRelativeName = MakeBuilderAbsolutePath(relativeName);
            if (IsRegularFile(std::filesystem::u8path(resolvedRelativeName))) {
                return resolvedRelativeName;
            }

            const std::string ancestorName = ResolveAncestorIncludeName(includeName, from, packageRoot);
            return ancestorName.empty() ? resolvedRelativeName : ancestorName;
        }
    }

    return MakeBuilderAbsolutePath(includeName);
}

} // namespace ScriptSourcePaths
