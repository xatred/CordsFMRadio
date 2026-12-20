#include "distance_tracker.h"
#include "logger.h"

#include <windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include <atomic>
#include <cmath>

namespace cordsfm {
namespace {

std::atomic<bool>  g_hasDistance{false};
std::atomic<bool>  g_inVehicle{false};
std::atomic<float> g_distanceMeters{0.0f};

vise::Host g_host{nullptr};
vise_handle_t g_tickHandle{};
bool g_tickRegistered = false;
vise::NativeHandle g_lastVehicle{};
ULONGLONG g_lastSampleMs = 0;

void VISE_CALL OnViseTick(void* /*user*/, double /*dt*/) {
    // Throttle to ~10 Hz (every 100ms) -> zero measurable FPS overhead.
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastSampleMs < 100) return;
    g_lastSampleMs = now;

    if (!g_host.get()) return;
    const vise::game::NativeInvoker inv(g_host);

    const auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
    if (!ped.valid()) return;

    const auto veh = inv.call<vise::NativeHandle>(vise::natives::PED::GET_VEHICLE_PED_IS_USING, ped);
    if (veh.valid()) {
        g_lastVehicle = veh;
        g_inVehicle.store(true, std::memory_order_relaxed);
        g_distanceMeters.store(0.0f, std::memory_order_relaxed);
        g_hasDistance.store(true, std::memory_order_release);
        return;
    }

    g_inVehicle.store(false, std::memory_order_relaxed);

    if (!g_lastVehicle.valid()) {
        g_distanceMeters.store(999.0f, std::memory_order_relaxed);
        g_hasDistance.store(true, std::memory_order_release);
        return;
    }

    const bool exists = inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, g_lastVehicle);
    if (!exists) {
        g_lastVehicle = {};
        g_distanceMeters.store(999.0f, std::memory_order_relaxed);
        g_hasDistance.store(true, std::memory_order_release);
        return;
    }

    const vise::Vec3 me = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
    const vise::Vec3 car = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, g_lastVehicle, true);

    const float dx = me.x - car.x;
    const float dy = me.y - car.y;
    const float dz = me.z - car.z;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

    g_distanceMeters.store(dist, std::memory_order_relaxed);
    g_hasDistance.store(true, std::memory_order_release);
}

} // namespace

namespace DistanceTracker {

bool HasDistance() {
    return g_hasDistance.load(std::memory_order_acquire);
}

bool IsInVehicle() {
    return g_inVehicle.load(std::memory_order_relaxed);
}

float DistanceMeters() {
    return g_distanceMeters.load(std::memory_order_relaxed);
}

} // namespace DistanceTracker
} // namespace cordsfm

// -----------------------------------------------------------------------------
// Optional VISE plugin exports (ignored when loaded standalone in VODKA mods/)
// -----------------------------------------------------------------------------
VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!host || !vise_host_compatible(host)) {
        return VISE_ERR_ABI_MISMATCH;
    }
    if (info) {
        info->name    = vise_str_view_t{"CordsFMRadio", 12};
        info->version = vise_str_view_t{"2.0.0", 5};
        info->author  = vise_str_view_t{"cordsFM", 7};
    }

    cordsfm::g_host = vise::Host(host);
    if (cordsfm::g_host.register_tick(&cordsfm::OnViseTick, nullptr, &cordsfm::g_tickHandle) == VISE_OK) {
        cordsfm::g_tickRegistered = true;
        cordsfm::LogInfo("VISE SDK connected -> real 3D car distance fade ENABLED.");
    } else {
        cordsfm::LogWarn("VISE register_tick failed -> using fallback fade.");
    }
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (cordsfm::g_host.get() != host) return;
    if (cordsfm::g_tickRegistered) {
        cordsfm::g_host.unregister_tick(cordsfm::g_tickHandle);
        cordsfm::g_tickRegistered = false;
    }
    cordsfm::g_hasDistance.store(false, std::memory_order_release);
    cordsfm::g_lastVehicle = {};
    cordsfm::g_host = vise::Host(nullptr);
}
