#pragma once

#include "audio_engine.h"
#include "config.h"
#include "game_hook.h"
#include "playlist.h"

#include <atomic>
#include <mutex>
#include <string>

namespace cordsfm {

struct PendingLiveUpdate {
    bool valid = false;
    std::string url;
    std::string title;
    std::string artist;
    double offsetSec = 0.0;
};

class RadioController {
public:
    explicit RadioController(std::wstring modDir);

    void Run(std::atomic<bool>& stopFlag);

private:
    void Reload();
    void TogglePower();
    void SwitchMode();
    void PlayCurrentMode();
    void ApplyLiveTrack(const std::string& url, const std::string& title, const std::string& artist, double offsetSec);
    void NextTrack();
    void PrevTrack();
    void AdjustVolume(int delta);
    bool WasKeyJustPressed(int vk);

    std::wstring modDir_;
    RadioConfig config_;
    AudioEngine audio_;
    Playlist playlist_;
    GameStateAdapter game_;

    std::atomic<bool> radioEnabled_{false};
    std::atomic<bool> streamModeActive_{true};
    bool prevKeyState_[256]{};
    std::atomic<bool> trackEndedPending_{false};

    std::mutex liveMutex_;
    std::string currentStreamUrl_;
    std::string lastTrackUrl_;
    unsigned long long lastTrackStartMs_ = 0;
    double lastTrackStartOffsetSec_ = 0.0;
    std::string configStreamUrl_;
    PendingLiveUpdate pendingLive_;
};

} // namespace cordsfm
