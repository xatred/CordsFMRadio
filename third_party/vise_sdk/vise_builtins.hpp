#pragma once

// Header-only wrappers for VISE built-in subtitle and wardrobe natives.
// Hashes match core/include/vise/subtitle.hpp and clothing_inventory.hpp.

#include "vise.hpp"

#include <cstdint>
#include <optional>

namespace vise::subtitle {

inline constexpr uint64_t show_native_hash = 0x5649534553554231ull;  // "VISESUB1"
inline constexpr uint64_t clear_native_hash = 0x5649534553554230ull; // "VISESUB0"

// duration_ms <= 0 selects the native default. Returns the subtitle handle.
[[nodiscard]] inline std::optional<uint32_t> show(vise::Host host, const char* text,
                                                  int32_t duration_ms) noexcept
{
    if (!text)
        return std::nullopt;
    vise::NativeCall call{};
    if (!call.push_u64(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(text))) ||
        !call.push_i32(duration_ms)) {
        return std::nullopt;
    }
    if (host.invoke_native(show_native_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_u32();
}

// handle 0 clears the last handle tracked by the host.
[[nodiscard]] inline std::optional<bool> clear(vise::Host host, uint32_t handle = 0u) noexcept
{
    vise::NativeCall call{};
    if (!call.push_u32(handle))
        return std::nullopt;
    if (host.invoke_native(clear_native_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_bool();
}

} // namespace vise::subtitle

namespace vise::wardrobe {

inline constexpr uint64_t item_count_hash = 0x5649534557524443ull; // "VISEWRDC"
inline constexpr uint64_t get_item_hash = 0x5649534557524447ull;   // "VISEWRDG"
inline constexpr uint64_t has_item_hash = 0x5649534557524448ull;   // "VISEWRDH"
inline constexpr uint64_t add_item_hash = 0x5649534557524441ull;   // "VISEWRDA"

[[nodiscard]] inline std::optional<uint32_t> item_count(vise::Host host,
                                                       uint32_t ped_or_inv) noexcept
{
    vise::NativeCall call{};
    if (!call.push_u32(ped_or_inv))
        return std::nullopt;
    if (host.invoke_native(item_count_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_u32();
}

[[nodiscard]] inline std::optional<uint32_t> item_count(vise::Host host,
                                                       vise::NativeHandle ped) noexcept
{
    vise::NativeCall call{};
    if (!call.push_handle(ped))
        return std::nullopt;
    if (host.invoke_native(item_count_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_u32();
}

[[nodiscard]] inline std::optional<uint32_t> get_item(vise::Host host, uint32_t ped_or_inv,
                                                     uint32_t index) noexcept
{
    vise::NativeCall call{};
    if (!call.push_u32(ped_or_inv) || !call.push_u32(index))
        return std::nullopt;
    if (host.invoke_native(get_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_u32();
}

[[nodiscard]] inline std::optional<uint32_t> get_item(vise::Host host, vise::NativeHandle ped,
                                                     uint32_t index) noexcept
{
    vise::NativeCall call{};
    if (!call.push_handle(ped) || !call.push_u32(index))
        return std::nullopt;
    if (host.invoke_native(get_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_u32();
}

[[nodiscard]] inline std::optional<bool> has_item(vise::Host host, uint32_t ped_or_inv,
                                                 uint32_t item_hash) noexcept
{
    vise::NativeCall call{};
    if (!call.push_u32(ped_or_inv) || !call.push_u32(item_hash))
        return std::nullopt;
    if (host.invoke_native(has_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_bool();
}

[[nodiscard]] inline std::optional<bool> has_item(vise::Host host, vise::NativeHandle ped,
                                                 uint32_t item_hash) noexcept
{
    vise::NativeCall call{};
    if (!call.push_handle(ped) || !call.push_u32(item_hash))
        return std::nullopt;
    if (host.invoke_native(has_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_bool();
}

[[nodiscard]] inline std::optional<bool> add_item(vise::Host host, uint32_t ped_or_inv,
                                                 uint32_t item_hash,
                                                 uint32_t slot_hash = 0u) noexcept
{
    vise::NativeCall call{};
    if (!call.push_u32(ped_or_inv) || !call.push_u32(item_hash) || !call.push_u32(slot_hash))
        return std::nullopt;
    if (host.invoke_native(add_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_bool();
}

[[nodiscard]] inline std::optional<bool> add_item(vise::Host host, vise::NativeHandle ped,
                                                 uint32_t item_hash,
                                                 uint32_t slot_hash = 0u) noexcept
{
    vise::NativeCall call{};
    if (!call.push_handle(ped) || !call.push_u32(item_hash) || !call.push_u32(slot_hash))
        return std::nullopt;
    if (host.invoke_native(add_item_hash, call) != VISE_OK || call.ctx.return_count < 1u)
        return std::nullopt;
    return call.return_bool();
}

} // namespace vise::wardrobe
