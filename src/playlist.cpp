#include "playlist.h"
#include "logger.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <random>
#include <string>

namespace cordsfm {

namespace {

bool IsSupportedAudioExt(const std::wstring& filename) {
    auto dot = filename.rfind(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = filename.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return ext == L".mp3" || ext == L".wav" || ext == L".m4a" ||
           ext == L".aac" || ext == L".flac" || ext == L".wma" ||
           ext == L".ogg";
}

void ScanRecursive(const std::wstring& dir, std::vector<std::wstring>& out) {
    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ScanRecursive(full, out);
        } else if (IsSupportedAudioExt(fd.cFileName)) {
            out.push_back(full);
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

} // namespace

void Playlist::ScanDirectory(const std::wstring& dir, bool shuffle) {
    tracks_.clear();
    index_ = 0;

    CreateDirectoryW(dir.c_str(), nullptr);
    ScanRecursive(dir, tracks_);

    if (tracks_.empty()) {
        LogWarn("No audio files found in music folder.");
        return;
    }

    if (shuffle) {
        std::random_device rd;
        std::mt19937 rng(rd());
        std::shuffle(tracks_.begin(), tracks_.end(), rng);
    } else {
        std::sort(tracks_.begin(), tracks_.end());
    }

    LogInfo("Scanned " + std::to_string(tracks_.size()) + " local audio track(s).");
}

std::wstring Playlist::Current() const {
    if (tracks_.empty()) return {};
    return tracks_[index_];
}

std::wstring Playlist::Next() {
    if (tracks_.empty()) return {};
    index_ = (index_ + 1) % tracks_.size();
    return tracks_[index_];
}

std::wstring Playlist::Prev() {
    if (tracks_.empty()) return {};
    index_ = (index_ == 0) ? (tracks_.size() - 1) : (index_ - 1);
    return tracks_[index_];
}

} // namespace cordsfm
