#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "audio_engine.h"
#include "logger.h"

#include <windows.h>
#include <winhttp.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace cordsfm {

namespace {

constexpr size_t kMaxTrackBytes = 32 * 1024 * 1024; // 32 MiB cap
constexpr unsigned kMfTargetRate = 44100;
constexpr unsigned kMfTargetChannels = 2;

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

std::wstring GuessExtensionFromBytesOrUrl(const std::vector<uint8_t>& bytes, const std::wstring& url) {
    if (bytes.size() >= 12 &&
        bytes[4] == 'f' && bytes[5] == 't' && bytes[6] == 'y' && bytes[7] == 'p') {
        return L".m4a";
    }
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "OggS", 4) == 0) {
        return L".ogg";
    }
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "fLaC", 4) == 0) {
        return L".flac";
    }
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "RIFF", 4) == 0) {
        return L".wav";
    }
    if (bytes.size() >= 4 &&
        bytes[0] == 0x1A && bytes[1] == 0x45 && bytes[2] == 0xDF && bytes[3] == 0xA3) {
        return L".webm";
    }
    auto dot = url.rfind(L'.');
    if (dot != std::wstring::npos && url.size() - dot <= 6) {
        return url.substr(dot);
    }
    return L".mp3";
}

// Universal fallback decoder via Windows Media Foundation (IMFSourceReader).
// Handles .m4a, .mp4 (incl. DASH), .aac, .ogg, .opus, .webm, .wma, and weird MP3s.
bool DecodeWithMediaFoundation(const std::vector<uint8_t>& bytes,
                               const std::wstring& urlHint,
                               std::vector<float>& outPcmF32,
                               unsigned& outRate,
                               unsigned& outChannels) {
    outPcmF32.clear();
    outRate = kMfTargetRate;
    outChannels = kMfTargetChannels;

    wchar_t tempDir[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempDir) == 0) return false;
    std::wstring ext = GuessExtensionFromBytesOrUrl(bytes, urlHint);
    std::wstring tempFile = std::wstring(tempDir) + L"cordsfm_active" + ext;

    FILE* fp = _wfopen(tempFile.c_str(), L"wb");
    if (!fp) return false;
    size_t written = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    if (written != bytes.size()) {
        DeleteFileW(tempFile.c_str());
        return false;
    }

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool comOwned = SUCCEEDED(comHr);

    HRESULT mfHr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(mfHr)) {
        if (comOwned) CoUninitialize();
        DeleteFileW(tempFile.c_str());
        return false;
    }

    IMFSourceReader* reader = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(tempFile.c_str(), nullptr, &reader);
    if (FAILED(hr) || !reader) {
        LogWarn("MFCreateSourceReaderFromURL failed (HRESULT=" +
                std::to_string(static_cast<long>(hr)) + ")");
        MFShutdown();
        if (comOwned) CoUninitialize();
        DeleteFileW(tempFile.c_str());
        return false;
    }

    IMFMediaType* partialType = nullptr;
    hr = MFCreateMediaType(&partialType);
    if (SUCCEEDED(hr) && partialType) {
        partialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        partialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        partialType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kMfTargetChannels);
        partialType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kMfTargetRate);
        hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                         nullptr, partialType);
        partialType->Release();
    }

    if (FAILED(hr)) {
        // Retry asking only for float PCM and adapt to whatever rate/channels MF gives us.
        IMFMediaType* fallbackType = nullptr;
        if (SUCCEEDED(MFCreateMediaType(&fallbackType)) && fallbackType) {
            fallbackType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            fallbackType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
            hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                             nullptr, fallbackType);
            fallbackType->Release();
        }
    }

    if (SUCCEEDED(hr)) {
        IMFMediaType* actualType = nullptr;
        if (SUCCEEDED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                                  &actualType)) && actualType) {
            UINT32 ch = 0, sr = 0;
            if (SUCCEEDED(actualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch > 0) outChannels = ch;
            if (SUCCEEDED(actualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr)) && sr > 0) outRate = sr;
            actualType->Release();
        }

        // Cap decoded float PCM at ~10 min stereo 44.1kHz (~210 MB) to stay memory-safe.
        // Pre-reserve ~4 min once to avoid repeated huge vector reallocations during gameplay.
        constexpr size_t kMaxSamples = 44100u * 2u * 600u;
        outPcmF32.reserve(std::min<size_t>(kMaxSamples, static_cast<size_t>(outRate) * outChannels * 240u));
        while (outPcmF32.size() < kMaxSamples) {
            DWORD flags = 0;
            IMFSample* sample = nullptr;
            hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                    0, nullptr, &flags, nullptr, &sample);
            if (FAILED(hr)) break;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (sample) sample->Release();
                break;
            }
            if (!sample) continue;

            IMFMediaBuffer* buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                BYTE* data = nullptr;
                DWORD curLen = 0;
                if (SUCCEEDED(buf->Lock(&data, nullptr, &curLen)) && data && curLen >= sizeof(float)) {
                    size_t floatCount = curLen / sizeof(float);
                    const float* f = reinterpret_cast<const float*>(data);
                    outPcmF32.insert(outPcmF32.end(), f, f + floatCount);
                    buf->Unlock();
                }
                buf->Release();
            }
            sample->Release();
        }
    }

    reader->Release();
    MFShutdown();
    if (comOwned) CoUninitialize();
    DeleteFileW(tempFile.c_str());

    return !outPcmF32.empty();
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
            outBytes.reserve(8 * 1024 * 1024); // single allocation for typical 3-8 MB MP3/M4A
            uint8_t chunk[65536];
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

    // Mode A: miniaudio decoder (MP3 / WAV / FLAC)
    ma_decoder memDecoder{};
    bool memDecoderInit = false;

    // Mode B: Media Foundation decoded PCM (M4A / MP4 / DASH / AAC / OGG / Opus / WebM / WMA)
    bool usingRawPcm = false;
    std::vector<float> pcmF32;
    size_t pcmFrameCursor = 0;
    size_t pcmTotalFrames = 0;
    unsigned pcmChannels = 2;
    unsigned pcmSampleRate = kMfTargetRate;

    ma_device memDevice{};
    bool memDeviceInit = false;

    AudioEngine* owner = nullptr;
    std::atomic<bool> endNotified{false};

    // Smooth closed-car-door low-pass filter state (stereo, updated in audio thread).
    float lpfStateL = 0.0f;
    float lpfStateR = 0.0f;
    float muffleMix = 0.0f; // 0.0 = crisp in-car, 1.0 = muffled outside car
    unsigned cachedFilterRate = 0;
    float cachedAlpha = 0.0f;
    float cachedRampStep = 0.0f;

    void ApplyVolume() {
        float baseVol = owner->muted_.load() ? 0.0f : static_cast<float>(owner->volume_.load()) / 100.0f;
        if (engineInit) {
            float fileVol = owner->muffled_.load() ? (baseVol * 0.35f) : baseVol;
            ma_engine_set_volume(&engine, fileVol);
        }
        if (memDeviceInit) {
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
        usingRawPcm = false;
        pcmFrameCursor = 0;
        pcmTotalFrames = 0;
        endNotified.store(false);
    }

    static void MemDataCallback(ma_device* pDevice, void* pOutput, const void*, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(pDevice->pUserData);
        if (!self) return;

        ma_uint64 framesRead = 0;
        bool atEnd = false;

        if (self->usingRawPcm) {
            size_t avail = (self->pcmFrameCursor < self->pcmTotalFrames)
                ? (self->pcmTotalFrames - self->pcmFrameCursor) : 0;
            size_t toCopy = std::min<size_t>(frameCount, avail);
            if (toCopy > 0) {
                std::memcpy(pOutput,
                            self->pcmF32.data() + self->pcmFrameCursor * self->pcmChannels,
                            toCopy * self->pcmChannels * sizeof(float));
                self->pcmFrameCursor += toCopy;
            }
            framesRead = toCopy;
            atEnd = (self->pcmFrameCursor >= self->pcmTotalFrames);
        } else if (self->memDecoderInit) {
            ma_result r = ma_decoder_read_pcm_frames(&self->memDecoder, pOutput, frameCount, &framesRead);
            atEnd = (r == MA_AT_END || framesRead == 0);
        } else {
            return;
        }

        if (framesRead < frameCount) {
            size_t frameSize = ma_get_bytes_per_frame(pDevice->playback.format, pDevice->playback.channels);
            auto* out = static_cast<uint8_t*>(pOutput);
            std::memset(out + framesRead * frameSize, 0, (frameCount - framesRead) * frameSize);
        }

        // Apply smooth closed-car-door low-pass filter (~600 Hz) and volume attenuation.
        // Fast path: skip the entire per-sample loop when inside the car at full volume.
        if (self->owner && framesRead > 0 &&
            pDevice->playback.format == ma_format_f32 &&
            pDevice->playback.channels == 2) {
            const float targetMix = self->owner->muffled_.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
            const float fade = self->owner->fadeMult_.load(std::memory_order_relaxed);
            if (targetMix == 0.0f && self->muffleMix == 0.0f && fade >= 0.999f) {
                // Zero DSP overhead in normal in-car playback!
            } else {
                const unsigned srU = pDevice->sampleRate > 0 ? pDevice->sampleRate : 44100u;
                if (self->cachedFilterRate != srU) {
                    const float sr = static_cast<float>(srU);
                    constexpr float kCutoffHz = 600.0f;
                    self->cachedAlpha = 1.0f - std::exp(-2.0f * 3.14159265f * kCutoffHz / sr);
                    self->cachedRampStep = 1.0f / (sr * 0.12f);
                    self->cachedFilterRate = srU;
                }
                const float alpha = self->cachedAlpha;
                const float rampStep = self->cachedRampStep;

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
                        const float gain = (1.0f - 0.55f * m) * fade;
                        samples[i * 2]     = (inL * (1.0f - m) + self->lpfStateL * m) * gain;
                        samples[i * 2 + 1] = (inR * (1.0f - m) + self->lpfStateR * m) * gain;
                    } else {
                        samples[i * 2]     *= fade;
                        samples[i * 2 + 1] *= fade;
                    }
                }
            }
        }

        if (atEnd && !self->endNotified.exchange(true)) {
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
    LogInfo("Audio engine initialized (miniaudio + Media Foundation — all formats).");
    return true;
}

void AudioEngine::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->CleanupPlayback();
    impl_->cachedUrl.clear();
    impl_->cachedBytes.clear();
    impl_->pcmF32.clear();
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
        bool isNewUrl = (impl_->cachedUrl != urlOrPath || impl_->cachedBytes.empty());
        if (isNewUrl) {
            std::vector<uint8_t> bytes;
            if (!DownloadHttpBytes(urlOrPath, bytes)) {
                return false;
            }
            impl_->cachedUrl = urlOrPath;
            impl_->cachedBytes = std::move(bytes);
            impl_->pcmF32.clear();
        }

        unsigned devRate = kMfTargetRate;
        unsigned devChannels = kMfTargetChannels;

        // Fast path: miniaudio native decoder (MP3 / WAV / FLAC)
        ma_decoder_config decCfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
        if (impl_->pcmF32.empty() &&
            ma_decoder_init_memory(impl_->cachedBytes.data(), impl_->cachedBytes.size(),
                                   &decCfg, &impl_->memDecoder) == MA_SUCCESS) {
            impl_->memDecoderInit = true;
            devRate = impl_->memDecoder.outputSampleRate;
            devChannels = impl_->memDecoder.outputChannels;

            if (startOffsetSec > 0.5) {
                ma_uint64 totalFrames = 0;
                ma_decoder_get_length_in_pcm_frames(&impl_->memDecoder, &totalFrames);
                ma_uint64 targetFrame = static_cast<ma_uint64>(startOffsetSec * devRate);
                if (totalFrames > 0 && targetFrame >= totalFrames) {
                    LogWarn("Requested seek past end of track; starting from 0s.");
                } else {
                    ma_decoder_seek_to_pcm_frame(&impl_->memDecoder, targetFrame);
                    LogInfo("Synced live position to " + std::to_string(static_cast<int>(startOffsetSec)) + "s.");
                }
            }
        } else {
            // Universal fallback: Windows Media Foundation (M4A/MP4/DASH/AAC/OGG/Opus/WebM/WMA)
            if (impl_->pcmF32.empty()) {
                LogInfo("Decoding via Media Foundation fallback...");
                if (!DecodeWithMediaFoundation(impl_->cachedBytes, urlOrPath,
                                               impl_->pcmF32, devRate, devChannels)) {
                    LogError("Both miniaudio and Media Foundation failed to decode track: " +
                             WideToUtf8(urlOrPath));
                    return false;
                }
                impl_->pcmChannels = devChannels;
                impl_->pcmSampleRate = devRate;
                LogInfo("Media Foundation decoded OK (" +
                        std::to_string(impl_->pcmF32.size() / devChannels) + " frames @ " +
                        std::to_string(devRate) + "Hz, ch=" + std::to_string(devChannels) + ").");
            }
            impl_->usingRawPcm = true;
            impl_->pcmTotalFrames = impl_->pcmF32.size() / impl_->pcmChannels;
            impl_->pcmFrameCursor = 0;
            devRate = impl_->pcmSampleRate;
            devChannels = impl_->pcmChannels;

            if (startOffsetSec > 0.5) {
                size_t targetFrame = static_cast<size_t>(startOffsetSec * devRate);
                if (targetFrame < impl_->pcmTotalFrames) {
                    impl_->pcmFrameCursor = targetFrame;
                    LogInfo("Synced live position to " + std::to_string(static_cast<int>(startOffsetSec)) + "s.");
                }
            }
        }

        ma_device_config devCfg = ma_device_config_init(ma_device_type_playback);
        devCfg.playback.format   = ma_format_f32;
        devCfg.playback.channels = devChannels;
        devCfg.sampleRate        = devRate;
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
        ma_uint32 rate = ma_engine_get_sample_rate(&impl_->engine);
        ma_uint64 targetFrame = static_cast<ma_uint64>(startOffsetSec * (rate > 0 ? rate : 48000));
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
