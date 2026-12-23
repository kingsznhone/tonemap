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

using tonemap::dsp::detail::kTwoPi;
using tonemap::dsp::detail::choose_vqt_octave_fft;
using tonemap::dsp::detail::compute_vqt_fwhm_hz;
using tonemap::dsp::detail::compute_vqt_fwhm_ideal_hz;
using tonemap::dsp::detail::make_tukey_window_shared;

namespace {

struct MorletDirectFftParams {
    uint32_t sr = 0;
    uint32_t rows = 0;
    uint32_t width = 0;
    uint32_t sub_frames = 1;
    uint64_t col_start = 0;
    int64_t step_samples = 1;
    int64_t first_center = 0;
    double f_min = 0.0;
    double f_max = 0.0;
    double q = 0.0;
    double gamma_hz = 0.0;
    double inv_log_ratio = 0.0;
    bool synchrosqueeze = false;
    const std::vector<double>* row_freq_hz = nullptr;
    const std::vector<double>* row_sigma_hz = nullptr;
    const std::vector<double>* row_max_shift = nullptr;
    const std::vector<float>* inv_e = nullptr;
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
    const uint32_t sr = p.sr;
    const uint32_t rows = p.rows;
    const uint32_t width = p.width;
    const uint64_t col_start = p.col_start;
    const int64_t step_samples = p.step_samples;
    const auto& row_freq_hz = *p.row_freq_hz;
    const auto& row_sigma_hz = *p.row_sigma_hz;
    const auto& row_max_shift = *p.row_max_shift;
    const auto& inv_e = *p.inv_e;

    const uint32_t n_fft = (sr <= 48000u) ? 16384u : ((sr <= 96000u) ? 32768u : 65536u);
    const uint32_t half_fft = n_fft / 2u;
    const uint32_t coarse_subs =
        (step_samples <= static_cast<int64_t>(n_fft) || step_samples > static_cast<int64_t>(sr))
            ? 1u
            : std::min<uint32_t>(p.sub_frames, 2u);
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
    const int64_t span_first = p.first_center - static_cast<int64_t>(half_fft);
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
    const DirectKernCacheKey dkey{sr, rows, n_fft, p.f_min, p.f_max, p.q, p.gamma_hz};
    if (!(ctx.dir_kern.key == dkey)) {
        ctx.dir_kern.metas.clear();
        ctx.dir_kern.weights.clear();
        ctx.dir_kern.metas.reserve(rows);
        for (uint32_t row = 0; row < rows; ++row) {
            const double f_hz = row_freq_hz[row];
            const double sigma_hz = row_sigma_hz[row];
            const double u = f_hz / sr_d;
            const double sigma = std::max(sigma_hz / sr_d, 0.75 * inv_n_fft);
            const int m_lo_r = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_fft)));
            const int m_hi_r = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_fft)));
            const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_r, 1, static_cast<int>(half_fft - 1u)));
            const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_r, static_cast<int>(m_lo), static_cast<int>(half_fft - 1u)));

            const uint32_t w_off = static_cast<uint32_t>(ctx.dir_kern.weights.size());
            ctx.dir_kern.metas.push_back({row, m_lo, m_hi, w_off, static_cast<float>(row_max_shift[row]), 0.0f, 0u, 0u});

            const double inv_2sig2 = 0.5 / (sigma * sigma);
            const double dc_corr = std::exp(-u * u * inv_2sig2);
            const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
            const double inv_pg = 1.0 / peak_gain;
            for (uint32_t m = m_lo; m <= m_hi; ++m) {
                const double fm = static_cast<double>(m) * inv_n_fft;
                const double df = fm - u;
                double g = std::exp(-df * df * inv_2sig2);
                if (dc_corr > 1e-6) g = (g - dc_corr * std::exp(-fm * fm * inv_2sig2)) * inv_pg;
                ctx.dir_kern.weights.push_back(static_cast<float>(g));
            }
        }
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
                pow_s, static_cast<float>(inv_n_fft), static_cast<float>(p.f_min), static_cast<float>(p.f_max),
                static_cast<float>(p.inv_log_ratio), static_cast<float>(sr_d), 0.0f};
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
    const uint32_t rows = info.tile_height;
    const double f_min = std::max(10.0, info.freq_min_hz);
    const double f_max = std::max(f_min * 2.0, info.freq_max_hz);
    const double q = std::clamp(static_cast<double>(cfg.wavelet_q), 4.0, 48.0);

    const uint64_t col_start = static_cast<uint64_t>(tile_x) * static_cast<uint64_t>(info.tile_width);
    if (col_start >= info.total_columns) return DispatchResult::Cancelled;
    const uint32_t width = static_cast<uint32_t>(
        std::min<uint64_t>(info.tile_width, info.total_columns - col_start));
    const int64_t step_samples = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(info.step_sec * static_cast<double>(sr))));

    constexpr double kFwhmFactor = 2.3548200450309493;
    const double gamma_hz = std::max(0.0, static_cast<double>(cfg.wavelet_vqt_gamma));
    const uint32_t n_oct = choose_vqt_octave_fft(q, gamma_hz, sr);
    const uint32_t half_n = n_oct / 2u;

    uint32_t num_octaves = 1;
    while (num_octaves < 12u) {
        const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << (num_octaves - 1u));
        if (0.175 * sr_oct <= f_min) break;
        ++num_octaves;
    }

    const int64_t fine_hop = std::max<int64_t>(32, static_cast<int64_t>(sr / 250u));
    uint32_t sub_frames = 1u;
    if (step_samples > 2 * fine_hop) {
        const int64_t ratio = step_samples / fine_hop;
        // Cap coarse overview LODs (> 50 ms/col) at 2 sub-frames to keep LOD 0 cold load snappy
        // and reuse small cached VkFFT batch plans (<= 1024) instead of compiling 4096-batch plans.
        const int64_t max_subs = (step_samples > static_cast<int64_t>(sr / 20u)) ? 2 : 6;
        sub_frames = static_cast<uint32_t>(std::clamp<int64_t>(ratio, 2, max_subs));
    }

    const bool enable_2d = synchrosqueeze && reassign_time && (sub_frames == 1u);
    const uint32_t mode = enable_2d ? 2u : (synchrosqueeze ? 1u : 0u);
    constexpr double kMaxMorletShiftSec = 0.045;
    constexpr int64_t kMaxMorletHaloCols = 200;

    const double log_ratio = std::log(f_max / f_min);
    const double inv_log_ratio = 1.0 / std::max(log_ratio, 1e-12);
    const double inv_rows_m1 = (rows > 1u) ? (1.0 / static_cast<double>(rows - 1u)) : 0.0;
    const double bins_per_oct = (rows > 1u) ? (static_cast<double>(rows - 1u) / std::log2(f_max / f_min)) : 48.0;
    const double max_shift_cap = std::max(3.0, 0.85 * bins_per_oct);
    const double max_col_cap = std::min(
        kMaxMorletShiftSec / std::max(info.step_sec, 1e-9),
        static_cast<double>(kMaxMorletHaloCols));

    struct OctKernPack {
        std::vector<MorletKernMetaGpu> metas;
        std::vector<float> weights;
        std::vector<float> dweights;
        int64_t halo = 0;
    };
    std::vector<OctKernPack> oct_packs(num_octaves);
    std::vector<double> row_freq_hz(rows, f_min);
    std::vector<double> row_sigma_hz(rows, 1.0);
    std::vector<double> row_max_shift(rows, 2.0);
    int64_t global_halo = 0;

    for (uint32_t row = 0; row < rows; ++row) {
        const double f_hz = f_min * std::exp(log_ratio * static_cast<double>(row) * inv_rows_m1);
        const double sigma_ideal = compute_vqt_fwhm_ideal_hz(f_hz, q, gamma_hz) / kFwhmFactor;

        uint32_t chosen_oct = 0;
        for (uint32_t o = 1; o < num_octaves; ++o) {
            const double sr_oct_cand = static_cast<double>(sr) / static_cast<double>(1u << o);
            if (f_hz <= 0.35 * sr_oct_cand && (f_hz + 3.5 * sigma_ideal) <= 0.45 * sr_oct_cand) chosen_oct = o;
            else break;
        }
        const double sr_oct = static_cast<double>(sr) / static_cast<double>(1u << chosen_oct);
        const double fwhm_hz = compute_vqt_fwhm_hz(f_hz, q, gamma_hz, sr, sr_oct, n_oct);
        const double sigma_hz = fwhm_hz / kFwhmFactor;
        row_freq_hz[row] = f_hz;
        row_sigma_hz[row] = sigma_hz;

        const double sigma_rel = sigma_hz / std::max(f_hz, 1.0);
        const double max_shift = std::clamp(2.8 * (bins_per_oct / std::log(2.0)) * sigma_rel, 2.0, max_shift_cap);
        row_max_shift[row] = max_shift;

        double col_shift_cap = 0.0;
        if (enable_2d) {
            const double sigma_t_sec = 1.0 / std::max(kTwoPi * sigma_hz, 1e-6);
            col_shift_cap = std::clamp(2.4 * sigma_t_sec / std::max(info.step_sec, 1e-9), 0.5, std::max(1.0, max_col_cap));
        }
        if (enable_2d) {
            const int64_t h_row = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(col_shift_cap)), 1, kMaxMorletHaloCols);
            oct_packs[chosen_oct].halo = std::max(oct_packs[chosen_oct].halo, h_row);
            global_halo = std::max(global_halo, h_row);
        }

        const double u = f_hz / sr_oct;
        const double sigma = std::max(sigma_hz / sr_oct, 0.75 / static_cast<double>(n_oct));
        const int m_lo_r = static_cast<int>(std::floor((u - 4.2 * sigma) * static_cast<double>(n_oct)));
        const int m_hi_r = static_cast<int>(std::ceil((u + 4.2 * sigma) * static_cast<double>(n_oct)));
        const uint32_t m_lo = static_cast<uint32_t>(std::clamp(m_lo_r, 1, static_cast<int>(half_n - 1u)));
        const uint32_t m_hi = static_cast<uint32_t>(std::clamp(m_hi_r, static_cast<int>(m_lo), static_cast<int>(half_n - 1u)));

        auto& pack = oct_packs[chosen_oct];
        const uint32_t w_off = static_cast<uint32_t>(pack.weights.size());
        pack.metas.push_back({row, m_lo, m_hi, w_off, static_cast<float>(max_shift), static_cast<float>(col_shift_cap), 0u, 0u});

        const double inv_sig2 = 1.0 / (sigma * sigma);
        const double inv_2sig2 = 0.5 * inv_sig2;
        const double dc_corr = std::exp(-u * u * inv_2sig2);
        const double peak_gain = (dc_corr > 1e-6) ? std::max(1e-6, 1.0 - dc_corr * dc_corr) : 1.0;
        const double inv_pg = 1.0 / peak_gain;
        for (uint32_t m = m_lo; m <= m_hi; ++m) {
            const double fm = static_cast<double>(m) / static_cast<double>(n_oct);
            const double df = fm - u;
            const double e_main = std::exp(-df * df * inv_2sig2);
            double g = e_main;
            double dg = -df * inv_sig2 * e_main;
            if (dc_corr > 1e-6) {
                const double e_dc = dc_corr * std::exp(-fm * fm * inv_2sig2);
                g = (g - e_dc) * inv_pg;
                dg = (dg + fm * inv_sig2 * e_dc) * inv_pg;
            }
            pack.weights.push_back(static_cast<float>(g));
            if (enable_2d) pack.dweights.push_back(static_cast<float>(dg));
        }
    }

    const int64_t halo = enable_2d ? global_halo : 0;
    const int64_t max_decim = 1LL << (num_octaves - 1u);
    const int64_t margin_samples = (static_cast<int64_t>(half_n) + 32) * max_decim;
    const int64_t first_center = static_cast<int64_t>(col_start) * step_samples;
    const int64_t halo_first = (static_cast<int64_t>(col_start) - halo) * step_samples;
    const int64_t halo_last = (static_cast<int64_t>(col_start + width - 1u) + halo) * step_samples +
        (sub_frames > 1u ? step_samples : 0);

    auto floor_align = [](int64_t v, int64_t align) noexcept -> int64_t {
        const int64_t r = v % align;
        return r < 0 ? (v - r - align) : (v - r);
    };
    const int64_t read_start = floor_align(halo_first - margin_samples, max_decim);
    const int64_t read_end = halo_last + margin_samples + max_decim;
    const size_t read_count = static_cast<size_t>(std::max<int64_t>(n_oct, read_end - read_start));

    if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;

    std::vector<float> inv_e(rows, 1.0f);
    if (synchrosqueeze) {
        std::vector<double> target_energy(rows, 0.0);
        for (uint32_t r = 0; r < rows; ++r) {
            const double fr = row_freq_hz[r];
            const double sr_hz = std::max(row_sigma_hz[r], 1e-6);
            const double inv_2sig2_hz = 0.5 / (sr_hz * sr_hz);
            const double dc_r = std::exp(-fr * fr * inv_2sig2_hz);
            const double inv_pg_r = (dc_r > 1e-6) ? (1.0 / std::max(1e-6, 1.0 - dc_r * dc_r)) : 1.0;
            const int span = static_cast<int>(std::ceil(row_max_shift[r]));
            const int y0 = std::max(0, static_cast<int>(r) - span);
            const int y1 = std::min(static_cast<int>(rows) - 1, static_cast<int>(r) + span);
            for (int y = y0; y <= y1; ++y) {
                const double fy = row_freq_hz[static_cast<size_t>(y)];
                const double df = fy - fr;
                double g = std::exp(-df * df * inv_2sig2_hz);
                if (dc_r > 1e-6) g = (g - dc_r * std::exp(-fy * fy * inv_2sig2_hz)) * inv_pg_r;
                target_energy[static_cast<size_t>(y)] += g * g;
            }
        }
        for (uint32_t y = 0; y < rows; ++y) {
            inv_e[y] = static_cast<float>(1.0 / std::max(target_energy[y], 1.0));
        }
    }

    constexpr size_t kMaxOctaveBatchPcm = 4u * 1024u * 1024u;
    if (!enable_2d && read_count > kMaxOctaveBatchPcm) {
        const MorletDirectFftParams dp{
            sr, rows, width, sub_frames, col_start, step_samples, first_center,
            f_min, f_max, q, gamma_hz, inv_log_ratio, synchrosqueeze,
            &row_freq_hz, &row_sigma_hz, &row_max_shift, &inv_e};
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

    // Precompute full-rate sample centers for all virtual columns (including halo for 2D)
    // Note: when enable_2d == true, sub_frames == 1 so virtual_width == width!
    struct OctDispatch {
        uint32_t oct = 0;
        uint32_t num_cols = 0;
        int64_t o_halo = 0;
        std::vector<int32_t> unique_centers;
        std::vector<uint32_t> col_to_fft;
    };
    std::vector<OctDispatch> dispatches;
    size_t max_unique_ffts = 0;
    size_t max_col_to_fft = 0;
    size_t max_kern_metas = 0;
    size_t max_kern_w = 0;

    for (uint32_t o = 0; o < num_octaves; ++o) {
        if (oct_packs[o].metas.empty()) continue;
        const int64_t decim = 1LL << o;
        const int64_t o_halo = enable_2d ? oct_packs[o].halo : 0;
        const uint32_t n_cols = virtual_width + static_cast<uint32_t>(2 * o_halo);

        OctDispatch od;
        od.oct = o;
        od.num_cols = n_cols;
        od.o_halo = o_halo;
        od.col_to_fft.resize(n_cols);
        od.unique_centers.reserve(n_cols);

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
        max_kern_metas = std::max(max_kern_metas, oct_packs[o].metas.size());
        max_kern_w = std::max(max_kern_w, oct_packs[o].weights.size());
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
    const double inv_step_samples = 1.0 / static_cast<double>(step_samples);

    for (size_t di = 0; di < dispatches.size(); ++di) {
        if (is_cancelled && is_cancelled()) return DispatchResult::Cancelled;
        const auto& od = dispatches[di];
        const auto& pack = oct_packs[od.oct];
        const uint32_t num_ffts = static_cast<uint32_t>(od.unique_centers.size());
        const uint32_t fft_batch = next_pow2_clamped(num_ffts, 32u);
        auto& plan = ctx.get_r2c_plan(n_oct, fft_batch, 0u, ctx.bufs.fft_0);

        VkCommandBuffer cmd = ctx.begin_cmd();
        VkDeviceSize cur = 0;
        ctx.upload_buf(cmd, ctx.bufs.starts, od.unique_centers.data(), od.unique_centers.size() * sizeof(int32_t), cur);
        ctx.upload_buf(cmd, ctx.bufs.col_to_fft, od.col_to_fft.data(), od.col_to_fft.size() * sizeof(uint32_t), cur);
        ctx.upload_buf(cmd, ctx.bufs.kern_meta, pack.metas.data(), pack.metas.size() * sizeof(MorletKernMetaGpu), cur);
        ctx.upload_buf(cmd, ctx.bufs.kern_w, pack.weights.data(), pack.weights.size() * sizeof(float), cur);
        if (enable_2d) ctx.upload_buf(cmd, ctx.bufs.kern_dw, pack.dweights.data(), pack.dweights.size() * sizeof(float), cur);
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
                static_cast<uint32_t>(pack.metas.size()), half_n + 1u, mode,
                pow_scale, inv_n_oct, static_cast<float>(f_min), static_cast<float>(f_max),
                static_cast<float>(inv_log_ratio), static_cast<float>(sr_oct), decim_inv_step};
            VkDescriptorSet ds = ctx.alloc_ds(
                ctx.pipes.morlet_eval,
                {&ctx.bufs.fft_0, &ctx.bufs.col_to_fft, &ctx.bufs.kern_meta, &ctx.bufs.kern_w,
                 enable_2d ? &ctx.bufs.kern_dw : &ctx.bufs.dummy, &ctx.bufs.sq, &ctx.bufs.raw});
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.pipes.morlet_eval.layout, 0, 1, &ds, 0, nullptr);
            vkCmdPushConstants(cmd, ctx.pipes.morlet_eval.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(epc), &epc);
            vkCmdDispatch(cmd, (od.num_cols + 15u) / 16u, (static_cast<uint32_t>(pack.metas.size()) + 15u) / 16u, 1);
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
