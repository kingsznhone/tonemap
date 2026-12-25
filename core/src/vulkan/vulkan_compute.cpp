#include "vulkan/vulkan_compute.hpp"

#if !defined(TONEMAP_ENABLE_VULKAN)

namespace tonemap::dsp::vk {

ComputeBackendInfo backend_info() {
    return ComputeBackendInfo{};
}

std::vector<ComputeBackendInfo> available_devices() {
    return {};
}

void set_preference(ComputePreference) {}
ComputePreference preference() noexcept { return ComputePreference::Cpu; }

void prewarm() {}

void invalidate_pcm_cache(uint64_t) noexcept {}

void shutdown() noexcept {}

void set_enabled(bool) noexcept {}
bool is_enabled() noexcept { return false; }

DispatchResult try_compute_tile(
    AudioDecoder&,
    const SpectrogramConfig&,
    const LodInfo&,
    uint32_t,
    uint32_t,
    const std::function<bool()>&,
    RenderedTile&) {
    return DispatchResult::FallbackCpu;
}

}  // namespace tonemap::dsp::vk

#else

#include "vulkan/vulkan_context.hpp"

namespace tonemap::dsp::vk {

ComputeBackendInfo backend_info() {
    return detail::get_context().backend_info();
}

std::vector<ComputeBackendInfo> available_devices() {
    return detail::get_context().available_devices();
}

void set_preference(ComputePreference pref) {
    detail::get_context().set_preference(pref);
}

ComputePreference preference() noexcept {
    return detail::VulkanContext::preference();
}

void prewarm() {
    if (!detail::VulkanContext::is_enabled()) return;
    detail::get_context().prewarm();
}

void invalidate_pcm_cache(uint64_t decoder_id) noexcept {
    if (!detail::VulkanContext::is_enabled() || !detail::is_context_initialized()) return;
    auto& ctx = detail::get_context();
    if (ctx.ready()) {
        ctx.invalidate_resident_pcm(decoder_id);
    }
}

void shutdown() noexcept {
    if (!detail::is_context_initialized()) return;
    detail::get_context().shutdown();
}

void set_enabled(bool enabled) noexcept {
    detail::VulkanContext::set_enabled(enabled);
}

bool is_enabled() noexcept {
    return detail::VulkanContext::is_enabled();
}

DispatchResult try_compute_tile(
    AudioDecoder& decoder,
    const SpectrogramConfig& eff_cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    if (!detail::VulkanContext::is_enabled()) {
        return DispatchResult::FallbackCpu;
    }

    auto& ctx = detail::get_context();
    if (!ctx.ready()) {
        return DispatchResult::FallbackCpu;
    }

    try {
        if (eff_cfg.transform_mode == TransformMode::Wavelet) {
            return detail::run_morlet(
                ctx, decoder, eff_cfg, info, generation_id, tile_x,
                eff_cfg.reassigned_2d, eff_cfg.reassigned_2d, is_cancelled, out_tile);
        }
        if (eff_cfg.transform_mode == TransformMode::Reassigned) {
            return detail::run_morlet(
                ctx, decoder, eff_cfg, info, generation_id, tile_x,
                true, eff_cfg.reassigned_2d, is_cancelled, out_tile);
        }
        if (eff_cfg.transform_mode == TransformMode::MultiRes) {
            if (eff_cfg.reassigned_2d) {
                return detail::run_multires_reassigned(
                    ctx, decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
            }
            return detail::run_multires_smooth(
                ctx, decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
        }
        if (eff_cfg.reassigned_2d) {
            return detail::run_stft_reassigned(
                ctx, decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
        }
        return detail::run_stft_smooth(
            ctx, decoder, eff_cfg, info, generation_id, tile_x, is_cancelled, out_tile);
    } catch (const detail::VkError& e) {
        if (e.result == VK_ERROR_DEVICE_LOST) {
            ctx.mark_device_lost();
        }
        return DispatchResult::FallbackCpu;
    } catch (...) {
        return DispatchResult::FallbackCpu;
    }
}

}  // namespace tonemap::dsp::vk

#endif  // !defined(TONEMAP_ENABLE_VULKAN)
