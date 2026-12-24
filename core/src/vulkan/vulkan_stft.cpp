#include "vulkan/vulkan_context.hpp"

#if defined(TONEMAP_ENABLE_VULKAN)

#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace tonemap::dsp::vk::detail {

using tonemap::dsp::detail::kTwoPi;
using tonemap::dsp::detail::MelProjectionLut;
using tonemap::dsp::detail::MultiResBandPlan;
using tonemap::dsp::detail::ReassignWindowSet;
using tonemap::dsp::detail::hz_to_mel;
using tonemap::dsp::detail::make_reassign_windows;
using tonemap::dsp::detail::mel_to_hz;
using tonemap::dsp::detail::plan_multires_bands;
using tonemap::dsp::detail::smoothstep_log;

// =========================================================================
// 1. Standard STFT Smooth (Linear & Mel, sub_frames >= 1, chunked for huge FFT)
// =========================================================================
DispatchResult run_stft_smooth(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();
    const uint32_t win_len = cfg.window_size;
    const int64_t half_win = static_cast<int64_t>(win_len / 2u);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
    const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));
    uint32_t sub_frames = 1u;
    if (step_samples > 2 * hop_min) {
        const int64_t ratio = step_samples / std::max<int64_t>(hop_min, static_cast<int64_t>(win_len / 2u));
        const int64_t max_subs = (fft_size >= 16384u && step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 6;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1u) * step_samples +
        (sub_frames > 1u ? step_samples : 0);
    int64_t read_start = first_center - (sub_frames > 1u ? step_samples / 2 : 0) - half_win;
    const int64_t read_end = last_center + static_cast<int64_t>(win_len) - half_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    // Decode PCM only on VRAM cache miss; otherwise bind resident VRAM buffer directly.
    std::vector<float> pcm;
    if (use_resident) {
        read_start = 0;
    } else {
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    }

    const WindowData win = make_window(cfg.window_fn, win_len, cfg.kaiser_beta);
    const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel ? info.tile_height : bins;
    std::vector<MelRowSpanGpu> mel_gpu;
    if (use_mel) {
        mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
    }

    std::vector<int32_t> starts(static_cast<size_t>(width) * sub_frames);
    for (uint32_t x = 0; x < width; ++x) {
        const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
        if (sub_frames == 1u) {
            starts[x] = static_cast<int32_t>((col_center - half_win) - read_start);
        } else {
            for (uint32_t s = 0; s < sub_frames; ++s) {
                const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                const int64_t sub_center = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                starts[static_cast<size_t>(x) * sub_frames + s] =
                    static_cast<int32_t>((sub_center - half_win) - read_start);
            }
        }
    }

    // Compute VRAM-safe and workgroup-X-safe even column chunk size (even so 2-px packing aligns cleanly)
    const VkDeviceSize bytes_per_col = static_cast<VkDeviceSize>(sub_frames) *
        static_cast<VkDeviceSize>(fft_size + 2u) * sizeof(float);
    uint32_t max_cols = static_cast<uint32_t>(std::max<VkDeviceSize>(2, kMaxFftChunkBytes / std::max<VkDeviceSize>(bytes_per_col, 1)));
    const uint64_t max_wg_invocations = static_cast<uint64_t>(ctx.max_compute_work_group_count_x()) * 256ULL;
    const uint64_t inv_per_col = static_cast<uint64_t>(sub_frames) * static_cast<uint64_t>(fft_size);
    const uint32_t max_wg_cols = static_cast<uint32_t>(
        std::min<uint64_t>(max_cols, max_wg_invocations / std::max<uint64_t>(inv_per_col, 1ULL)));
    max_cols = max_wg_cols & ~1u;
    if (max_cols < 2u) return DispatchResult::FallbackCpu;
    const uint32_t chunk_cols = std::min(width, max_cols);

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    const GpuBuf* pcm_buf = nullptr;
    size_t pcm_samples = pcm.size();
    uint32_t pcm_mode = 0u;
    if (use_resident) {
        pcm_buf = ctx.find_resident_pcm_locked(decoder, cfg, pcm_samples, pcm_mode);
        if (pcm_buf == nullptr) return DispatchResult::FallbackCpu;
    } else {
        pcm_buf = &ctx.bufs.pcm;
    }

    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
    const VkDeviceSize stg_need =
        (use_resident ? 0u : pcm.size() * sizeof(float)) + win.weights.size() * sizeof(float) +
        starts.size() * sizeof(int32_t) + mel_gpu.size() * sizeof(MelRowSpanGpu) + 256u;

    ctx.ensure_staging_in(stg_need);
    ctx.ensure_staging_out(out_bytes);
    if (!use_resident) ctx.ensure_device_buf(ctx.bufs.pcm, pcm.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win, win.weights.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.starts, starts.size() * sizeof(int32_t));
    if (use_mel) ctx.ensure_device_buf(ctx.bufs.mel_lut, mel_gpu.size() * sizeof(MelRowSpanGpu));
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);

    const uint32_t max_fft_batch = next_pow2_clamped(chunk_cols * sub_frames, 32u);
    ctx.ensure_device_buf(ctx.bufs.fft_0, static_cast<VkDeviceSize>(max_fft_batch) * (fft_size + 2u) * sizeof(float));

    // Upload static inputs once, then run chunked FFT + mag/Mel projection
    for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
        if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const uint32_t bcols = std::min(chunk_cols, width - col_base);
        const uint32_t num_ffts = bcols * sub_frames;
        const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
        auto& plan = ctx.get_r2c_plan(fft_size, fft_batch, 0u, ctx.bufs.fft_0);

        VkCommandBuffer cmd = ctx.begin_cmd();
        if (col_base == 0) {
            VkDeviceSize cur = 0;
            if (!use_resident) ctx.upload_buf(cmd, ctx.bufs.pcm, pcm.data(), pcm.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win, win.weights.data(), win.weights.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.starts, starts.data(), starts.size() * sizeof(int32_t), cur);
            if (use_mel) ctx.upload_buf(cmd, ctx.bufs.mel_lut, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
            VulkanContext::barrier_compute(cmd);
        }

        // Window + zero-pad
        {
            struct Pc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase, pcmMode; } pc{
                num_ffts, win_len, fft_size, static_cast<uint32_t>(pcm_samples), col_base * sub_frames, pcm_mode};
            VkDescriptorSet ds = ctx.alloc_ds(ctx.pipes.stft_win, {pcm_buf, &ctx.bufs.win, &ctx.bufs.starts, &ctx.bufs.fft_0});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.stft_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            const uint32_t wg_x = static_cast<uint32_t>(
                (static_cast<uint64_t>(num_ffts) * static_cast<uint64_t>(fft_size) + 255ULL) / 256ULL);
            vkCmdDispatch(cmd, wg_x, 1, 1);
            VulkanContext::clear_r2c_unused_batches(cmd, ctx.bufs.fft_0, fft_size, num_ffts, fft_batch);
            VulkanContext::barrier_compute(cmd);
        }

        // Batched R2C FFT
        ctx.record_r2c(cmd, plan);
        VulkanContext::barrier_compute(cmd);

        // Magnitude -> dB (+ optional Mel LUT) -> packed uint16
        {
            const float inv_gc = static_cast<float>(1.0 / std::max(win.coherent_gain, 1e-12));
            struct Pc {
                uint32_t width, colBase, batchCols, subFrames, srcBins, outRows, useMel;
                float invGc, invGcTwo;
            } pc{width, col_base, bcols, sub_frames, bins, out_rows, use_mel ? 1u : 0u, inv_gc, 2.0f * inv_gc};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.stft_mag,
                {&ctx.bufs.fft_0, use_mel ? &ctx.bufs.mel_lut : &ctx.bufs.dummy, &ctx.bufs.out_q});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_mag.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_mag.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.stft_mag.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            const uint32_t bhalf = (bcols + 1u) / 2u;
            vkCmdDispatch(cmd, (bhalf + 15u) / 16u, (out_rows + 15u) / 16u, 1);
        }

        if (col_base + bcols >= width) {
            VulkanContext::barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        }
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = out_rows;
    out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, out_rows, out_tile);
    return DispatchResult::Rendered;
}

// =========================================================================
// 2. STFT 2D Reassignment (Linear & Mel, chunked for huge FFT up to 262144)
// =========================================================================
DispatchResult run_stft_reassigned(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint32_t win_len = cfg.window_size;
    const uint32_t fft_size = cfg.fft_size();
    const uint32_t bins = cfg.num_bins();
    const int64_t half_win = static_cast<int64_t>(win_len / 2u);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const double hop_min_d = std::floor(static_cast<double>(win_len) * (1.0 - static_cast<double>(cfg.overlap_ratio)));
    const int64_t hop_min = std::max<int64_t>(8, static_cast<int64_t>(hop_min_d));
    if (step_samples > 2 * hop_min) {
        // Coarse LOD: delegate to CPU 1D FSST peak-pooled reassignment (never downgrade to blurry smooth STFT)
        return DispatchResult::FallbackCpu;
    }

    const double zp = static_cast<double>(fft_size) / static_cast<double>(std::max(1u, win_len));
    const double max_dk = std::max(2.5, 2.5 * zp);
    const double max_dx = std::clamp(0.35 * static_cast<double>(win_len) / static_cast<double>(step_samples), 1.0, 8.0);
    const int64_t halo = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(max_dx)), 1, 8);

    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
    const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples;
    int64_t read_start = halo_first - half_win;
    const int64_t read_end = halo_last + static_cast<int64_t>(win_len) - half_win;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(win_len, read_end - read_start));

    // Guard sq/raw accumulator buffer size (width * bins * 4 bytes <= 128 MB -> up to 65536 FFT = 67 MB)
    const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(width) * bins * sizeof(float);
    if (grid_bytes > 160ULL * 1024u * 1024u) {
        return DispatchResult::FallbackCpu;
    }

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    std::vector<float> pcm;
    if (use_resident) {
        read_start = 0;
    } else {
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    }

    const ReassignWindowSet rwin = make_reassign_windows(cfg.window_fn, win_len, fft_size, cfg.kaiser_beta);
    const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel ? info.tile_height : bins;
    std::vector<MelRowSpanGpu> mel_gpu;
    std::vector<float> inv_e;
    if (use_mel) {
        mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
    } else {
        inv_e.assign(out_rows, 1.0f);
    }

    const uint32_t total_cols = width + static_cast<uint32_t>(2 * halo);
    std::vector<int32_t> starts(total_cols);
    for (uint32_t c = 0; c < total_cols; ++c) {
        const int64_t rel_x = static_cast<int64_t>(c) - halo;
        const int64_t center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
        starts[c] = static_cast<int32_t>((center - half_win) - read_start);
    }

    // Chunk columns so 3 * chunk * (fft_size + 2) * 4 <= 96 MB and dispatch stays within maxComputeWorkGroupCount[0]
    const VkDeviceSize per_col_3 = 3ULL * static_cast<VkDeviceSize>(fft_size + 2u) * sizeof(float);
    const uint32_t max_mem_cols = static_cast<uint32_t>(
        std::max<VkDeviceSize>(16, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(per_col_3, 1)));
    const uint32_t max_wg_cols = static_cast<uint32_t>(std::max<uint64_t>(
        1ULL, (static_cast<uint64_t>(ctx.max_compute_work_group_count_x()) * 256ULL) / std::max<uint64_t>(fft_size, 1ULL)));
    const uint32_t chunk_cols = std::min(total_cols, std::min(max_mem_cols, max_wg_cols));

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    const GpuBuf* pcm_buf = nullptr;
    size_t pcm_samples = pcm.size();
    uint32_t pcm_mode = 0u;
    if (use_resident) {
        pcm_buf = ctx.find_resident_pcm_locked(decoder, cfg, pcm_samples, pcm_mode);
        if (pcm_buf == nullptr) return DispatchResult::FallbackCpu;
    } else {
        pcm_buf = &ctx.bufs.pcm;
    }

    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
    const VkDeviceSize stg_need =
        (use_resident ? 0u : pcm.size() * sizeof(float)) + 3u * win_len * sizeof(float) +
        starts.size() * sizeof(int32_t) + mel_gpu.size() * sizeof(MelRowSpanGpu) +
        inv_e.size() * sizeof(float) + 256u;

    ctx.ensure_staging_in(stg_need);
    ctx.ensure_staging_out(out_bytes);
    if (!use_resident) ctx.ensure_device_buf(ctx.bufs.pcm, pcm.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win, win_len * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win_dg, win_len * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win_tg, win_len * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.starts, starts.size() * sizeof(int32_t));
    if (use_mel) ctx.ensure_device_buf(ctx.bufs.mel_lut, mel_gpu.size() * sizeof(MelRowSpanGpu));
    else ctx.ensure_device_buf(ctx.bufs.inv_e, inv_e.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.sq, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.raw, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);

    const uint32_t max_batch = next_pow2_clamped(chunk_cols, 32u);
    const VkDeviceSize fft_bytes = static_cast<VkDeviceSize>(max_batch) * (fft_size + 2u) * sizeof(float);
    ctx.ensure_device_buf(ctx.bufs.fft_0, fft_bytes);
    ctx.ensure_device_buf(ctx.bufs.fft_1, fft_bytes);
    ctx.ensure_device_buf(ctx.bufs.fft_2, fft_bytes);

    const float inv_gc = static_cast<float>(1.0 / std::max(rwin.base.coherent_gain, 1e-12));
    const float pow_edge = inv_gc * inv_gc;
    const float pow_int = 4.0f * pow_edge;
    const float dk_factor = static_cast<float>(static_cast<double>(fft_size) / kTwoPi);
    const float inv_step = static_cast<float>(1.0 / static_cast<double>(step_samples));

    for (uint32_t c_base = 0; c_base < total_cols; c_base += chunk_cols) {
        if (c_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const uint32_t bcols = std::min(chunk_cols, total_cols - c_base);
        const uint32_t fft_batch = next_pow2_clamped(bcols, 32u);
        auto& plan0 = ctx.get_r2c_plan(fft_size, fft_batch, 0u, ctx.bufs.fft_0);
        auto& plan1 = ctx.get_r2c_plan(fft_size, fft_batch, 1u, ctx.bufs.fft_1);
        auto& plan2 = ctx.get_r2c_plan(fft_size, fft_batch, 2u, ctx.bufs.fft_2);
        CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

        VkCommandBuffer cmd = ctx.begin_cmd();
        if (c_base == 0) {
            VkDeviceSize cur = 0;
            if (!use_resident) ctx.upload_buf(cmd, ctx.bufs.pcm, pcm.data(), pcm.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win, rwin.base.weights.data(), win_len * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win_dg, rwin.deriv.data(), win_len * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win_tg, rwin.ramp.data(), win_len * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.starts, starts.data(), starts.size() * sizeof(int32_t), cur);
            if (use_mel) ctx.upload_buf(cmd, ctx.bufs.mel_lut, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
            else ctx.upload_buf(cmd, ctx.bufs.inv_e, inv_e.data(), inv_e.size() * sizeof(float), cur);
            vkCmdFillBuffer(cmd, ctx.bufs.sq.buf, 0, grid_bytes, 0u);
            vkCmdFillBuffer(cmd, ctx.bufs.raw.buf, 0, grid_bytes, 0u);
            VulkanContext::barrier_compute(cmd);
        }

        // Pack 3 windows (g, dg, tg)
        struct WinPc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase, pcmMode; } wpc{
            bcols, win_len, fft_size, static_cast<uint32_t>(pcm_samples), c_base, pcm_mode};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.pipe);
        vkCmdPushConstants(cmd, ctx.pipes.stft_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(wpc), &wpc);
        const uint32_t wg_win = static_cast<uint32_t>(
            (static_cast<uint64_t>(bcols) * static_cast<uint64_t>(fft_size) + 255ULL) / 256ULL);
        const GpuBuf* wins[3] = {&ctx.bufs.win, &ctx.bufs.win_dg, &ctx.bufs.win_tg};
        GpuBuf* ffts[3] = {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2};
        for (int w = 0; w < 3; ++w) {
            VkDescriptorSet ds = ctx.alloc_ds(ctx.pipes.stft_win, {pcm_buf, wins[w], &ctx.bufs.starts, ffts[w]});
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.layout, 0, 1, &ds, 0, nullptr);
            vkCmdDispatch(cmd, wg_win, 1, 1);
            VulkanContext::clear_r2c_unused_batches(cmd, *ffts[w], fft_size, bcols, fft_batch);
        }
        VulkanContext::barrier_compute(cmd);

        for (int w = 0; w < 3; ++w) ctx.record_r2c(cmd, *plans[w]);
        VulkanContext::barrier_compute(cmd);

        // 2D Reassignment scatter
        {
            struct RPc {
                uint32_t width, numCols;
                int32_t colStartRel;
                uint32_t srcBins, outBins, kBegin, kEnd;
                float powScaleEdge, powScaleInt, dkFactor, invStepSamples, invEnbw, maxDk, maxDx, yScale;
                uint32_t useBandW;
            } rpc{
                width, bcols, static_cast<int32_t>(c_base) - static_cast<int32_t>(halo),
                bins, bins, 0u, bins,
                pow_edge, pow_int, dk_factor, inv_step, static_cast<float>(rwin.inv_enbw),
                static_cast<float>(max_dk), static_cast<float>(max_dx), 1.0f, 0u};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.reassign_2d,
                {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2, &ctx.bufs.dummy, &ctx.bufs.sq, &ctx.bufs.raw});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.reassign_2d.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.reassign_2d.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.reassign_2d.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
            vkCmdDispatch(cmd, (bcols + 15u) / 16u, (bins + 15u) / 16u, 1);
        }

        if (c_base + bcols >= total_cols) {
            VulkanContext::barrier_compute(cmd);
            struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                width, 1u, bins, out_rows, use_mel ? 1u : 0u, 0.88f, 0.12f};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.mel_fin,
                {&ctx.bufs.sq, &ctx.bufs.raw, use_mel ? &ctx.bufs.mel_lut : &ctx.bufs.dummy,
                 use_mel ? &ctx.bufs.dummy : &ctx.bufs.inv_e, &ctx.bufs.out_q});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.mel_fin.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
            vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (out_rows + 15u) / 16u, 1);
            VulkanContext::barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        }
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = out_rows;
    out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, out_rows, out_tile);
    return DispatchResult::Rendered;
}

// =========================================================================
// 3. Multi-Res 3-Band Smooth (Linear & Mel, sub_frames >= 1)
// =========================================================================
DispatchResult run_multires_smooth(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const MultiResBandPlan bplan = plan_multires_bands(cfg);
    const auto& band_wins = bplan.win_sizes;
    const auto& band_ffts = bplan.fft_sizes;
    const uint32_t max_win = bplan.max_win;
    const uint32_t max_fft = bplan.max_fft;
    const uint32_t bins = bplan.raw_bins;
    const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel ? info.tile_height : bins;

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const int64_t fine_hop = std::max<int64_t>(
        8, static_cast<int64_t>(std::floor(static_cast<double>(bplan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
    uint32_t sub_frames = 1u;
    if (step_samples > 2 * fine_hop) {
        const int64_t ratio = step_samples / std::max<int64_t>(fine_hop, static_cast<int64_t>(bplan.short_win / 2u));
        const int64_t max_subs = (max_fft >= 16384u && step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 4;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    const int64_t half_max = static_cast<int64_t>(max_win / 2u);
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t last_center = static_cast<int64_t>(col_start + width - 1u) * step_samples +
        (sub_frames > 1u ? step_samples : 0);
    int64_t read_start = first_center - (sub_frames > 1u ? step_samples / 2 : 0) - half_max;
    const int64_t read_end = last_center + static_cast<int64_t>(max_win) - half_max;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    std::vector<float> pcm;
    if (use_resident) {
        read_start = 0;
    } else {
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    }

    std::array<WindowData, 3> wins;
    for (size_t b = 0; b < 3; ++b) {
        wins[b] = make_window(cfg.window_fn, band_wins[b], cfg.kaiser_beta);
    }

    // Build per-band starts buffers (3 * width * sub_frames)
    const uint32_t total_ffts = width * sub_frames;
    std::array<std::vector<int32_t>, 3> band_starts;
    for (size_t b = 0; b < 3; ++b) {
        band_starts[b].resize(total_ffts);
        const int64_t hw = static_cast<int64_t>(band_wins[b] / 2u);
        for (uint32_t x = 0; x < width; ++x) {
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            if (sub_frames == 1u) {
                band_starts[b][x] = static_cast<int32_t>((col_center - hw) - read_start);
            } else {
                for (uint32_t s = 0; s < sub_frames; ++s) {
                    const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                    const int64_t sc = col_center + static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
                    band_starts[b][static_cast<size_t>(x) * sub_frames + s] =
                        static_cast<int32_t>((sc - hw) - read_start);
                }
            }
        }
    }

    std::vector<MelRowSpanGpu> mel_all;
    std::vector<BlendRowGpu> blend_rows(out_rows);
    if (use_mel) {
        mel_all.resize(static_cast<size_t>(out_rows) * 3u);
        for (size_t b = 0; b < 3; ++b) {
            auto packed = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, band_ffts[b] / 2u + 1u, static_cast<double>(sr) * 0.5));
            std::memcpy(mel_all.data() + b * out_rows, packed.data(), out_rows * sizeof(MelRowSpanGpu));
        }
        const double m_max = hz_to_mel(static_cast<double>(sr) * 0.5);
        const double inv_m1 = 1.0 / static_cast<double>(std::max(1u, out_rows - 1u));
        for (uint32_t y = 0; y < out_rows; ++y) {
            const double f = mel_to_hz(m_max * static_cast<double>(y) * inv_m1);
            if (f < 560.0) blend_rows[y] = {0, 0, 0.0f, 0.0f, 0.0f, 0, 0, 0};
            else if (f < 1000.0) blend_rows[y] = {0, 1, smoothstep_log(f, 560.0, 1000.0), 0.0f, 0.0f, 0, 0, 0};
            else if (f < 2250.0) blend_rows[y] = {1, 1, 0.0f, 0.0f, 0.0f, 0, 0, 0};
            else if (f < 4000.0) blend_rows[y] = {1, 2, smoothstep_log(f, 2250.0, 4000.0), 0.0f, 0.0f, 0, 0, 0};
            else blend_rows[y] = {2, 2, 0.0f, 0.0f, 0.0f, 0, 0, 0};
        }
    } else {
        const double hz_per_bin = static_cast<double>(sr) / static_cast<double>(max_fft);
        for (uint32_t k = 0; k < bins; ++k) {
            const double f = static_cast<double>(k) * hz_per_bin;
            uint32_t b0 = 0, b1 = 0;
            float t = 0.0f;
            if (f < 560.0) { b0 = 0; b1 = 0; }
            else if (f < 1000.0) { b0 = 0; b1 = 1; t = smoothstep_log(f, 560.0, 1000.0); }
            else if (f < 2250.0) { b0 = 1; b1 = 1; }
            else if (f < 4000.0) { b0 = 1; b1 = 2; t = smoothstep_log(f, 2250.0, 4000.0); }
            else { b0 = 2; b1 = 2; }
            const float r0 = static_cast<float>(band_ffts[b0]) / static_cast<float>(max_fft);
            const float r1 = static_cast<float>(band_ffts[b1]) / static_cast<float>(max_fft);
            blend_rows[k] = {b0, b1, t, static_cast<float>(k) * r0, static_cast<float>(k) * r1, 0, 0, 0};
        }
    }

    const VkDeviceSize bytes_per_col = static_cast<VkDeviceSize>(sub_frames) *
        static_cast<VkDeviceSize>(band_ffts[0] + band_ffts[1] + band_ffts[2] + 6u) * sizeof(float);
    uint32_t max_cols = static_cast<uint32_t>(std::max<VkDeviceSize>(2, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(bytes_per_col, 1)));
    const uint64_t max_wg_invocations = static_cast<uint64_t>(ctx.max_compute_work_group_count_x()) * 256ULL;
    const uint64_t inv_per_col = static_cast<uint64_t>(sub_frames) * static_cast<uint64_t>(max_fft);
    const uint32_t max_wg_cols = static_cast<uint32_t>(
        std::min<uint64_t>(max_cols, max_wg_invocations / std::max<uint64_t>(inv_per_col, 1ULL)));
    max_cols = max_wg_cols & ~1u;
    if (max_cols < 2u) return DispatchResult::FallbackCpu;
    const uint32_t chunk_cols = std::min(width, max_cols);

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    const GpuBuf* pcm_buf = nullptr;
    size_t pcm_samples = pcm.size();
    uint32_t pcm_mode = 0u;
    if (use_resident) {
        pcm_buf = ctx.find_resident_pcm_locked(decoder, cfg, pcm_samples, pcm_mode);
        if (pcm_buf == nullptr) return DispatchResult::FallbackCpu;
    } else {
        pcm_buf = &ctx.bufs.pcm;
    }

    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
    const VkDeviceSize stg_need =
        (use_resident ? 0u : pcm.size() * sizeof(float)) +
        (band_wins[0] + band_wins[1] + band_wins[2]) * sizeof(float) +
        3u * total_ffts * sizeof(int32_t) +
        mel_all.size() * sizeof(MelRowSpanGpu) +
        blend_rows.size() * sizeof(BlendRowGpu) + 512u;

    ctx.ensure_staging_in(stg_need);
    ctx.ensure_staging_out(out_bytes);
    if (!use_resident) ctx.ensure_device_buf(ctx.bufs.pcm, pcm.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win, band_wins[0] * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win_dg, band_wins[1] * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.win_tg, band_wins[2] * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.starts, 3u * total_ffts * sizeof(int32_t));
    if (use_mel) ctx.ensure_device_buf(ctx.bufs.mel_lut, mel_all.size() * sizeof(MelRowSpanGpu));
    ctx.ensure_device_buf(ctx.bufs.blend_lut, blend_rows.size() * sizeof(BlendRowGpu));
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);

    const uint32_t max_batch = next_pow2_clamped(chunk_cols * sub_frames, 32u);
    ctx.ensure_device_buf(ctx.bufs.fft_0, static_cast<VkDeviceSize>(max_batch) * (band_ffts[0] + 2u) * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.fft_1, static_cast<VkDeviceSize>(max_batch) * (band_ffts[1] + 2u) * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.fft_2, static_cast<VkDeviceSize>(max_batch) * (band_ffts[2] + 2u) * sizeof(float));

    std::vector<int32_t> flat_starts(3u * total_ffts);
    for (size_t b = 0; b < 3; ++b) {
        std::memcpy(flat_starts.data() + b * total_ffts, band_starts[b].data(), total_ffts * sizeof(int32_t));
    }

    const GpuBuf* win_bufs[3] = {&ctx.bufs.win, &ctx.bufs.win_dg, &ctx.bufs.win_tg};
    GpuBuf* fft_bufs[3] = {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2};

    for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
        if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const uint32_t bcols = std::min(chunk_cols, width - col_base);
        const uint32_t num_ffts = bcols * sub_frames;
        const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
        auto& plan0 = ctx.get_r2c_plan(band_ffts[0], fft_batch, 0u, ctx.bufs.fft_0);
        auto& plan1 = ctx.get_r2c_plan(band_ffts[1], fft_batch, 1u, ctx.bufs.fft_1);
        auto& plan2 = ctx.get_r2c_plan(band_ffts[2], fft_batch, 2u, ctx.bufs.fft_2);
        CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

        VkCommandBuffer cmd = ctx.begin_cmd();
        if (col_base == 0) {
            VkDeviceSize cur = 0;
            if (!use_resident) ctx.upload_buf(cmd, ctx.bufs.pcm, pcm.data(), pcm.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win, wins[0].weights.data(), band_wins[0] * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win_dg, wins[1].weights.data(), band_wins[1] * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.win_tg, wins[2].weights.data(), band_wins[2] * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.starts, flat_starts.data(), flat_starts.size() * sizeof(int32_t), cur);
            if (use_mel) ctx.upload_buf(cmd, ctx.bufs.mel_lut, mel_all.data(), mel_all.size() * sizeof(MelRowSpanGpu), cur);
            ctx.upload_buf(cmd, ctx.bufs.blend_lut, blend_rows.data(), blend_rows.size() * sizeof(BlendRowGpu), cur);
            VulkanContext::barrier_compute(cmd);
        }

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.pipe);
        for (uint32_t b = 0; b < 3; ++b) {
            struct Pc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase, pcmMode; } pc{
                num_ffts, band_wins[b], band_ffts[b], static_cast<uint32_t>(pcm_samples),
                b * total_ffts + col_base * sub_frames, pcm_mode};
            VkDescriptorSet ds = ctx.alloc_ds(ctx.pipes.stft_win, {pcm_buf, win_bufs[b], &ctx.bufs.starts, fft_bufs[b]});
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.stft_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            const uint32_t wg_x = static_cast<uint32_t>(
                (static_cast<uint64_t>(num_ffts) * static_cast<uint64_t>(band_ffts[b]) + 255ULL) / 256ULL);
            vkCmdDispatch(cmd, wg_x, 1, 1);
            VulkanContext::clear_r2c_unused_batches(cmd, *fft_bufs[b], band_ffts[b], num_ffts, fft_batch);
        }
        VulkanContext::barrier_compute(cmd);

        for (uint32_t b = 0; b < 3; ++b) ctx.record_r2c(cmd, *plans[b]);
        VulkanContext::barrier_compute(cmd);

        {
            struct BPc {
                uint32_t width, colBase, batchCols, subFrames, outRows, useMel;
                uint32_t bins0, bins1, bins2;
                float invGc0, invGc1, invGc2;
            } bpc{
                width, col_base, bcols, sub_frames, out_rows, use_mel ? 1u : 0u,
                band_ffts[0] / 2u + 1u, band_ffts[1] / 2u + 1u, band_ffts[2] / 2u + 1u,
                static_cast<float>(1.0 / std::max(wins[0].coherent_gain, 1e-12)),
                static_cast<float>(1.0 / std::max(wins[1].coherent_gain, 1e-12)),
                static_cast<float>(1.0 / std::max(wins[2].coherent_gain, 1e-12))};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.multires_blend,
                {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2,
                 use_mel ? &ctx.bufs.mel_lut : &ctx.bufs.dummy, &ctx.bufs.blend_lut, &ctx.bufs.out_q});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.multires_blend.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.multires_blend.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.multires_blend.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(bpc), &bpc);
            const uint32_t bhalf = (bcols + 1u) / 2u;
            vkCmdDispatch(cmd, (bhalf + 15u) / 16u, (out_rows + 15u) / 16u, 1);
        }

        if (col_base + bcols >= width) {
            VulkanContext::barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        }
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = out_rows;
    out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, out_rows, out_tile);
    return DispatchResult::Rendered;
}

// =========================================================================
// 4. Multi-Res 3-Band 2D Reassignment (28x faster than CPU on RTX 3070 Ti!)
// =========================================================================
DispatchResult run_multires_reassigned(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const MultiResBandPlan bplan = plan_multires_bands(cfg);
    const auto& band_wins = bplan.win_sizes;
    const auto& band_ffts = bplan.fft_sizes;
    const uint32_t max_win = bplan.max_win;
    const uint32_t max_fft = bplan.max_fft;
    const uint32_t bins = bplan.raw_bins;
    const bool use_mel = (info.freq_axis == FreqAxisMapping::Mel);
    const uint32_t out_rows = use_mel ? info.tile_height : bins;

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    const int64_t fine_hop = std::max<int64_t>(
        8, static_cast<int64_t>(std::floor(static_cast<double>(bplan.short_win) * (1.0 - static_cast<double>(cfg.overlap_ratio)))));
    if (step_samples > 2 * fine_hop) {
        // Coarse LOD: delegate to CPU 3-band 1D FSST peak-pooled reassignment
        return DispatchResult::FallbackCpu;
    }

    const double max_dx_global = std::clamp(0.35 * static_cast<double>(max_win) / static_cast<double>(step_samples), 1.0, 8.0);
    const int64_t halo = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(max_dx_global)), 1, 8);

    const int64_t half_max = static_cast<int64_t>(max_win / 2u);
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
    const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples;
    int64_t read_start = halo_first - half_max;
    const int64_t read_end = halo_last + static_cast<int64_t>(max_win) - half_max;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(max_win, read_end - read_start));

    const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(width) * bins * sizeof(float);
    if (grid_bytes > 160ULL * 1024u * 1024u) return DispatchResult::FallbackCpu;

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    std::vector<float> pcm;
    if (use_resident) {
        read_start = 0;
    } else {
        if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    }

    std::array<ReassignWindowSet, 3> rwins;
    std::array<std::vector<float>, 3> band_w;
    std::array<uint32_t, 3> k_begin{};
    std::array<uint32_t, 3> k_end{};
    for (size_t b = 0; b < 3; ++b) {
        rwins[b] = make_reassign_windows(cfg.window_fn, band_wins[b], band_ffts[b], cfg.kaiser_beta);
        const uint32_t b_bins = band_ffts[b] / 2u + 1u;
        const double b_hz = static_cast<double>(sr) / static_cast<double>(band_ffts[b]);
        band_w[b].resize(b_bins, 0.0f);
        uint32_t lo = b_bins, hi = 0u;
        for (uint32_t k = 0; k < b_bins; ++k) {
            const double f = static_cast<double>(k) * b_hz;
            float w = 0.0f;
            if (b == 0u) w = (f < 560.0) ? 1.0f : (f < 1000.0 ? (1.0f - smoothstep_log(f, 560.0, 1000.0)) : 0.0f);
            else if (b == 1u) {
                if (f >= 560.0 && f < 1000.0) w = smoothstep_log(f, 560.0, 1000.0);
                else if (f >= 1000.0 && f < 2250.0) w = 1.0f;
                else if (f >= 2250.0 && f < 4000.0) w = 1.0f - smoothstep_log(f, 2250.0, 4000.0);
            } else {
                w = (f >= 4000.0) ? 1.0f : (f >= 2250.0 ? smoothstep_log(f, 2250.0, 4000.0) : 0.0f);
            }
            band_w[b][k] = w;
            if (w > 1e-5f) { lo = std::min(lo, k); hi = k + 1u; }
        }
        k_begin[b] = lo;
        k_end[b] = hi;
    }

    std::vector<MelRowSpanGpu> mel_gpu;
    std::vector<float> inv_e;
    if (use_mel) mel_gpu = pack_mel_lut_gpu(MelProjectionLut::build(out_rows, bins, static_cast<double>(sr) * 0.5));
    else inv_e.assign(out_rows, 1.0f);

    const uint32_t total_cols = width + static_cast<uint32_t>(2 * halo);
    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * out_rows * sizeof(uint32_t);
    const float inv_step = static_cast<float>(1.0 / static_cast<double>(step_samples));

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    const GpuBuf* pcm_buf = nullptr;
    size_t pcm_samples = pcm.size();
    uint32_t pcm_mode = 0u;
    if (use_resident) {
        pcm_buf = ctx.find_resident_pcm_locked(decoder, cfg, pcm_samples, pcm_mode);
        if (pcm_buf == nullptr) return DispatchResult::FallbackCpu;
    } else {
        pcm_buf = &ctx.bufs.pcm;
    }

    ctx.ensure_staging_in(std::max<VkDeviceSize>(
        (use_resident ? 0u : pcm.size() * sizeof(float)) + 256u * 1024u, 2ULL * 1024u * 1024u));
    ctx.ensure_staging_out(out_bytes);
    if (!use_resident) ctx.ensure_device_buf(ctx.bufs.pcm, pcm.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.sq, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.raw, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);
    if (use_mel) ctx.ensure_device_buf(ctx.bufs.mel_lut, mel_gpu.size() * sizeof(MelRowSpanGpu));
    else ctx.ensure_device_buf(ctx.bufs.inv_e, inv_e.size() * sizeof(float));

    // Upload PCM (only if not resident) + clear grids once
    {
        VkCommandBuffer cmd = ctx.begin_cmd();
        VkDeviceSize cur = 0;
        if (!use_resident) ctx.upload_buf(cmd, ctx.bufs.pcm, pcm.data(), pcm.size() * sizeof(float), cur);
        if (use_mel) ctx.upload_buf(cmd, ctx.bufs.mel_lut, mel_gpu.data(), mel_gpu.size() * sizeof(MelRowSpanGpu), cur);
        else ctx.upload_buf(cmd, ctx.bufs.inv_e, inv_e.data(), inv_e.size() * sizeof(float), cur);
        vkCmdFillBuffer(cmd, ctx.bufs.sq.buf, 0, grid_bytes, 0u);
        vkCmdFillBuffer(cmd, ctx.bufs.raw.buf, 0, grid_bytes, 0u);
        ctx.submit_wait(cmd);
    }

    // Process each band sequentially (3 bands), chunked for huge FFTs
    for (uint32_t b = 0; b < 3; ++b) {
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        if (k_begin[b] >= k_end[b]) continue;

        const uint32_t wlen = band_wins[b];
        const uint32_t bfft = band_ffts[b];
        const uint32_t b_bins = bfft / 2u + 1u;
        const int64_t hw = static_cast<int64_t>(wlen / 2u);
        std::vector<int32_t> starts(total_cols);
        for (uint32_t c = 0; c < total_cols; ++c) {
            const int64_t rel_x = static_cast<int64_t>(c) - halo;
            const int64_t center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
            starts[c] = static_cast<int32_t>((center - hw) - read_start);
        }

        const VkDeviceSize per_col_3 = 3ULL * static_cast<VkDeviceSize>(bfft + 2u) * sizeof(float);
        const uint32_t max_mem_cols = static_cast<uint32_t>(
            std::max<VkDeviceSize>(16, (96ULL * 1024u * 1024u) / std::max<VkDeviceSize>(per_col_3, 1)));
        const uint32_t max_wg_cols = static_cast<uint32_t>(std::max<uint64_t>(
            1ULL, (static_cast<uint64_t>(ctx.max_compute_work_group_count_x()) * 256ULL) / std::max<uint64_t>(bfft, 1ULL)));
        const uint32_t chunk_cols = std::min(total_cols, std::min(max_mem_cols, max_wg_cols));
        const uint32_t max_batch = next_pow2_clamped(chunk_cols, 32u);
        const VkDeviceSize fft_bytes = static_cast<VkDeviceSize>(max_batch) * (bfft + 2u) * sizeof(float);

        ctx.ensure_device_buf(ctx.bufs.win, wlen * sizeof(float));
        ctx.ensure_device_buf(ctx.bufs.win_dg, wlen * sizeof(float));
        ctx.ensure_device_buf(ctx.bufs.win_tg, wlen * sizeof(float));
        ctx.ensure_device_buf(ctx.bufs.starts, starts.size() * sizeof(int32_t));
        ctx.ensure_device_buf(ctx.bufs.band_w, band_w[b].size() * sizeof(float));
        ctx.ensure_device_buf(ctx.bufs.fft_0, fft_bytes);
        ctx.ensure_device_buf(ctx.bufs.fft_1, fft_bytes);
        ctx.ensure_device_buf(ctx.bufs.fft_2, fft_bytes);

        const float inv_gc = static_cast<float>(1.0 / std::max(rwins[b].base.coherent_gain, 1e-12));
        const float pow_edge = inv_gc * inv_gc;
        const float pow_int = 4.0f * pow_edge;
        const float dk_factor = static_cast<float>(static_cast<double>(bfft) / kTwoPi);
        const double zp_b = static_cast<double>(bfft) / static_cast<double>(std::max(1u, wlen));
        const float max_dk = static_cast<float>(std::max(2.5, 2.5 * zp_b));
        const float max_dx = static_cast<float>(std::clamp(0.35 * static_cast<double>(wlen) / static_cast<double>(step_samples), 1.0, 8.0));
        const float y_scale = static_cast<float>(static_cast<double>(max_fft) / static_cast<double>(bfft));

        for (uint32_t c_base = 0; c_base < total_cols; c_base += chunk_cols) {
            const uint32_t bcols = std::min(chunk_cols, total_cols - c_base);
            const uint32_t fft_batch = next_pow2_clamped(bcols, 32u);
            auto& plan0 = ctx.get_r2c_plan(bfft, fft_batch, 0u, ctx.bufs.fft_0);
            auto& plan1 = ctx.get_r2c_plan(bfft, fft_batch, 1u, ctx.bufs.fft_1);
            auto& plan2 = ctx.get_r2c_plan(bfft, fft_batch, 2u, ctx.bufs.fft_2);
            CachedFftPlan* plans[3] = {&plan0, &plan1, &plan2};

            VkCommandBuffer cmd = ctx.begin_cmd();
            if (c_base == 0) {
                VkDeviceSize cur = 0;
                ctx.upload_buf(cmd, ctx.bufs.win, rwins[b].base.weights.data(), wlen * sizeof(float), cur);
                ctx.upload_buf(cmd, ctx.bufs.win_dg, rwins[b].deriv.data(), wlen * sizeof(float), cur);
                ctx.upload_buf(cmd, ctx.bufs.win_tg, rwins[b].ramp.data(), wlen * sizeof(float), cur);
                ctx.upload_buf(cmd, ctx.bufs.starts, starts.data(), starts.size() * sizeof(int32_t), cur);
                ctx.upload_buf(cmd, ctx.bufs.band_w, band_w[b].data(), band_w[b].size() * sizeof(float), cur);
                VulkanContext::barrier_compute(cmd);
            }

            struct WinPc { uint32_t numFfts, winLen, fftSize, pcmLen, centerBase, pcmMode; } wpc{
                bcols, wlen, bfft, static_cast<uint32_t>(pcm_samples), c_base, pcm_mode};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.pipe);
            vkCmdPushConstants(cmd, ctx.pipes.stft_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(wpc), &wpc);
            const uint32_t wg_win = static_cast<uint32_t>(
                (static_cast<uint64_t>(bcols) * static_cast<uint64_t>(bfft) + 255ULL) / 256ULL);
            const GpuBuf* wins[3] = {&ctx.bufs.win, &ctx.bufs.win_dg, &ctx.bufs.win_tg};
            GpuBuf* ffts[3] = {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2};
            for (int w = 0; w < 3; ++w) {
                VkDescriptorSet ds = ctx.alloc_ds(ctx.pipes.stft_win, {pcm_buf, wins[w], &ctx.bufs.starts, ffts[w]});
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.stft_win.layout, 0, 1, &ds, 0, nullptr);
                vkCmdDispatch(cmd, wg_win, 1, 1);
                VulkanContext::clear_r2c_unused_batches(cmd, *ffts[w], bfft, bcols, fft_batch);
            }
            VulkanContext::barrier_compute(cmd);

            for (int w = 0; w < 3; ++w) ctx.record_r2c(cmd, *plans[w]);
            VulkanContext::barrier_compute(cmd);

            struct RPc {
                uint32_t width, numCols;
                int32_t colStartRel;
                uint32_t srcBins, outBins, kBegin, kEnd;
                float powScaleEdge, powScaleInt, dkFactor, invStepSamples, invEnbw, maxDk, maxDx, yScale;
                uint32_t useBandW;
            } rpc{
                width, bcols, static_cast<int32_t>(c_base) - static_cast<int32_t>(halo),
                b_bins, bins, k_begin[b], k_end[b],
                pow_edge, pow_int, dk_factor, inv_step, static_cast<float>(rwins[b].inv_enbw),
                max_dk, max_dx, y_scale, 1u};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.reassign_2d,
                {&ctx.bufs.fft_0, &ctx.bufs.fft_1, &ctx.bufs.fft_2, &ctx.bufs.band_w, &ctx.bufs.sq, &ctx.bufs.raw});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.reassign_2d.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.reassign_2d.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.reassign_2d.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(rpc), &rpc);
            vkCmdDispatch(cmd, (bcols + 15u) / 16u, (k_end[b] - k_begin[b] + 15u) / 16u, 1);
            ctx.submit_wait(cmd);
        }
    }

    // Finalize + readback
    {
        VkCommandBuffer cmd = ctx.begin_cmd();
        struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
            width, 1u, bins, out_rows, use_mel ? 1u : 0u, 0.88f, 0.12f};
        VkDescriptorSet ds = ctx.alloc_ds(
            ctx.pipes.mel_fin,
            {&ctx.bufs.sq, &ctx.bufs.raw, use_mel ? &ctx.bufs.mel_lut : &ctx.bufs.dummy,
             use_mel ? &ctx.bufs.dummy : &ctx.bufs.inv_e, &ctx.bufs.out_q});
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.layout, 0, 1, &ds, 0, nullptr);
        vkCmdPushConstants(cmd, ctx.pipes.mel_fin.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
        vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (out_rows + 15u) / 16u, 1);
        VulkanContext::barrier_compute(cmd);
        VkBufferCopy cp{0, 0, out_bytes};
        vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = out_rows;
    out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, out_rows, out_tile);
    return DispatchResult::Rendered;
}

}  // namespace tonemap::dsp::vk::detail

#else

namespace tonemap::dsp::vk {
// Empty translation unit guard for CPU-only builds.
}  // namespace tonemap::dsp::vk

#endif  // defined(TONEMAP_ENABLE_VULKAN)
