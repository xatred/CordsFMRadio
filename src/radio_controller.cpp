#include "radio_controller.h"
#include "distance_tracker.h"
#include "logger.h"
#include "stream_resolver.h"

#include <windows.h>
#include <algorithm>
#include <string>
#include <thread>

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
    streamModeActive_.store(config_.mode == RadioMode::Stream);
    {
        std::lock_guard<std::mutex> lock(liveMutex_);
        configStreamUrl_ = config_.streamUrl;
    }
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

void RadioController::ApplyLiveTrack(const std::string& url, const std::string& title,
                                     const std::string& artist, double offsetSec) {
    double effectiveOffset = offsetSec;
    {
        std::lock_guard<std::mutex> lock(liveMutex_);
        // If the API returned 0s for the exact same track we already started,
        // keep continuous broadcast time instead of restarting from 0:00!
        if (effectiveOffset < 1.0 && url == lastTrackUrl_ && lastTrackStartMs_ > 0) {
            double elapsed = static_cast<double>(GetTickCount64() - lastTrackStartMs_) / 1000.0;
            effectiveOffset = lastTrackStartOffsetSec_ + elapsed;
        } else {
            lastTrackUrl_ = url;
            lastTrackStartMs_ = GetTickCount64();
            lastTrackStartOffsetSec_ = effectiveOffset;
        }
        currentStreamUrl_ = url;
    }
    std::string label = config_.stationName;
    if (!title.empty()) {
        label += "~n~" + title;
    }
    if (!artist.empty()) {
        label += "~n~" + artist;
    }
    game_.SetStationDisplayName(label);
    LogInfo("Playing cords.fm track: " +
            (artist.empty() ? "" : artist + " - ") +
            (title.empty() ? url : title) +
            " @" + std::to_string(static_cast<int>(effectiveOffset)) + "s (" + url + ")");
    audio_.PlayUrl(Utf8ToWide(url), effectiveOffset);
}

void RadioController::PlayCurrentMode() {
    if (config_.mode == RadioMode::Stream) {
        CordsLiveTrack live{};
        if (FetchCordsFmLive(config_.streamUrl, live)) {
            ApplyLiveTrack(live.url, live.title, live.artist, live.offsetSec);
            return;
        }

        std::string resolved = ResolveStreamUrl(config_.streamUrl);
        if (!resolved.empty()) {
            {
                std::lock_guard<std::mutex> lock(liveMutex_);
                currentStreamUrl_ = resolved;
            }
            game_.SetStationDisplayName(config_.stationName);
            LogInfo("Playing stream: " + resolved);
            audio_.PlayUrl(Utf8ToWide(resolved));
            return;
        }

        if (!playlist_.Empty()) {
            LogWarn("Stream unreachable; falling back to local tracks in music folder.");
            std::wstring track = playlist_.Current();
            std::string name = BasenameUtf8(track);
            game_.SetStationDisplayName(config_.stationName + "~n~" + name);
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
        game_.SetStationDisplayName(config_.stationName + "~n~" + name);
        LogInfo("Playing local track [" + std::to_string(playlist_.CurrentIndex() + 1) +
                "/" + std::to_string(playlist_.Size()) + "]: " + name);
        audio_.PlayUrl(track);
    }
}

void RadioController::TogglePower() {
    bool next = !radioEnabled_.load();
    radioEnabled_.store(next);
    if (next) {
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
    streamModeActive_.store(config_.mode == RadioMode::Stream);
    LogInfo(std::string("Switched mode -> ") +
            (config_.mode == RadioMode::Stream ? "CordsFM Stream" : "Local MP3"));
    if (radioEnabled_.load()) {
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
    bool wasOutsideCar = false;
    ULONGLONG exitedCarAtMs = 0;
    ULONGLONG offPendingSinceMs = 0;

    // Lower priority so VODKA / GTA 6 render and game threads always win the CPU.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    // Background /api/live poller: zero impact on game thread or hotkeys.
    std::thread livePoller([this, &stopFlag]() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        while (!stopFlag.load()) {
            // Sleep ~12s in small slices so exit is instantaneous & zero lag.
            for (int i = 0; i < 60 && !stopFlag.load(); ++i) {
                Sleep(200);
            }
            if (stopFlag.load()) break;
            if (!radioEnabled_.load() || !streamModeActive_.load()) continue;

            std::string urlSnapshot;
            std::string curSnapshot;
            {
                std::lock_guard<std::mutex> lock(liveMutex_);
                urlSnapshot = configStreamUrl_;
                curSnapshot = currentStreamUrl_;
            }
            if (urlSnapshot.empty() || curSnapshot.empty()) continue;

            CordsLiveTrack live{};
            if (!FetchCordsFmLive(urlSnapshot, live) || live.url.empty()) continue;
            if (live.url != curSnapshot && radioEnabled_.load() && streamModeActive_.load()) {
                std::lock_guard<std::mutex> lock(liveMutex_);
                if (live.url != currentStreamUrl_) {
                    pendingLive_.valid = true;
                    pendingLive_.url = std::move(live.url);
                    pendingLive_.title = std::move(live.title);
                    pendingLive_.artist = std::move(live.artist);
                    pendingLive_.offsetSec = live.offsetSec;
                }
            }
        }
    });

    while (!stopFlag.load()) {
        if (config_.wheelMode && !game_.IsAvailable()) {
            ULONGLONG now = GetTickCount64();
            if (now - lastInjectAttemptMs >= 2000) {
                lastInjectAttemptMs = now;
                game_.TryInjectWheel();
            }
        }

        if (config_.wheelMode && game_.IsAvailable()) {
            WheelRadioState state = game_.GetWheelRadioState();
            ULONGLONG now = GetTickCount64();

            if (state == WheelRadioState::CordsFmActive) {
                offPendingSinceMs = 0;
                audio_.SetFadeMultiplier(1.0f);
                if (!wheelWasSelected) {
                    wheelWasSelected = true;
                    wasOutsideCar = false;
                    radioEnabled_.store(true);
                    audio_.SetMuffled(false);
                    LogInfo("Wheel tuned to " + config_.stationName + " -> starting playback.");
                    PlayCurrentMode();
                } else if (wasOutsideCar) {
                    wasOutsideCar = false;
                    audio_.SetMuffled(false);
                    LogInfo("Back inside car -> clear in-car audio (continuous).");
                }
            } else if (state == WheelRadioState::ExitedCar && wheelWasSelected && config_.muffleWhenOutside) {
                offPendingSinceMs = 0;
                if (!wasOutsideCar) {
                    wasOutsideCar = true;
                    exitedCarAtMs = now;
                    audio_.SetMuffled(true);
                    LogInfo(DistanceTracker::HasDistance()
                        ? "Exited car -> muffled closed-door audio (real 3D distance)."
                        : "Exited car -> muffled closed-door audio (fades over 15s fallback).");
                }
                if (DistanceTracker::HasDistance()) {
                    // Real 3D distance fade: 0..3m = full muffled, 3..25m = smooth fade to 0%,
                    // walking back near the car brings sound right back!
                    const float dist = DistanceTracker::DistanceMeters();
                    float fade = 1.0f;
                    if (dist > 3.0f) {
                        const float t = std::clamp((dist - 3.0f) / 22.0f, 0.0f, 1.0f);
                        fade = (1.0f - t) * (1.0f - t);
                    }
                    audio_.SetFadeMultiplier(fade);
                } else {
                    // Fallback when loaded standalone without VISE.
                    double secsOut = static_cast<double>(now - exitedCarAtMs) / 1000.0;
                    float fade = 1.0f;
                    if (secsOut > 3.0) {
                        fade = static_cast<float>(std::max(0.0, 1.0 - (secsOut - 3.0) / 12.0));
                    }
                    audio_.SetFadeMultiplier(fade);
                }
            } else if (wheelWasSelected) {
                // 400ms debounce so GTA 6's 1-frame (cur=cordsFM, radioOn=0) glitch
                // when re-entering a car never restarts the track!
                if (offPendingSinceMs == 0) {
                    offPendingSinceMs = now;
                } else if (now - offPendingSinceMs >= 400) {
                    offPendingSinceMs = 0;
                    wheelWasSelected = false;
                    wasOutsideCar = false;
                    radioEnabled_.store(false);
                    audio_.SetMuffled(false);
                    audio_.SetFadeMultiplier(1.0f);
                    LogInfo("Wheel switched away / Radio OFF -> stopping playback.");
                    audio_.Stop();
                    game_.SetStationDisplayName(config_.stationName);
                }
            }
        }

        // Apply live track change detected by background poller (non-blocking).
        PendingLiveUpdate update{};
        {
            std::lock_guard<std::mutex> lock(liveMutex_);
            if (pendingLive_.valid) {
                update = std::move(pendingLive_);
                pendingLive_ = {};
            }
        }
        if (update.valid && radioEnabled_.load() && streamModeActive_.load()) {
            LogInfo("Live track changed on site -> switching in game.");
            ApplyLiveTrack(update.url, update.title, update.artist, update.offsetSec);
        }

        if (config_.toggleKey > 0 && WasKeyJustPressed(config_.toggleKey)) {
            TogglePower();
        }
        if (config_.switchModeKey > 0 && WasKeyJustPressed(config_.switchModeKey)) {
            SwitchMode();
        }
        if (config_.reloadKey > 0 && WasKeyJustPressed(config_.reloadKey)) {
            LogInfo("Reloading config and music folder...");
            RadioMode prevMode = config_.mode;
            std::string prevUrl = config_.streamUrl;
            Reload();
            if (radioEnabled_ && (prevMode != config_.mode || prevUrl != config_.streamUrl)) {
                PlayCurrentMode();
            }
        }
        if (config_.nextTrackKey > 0 && WasKeyJustPressed(config_.nextTrackKey)) {
            NextTrack();
        }
        if (config_.prevTrackKey > 0 && WasKeyJustPressed(config_.prevTrackKey)) {
            PrevTrack();
        }
        if (config_.volumeUpKey > 0 && WasKeyJustPressed(config_.volumeUpKey)) {
            AdjustVolume(+5);
        }
        if (config_.volumeDownKey > 0 && WasKeyJustPressed(config_.volumeDownKey)) {
            AdjustVolume(-5);
        }

        if (trackEndedPending_.exchange(false)) {
            if (radioEnabled_.load() && config_.mode == RadioMode::LocalMp3 && config_.autoNext) {
                NextTrack();
            } else if (radioEnabled_.load() && config_.mode == RadioMode::Stream) {
                LogWarn("Stream ended; checking next live track...");
                {
                    std::lock_guard<std::mutex> lock(liveMutex_);
                    lastTrackStartMs_ = 0;
                    lastTrackStartOffsetSec_ = 0.0;
                    lastTrackUrl_.clear();
                }
                Sleep(300);
                if (!stopFlag.load() && radioEnabled_.load()) {
                    PlayCurrentMode();
                }
            }
        }

        Sleep(120);
    }

    if (livePoller.joinable()) {
        livePoller.join();
    }
    audio_.Stop();
    audio_.Shutdown();
    LogInfo("CordsFMRadio stopped cleanly.");
}

} // namespace cordsfm
