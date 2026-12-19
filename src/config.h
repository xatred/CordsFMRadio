#pragma once

#include <string>

namespace cordsfm {

enum class RadioMode {
    Stream,
    LocalMp3
};

struct RadioConfig {
    RadioMode mode = RadioMode::Stream;
    std::string streamUrl = "https://cordsfm.pages.dev/";
    std::wstring musicDir; // resolved absolute path
    int volume = 65;       // 0..100
    bool autoStart = false;
    bool shuffle = true;
    bool autoNext = true;
    bool carOnlyMode = false;

    int toggleKey = 0x76;     // F7
    int switchModeKey = 0x77; // F8
    int reloadKey = 0x78;     // F9
    int nextTrackKey = 0x22;  // PageDown
    int prevTrackKey = 0x21;  // PageUp
    int volumeUpKey = 0x6B;   // Numpad +
    int volumeDownKey = 0x6D; // Numpad -
};

RadioConfig LoadConfig(const std::wstring& modDir);

} // namespace cordsfm
