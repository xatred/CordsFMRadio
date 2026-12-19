#include "radio_controller.h"
#include "logger.h"
#include "stream_resolver.h"

#include <windows.h>
#include <string>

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

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string BasenameUtf8(const std::wstring& fullPath) {
    auto slash = fullPath.find_last_of(L"\\/");
    std::wstring name = (slash == std::wstring::npos) ? fullPath : fullPath.substr(slash + 1);
    return WideToUtf8(name);
}

} // namespace

RadioController::RadioController(std::wstring modDir)
    : modDir_(std::move(modDir)) {}

bool RadioController::WasKeyJustPressed(int vk) {
    if (vk <= 0 || vk >= 256) return false;
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool pressed = down && !prevKeyState_[vk];
    prevKeyState_[vk] = down;
    return pressed;
}

void RadioController::Reload() {
    config_ = LoadConfig(modDir_);
    audio_.SetVolume(config_.volume);
    playlist_.ScanDirectory(config_.musicDir, config_.shuffle);

    if (config_.carOnlyMode && !game_.IsAvailable()) {
        LogWarn("CarOnlyMode=1 in INI, but no ViceHook/SDK adapter is linked; "
                "falling back to hotkey mode.");
    }

    LogInfo(std::string("Config loaded. Mode=") +
            (config_.mode == RadioMode::Stream ? "stream" : "mp3") +
            ", Volume=" + std::to_string(config_.volume) +
            ", StreamUrl=" + config_.streamUrl);
}

void RadioController::PlayCurrentMode() {
    if (config_.mode == RadioMode::Stream) {
        CordsLiveTrack live{};
        if (FetchCordsFmLive(config_.streamUrl, live)) {
            std::string label = config_.stationName;
            if (!live.title.empty()) {
                label += " - " + live.title;
            }
            game_.SetStationDisplayName(label);
            LogInfo("Playing cords.fm track: " + live.url);
            audio_.PlayUrl(Utf8ToWide(live.url));
            return;
        }

        std::string resolved = ResolveStreamUrl(config_.streamUrl);
        if (!resolved.empty()) {
            game_.SetStationDisplayName(config_.stationName);
            LogInfo("Playing stream: " + resolved);
            audio_.PlayUrl(Utf8ToWide(resolved));
            return;
        }

        if (!playlist_.Empty()) {
            LogWarn("Stream unreachable; falling back to local tracks in music folder.");
            std::wstring track = playlist_.Current();
            std::string name = BasenameUtf8(track);
            game_.SetStationDisplayName(config_.stationName + " - " + name);
            audio_.PlayUrl(track);
            return;
        }

        LogError("Stream unreachable and music folder is empty. "
                 "Run web-radio locally (http://127.0.0.1:3000) or drop MP3s into mods/CordsFMRadio/music/.");
    } else {
        if (playlist_.Empty()) {
            LogWarn("No MP3/audio files in " + WideToUtf8(config_.musicDir) +
                    ". Drop tracks there and press F9.");
            return;
        }
        std::wstring track = playlist_.Current();
        std::string name = BasenameUtf8(track);
        game_.SetStationDisplayName(config_.stationName + " - " + name);
        LogInfo("Playing local track [" + std::to_string(playlist_.CurrentIndex() + 1) +
                "/" + std::to_string(playlist_.Size()) + "]: " + name);
        audio_.PlayUrl(track);
    }
}

void RadioController::TogglePower() {
    radioEnabled_ = !radioEnabled_;
    if (radioEnabled_) {
        LogInfo("CordsFM Radio: ON");
        PlayCurrentMode();
        game_.SetVanillaRadioMuted(true);
    } else {
        LogInfo("CordsFM Radio: OFF");
        audio_.Stop();
        game_.SetVanillaRadioMuted(false);
    }
}

void RadioController::SwitchMode() {
    config_.mode = (config_.mode == RadioMode::Stream) ? RadioMode::LocalMp3 : RadioMode::Stream;
    LogInfo(std::string("Switched mode -> ") +
            (config_.mode == RadioMode::Stream ? "CordsFM Stream" : "Local MP3"));
    if (radioEnabled_) {
        PlayCurrentMode();
    }
}

void RadioController::NextTrack() {
    if (config_.mode != RadioMode::LocalMp3 || playlist_.Empty()) return;
    std::wstring track = playlist_.Next();
    LogInfo("Next track [" + std::to_string(playlist_.CurrentIndex() + 1) +
            "/" + std::to_string(playlist_.Size()) + "]: " + BasenameUtf8(track));
    if (radioEnabled_) {
        audio_.PlayUrl(track);
    }
}

void RadioController::PrevTrack() {
    if (config_.mode != RadioMode::LocalMp3 || playlist_.Empty()) return;
    std::wstring track = playlist_.Prev();
    LogInfo("Prev track [" + std::to_string(playlist_.CurrentIndex() + 1) +
            "/" + std::to_string(playlist_.Size()) + "]: " + BasenameUtf8(track));
    if (radioEnabled_) {
        audio_.PlayUrl(track);
    }
}

void RadioController::AdjustVolume(int delta) {
    int next = audio_.Volume() + delta;
    audio_.SetVolume(next);
    LogInfo("Volume: " + std::to_string(audio_.Volume()) + "%");
}

void RadioController::Run(std::atomic<bool>& stopFlag) {
    if (!audio_.Initialize()) {
        LogError("Audio engine failed to initialize. CordsFMRadio disabled.");
        return;
    }

    audio_.SetOnTrackEnded([this]() {
        trackEndedPending_.store(true);
    });

    Reload();

    if (config_.wheelMode) {
        game_.Initialize(config_.stationName, config_.iconSlot);
    }

    LogInfo("Hotkeys: F7=On/Off | F8=Stream/MP3 | F9=Reload | PgDn/PgUp=Next/Prev | Num+/Num-=Vol");

    if (config_.autoStart && !config_.wheelMode) {
        radioEnabled_ = true;
        PlayCurrentMode();
    }

    ULONGLONG lastInjectAttemptMs = 0;
    bool wheelWasSelected = false;

    while (!stopFlag.load()) {
        if (config_.wheelMode && !game_.IsAvailable()) {
            ULONGLONG now = GetTickCount64();
            if (now - lastInjectAttemptMs >= 2000) {
                lastInjectAttemptMs = now;
                game_.TryInjectWheel();
            }
        }

        if (config_.wheelMode && game_.IsAvailable()) {
            bool selected = game_.IsCordsFmSelected();
            if (selected && !wheelWasSelected) {
                wheelWasSelected = true;
                radioEnabled_ = true;
                LogInfo("Wheel tuned to " + config_.stationName + " -> starting playback.");
                PlayCurrentMode();
            } else if (!selected && wheelWasSelected) {
                wheelWasSelected = false;
                radioEnabled_ = false;
                LogInfo("Wheel switched away from " + config_.stationName + " -> stopping playback.");
                audio_.Stop();
                game_.SetStationDisplayName(config_.stationName);
            }
        }

        if (WasKeyJustPressed(config_.toggleKey)) {
            TogglePower();
        }
        if (WasKeyJustPressed(config_.switchModeKey)) {
            SwitchMode();
        }
        if (WasKeyJustPressed(config_.reloadKey)) {
            LogInfo("Reloading config and music folder...");
            bool wasOn = radioEnabled_;
            Reload();
            if (wasOn) PlayCurrentMode();
        }
        if (WasKeyJustPressed(config_.nextTrackKey)) {
            NextTrack();
        }
        if (WasKeyJustPressed(config_.prevTrackKey)) {
            PrevTrack();
        }
        if (WasKeyJustPressed(config_.volumeUpKey)) {
            AdjustVolume(+5);
        }
        if (WasKeyJustPressed(config_.volumeDownKey)) {
            AdjustVolume(-5);
        }

        if (trackEndedPending_.exchange(false)) {
            if (radioEnabled_ && config_.mode == RadioMode::LocalMp3 && config_.autoNext) {
                NextTrack();
            } else if (radioEnabled_ && config_.mode == RadioMode::Stream) {
                LogWarn("Stream ended; reconnecting in 1s...");
                Sleep(1000);
                if (!stopFlag.load() && radioEnabled_) {
                    PlayCurrentMode();
                }
            }
        }

        Sleep(30);
    }

    audio_.Stop();
    audio_.Shutdown();
    LogInfo("CordsFMRadio stopped cleanly.");
}

} // namespace cordsfm
