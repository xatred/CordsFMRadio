#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "audio_engine.h"
#include "logger.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace cordsfm {

namespace {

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

// Buffered byte queue fed by WinHTTP and consumed by miniaudio's decoder.
struct HttpByteStream {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<uint8_t> buffer;
    bool eof = false;
    std::atomic<bool> stop{false};
    std::thread readerThread;

    static constexpr size_t kMaxBufferBytes = 512 * 1024;
    static constexpr size_t kLowWaterBytes  = 128 * 1024;

    void Start(const std::wstring& url) {
        Stop();
        stop.store(false);
        {
            std::lock_guard<std::mutex> lock(mu);
            buffer.clear();
            eof = false;
        }
        readerThread = std::thread([this, url]() { ReaderLoop(url); });
    }

    void Stop() {
        stop.store(true);
        cv.notify_all();
        if (readerThread.joinable()) {
            readerThread.join();
        }
        std::lock_guard<std::mutex> lock(mu);
        buffer.clear();
        eof = true;
    }

    size_t Read(void* dst, size_t bytesWanted) {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [this]() {
            return stop.load() || eof || !buffer.empty();
        });
        if (stop.load()) return 0;

        size_t n = std::min(bytesWanted, buffer.size());
        auto* out = static_cast<uint8_t*>(dst);
        for (size_t i = 0; i < n; ++i) {
            out[i] = buffer.front();
            buffer.pop_front();
        }
        if (buffer.size() < kLowWaterBytes) {
            cv.notify_all();
        }
        return n;
    }

    void ReaderLoop(const std::wstring& url) {
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256]{};
        wchar_t path[1024]{};
        uc.lpszHostName = host;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 1024;

        if (!WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0, &uc)) {
            LogError("WinHttpCrackUrl failed for stream URL.");
            MarkEof();
            return;
        }

        HINTERNET hSession = WinHttpOpen(L"CordsFMRadio/2.0",
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) {
            LogError("WinHttpOpen failed.");
            MarkEof();
            return;
        }
        DWORD tlsProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        tlsProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsProtocols, sizeof(tlsProtocols));
        WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 10000);

        HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hRequest = hConnect
            ? WinHttpOpenRequest(hConnect, L"GET", path, nullptr,
                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)
            : nullptr;

        if (hRequest &&
            WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hRequest, nullptr)) {

            uint8_t chunk[8192];
            while (!stop.load()) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
                if (avail == 0) break;

                DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(chunk)));
                DWORD read = 0;
                if (!WinHttpReadData(hRequest, chunk, toRead, &read) || read == 0) break;

                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [this]() {
                    return stop.load() || buffer.size() < kMaxBufferBytes;
                });
                if (stop.load()) break;

                buffer.insert(buffer.end(), chunk, chunk + read);
                cv.notify_all();
            }
        } else {
            DWORD err = GetLastError();
            LogError("Failed to open HTTP stream: " + WideToUtf8(url) +
                     " (WinHTTP GetLastError=" + std::to_string(err) + ")");
        }

        if (hRequest) WinHttpCloseHandle(hRequest);
        if (hConnect) WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        MarkEof();
    }

    void MarkEof() {
        {
            std::lock_guard<std::mutex> lock(mu);
            eof = true;
        }
        cv.notify_all();
    }
};

ma_result StreamReadCallback(ma_decoder* pDecoder, void* pBufferOut, size_t bytesToRead, size_t* pBytesRead) {
    auto* stream = static_cast<HttpByteStream*>(pDecoder->pUserData);
    if (!stream) return MA_ERROR;
    size_t got = stream->Read(pBufferOut, bytesToRead);
    if (pBytesRead) *pBytesRead = got;
    return (got > 0) ? MA_SUCCESS : MA_AT_END;
}

ma_result StreamSeekCallback(ma_decoder*, ma_int64, ma_seek_origin) {
    // Live streams are non-seekable.
    return MA_NOT_IMPLEMENTED;
}

} // namespace

struct AudioEngine::Impl {
    ma_engine engine{};
    bool engineInit = false;

    ma_sound fileSound{};
    bool fileSoundInit = false;

    // Live stream playback via ma_device + ma_decoder
    HttpByteStream httpStream;
    ma_decoder streamDecoder{};
    bool streamDecoderInit = false;
    ma_device streamDevice{};
    bool streamDeviceInit = false;
    bool usingStream = false;

    AudioEngine* owner = nullptr;
    std::atomic<bool> streamEndedNotified{false};

    void ApplyVolume() {
        float vol = owner->muted_.load() ? 0.0f : static_cast<float>(owner->volume_.load()) / 100.0f;
        if (engineInit) {
            ma_engine_set_volume(&engine, vol);
        }
        if (streamDeviceInit) {
            ma_device_set_master_volume(&streamDevice, vol);
        }
    }

    void CleanupPlayback() {
        if (fileSoundInit) {
            ma_sound_uninit(&fileSound);
            fileSoundInit = false;
        }
        if (streamDeviceInit) {
            ma_device_uninit(&streamDevice);
            streamDeviceInit = false;
        }
        if (streamDecoderInit) {
            ma_decoder_uninit(&streamDecoder);
            streamDecoderInit = false;
        }
        httpStream.Stop();
        usingStream = false;
        streamEndedNotified.store(false);
    }

    static void StreamDataCallback(ma_device* pDevice, void* pOutput, const void*, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(pDevice->pUserData);
        if (!self || !self->streamDecoderInit) return;

        ma_uint64 framesRead = 0;
        ma_result r = ma_decoder_read_pcm_frames(&self->streamDecoder, pOutput, frameCount, &framesRead);
        if (framesRead < frameCount) {
            size_t frameSize = ma_get_bytes_per_frame(pDevice->playback.format, pDevice->playback.channels);
            auto* out = static_cast<uint8_t*>(pOutput);
            std::memset(out + framesRead * frameSize, 0, (frameCount - framesRead) * frameSize);
        }
        if ((r == MA_AT_END || framesRead == 0) && !self->streamEndedNotified.exchange(true)) {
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

bool AudioEngine::PlayUrl(const std::wstring& urlOrPath) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!impl_->engineInit) return false;

    impl_->CleanupPlayback();

    if (IsHttpUrl(urlOrPath)) {
        impl_->httpStream.Start(urlOrPath);

        ma_decoder_config decCfg = ma_decoder_config_init(ma_format_f32, 2, 44100);
        ma_result dr = ma_decoder_init(StreamReadCallback, StreamSeekCallback,
                                       &impl_->httpStream, &decCfg, &impl_->streamDecoder);
        if (dr != MA_SUCCESS) {
            LogError("Failed to initialize stream decoder (code=" +
                     std::to_string(static_cast<int>(dr)) + "). Ensure URL is direct MP3/WAV/FLAC.");
            impl_->httpStream.Stop();
            return false;
        }
        impl_->streamDecoderInit = true;

        ma_device_config devCfg = ma_device_config_init(ma_device_type_playback);
        devCfg.playback.format   = impl_->streamDecoder.outputFormat;
        devCfg.playback.channels = impl_->streamDecoder.outputChannels;
        devCfg.sampleRate        = impl_->streamDecoder.outputSampleRate;
        devCfg.dataCallback      = Impl::StreamDataCallback;
        devCfg.pUserData         = impl_.get();

        if (ma_device_init(nullptr, &devCfg, &impl_->streamDevice) != MA_SUCCESS) {
            LogError("Failed to open playback device for stream.");
            impl_->CleanupPlayback();
            return false;
        }
        impl_->streamDeviceInit = true;
        impl_->usingStream = true;
        impl_->ApplyVolume();

        if (ma_device_start(&impl_->streamDevice) != MA_SUCCESS) {
            LogError("Failed to start playback device for stream.");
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
    if (impl_->streamDeviceInit) {
        ma_device_stop(&impl_->streamDevice);
    }
    playing_.store(false);
}

void AudioEngine::Resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    impl_->ApplyVolume();
    if (impl_->fileSoundInit) {
        ma_sound_start(&impl_->fileSound);
        playing_.store(true);
    } else if (impl_->streamDeviceInit) {
        ma_device_start(&impl_->streamDevice);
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

void AudioEngine::NotifyEnded() {
    EndCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = onEnded_;
    }
    if (cb) cb();
}

} // namespace cordsfm
