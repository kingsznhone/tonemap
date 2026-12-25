#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/types.hpp"

#include <cstdint>
#include <functional>

namespace tonemap::dsp::vk {

enum class DispatchResult : uint8_t {
    Rendered = 0,
    Cancelled = 1,
    FallbackCpu = 2,
};

/// Returns the auto-probed compute backend info (Vulkan Discrete -> Vulkan Integrated -> CPU FFT).
[[nodiscard]] ComputeBackendInfo backend_info();

/// Returns all eligible hardware Vulkan GPUs detected on the system (Discrete first, then Integrated).
[[nodiscard]] std::vector<ComputeBackendInfo> available_devices();

/// Switches the active Vulkan/CPU compute preference at runtime (thread-safe).
void set_preference(ComputePreference pref);
[[nodiscard]] ComputePreference preference() noexcept;

/// Initializes the Vulkan Compute backend and pre-warms common FFT plans (safe to call from a background thread).
void prewarm();

/// Releases the GPU-resident full-track PCM buffer if it belongs to `decoder_id` (or unconditionally if 0).
void invalidate_pcm_cache(uint64_t decoder_id = 0) noexcept;

/// Deterministically tears down the Vulkan Compute context before DLL/process unload.
void shutdown() noexcept;

/// Enables or disables GPU acceleration at runtime (default: true).
void set_enabled(bool enabled) noexcept;
[[nodiscard]] bool is_enabled() noexcept;

/// Attempts to compute a single spectrogram tile on the Vulkan Compute backend.
/// Returns Rendered on success, Cancelled if `is_cancelled()` triggered, or FallbackCpu if
/// Vulkan is disabled/unavailable, the tile requires multi-hour sparse reading, or a GPU error occurs.
[[nodiscard]] DispatchResult try_compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& eff_cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

}  // namespace tonemap::dsp::vk
