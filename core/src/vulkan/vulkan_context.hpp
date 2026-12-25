#pragma once

#include "vulkan/vulkan_compute.hpp"

#if defined(TONEMAP_ENABLE_VULKAN)

#include "dsp/dsp_internal.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <volk.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace tonemap::dsp::vk::detail {

inline constexpr size_t kMaxGpuPcmSamples = 12u * 1024u * 1024u;  // 48 MB; covers normal 4-6 min 96 kHz LOD 0 while multi-hour tiles stay on CPU sparse path
inline constexpr VkDeviceSize kMaxFftChunkBytes = 64ULL * 1024u * 1024u;
inline constexpr size_t kMaxCachedFftPlans = 32u;

struct VkError : std::runtime_error {
    VkResult result = VK_SUCCESS;
    VkError(const char* expr, VkResult r)
        : std::runtime_error(std::string(expr) + " failed (" + std::to_string(static_cast<int>(r)) + ")"),
          result(r) {}
};

#define TONEMAP_VK_CHECK(expr) \
    do { \
        const VkResult _vk_r = (expr); \
        if (_vk_r != VK_SUCCESS) throw ::tonemap::dsp::vk::detail::VkError(#expr, _vk_r); \
    } while (0)

[[nodiscard]] inline uint32_t next_pow2_clamped(uint32_t v, uint32_t min_pow2 = 32u) noexcept {
    uint32_t p = min_pow2;
    while (p < v && p < (1u << 20u)) p <<= 1u;
    return std::max(p, v);
}

struct GpuBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
};

struct ComputePipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
};

struct MelRowSpanGpu {
    uint32_t k0 = 0;
    uint32_t k1 = 0;
    float frac = 0.0f;
    uint32_t pool = 0;
};

struct BlendRowGpu {
    uint32_t b0 = 0;
    uint32_t b1 = 0;
    float t = 0.0f;
    float pos0 = 0.0f;
    float pos1 = 0.0f;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
    uint32_t pad2 = 0;
};

struct MorletKernMetaGpu {
    uint32_t row = 0;
    uint32_t m_lo = 0;
    uint32_t m_hi = 0;
    uint32_t w_offset = 0;
    float max_row_shift = 0.0f;
    float max_col_shift = 0.0f;
    uint32_t pad0 = 0;
    uint32_t pad1 = 0;
};

[[nodiscard]] inline std::vector<MelRowSpanGpu> pack_mel_lut_gpu(
    const tonemap::dsp::detail::MelProjectionLut& lut) {
    std::vector<MelRowSpanGpu> out(lut.spans.size());
    for (size_t i = 0; i < lut.spans.size(); ++i) {
        out[i] = {lut.spans[i].k0, lut.spans[i].k1, lut.spans[i].frac, lut.spans[i].pool ? 1u : 0u};
    }
    return out;
}

// Forward-declared so VkFFT's large header-only implementation stays isolated in vulkan_context.cpp.
struct CachedFftPlan;

struct CachedFftPlanDeleter {
    void operator()(CachedFftPlan* p) const noexcept;
};

// Cached Direct-FFT Morlet kernel table for coarse LOD 0/1 (avoids recomputing ~200k exp() per tile).
struct DirectKernCacheKey {
    uint32_t sr = 0, rows = 0, n_fft = 0;
    double f_min = 0.0, f_max = 0.0, q = 0.0, gamma = 0.0;
    bool operator==(const DirectKernCacheKey& o) const noexcept {
        return sr == o.sr && rows == o.rows && n_fft == o.n_fft &&
            f_min == o.f_min && f_max == o.f_max && q == o.q && gamma == o.gamma;
    }
};

struct VulkanPipelines {
    ComputePipe stft_win{};
    ComputePipe stft_mag{};
    ComputePipe multires_blend{};
    ComputePipe reassign_2d{};
    ComputePipe mel_fin{};
    ComputePipe decimate2{};
    ComputePipe morlet_win{};
    ComputePipe morlet_eval{};
    ComputePipe pcm_mix_slice{};
};

struct VulkanBuffers {
    GpuBuf fir_taps{};
    GpuBuf dummy{};
    GpuBuf stg_in{};
    GpuBuf stg_out{};
    GpuBuf pcm{};
    GpuBuf win{};
    GpuBuf win_dg{};
    GpuBuf win_tg{};
    GpuBuf starts{};
    GpuBuf mel_lut{};
    GpuBuf blend_lut{};
    GpuBuf band_w{};
    GpuBuf inv_e{};
    GpuBuf out_q{};
    GpuBuf fft_0{};
    GpuBuf fft_1{};
    GpuBuf fft_2{};
    GpuBuf sq{};
    GpuBuf raw{};
    GpuBuf tukey{};
    GpuBuf kern_meta{};
    GpuBuf kern_w{};
    GpuBuf kern_dw{};
    GpuBuf col_to_fft{};
    std::array<GpuBuf, 12> oct{};
};

struct DirectKernCache {
    DirectKernCacheKey key{};
    std::vector<MorletKernMetaGpu> metas;
    std::vector<float> weights;
    std::vector<float> tukey;
};

struct ResidentPcmKey {
    uint64_t decoder_id = 0;
    uint32_t stream_index = 0;
    uint8_t channel_mode = 0;  // StereoPan normalized to MonoMix
    uint32_t channel_index = 0;
    bool operator==(const ResidentPcmKey& o) const noexcept {
        return decoder_id == o.decoder_id && stream_index == o.stream_index &&
            channel_mode == o.channel_mode && channel_index == o.channel_index;
    }
};

struct ResidentPcmEntry {
    ResidentPcmKey key{};
    GpuBuf buf{};
    size_t sample_count = 0;
    uint64_t last_used = 0;
    bool is_stereo_interleaved = false;
};

inline constexpr VkDeviceSize kMaxResidentGpuPcmBudgetBytes = 512ULL * 1024ULL * 1024ULL;  // 512 MB VRAM LRU cap

class VulkanContext {
public:
    VulkanContext();
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    [[nodiscard]] ComputeBackendInfo backend_info() const;
    [[nodiscard]] std::vector<ComputeBackendInfo> available_devices() const;
    [[nodiscard]] bool ready() const noexcept;
    void set_preference(ComputePreference pref);
    void prewarm();
    void shutdown() noexcept;
    void mark_device_lost() noexcept;

    static void set_enabled(bool enabled) noexcept;
    [[nodiscard]] static bool is_enabled() noexcept;
    [[nodiscard]] static ComputePreference preference() noexcept;

    [[nodiscard]] std::mutex& submit_mutex() noexcept { return submit_mutex_; }
    [[nodiscard]] uint32_t max_compute_work_group_count_x() const noexcept { return max_compute_work_group_count_x_; }

    void ensure_device_buf(GpuBuf& b, VkDeviceSize sz);
    void ensure_staging_in(VkDeviceSize sz);
    void ensure_staging_out(VkDeviceSize sz);

    VkDescriptorSet alloc_ds(const ComputePipe& cp, const std::vector<const GpuBuf*>& bufs_list);
    VkCommandBuffer begin_cmd();
    void submit_wait(VkCommandBuffer cmd);
    static void barrier_compute(VkCommandBuffer cmd) noexcept;
    /// Zeroes unused trailing R2C batch slots `[used_batches, total_batches)` before `record_r2c`.
    /// Prevents VkFFT's 2-for-1 paired-real R2C transform from pairing an odd final active batch
    /// with stale complex FFT output left by prior tiles/octaves (which compounds by sqrt(N) per
    /// pass and bleeds bright artifacts into the final tile column).
    static void clear_r2c_unused_batches(
        VkCommandBuffer cmd,
        const GpuBuf& fft_buf,
        uint32_t fft_size,
        uint32_t used_batches,
        uint32_t total_batches) noexcept;

    void upload_buf(VkCommandBuffer cmd, GpuBuf& dst, const void* src_data, size_t bytes, VkDeviceSize& stg_cursor);
    void upload_buf(VkCommandBuffer cmd, GpuBuf& dst, const void* src_data, size_t bytes);

    CachedFftPlan& get_r2c_plan(uint32_t fft_size, uint32_t batch_count, uint32_t slot, const GpuBuf& buf);
    void record_r2c(VkCommandBuffer cmd, CachedFftPlan& plan);
    void readback_tile_u16(uint32_t width, uint32_t out_rows, RenderedTile& out_tile) const;

    /// Ensures the full track PCM for `(decoder, channel_mode, channel_index)` is resident in
    /// the multi-entry VRAM PCM LRU cache (up to min(512 MB, 25% device-local VRAM)).
    /// Must be called OUTSIDE `submit_mutex()` so CPU decoding never blocks GPU submissions.
    [[nodiscard]] bool ensure_resident_pcm(
        AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        const std::function<bool()>& is_cancelled,
        size_t& out_sample_count);

    /// Looks up the resident PCM buffer while holding `submit_mutex()`. Returns nullptr on miss.
    /// Sets `out_pcm_mode`: 0=mono, 1=stereo->L, 2=stereo->R, 3=stereo->Mid/Mix, 4=stereo->Side.
    [[nodiscard]] const GpuBuf* find_resident_pcm_locked(
        const AudioDecoder& decoder,
        const SpectrogramConfig& cfg,
        size_t& out_sample_count,
        uint32_t& out_pcm_mode) noexcept;

    /// Frees resident PCM LRU entries belonging to `decoder_id` (or all entries when 0).
    void invalidate_resident_pcm(uint64_t decoder_id = 0) noexcept;

    // Reusable pipelines, persistent grow-only buffers, and Direct-FFT Morlet kernel cache
    // (must only be accessed while holding submit_mutex()).
    VulkanPipelines pipes{};
    VulkanBuffers bufs{};
    DirectKernCache dir_kern{};

private:
    struct PlanKey {
        uint32_t fft_size = 0;
        uint32_t batch_count = 0;
        uint32_t slot = 0;
        bool operator==(const PlanKey& o) const noexcept {
            return fft_size == o.fft_size && batch_count == o.batch_count && slot == o.slot;
        }
    };
    struct PlanKeyHash {
        size_t operator()(const PlanKey& k) const noexcept {
            uint64_t h = (static_cast<uint64_t>(k.fft_size) << 32u) ^ static_cast<uint64_t>(k.batch_count);
            h ^= static_cast<uint64_t>(k.slot) * 0x9e3779b97f4a7c15ULL;
            return static_cast<size_t>(h);
        }
    };

    void init(ComputePreference pref = ComputePreference::Auto);
    void teardown() noexcept;
    void save_pipeline_cache() const noexcept;
    [[nodiscard]] uint32_t find_mem_type(
        uint32_t bits,
        VkMemoryPropertyFlags req,
        VkMemoryPropertyFlags prefer = 0) const;
    void destroy_buf(GpuBuf& b) noexcept;
    void ensure_buf(
        GpuBuf& b,
        VkDeviceSize need_sz,
        VkBufferUsageFlags usage,
        VkMemoryPropertyFlags req,
        bool map = false,
        VkMemoryPropertyFlags prefer = 0);
    ComputePipe create_pipe(const char* glsl_source, uint32_t num_bindings, uint32_t push_bytes);

    std::atomic<bool> available_{false};
    std::atomic<bool> device_lost_{false};
    mutable std::mutex info_mutex_;
    ComputeBackendInfo info_{};
    std::vector<ComputeBackendInfo> available_devices_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cmd_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkPipelineCache pipe_cache_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    uint32_t max_compute_work_group_count_x_ = 65535u;
    bool glslang_inited_ = false;

    std::mutex submit_mutex_;
    std::mutex pcm_upload_mutex_;
    std::vector<ResidentPcmEntry> resident_pcm_lru_;
    VkDeviceSize resident_pcm_used_bytes_ = 0;
    uint64_t resident_pcm_clock_ = 0;
    uint64_t fft_lru_clock_ = 0;
    std::unordered_map<PlanKey, std::unique_ptr<CachedFftPlan, CachedFftPlanDeleter>, PlanKeyHash> fft_plans_;
};

[[nodiscard]] bool is_context_initialized() noexcept;
[[nodiscard]] VulkanContext& get_context();

// STFT / MultiRes compute entry points (implemented in vulkan_stft.cpp)
[[nodiscard]] DispatchResult run_stft_smooth(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

[[nodiscard]] DispatchResult run_stft_reassigned(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

[[nodiscard]] DispatchResult run_multires_smooth(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

[[nodiscard]] DispatchResult run_multires_reassigned(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

// Wavelet / VQT Morlet / SSWT compute entry point (implemented in vulkan_wavelet.cpp)
[[nodiscard]] DispatchResult run_morlet(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    bool reassign_time,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile);

}  // namespace tonemap::dsp::vk::detail

#endif  // defined(TONEMAP_ENABLE_VULKAN)
