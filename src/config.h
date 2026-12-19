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
    std::string stationName = "cordsFM";
    std::wstring musicDir; // resolved absolute path
    int volume = 65;       // 0..100
    int iconSlot = 0;      // 0 = default donor logo, 1..22 = copy icon from wheel slot N
    bool autoStart = false;
    bool shuffle = true;
    bool autoNext = true;
    bool wheelMode = true;   // Inject cordsFM as its own station on the GTA 6 radio wheel
    bool muffleWhenOutside = true; // Keep playing muffled (~600Hz low-pass) when exiting car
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
