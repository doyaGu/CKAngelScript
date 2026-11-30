#include "Logger.h"

#include <ctime>
#include <filesystem>
#include <string_view>

namespace {

std::filesystem::path PathFromUtf8(const char *utf8) {
    if (!utf8 || utf8[0] == '\0') {
        return {};
    }
    const auto *begin = reinterpret_cast<const char8_t *>(utf8);
    return std::filesystem::path(std::u8string_view(begin, std::char_traits<char>::length(utf8)));
}

std::string PathToUtf8(const std::filesystem::path &path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

} // namespace

struct LogInfo {
    va_list ap;
    const char *format;
    struct tm *time;
    void *userdata;
    LogLevel level;

    static void Init(LogInfo &info, void *userdata) {
        if (!info.time) {
            time_t t = std::time(nullptr);
            info.time = localtime(&t);
        }
        info.userdata = userdata;
    }
};

static const char *g_LevelStrings[6] = {
    "TRACE", "DEBUG", "INFO", "WARN", "ERROR", "FATAL"
};

static void FileCallback(LogInfo &info) {
    char buf[64];
    buf[strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", info.time)] = '\0';
    FILE *fp = (FILE *) info.userdata;
    fprintf(fp, "%s [%s]: ", buf, g_LevelStrings[info.level]);
    vfprintf(fp, info.format, info.ap);
    fprintf(fp, "\n");
    fflush(fp);
}

std::string Logger::ResolvePath(const char *envOverride,
                                const char *baseDir,
                                const char *defaultFilename) {
    if (envOverride && envOverride[0] != '\0') {
        return std::string(envOverride);
    }

    const char *leaf = (defaultFilename && defaultFilename[0] != '\0') ? defaultFilename : "AngelScript.log";
    if (baseDir && baseDir[0] != '\0') {
        return PathToUtf8(PathFromUtf8(baseDir) / PathFromUtf8(leaf));
    }

    return std::string(leaf);
}

bool Logger::Init(const char *filename, LogLevel level) {
    if (!filename || filename[0] == '\0')
        return false;

    if (m_File) {
        fclose(m_File);
        m_File = nullptr;
    }

    const std::filesystem::path logPath = PathFromUtf8(filename);
    if (logPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(logPath.parent_path(), ec);
    }

#ifdef _WIN32
    FILE *fp = _wfopen(logPath.c_str(), L"w");
#else
    FILE *fp = fopen(logPath.c_str(), "w");
#endif
    if (!fp)
        return false;

    m_File = fp;
    m_Level = level;
    return true;
}

Logger &Logger::Get() {
    static Logger instance;
    return instance;
}

Logger::~Logger() {
    if (m_File) {
        fclose(m_File);
        m_File = nullptr;
    }
}

void Logger::Log(LogLevel level, const char *format, va_list args) {
    if (m_File && level >= m_Level && level < LOG_LEVEL_OFF) {
        LogInfo info = {{}, format, nullptr, nullptr, level};
        va_copy(info.ap, args);
        LogInfo::Init(info, m_File);
        FileCallback(info);
        va_end(info.ap);
    }
}

Logger::Logger() : m_Level(LOG_LEVEL_TRACE), m_File(nullptr) {}
