#include "vulkan/vulkan_context.hpp"

#if defined(TONEMAP_ENABLE_VULKAN)

#include "dsp/dsp_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace tonemap::dsp::vk::detail {

using tonemap::dsp::detail::MorletBankPlan;
using tonemap::dsp::detail::MorletDirectKernelBank;
using tonemap::dsp::detail::build_morlet_bank_plan;
using tonemap::dsp::detail::build_morlet_direct_kernels;
using tonemap::dsp::detail::make_tukey_window_shared;

namespace {

struct MorletDirectFftParams {
    const MorletBankPlan* bank = nullptr;
    uint32_t width = 0;
    uint64_t col_start = 0;
    int64_t step_samples = 1;
    int64_t first_center = 0;
    bool synchrosqueeze = false;
};

// GPU Direct-FFT Sparse Coarse-LOD Fast Path:
// Whenever a coarse overview tile spans > 4M samples (e.g. LOD 0 of a 4-min 44.1/96 kHz song
// or a 3-hour live recording), skip the 10-stage FIR octave pyramid completely and evaluate
// VQT Morlet / 1D SSWT directly on GPU using compact centered Tukey FFT frames (~10-25 ms/tile!).
DispatchResult run_morlet_direct_fft(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    const MorletDirectFftParams& p,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const auto& bank = *p.bank;
    const uint32_t sr = bank.sr;
    const uint32_t rows = bank.rows;
    const uint32_t width = p.width;
    const uint64_t col_start = p.col_start;
    const int64_t step_samples = p.step_samples;
    const auto& inv_e = bank.inv_target_energy;

    const uint32_t n_fft = bank.sub_plan.direct_fft_size;
    const uint32_t half_fft = n_fft / 2u;
    const uint32_t coarse_subs = bank.sub_plan.coarse_subs;
    const uint32_t virtual_w = width * coarse_subs;
    const double sr_d = static_cast<double>(sr);
    const double inv_n_fft = 1.0 / static_cast<double>(n_fft);

    // Pick VRAM-bounded chunk size (<= 32 MB per FFT batch -> halves 192 kHz 65536-pt submit/fence roundtrips)
    const uint32_t max_chunk_ffts = (n_fft <= 16384u) ? 256u : 128u;
    const uint32_t chunk_cols = std::max(1u, std::min(width, max_chunk_ffts / coarse_subs));

    // Gather PCM outside GPU lock:
    // - Preferred: full-track VRAM resident PCM LRU (0-byte upload, 0 CPU decode on cache hit!)
    // - Fallback (normal songs <= 48 MB tile span): ONE direct batch upload to bufs.oct[0]
    // - Multi-hour recordings (> 48 MB span): sparse per-column reads packed compactly.
    const int64_t span_first = p.first_center -
        (coarse_subs > 1u ? step_samples / 2 : 0) - static_cast<int64_t>(half_fft);
    const int64_t span_last = static_cast<int64_t>(col_start + width - 1u) * step_samples +
        (coarse_subs > 1u ? step_samples : 0) + static_cast<int64_t>(half_fft);
    const size_t span_samples = static_cast<size_t>(std::max<int64_t>(n_fft, span_last - span_first));

    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    const bool direct_pcm_upload = !use_resident && !decoder.exceeds_pcm_cache() && (span_samples <= kMaxGpuPcmSamples);

    std::vector<float> full_pcm;
    std::vector<int32_t> all_centers(virtual_w, 0);
    std::vector<float> packed_frames;

    if (use_resident) {
        for (uint32_t x = 0; x < width; ++x) {
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            for (uint32_t s = 0; s < coarse_subs; ++s) {
                const int64_t center = (coarse_subs == 1u)
                    ? col_center
                    : (col_center + static_cast<int64_t>(std::llround(
                          ((static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5) *
                          static_cast<double>(step_samples))));
                all_centers[x * coarse_subs + s] = static_cast<int32_t>(center);
            }
        }
    } else if (direct_pcm_upload) {
        decoder.read_mono(span_first, span_samples, cfg.channel_mode, cfg.channel_index, full_pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        for (uint32_t x = 0; x < width; ++x) {
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            for (uint32_t s = 0; s < coarse_subs; ++s) {
                const int64_t center = (coarse_subs == 1u)
                    ? col_center
                    : (col_center + static_cast<int64_t>(std::llround(
                          ((static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5) *
                          static_cast<double>(step_samples))));
                all_centers[x * coarse_subs + s] = static_cast<int32_t>(center - span_first);
            }
        }
    } else {
        packed_frames.assign(static_cast<size_t>(virtual_w) * n_fft, 0.0f);
        std::vector<float> tmp_frame;
        for (uint32_t x = 0; x < width; ++x) {
            if ((x & 15u) == 0u && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
            const int64_t col_center = static_cast<int64_t>(col_start + x) * step_samples;
            for (uint32_t s = 0; s < coarse_subs; ++s) {
                const int64_t center = (coarse_subs == 1u)
                    ? col_center
                    : (col_center + static_cast<int64_t>(std::llround(
                          ((static_cast<double>(s) + 0.5) / static_cast<double>(coarse_subs) - 0.5) *
                          static_cast<double>(step_samples))));
                const int64_t f_start = center - static_cast<int64_t>(half_fft);
                decoder.read_mono(f_start, n_fft, cfg.channel_mode, cfg.channel_index, tmp_frame);
                float* dst = packed_frames.data() + static_cast<size_t>(x * coarse_subs + s) * n_fft;
                std::memcpy(dst, tmp_frame.data(), std::min<size_t>(tmp_frame.size(), n_fft) * sizeof(float));
            }
        }
    }

    const uint32_t max_b_ffts = chunk_cols * coarse_subs;
    std::vector<int32_t> chunk_centers(max_b_ffts);
    std::vector<uint32_t> chunk_col_to_fft(max_b_ffts);
    for (uint32_t i = 0; i < max_b_ffts; ++i) {
        chunk_centers[i] = static_cast<int32_t>(i * n_fft + half_fft);
        chunk_col_to_fft[i] = i;
    }

    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * rows * sizeof(uint32_t);
    const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(virtual_w) * rows * sizeof(float);

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    // Build or reuse cached Direct-FFT Morlet kernels (eliminates ~200k exp() per tile)
    const DirectKernCacheKey dkey{sr, rows, n_fft, bank.f_min, bank.f_max, bank.q, bank.gamma_hz};
    if (!(ctx.dir_kern.key == dkey)) {
        MorletDirectKernelBank direct = build_morlet_direct_kernels(bank, n_fft);
        ctx.dir_kern.metas.clear();
        ctx.dir_kern.metas.reserve(direct.kernels.size());
        for (const auto& k : direct.kernels) {
            ctx.dir_kern.metas.push_back(
                {k.row, k.m_lo, k.m_hi, k.w_offset, static_cast<float>(k.max_row_shift), 0.0f, 0u, 0u});
        }
        ctx.dir_kern.weights = std::move(direct.weights);
        ctx.dir_kern.tukey = make_tukey_window_shared(n_fft, 0.25);
        ctx.dir_kern.key = dkey;
    }

    const GpuBuf* pcm_buf = nullptr;
    size_t pcm_samples = full_pcm.size();
    uint32_t pcm_mode = 0u;
    if (use_resident) {
        pcm_buf = ctx.find_resident_pcm_locked(decoder, cfg, pcm_samples, pcm_mode);
        if (pcm_buf == nullptr) return DispatchResult::FallbackCpu;
    } else {
        pcm_buf = &ctx.bufs.oct[0];
    }

    const VkDeviceSize pcm_upload_bytes = use_resident
        ? 0u
        : (direct_pcm_upload
               ? (full_pcm.size() * sizeof(float))
               : (static_cast<VkDeviceSize>(max_b_ffts) * n_fft * sizeof(float)));
    const VkDeviceSize meta_bytes =
        ctx.dir_kern.tukey.size() * sizeof(float) + inv_e.size() * sizeof(float) +
        ctx.dir_kern.metas.size() * sizeof(MorletKernMetaGpu) + ctx.dir_kern.weights.size() * sizeof(float) +
        max_b_ffts * sizeof(int32_t) + chunk_col_to_fft.size() * sizeof(uint32_t) + 512u;

    ctx.ensure_staging_in(pcm_upload_bytes + meta_bytes);
    ctx.ensure_staging_out(out_bytes);
    if (!use_resident) ctx.ensure_device_buf(ctx.bufs.oct[0], pcm_upload_bytes);
    ctx.ensure_device_buf(ctx.bufs.tukey, ctx.dir_kern.tukey.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.inv_e, inv_e.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.kern_meta, ctx.dir_kern.metas.size() * sizeof(MorletKernMetaGpu));
    ctx.ensure_device_buf(ctx.bufs.kern_w, ctx.dir_kern.weights.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.starts, max_b_ffts * sizeof(int32_t));
    ctx.ensure_device_buf(ctx.bufs.col_to_fft, chunk_col_to_fft.size() * sizeof(uint32_t));
    ctx.ensure_device_buf(ctx.bufs.sq, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.raw, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);

    // Always reuse the single fixed batch plan (max_chunk_ffts = 256 / 128 / 64) even on partial
    // last tiles so partial chunks NEVER trigger a ~250 ms cold glslang VkFFT plan compilation!
    const uint32_t fixed_fft_batch = max_chunk_ffts;
    ctx.ensure_device_buf(ctx.bufs.fft_0, static_cast<VkDeviceSize>(fixed_fft_batch) * (n_fft + 2u) * sizeof(float));
    auto& plan = ctx.get_r2c_plan(n_fft, fixed_fft_batch, 0u, ctx.bufs.fft_0);

    const float amp_s = 2.0f / static_cast<float>(n_fft);
    const float pow_s = amp_s * amp_s;
    const uint32_t dir_mode = p.synchrosqueeze ? 1u : 0u;

    for (uint32_t col_base = 0; col_base < width; col_base += chunk_cols) {
        if (col_base > 0 && is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const uint32_t bcols = std::min(chunk_cols, width - col_base);
        const uint32_t b_ffts = bcols * coarse_subs;

        VkCommandBuffer cmd = ctx.begin_cmd();
        VkDeviceSize cur = 0;
        if (col_base == 0) {
            ctx.upload_buf(cmd, ctx.bufs.tukey, ctx.dir_kern.tukey.data(), ctx.dir_kern.tukey.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.inv_e, inv_e.data(), inv_e.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.kern_meta, ctx.dir_kern.metas.data(), ctx.dir_kern.metas.size() * sizeof(MorletKernMetaGpu), cur);
            ctx.upload_buf(cmd, ctx.bufs.kern_w, ctx.dir_kern.weights.data(), ctx.dir_kern.weights.size() * sizeof(float), cur);
            ctx.upload_buf(cmd, ctx.bufs.col_to_fft, chunk_col_to_fft.data(), chunk_col_to_fft.size() * sizeof(uint32_t), cur);
            if (direct_pcm_upload) {
                ctx.upload_buf(cmd, ctx.bufs.oct[0], full_pcm.data(), full_pcm.size() * sizeof(float), cur);
            } else if (!use_resident) {
                ctx.upload_buf(cmd, ctx.bufs.starts, chunk_centers.data(), chunk_centers.size() * sizeof(int32_t), cur);
            }
            vkCmdFillBuffer(cmd, ctx.bufs.sq.buf, 0, grid_bytes, 0u);
            vkCmdFillBuffer(cmd, ctx.bufs.raw.buf, 0, grid_bytes, 0u);
        }
        if (use_resident || direct_pcm_upload) {
            ctx.upload_buf(cmd, ctx.bufs.starts, all_centers.data() + col_base * coarse_subs, b_ffts * sizeof(int32_t), cur);
        } else {
            const float* chunk_src = packed_frames.data() + static_cast<size_t>(col_base * coarse_subs) * n_fft;
            ctx.upload_buf(cmd, ctx.bufs.oct[0], chunk_src, static_cast<size_t>(b_ffts) * n_fft * sizeof(float), cur);
        }
        VulkanContext::barrier_compute(cmd);

        {
            const uint32_t pcm_len_u = (use_resident || direct_pcm_upload)
                ? static_cast<uint32_t>(pcm_samples)
                : (b_ffts * n_fft);
            struct MPc { uint32_t numFfts, nOct, halfN, pcmLen, pcmMode; } mpc{
                b_ffts, n_fft, half_fft, pcm_len_u, pcm_mode};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.morlet_win,
                {pcm_buf, &ctx.bufs.starts, &ctx.bufs.tukey, &ctx.bufs.fft_0});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_win.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_win.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.morlet_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
            vkCmdDispatch(cmd, (b_ffts * n_fft + 255u) / 256u, 1, 1);
            VulkanContext::clear_r2c_unused_batches(cmd, ctx.bufs.fft_0, n_fft, b_ffts, fixed_fft_batch);
            VulkanContext::barrier_compute(cmd);
        }

        ctx.record_r2c(cmd, plan);
        VulkanContext::barrier_compute(cmd);

        {
            struct EPc {
                uint32_t width, rows, numCols;
                int32_t oHalo;
                uint32_t numKernels, specBins, mode;
                float powScale, invNOct, fMin, fMax, invLogRatio, srOct, decimInvStep;
            } epc{
                virtual_w, rows, b_ffts, -static_cast<int32_t>(col_base * coarse_subs),
                rows, half_fft + 1u, dir_mode,
                pow_s, static_cast<float>(inv_n_fft), static_cast<float>(bank.f_min), static_cast<float>(bank.f_max),
                static_cast<float>(bank.inv_log_ratio), static_cast<float>(sr_d), 0.0f};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.morlet_eval,
                {&ctx.bufs.fft_0, &ctx.bufs.col_to_fft, &ctx.bufs.kern_meta, &ctx.bufs.kern_w,
                 &ctx.bufs.dummy, &ctx.bufs.sq, &ctx.bufs.raw});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.morlet_eval.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(epc), &epc);
            vkCmdDispatch(cmd, (b_ffts + 15u) / 16u, (rows + 15u) / 16u, 1);
        }

        if (col_base + bcols >= width) {
            VulkanContext::barrier_compute(cmd);
            const float w_sq = p.synchrosqueeze ? 0.94f : 0.0f;
            const float w_raw = p.synchrosqueeze ? 0.06f : 1.0f;
            struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                width, coarse_subs, rows, rows, 0u, w_sq, w_raw};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.mel_fin,
                {&ctx.bufs.sq, &ctx.bufs.raw, &ctx.bufs.dummy, &ctx.bufs.inv_e, &ctx.bufs.out_q});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.mel_fin.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
            vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (rows + 15u) / 16u, 1);
            VulkanContext::barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        }
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = rows;
    out_tile.header.start_sec = static_cast<double>(p.first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, rows, out_tile);
    return DispatchResult::Rendered;
}

}  // namespace

// =========================================================================
// Wavelet VQT Smooth / SSWT 1D / 2D Reassignment (with sub_frames >= 1!)
// =========================================================================
DispatchResult run_morlet(
    VulkanContext& ctx,
    AudioDecoder& decoder,
    const SpectrogramConfig& cfg,
    const LodInfo& info,
    uint32_t generation_id,
    uint32_t tile_x,
    bool synchrosqueeze,
    bool reassign_time,
    const std::function<bool()>& is_cancelled,
    RenderedTile& out_tile) {
    const uint32_t sr = std::max(1u, decoder.sample_rate());
    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    const MorletBankPlan bank = build_morlet_bank_plan(
        sr, cfg, info, step_samples, synchrosqueeze, reassign_time);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    const uint32_t rows = bank.rows;
    const double f_min = bank.f_min;
    const double f_max = bank.f_max;
    const uint32_t n_oct = bank.n_oct;
    const uint32_t half_n = bank.half_n;
    const uint32_t num_octaves = bank.num_octaves;
    const uint32_t sub_frames = bank.sub_plan.sub_frames;
    const bool enable_2d = bank.enable_2d;
    const uint32_t mode = enable_2d ? 2u : (synchrosqueeze ? 1u : 0u);
    const double inv_log_ratio = bank.inv_log_ratio;
    const int64_t halo = bank.halo;
    const auto& inv_e = bank.inv_target_energy;

    const int64_t max_decim = 1LL << (num_octaves - 1u);
    const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples -
        (sub_frames > 1u ? step_samples / 2 : 0);
    const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);

    auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
        const int64_t r = v % align;
        return r < 0 ? (v - r - align) : (v - r);
    };
    const int64_t read_start = floor_align(halo_first - margin_samples, max_decim);
    const int64_t read_end = halo_last + margin_samples + max_decim;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

    constexpr size_t kMaxOctaveBatchPcm = 4u * 1024u * 1024u;
    if (!enable_2d && read_count > kMaxOctaveBatchPcm) {
        const MorletDirectFftParams dp{
            &bank, width, col_start, step_samples, first_center, synchrosqueeze};
        return run_morlet_direct_fft(ctx, decoder, cfg, info, generation_id, dp, is_cancelled, out_tile);
    }

    if (read_count > kMaxGpuPcmSamples) return DispatchResult::FallbackCpu;

    size_t resident_samples = 0;
    const bool use_resident = ctx.ensure_resident_pcm(decoder, cfg, is_cancelled, resident_samples);
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    std::vector<float> pcm;
    if (!use_resident) {
        decoder.read_mono(read_start, read_count, cfg.channel_mode, cfg.channel_index, pcm);
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    }

    const std::vector<float> tukey = make_tukey_window_shared(n_oct, 0.25);
    const uint32_t virtual_width = width * sub_frames;
    const double inv_step_samples = 1.0 / static_cast<double>(step_samples);

    // Precompute full-rate sample centers for all virtual columns (including halo for 2D)
    // Note: when enable_2d == true, sub_frames == 1 so virtual_width == width!
    struct OctDispatch {
        uint32_t oct = 0;
        uint32_t num_cols = 0;
        int64_t o_halo = 0;
        std::vector<int32_t> unique_centers;
        std::vector<uint32_t> col_to_fft;
        std::vector<MorletKernMetaGpu> metas;
    };
    std::vector<OctDispatch> dispatches;
    size_t max_unique_ffts = 0;
    size_t max_col_to_fft = 0;
    size_t max_kern_metas = 0;
    size_t max_kern_w = 0;

    for (uint32_t o = 0; o < num_octaves; ++o) {
        const auto& oct = bank.octaves[o];
        if (oct.kernels.empty()) continue;
        const int64_t decim = 1LL << o;
        const int64_t o_halo = enable_2d ? oct.halo : 0;
        const uint32_t n_cols = virtual_width + static_cast<uint32_t>(2 * o_halo);

        OctDispatch od;
        od.oct = o;
        od.num_cols = n_cols;
        od.o_halo = o_halo;
        od.col_to_fft.resize(n_cols);
        od.unique_centers.reserve(n_cols);
        od.metas.reserve(oct.kernels.size());
        for (const auto& k : oct.kernels) {
            od.metas.push_back({
                k.row, k.m_lo, k.m_hi, k.w_offset,
                static_cast<float>(k.max_row_shift), static_cast<float>(k.max_col_shift), 0u, 0u});
        }

        int64_t last_c = std::numeric_limits<int64_t>::min();
        for (uint32_t ci = 0; ci < n_cols; ++ci) {
            int64_t sample_center = 0;
            if (sub_frames == 1u) {
                const int64_t rel_x = static_cast<int64_t>(ci) - o_halo;
                sample_center = (static_cast<int64_t>(col_start) + rel_x) * step_samples;
            } else {
                const uint32_t x = ci / sub_frames;
                const uint32_t s = ci - x * sub_frames;
                const double frac = (static_cast<double>(s) + 0.5) / static_cast<double>(sub_frames) - 0.5;
                sample_center = static_cast<int64_t>(col_start + x) * step_samples +
                    static_cast<int64_t>(std::llround(frac * static_cast<double>(step_samples)));
            }
            const int64_t c = (sample_center - read_start + (decim / 2)) / decim;
            if (c != last_c) {
                last_c = c;
                od.unique_centers.push_back(static_cast<int32_t>(c));
            }
            od.col_to_fft[ci] = static_cast<uint32_t>(od.unique_centers.size() - 1u);
        }

        max_unique_ffts = std::max(max_unique_ffts, od.unique_centers.size());
        max_col_to_fft = std::max(max_col_to_fft, od.col_to_fft.size());
        max_kern_metas = std::max(max_kern_metas, od.metas.size());
        max_kern_w = std::max(max_kern_w, oct.weights.size());
        dispatches.push_back(std::move(od));
    }

    const uint32_t out_half_w = (width + 1u) / 2u;
    const VkDeviceSize out_bytes = static_cast<VkDeviceSize>(out_half_w) * rows * sizeof(uint32_t);
    const VkDeviceSize grid_bytes = static_cast<VkDeviceSize>(virtual_width) * rows * sizeof(float);

    std::lock_guard<std::mutex> lock(ctx.submit_mutex());
    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
    if (!ctx.ready()) return DispatchResult::FallbackCpu;

    const GpuBuf* resident_buf = nullptr;
    uint32_t resident_pcm_mode = 0u;
    if (use_resident) {
        resident_buf = ctx.find_resident_pcm_locked(decoder, cfg, resident_samples, resident_pcm_mode);
        if (resident_buf == nullptr) return DispatchResult::FallbackCpu;
    }

    const size_t oct0_samples = use_resident ? read_count : pcm.size();
    const VkDeviceSize max_stg = std::max<VkDeviceSize>(
        (use_resident ? 0u : pcm.size() * sizeof(float)) + tukey.size() * sizeof(float) + inv_e.size() * sizeof(float) + 256u,
        max_unique_ffts * sizeof(int32_t) + max_col_to_fft * sizeof(uint32_t) +
            max_kern_metas * sizeof(MorletKernMetaGpu) + 2u * max_kern_w * sizeof(float) + 512u);

    ctx.ensure_staging_in(max_stg);
    ctx.ensure_staging_out(out_bytes);
    ctx.ensure_device_buf(ctx.bufs.tukey, tukey.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.inv_e, inv_e.size() * sizeof(float));
    ctx.ensure_device_buf(ctx.bufs.sq, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.raw, grid_bytes);
    ctx.ensure_device_buf(ctx.bufs.out_q, out_bytes);
    ctx.ensure_device_buf(ctx.bufs.starts, std::max<size_t>(1, max_unique_ffts) * sizeof(int32_t));
    ctx.ensure_device_buf(ctx.bufs.col_to_fft, std::max<size_t>(1, max_col_to_fft) * sizeof(uint32_t));
    ctx.ensure_device_buf(ctx.bufs.kern_meta, std::max<size_t>(1, max_kern_metas) * sizeof(MorletKernMetaGpu));
    ctx.ensure_device_buf(ctx.bufs.kern_w, std::max<size_t>(1, max_kern_w) * sizeof(float));
    if (enable_2d) ctx.ensure_device_buf(ctx.bufs.kern_dw, std::max<size_t>(1, max_kern_w) * sizeof(float));

    const uint32_t max_fft_batch = next_pow2_clamped(static_cast<uint32_t>(max_unique_ffts), 32u);
    ctx.ensure_device_buf(ctx.bufs.fft_0, static_cast<VkDeviceSize>(max_fft_batch) * (n_oct + 2u) * sizeof(float));

    std::vector<uint32_t> oct_lens(num_octaves);
    oct_lens[0] = static_cast<uint32_t>(oct0_samples);
    ctx.ensure_device_buf(ctx.bufs.oct[0], oct0_samples * sizeof(float));
    for (uint32_t o = 1; o < num_octaves; ++o) {
        oct_lens[o] = (oct_lens[o - 1] + 1u) / 2u;
        ctx.ensure_device_buf(ctx.bufs.oct[o], static_cast<VkDeviceSize>(oct_lens[o]) * sizeof(float));
    }

    // Step A: populate oct[0] (in-VRAM mix/extract if resident, else PCIe upload), upload tukey + inv_e,
    // clear grids, and run GPU 31-tap FIR octave decimation pyramid.
    {
        VkCommandBuffer cmd = ctx.begin_cmd();
        VkDeviceSize cur = 0;
        if (use_resident && resident_buf != nullptr) {
            struct SlicePc { int32_t readStart; uint32_t outLen, pcmLen, pcmMode; } spc{
                static_cast<int32_t>(read_start),
                static_cast<uint32_t>(oct0_samples),
                static_cast<uint32_t>(resident_samples),
                resident_pcm_mode};
            VkDescriptorSet ds = ctx.alloc_ds(ctx.pipes.pcm_mix_slice, {resident_buf, &ctx.bufs.oct[0]});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.pcm_mix_slice.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.pcm_mix_slice.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.pcm_mix_slice.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(spc), &spc);
            vkCmdDispatch(cmd, (static_cast<uint32_t>(oct0_samples) + 255u) / 256u, 1, 1);
        } else {
            ctx.upload_buf(cmd, ctx.bufs.oct[0], pcm.data(), pcm.size() * sizeof(float), cur);
        }
        ctx.upload_buf(cmd, ctx.bufs.tukey, tukey.data(), tukey.size() * sizeof(float), cur);
        ctx.upload_buf(cmd, ctx.bufs.inv_e, inv_e.data(), inv_e.size() * sizeof(float), cur);
        vkCmdFillBuffer(cmd, ctx.bufs.sq.buf, 0, grid_bytes, 0u);
        vkCmdFillBuffer(cmd, ctx.bufs.raw.buf, 0, grid_bytes, 0u);
        VulkanContext::barrier_compute(cmd);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.decimate2.pipe);
        for (uint32_t o = 1; o < num_octaves; ++o) {
            struct DPc { uint32_t nIn, nOut; } dpc{oct_lens[o - 1], oct_lens[o]};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.decimate2,
                {&ctx.bufs.oct[o - 1], &ctx.bufs.fir_taps, &ctx.bufs.oct[o]});
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.decimate2.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.decimate2.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dpc), &dpc);
            vkCmdDispatch(cmd, (oct_lens[o] + 255u) / 256u, 1, 1);
            VulkanContext::barrier_compute(cmd);
        }
        ctx.submit_wait(cmd);
    }

    // Step B: per-octave deduplicated Tukey FFT + Morlet / SSWT / 2D Reassignment kernel eval
    const float amp_scale = 2.0f / static_cast<float>(n_oct);
    const float pow_scale = amp_scale * amp_scale;
    const float inv_n_oct = static_cast<float>(1.0 / static_cast<double>(n_oct));

    for (size_t di = 0; di < dispatches.size(); ++di) {
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const auto& od = dispatches[di];
        const auto& oct = bank.octaves[od.oct];
        const uint32_t num_ffts = static_cast<uint32_t>(od.unique_centers.size());
        const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
        auto& plan = ctx.get_r2c_plan(n_oct, fft_batch, 0u, ctx.bufs.fft_0);

        VkCommandBuffer cmd = ctx.begin_cmd();
        VkDeviceSize cur = 0;
        ctx.upload_buf(cmd, ctx.bufs.starts, od.unique_centers.data(), od.unique_centers.size() * sizeof(int32_t), cur);
        ctx.upload_buf(cmd, ctx.bufs.col_to_fft, od.col_to_fft.data(), od.col_to_fft.size() * sizeof(uint32_t), cur);
        ctx.upload_buf(cmd, ctx.bufs.kern_meta, od.metas.data(), od.metas.size() * sizeof(MorletKernMetaGpu), cur);
        ctx.upload_buf(cmd, ctx.bufs.kern_w, oct.weights.data(), oct.weights.size() * sizeof(float), cur);
        if (enable_2d) ctx.upload_buf(cmd, ctx.bufs.kern_dw, oct.dweights.data(), oct.dweights.size() * sizeof(float), cur);
        VulkanContext::barrier_compute(cmd);

        // Morlet centered-phase Tukey window
        {
            struct MPc { uint32_t numFfts, nOct, halfN, pcmLen, pcmMode; } mpc{
                num_ffts, n_oct, half_n, oct_lens[od.oct], 0u};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.morlet_win,
                {&ctx.bufs.oct[od.oct], &ctx.bufs.starts, &ctx.bufs.tukey, &ctx.bufs.fft_0});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_win.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_win.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.morlet_win.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(mpc), &mpc);
            vkCmdDispatch(cmd, (num_ffts * n_oct + 255u) / 256u, 1, 1);
            VulkanContext::clear_r2c_unused_batches(cmd, ctx.bufs.fft_0, n_oct, num_ffts, fft_batch);
            VulkanContext::barrier_compute(cmd);
        }

        // Batched R2C FFT
        ctx.record_r2c(cmd, plan);
        VulkanContext::barrier_compute(cmd);

        // Morlet / SSWT / 2D eval
        {
            const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << od.oct);
            const float decim_inv_step = static_cast<float>(static_cast<double>(1LL << od.oct) * inv_step_samples);
            struct EPc {
                uint32_t width, rows, numCols;
                int32_t oHalo;
                uint32_t numKernels, specBins, mode;
                float powScale, invNOct, fMin, fMax, invLogRatio, srOct, decimInvStep;
            } epc{
                virtual_width, rows, od.num_cols, static_cast<int32_t>(od.o_halo),
                static_cast<uint32_t>(od.metas.size()), half_n + 1u, mode,
                pow_scale, inv_n_oct, static_cast<float>(f_min), static_cast<float>(f_max),
                static_cast<float>(inv_log_ratio), static_cast<float>(sr_oct), decim_inv_step};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.morlet_eval,
                {&ctx.bufs.fft_0, &ctx.bufs.col_to_fft, &ctx.bufs.kern_meta, &ctx.bufs.kern_w,
                 enable_2d ? &ctx.bufs.kern_dw : &ctx.bufs.dummy, &ctx.bufs.sq, &ctx.bufs.raw});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.morlet_eval.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(epc), &epc);
            vkCmdDispatch(cmd, (od.num_cols + 15u) / 16u, (static_cast<uint32_t>(od.metas.size()) + 15u) / 16u, 1);
        }

        if (di + 1u == dispatches.size()) {
            VulkanContext::barrier_compute(cmd);
            const float w_sq = (mode == 2u) ? 0.88f : ((mode == 1u) ? 0.94f : 0.0f);
            const float w_raw = (mode == 2u) ? 0.12f : ((mode == 1u) ? 0.06f : 1.0f);
            struct FPc { uint32_t width, subFrames, srcBins, outRows, useMel; float wSq, wRaw; } fpc{
                width, sub_frames, rows, rows, 0u, w_sq, w_raw};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.mel_fin,
                {&ctx.bufs.sq, &ctx.bufs.raw, &ctx.bufs.dummy, &ctx.bufs.inv_e, &ctx.bufs.out_q});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.mel_fin.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.mel_fin.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(fpc), &fpc);
            vkCmdDispatch(cmd, (out_half_w + 15u) / 16u, (rows + 15u) / 16u, 1);
            VulkanContext::barrier_compute(cmd);
            VkBufferCopy cp{0, 0, out_bytes};
            vkCmdCopyBuffer(cmd, ctx.bufs.out_q.buf, ctx.bufs.stg_out.buf, 1, &cp);
        }
        ctx.submit_wait(cmd);
    }

    out_tile.header.generation_id = generation_id;
    out_tile.header.width = width;
    out_tile.header.height = rows;
    out_tile.header.start_sec = static_cast<double>(first_center) / static_cast<double>(sr);
    out_tile.header.step_sec = info.step_sec;
    out_tile.stereo_pan.clear();
    ctx.readback_tile_u16(width, rows, out_tile);
    return DispatchResult::Rendered;
}

}  // namespace tonemap::dsp::vk::detail

#else

namespace tonemap::dsp::vk {
// Empty translation unit guard for CPU-only builds.
}  // namespace tonemap::dsp::vk

#endif  // defined(TONEMAP_ENABLE_VULKAN)
