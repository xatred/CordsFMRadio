#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace cordsfm {

// Cross-platform audio engine built on miniaudio:
//   - Local files: .mp3, .wav, .flac (pure C decoding, no mfplay.dll)
//   - HTTP/HTTPS streams: WinHTTP reader thread -> miniaudio MP3/WAV/FLAC decoder
// Works natively on Windows 10/11 AND under Wine/Proton on Linux.
class AudioEngine {
public:
    using EndCallback = std::function<void()>;

    AudioEngine();
    ~AudioEngine();

    bool Initialize();
    void Shutdown();

    void SetOnTrackEnded(EndCallback cb);
    bool PlayUrl(const std::wstring& urlOrPath, double startOffsetSec = 0.0);
    void Stop();
    void Pause();
    void Resume();
    void SetVolume(int percent); // 0..100
    int Volume() const { return volume_.load(); }
    bool IsPlaying() const { return playing_.load(); }
    bool IsMuted() const { return muted_.load(); }
    void SetMuted(bool muted);
    bool IsMuffled() const { return muffled_.load(); }
    void SetMuffled(bool muffled);
    // Extra attenuation factor 0.0..1.0 (used to fade out as you walk away from the car).
    void SetFadeMultiplier(float mult);
    void NotifyEnded();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    mutable std::mutex mutex_;
    EndCallback onEnded_;
    std::atomic<int> volume_{65};
    std::atomic<bool> playing_{false};
    std::atomic<bool> muted_{false};
    std::atomic<bool> muffled_{false};
    std::atomic<float> fadeMult_{1.0f};
};

} // namespace cordsfm
