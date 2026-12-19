#pragma once

namespace cordsfm {

// Optional adapter for ViceHook / gta6-modding-sdk in-car detection.
// Safe no-op by default so the .asi never relies on guessed memory offsets.
class GameStateAdapter {
public:
    bool Initialize();
    bool IsAvailable() const { return available_; }

    // Returns true if the local player is currently inside any vehicle.
    // Always returns true when the adapter is not linked to an SDK.
    bool IsPlayerInVehicle() const;

    // Optional hook to mute/override the vanilla vehicle radio when CordsFM plays.
    void SetVanillaRadioMuted(bool muted);

private:
    bool available_ = false;
};

} // namespace cordsfm
