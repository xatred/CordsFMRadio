#pragma once

#include <cstdint>
#include <string>

namespace cordsfm {

enum class WheelRadioState {
    OffOrOtherStation,
    CordsFmActive,
    ExitedCar
};

// Real GTA VI 1.0.2.1 (VODKA / Xbox PC) radio wheel & text-hook integration
// based on verified offsets from letilav0/VISE & kunaiss/GTA-6-Custom-Radio-Station.
class GameStateAdapter {
public:
    bool Initialize(const std::string& stationName, int iconSlot = 0);
    bool IsAvailable() const { return wheelInjected_; }

    // Attempts to inject the cordsFM station onto the radio wheel if not present yet.
    bool TryInjectWheel();

    // Returns detailed state so exiting a car muffles playback instead of stopping it.
    WheelRadioState GetWheelRadioState() const;

    // Returns true when the player has tuned the in-game radio wheel to cordsFM.
    bool IsCordsFmSelected() const;

    // Updates the displayed station name on the wheel (e.g. "cordsFM" or "cordsFM - Peroxide").
    void SetStationDisplayName(const std::string& displayName);

    // Compatible alias for radio_controller.cpp.
    bool IsPlayerInVehicle() const { return IsCordsFmSelected(); }
    void SetVanillaRadioMuted(bool /*muted*/) {}

    uint32_t StationHash() const { return stationHash_; }
    uint32_t LabelHash() const { return labelHash_; }

private:
    std::string stationName_ = "cordsFM";
    int iconSlot_ = 0;
    uint32_t stationHash_ = 0;
    uint32_t labelHash_ = 0;
    bool initialized_ = false;
    bool wheelInjected_ = false;
    bool textHooked_ = false;
};

} // namespace cordsfm
