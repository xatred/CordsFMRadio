#include "logger.h"
#include "radio_controller.h"

#include <windows.h>
#include <atomic>
#include <string>

namespace {

std::atomic<bool> g_stopFlag{false};
HANDLE g_workerThread = nullptr;
HMODULE g_module = nullptr;

std::wstring GetModuleDirectory(HMODULE hMod) {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(hMod, path, MAX_PATH);
    if (len == 0) return L".";
    std::wstring s(path, len);
    auto slash = s.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"." : s.substr(0, slash);
}

DWORD WINAPI WorkerThreadProc(LPVOID /*param*/) {
    std::wstring modDir = GetModuleDirectory(g_module);
    cordsfm::LogInit(modDir);
    cordsfm::LogInfo("CordsFMRadio.asi loaded into VODKA.");

    cordsfm::RadioController controller(modDir);
    controller.Run(g_stopFlag);

    cordsfm::LogShutdown();
    return 0;
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        g_module = hModule;
        DisableThreadLibraryCalls(hModule);
        g_stopFlag.store(false);
        g_workerThread = CreateThread(nullptr, 0, WorkerThreadProc, nullptr, 0, nullptr);
        break;
    case DLL_PROCESS_DETACH:
        g_stopFlag.store(true);
        // Only wait when unloaded dynamically (lpReserved == nullptr).
        // During process exit, OS cleans up threads; waiting would risk loader-lock deadlock.
        if (g_workerThread) {
            if (lpReserved == nullptr) {
                WaitForSingleObject(g_workerThread, 3000);
            }
            CloseHandle(g_workerThread);
            g_workerThread = nullptr;
        }
        break;
    default:
        break;
    }
    return TRUE;
}
