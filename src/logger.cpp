#include "logger.h"

#include <windows.h>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace cordsfm {

namespace {
std::mutex g_logMutex;
FILE* g_logFile = nullptr;

void WriteLine(const char* level, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char header[64];
    std::snprintf(header, sizeof(header),
        "[%02u:%02u:%02u.%03u] [CordsFMRadio] [%s] ",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level);

    std::string line = header + msg + "\n";
    OutputDebugStringA(line.c_str());

    if (g_logFile) {
        std::fputs(line.c_str(), g_logFile);
        if (level[0] != 'I') { // flush immediately only for WARN/ERROR
            std::fflush(g_logFile);
        }
    }
}
} // namespace

void LogInit(const std::wstring& modDir) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) return;

    std::wstring path = modDir + L"\\CordsFMRadio.log";
    g_logFile = _wfopen(path.c_str(), L"w");
}

void LogShutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) {
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void LogInfo(const std::string& msg)  { WriteLine("INFO",  msg); }
void LogWarn(const std::string& msg)  { WriteLine("WARN",  msg); }
void LogError(const std::string& msg) { WriteLine("ERROR", msg); }

} // namespace cordsfm
