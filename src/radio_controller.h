#pragma once

#include "audio_engine.h"
#include "config.h"
#include "game_hook.h"
#include "playlist.h"

#include <atomic>
#include <string>

namespace cordsfm {

class RadioController {
public:
    explicit RadioController(std::wstring modDir);

    void Run(std::atomic<bool>& stopFlag);

private:
    void Reload();
    void TogglePower();
    void SwitchMode();
    void PlayCurrentMode();
    void NextTrack();
    void PrevTrack();
    void AdjustVolume(int delta);
    bool WasKeyJustPressed(int vk);

    std::wstring modDir_;
    RadioConfig config_;
    AudioEngine audio_;
    Playlist playlist_;
    GameStateAdapter game_;

    bool radioEnabled_ = false;
    bool prevKeyState_[256]{};
    std::atomic<bool> trackEndedPending_{false};
};

} // namespace cordsfm
