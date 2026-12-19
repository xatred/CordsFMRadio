#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "audio_engine.h"
#include "logger.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace cordsfm {

namespace {

constexpr size_t kMaxTrackBytes = 32 * 1024 * 1024; // 32 MiB cap

bool IsHttpUrl(const std::wstring& s) {
    return s.rfind(L"http://", 0) == 0 || s.rfind(L"https://", 0) == 0;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

bool DownloadHttpBytes(const std::wstring& url, std::vector<uint8_t>& outBytes) {
    outBytes.clear();

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;

    if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
        LogError("WinHttpCrackUrl failed for URL: " + WideToUtf8(url));
        return false;
    }

    HINTERNET hSession = WinHttpOpen(L"CordsFMRadio/2.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;

    DWORD tlsProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    tlsProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsProtocols, sizeof(tlsProtocols));
    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 15000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = hConnect
        ? WinHttpOpenRequest(hConnect, L"GET", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)
        : nullptr;

    bool ok = false;
    if (hRequest &&
        WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {

        DWORD statusCode = 0;
        DWORD scSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize, WINHTTP_NO_HEADER_INDEX);

        if (statusCode == 200) {
            uint8_t chunk[16384];
            DWORD avail = 0;
            while (outBytes.size() < kMaxTrackBytes &&
                   WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
                DWORD read = 0;
                if (!WinHttpReadData(hRequest, chunk, toRead, &read) || read == 0) break;
                outBytes.insert(outBytes.end(), chunk, chunk + read);
            }
            ok = !outBytes.empty();
        } else {
            LogError("HTTP " + std::to_string(statusCode) + " downloading track: " + WideToUtf8(url));
        }
    } else {
        DWORD err = GetLastError();
        LogError("Failed to download HTTP track: " + WideToUtf8(url) +
                 " (WinHTTP GetLastError=" + std::to_string(err) + ")");
    }

    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

} // namespace

struct AudioEngine::Impl {
    ma_engine engine{};
    bool engineInit = false;

    ma_sound fileSound{};
    bool fileSoundInit = false;

    // Memory-backed HTTP track playback with exact seeking (live radio sync).
    std::wstring cachedUrl;
    std::vector<uint8_t> cachedBytes;
    ma_decoder memDecoder{};
    bool memDecoderInit = false;
    ma_device memDevice{};
    bool memDeviceInit = false;

    AudioEngine* owner = nullptr;
    std::atomic<bool> endNotified{false};

    // Smooth closed-car-door low-pass filter state (stereo, updated in audio thread).
    float lpfStateL = 0.0f;
    float lpfStateR = 0.0f;
    float muffleMix = 0.0f; // 0.0 = crisp in-car, 1.0 = muffled outside car

    void ApplyVolume() {
        float baseVol = owner->muted_.load() ? 0.0f : static_cast<float>(owner->volume_.load()) / 100.0f;
        if (engineInit) {
            float fileVol = owner->muffled_.load() ? (baseVol * 0.35f) : baseVol;
            ma_engine_set_volume(&engine, fileVol);
        }
        if (memDeviceInit) {
            // MemDataCallback applies the smooth muffle gain ramp itself.
            ma_device_set_master_volume(&memDevice, baseVol);
        }
    }

    void CleanupPlayback() {
        if (fileSoundInit) {
            ma_sound_uninit(&fileSound);
            fileSoundInit = false;
        }
        if (memDeviceInit) {
            ma_device_uninit(&memDevice);
            memDeviceInit = false;
        }
        if (memDecoderInit) {
            ma_decoder_uninit(&memDecoder);
            memDecoderInit = false;
        }
        endNotified.store(false);
    }

    static void MemDataCallback(ma_device* pDevice, void* pOutput, const void*, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(pDevice->pUserData);
        if (!self || !self->memDecoderInit) return;

        ma_uint64 framesRead = 0;
        ma_result r = ma_decoder_read_pcm_frames(&self->memDecoder, pOutput, frameCount, &framesRead);
        if (framesRead < frameCount) {
            size_t frameSize = ma_get_bytes_per_frame(pDevice->playback.format, pDevice->playback.channels);
            auto* out = static_cast<uint8_t*>(pOutput);
            std::memset(out + framesRead * frameSize, 0, (frameCount - framesRead) * frameSize);
        }

        // Apply smooth closed-car-door low-pass filter (~600 Hz) and volume attenuation.
        if (self->owner && framesRead > 0 &&
            pDevice->playback.format == ma_format_f32 &&
            pDevice->playback.channels == 2) {
            const float targetMix = self->owner->muffled_.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
            const float sr = static_cast<float>(pDevice->sampleRate > 0 ? pDevice->sampleRate : 44100);
            constexpr float kCutoffHz = 600.0f;
            const float alpha = 1.0f - std::exp(-2.0f * 3.14159265f * kCutoffHz / sr);
            const float rampStep = 1.0f / (sr * 0.12f); // ~120ms smooth transition

            float* samples = static_cast<float*>(pOutput);
            for (ma_uint64 i = 0; i < framesRead; ++i) {
                if (self->muffleMix < targetMix) {
                    self->muffleMix = std::min(targetMix, self->muffleMix + rampStep);
                } else if (self->muffleMix > targetMix) {
                    self->muffleMix = std::max(targetMix, self->muffleMix - rampStep);
                }

                float inL = samples[i * 2];
                float inR = samples[i * 2 + 1];
                self->lpfStateL += alpha * (inL - self->lpfStateL);
                self->lpfStateR += alpha * (inR - self->lpfStateR);

                if (self->muffleMix > 0.0001f) {
                    const float m = self->muffleMix;
                    const float fade = self->owner->fadeMult_.load(std::memory_order_relaxed);
                    const float gain = (1.0f - 0.55f * m) * fade;
                    samples[i * 2]     = (inL * (1.0f - m) + self->lpfStateL * m) * gain;
                    samples[i * 2 + 1] = (inR * (1.0f - m) + self->lpfStateR * m) * gain;
                } else {
                    const float fade = self->owner->fadeMult_.load(std::memory_order_relaxed);
                    if (fade < 0.999f) {
                        samples[i * 2]     *= fade;
                        samples[i * 2 + 1] *= fade;
                    }
                }
            }
        }

        if ((r == MA_AT_END || framesRead == 0) && !self->endNotified.exchange(true)) {
            if (self->owner) {
                self->owner->NotifyEnded();
            }
        }
    }

    static void FileEndCallback(void* pUserData, ma_sound*) {
        auto* self = static_cast<Impl*>(pUserData);
        if (self && self->owner) {
            self->owner->NotifyEnded();
        }
    }
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {
    impl_->owner = this;
}

AudioEngine::~AudioEngine() {
    Shutdown();
}

bool AudioEngine::Initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (impl_->engineInit) return true;

    ma_result res = ma_engine_init(nullptr, &impl_->engine);
    if (res != MA_SUCCESS) {
        LogError("miniaudio engine init failed (code=" + std::to_string(static_cast<int>(res)) + ").");
        return false;
    }

    impl_->engineInit = true;
    impl_->ApplyVolume();
    LogInfo("Audio engine initialized (miniaudio — Windows & Wine/Proton compatible).");
    return true;
}

void AudioEngine::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->CleanupPlayback();
    impl_->cachedUrl.clear();
    impl_->cachedBytes.clear();
    if (impl_->engineInit) {
        ma_engine_uninit(&impl_->engine);
        impl_->engineInit = false;
    }
    playing_.store(false);
}

void AudioEngine::SetOnTrackEnded(EndCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    onEnded_ = std::move(cb);
}

bool AudioEngine::PlayUrl(const std::wstring& urlOrPath, double startOffsetSec) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!impl_->engineInit) return false;

    impl_->CleanupPlayback();

    if (IsHttpUrl(urlOrPath)) {
        // Reuse cached track bytes when re-entering car on the same live track.
        if (impl_->cachedUrl != urlOrPath || impl_->cachedBytes.empty()) {
            std::vector<uint8_t> bytes;
            if (!DownloadHttpBytes(urlOrPath, bytes)) {
                return false;
            }
            impl_->cachedUrl = urlOrPath;
            impl_->cachedBytes = std::move(bytes);
        }

        ma_decoder_config decCfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
        ma_result dr = ma_decoder_init_memory(
            impl_->cachedBytes.data(),
            impl_->cachedBytes.size(),
            &decCfg,
            &impl_->memDecoder);
        if (dr != MA_SUCCESS) {
            LogError("Failed to decode HTTP audio (code=" + std::to_string(static_cast<int>(dr)) +
                     ", bytes=" + std::to_string(impl_->cachedBytes.size()) + ").");
            return false;
        }
        impl_->memDecoderInit = true;

        if (startOffsetSec > 0.5) {
            ma_uint64 totalFrames = 0;
            ma_decoder_get_length_in_pcm_frames(&impl_->memDecoder, &totalFrames);
            ma_uint64 targetFrame = static_cast<ma_uint64>(startOffsetSec * impl_->memDecoder.outputSampleRate);
            if (totalFrames > 0 && targetFrame >= totalFrames) {
                LogWarn("Requested seek (" + std::to_string(static_cast<int>(startOffsetSec)) +
                        "s) is past end of track; starting from 0s.");
            } else {
                ma_decoder_seek_to_pcm_frame(&impl_->memDecoder, targetFrame);
                LogInfo("Synced live position to " + std::to_string(static_cast<int>(startOffsetSec)) + "s.");
            }
        }

        ma_device_config devCfg = ma_device_config_init(ma_device_type_playback);
        devCfg.playback.format   = impl_->memDecoder.outputFormat;
        devCfg.playback.channels = impl_->memDecoder.outputChannels;
        devCfg.sampleRate        = impl_->memDecoder.outputSampleRate;
        devCfg.dataCallback      = Impl::MemDataCallback;
        devCfg.pUserData         = impl_.get();

        if (ma_device_init(nullptr, &devCfg, &impl_->memDevice) != MA_SUCCESS) {
            LogError("Failed to open playback device.");
            impl_->CleanupPlayback();
            return false;
        }
        impl_->memDeviceInit = true;
        impl_->ApplyVolume();

        if (ma_device_start(&impl_->memDevice) != MA_SUCCESS) {
            LogError("Failed to start playback device.");
            impl_->CleanupPlayback();
            return false;
        }

        playing_.store(true);
        return true;
    }

    // Local audio file
    ma_result sr = ma_sound_init_from_file_w(
        &impl_->engine,
        urlOrPath.c_str(),
        MA_SOUND_FLAG_STREAM,
        nullptr,
        nullptr,
        &impl_->fileSound);

    if (sr != MA_SUCCESS) {
        LogError("Failed to load local audio file: " + WideToUtf8(urlOrPath) +
                 " (code=" + std::to_string(static_cast<int>(sr)) + ").");
        return false;
    }

    impl_->fileSoundInit = true;
    if (startOffsetSec > 0.5) {
        ma_uint32 sr = ma_engine_get_sample_rate(&impl_->engine);
        ma_uint64 targetFrame = static_cast<ma_uint64>(startOffsetSec * (sr > 0 ? sr : 48000));
        ma_sound_seek_to_pcm_frame(&impl_->fileSound, targetFrame);
    }
    ma_sound_set_end_callback(&impl_->fileSound, Impl::FileEndCallback, impl_.get());
    impl_->ApplyVolume();
    ma_sound_start(&impl_->fileSound);
    playing_.store(true);
    return true;
}

void AudioEngine::Stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->CleanupPlayback();
    playing_.store(false);
}

void AudioEngine::Pause() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (impl_->fileSoundInit) {
        ma_sound_stop(&impl_->fileSound);
    }
    if (impl_->memDeviceInit) {
        ma_device_stop(&impl_->memDevice);
    }
    playing_.store(false);
}

void AudioEngine::Resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->ApplyVolume();
    if (impl_->fileSoundInit) {
        ma_sound_start(&impl_->fileSound);
        playing_.store(true);
    } else if (impl_->memDeviceInit) {
        ma_device_start(&impl_->memDevice);
        playing_.store(true);
    }
}

void AudioEngine::SetVolume(int percent) {
    int clamped = std::clamp(percent, 0, 100);
    volume_.store(clamped);
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->ApplyVolume();
}

void AudioEngine::SetMuted(bool muted) {
    muted_.store(muted);
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->ApplyVolume();
}

void AudioEngine::SetMuffled(bool muffled) {
    muffled_.store(muffled);
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->ApplyVolume();
}

void AudioEngine::SetFadeMultiplier(float mult) {
    float clamped = std::clamp(mult, 0.0f, 1.0f);
    fadeMult_.store(clamped, std::memory_order_relaxed);
}

void AudioEngine::NotifyEnded() {
    EndCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = onEnded_;
    }
    if (cb) cb();
}

} // namespace cordsfm
