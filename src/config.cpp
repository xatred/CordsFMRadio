#include "config.h"
#include "logger.h"

#include <windows.h>
#include <algorithm>
#include <cstdlib>

namespace cordsfm {

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    return out;
}

std::string ReadIniStr(const std::wstring& path, const wchar_t* section,
                       const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024]{};
    GetPrivateProfileStringW(section, key, def, buf, 1024, path.c_str());
    int len = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, out.data(), len, nullptr, nullptr);
    return out;
}

int ReadIniKey(const std::wstring& path, const wchar_t* section,
               const wchar_t* key, int def) {
    std::string raw = ReadIniStr(path, section, key, L"");
    if (raw.empty()) return def;
    char* end = nullptr;
    long val = std::strtol(raw.c_str(), &end, 0); // supports 0x.. and decimal
    if (end == raw.c_str()) return def;
    return static_cast<int>(val);
}

bool IsAbsolutePath(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    if (p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\') return true;
    return false;
}

} // namespace

RadioConfig LoadConfig(const std::wstring& modDir) {
    RadioConfig cfg;
    std::wstring iniPath = modDir + L"\\CordsFMRadio.ini";

    if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LogWarn("CordsFMRadio.ini not found beside the .asi; using built-in defaults.");
        cfg.musicDir = modDir + L"\\CordsFMRadio\\music";
        return cfg;
    }

    std::string mode = ReadIniStr(iniPath, L"Radio", L"Mode", L"stream");
    std::transform(mode.begin(), mode.end(), mode.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    cfg.mode = (mode == "mp3" || mode == "local") ? RadioMode::LocalMp3 : RadioMode::Stream;

    cfg.streamUrl = ReadIniStr(iniPath, L"Radio", L"StreamUrl", L"https://cordsfm.pages.dev/");
    cfg.stationName = ReadIniStr(iniPath, L"Radio", L"StationName", L"cordsFM");

    std::wstring rawMusicDir = Utf8ToWide(ReadIniStr(iniPath, L"Radio", L"MusicDir", L"CordsFMRadio\\music"));
    if (IsAbsolutePath(rawMusicDir)) {
        cfg.musicDir = rawMusicDir;
    } else {
        cfg.musicDir = modDir + L"\\" + rawMusicDir;
    }

    cfg.volume = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Radio", L"Volume", 65, iniPath.c_str())), 0, 100);
    cfg.iconSlot = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"Radio", L"IconSlot", 0, iniPath.c_str())), 0, 22);
    cfg.autoStart = GetPrivateProfileIntW(L"Radio", L"AutoStart", 0, iniPath.c_str()) != 0;
    cfg.shuffle = GetPrivateProfileIntW(L"Radio", L"Shuffle", 1, iniPath.c_str()) != 0;
    cfg.autoNext = GetPrivateProfileIntW(L"Radio", L"AutoNext", 1, iniPath.c_str()) != 0;
    cfg.wheelMode = GetPrivateProfileIntW(L"Radio", L"WheelMode", 1, iniPath.c_str()) != 0;
    cfg.muffleWhenOutside = GetPrivateProfileIntW(L"Radio", L"MuffleWhenOutside", 1, iniPath.c_str()) != 0;
    cfg.carOnlyMode = GetPrivateProfileIntW(L"Radio", L"CarOnlyMode", 0, iniPath.c_str()) != 0;

    cfg.toggleKey     = ReadIniKey(iniPath, L"Hotkeys", L"ToggleKey",     cfg.toggleKey);
    cfg.switchModeKey = ReadIniKey(iniPath, L"Hotkeys", L"SwitchModeKey", cfg.switchModeKey);
    cfg.reloadKey     = ReadIniKey(iniPath, L"Hotkeys", L"ReloadKey",     cfg.reloadKey);
    cfg.nextTrackKey  = ReadIniKey(iniPath, L"Hotkeys", L"NextTrackKey",  cfg.nextTrackKey);
    cfg.prevTrackKey  = ReadIniKey(iniPath, L"Hotkeys", L"PrevTrackKey",  cfg.prevTrackKey);
    cfg.volumeUpKey   = ReadIniKey(iniPath, L"Hotkeys", L"VolumeUpKey",   cfg.volumeUpKey);
    cfg.volumeDownKey = ReadIniKey(iniPath, L"Hotkeys", L"VolumeDownKey", cfg.volumeDownKey);

    return cfg;
}

} // namespace cordsfm
