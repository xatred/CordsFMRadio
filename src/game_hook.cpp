#include "game_hook.h"
#include "logger.h"

namespace cordsfm {

bool GameStateAdapter::Initialize() {
#ifdef CORDSFM_USE_VICEHOOK
    // TODO: Wire up your installed ViceHook / gta6-modding-sdk headers here.
    // Example flow once you add the SDK include path & native wrappers:
    //   1. Resolve script-thread context from ViceHook / gta6-modding-sdk.
    //   2. Set available_ = true.
    LogInfo("GameStateAdapter: ViceHook mode compiled, waiting for SDK bindings.");
    available_ = false;
#else
    available_ = false;
#endif
    return available_;
}

bool GameStateAdapter::IsPlayerInVehicle() const {
    if (!available_) {
        return true;
    }
#ifdef CORDSFM_USE_VICEHOOK
    // Example:
    //   auto ped = natives::PLAYER::PLAYER_PED_ID();
    //   return natives::PED::IS_PED_IN_ANY_VEHICLE(ped, false);
#endif
    return true;
}

void GameStateAdapter::SetVanillaRadioMuted(bool /*muted*/) {
    if (!available_) {
        return;
    }
#ifdef CORDSFM_USE_VICEHOOK
    // Example:
    //   if (muted && IsPlayerInVehicle()) {
    //       auto veh = natives::PED::GET_VEHICLE_PED_IS_IN(ped, false);
    //       natives::AUDIO::SET_VEH_RADIO_STATION(veh, "OFF");
    //   }
#endif
}

} // namespace cordsfm
