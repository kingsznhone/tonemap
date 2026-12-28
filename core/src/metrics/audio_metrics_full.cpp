#include "tonemap/audio_metrics.hpp"
#include "tonemap/dsp.hpp"
#include "dsp/dsp_internal.hpp"
#include "metrics/metrics_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace tonemap {

using metrics::detail::Biquad;
using metrics::detail::BitDepthProbe;
using metrics::detail::TruePeakDetector;
using metrics::detail::analyze_audio_authenticity;
using metrics::detail::compute_bs1770_lufs_from_subblocks;
using metrics::detail::compute_ebu_lra;
using metrics::detail::compute_tt_dr;
using metrics::detail::make_k_weight_highpass;
using metrics::detail::make_k_weight_shelf;

std::optional<AudioMetrics> compute_audio_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    const std::atomic<bool>& cancel_flag,
    const std::function<void(double decoded_ratio)>& progress_cb) {
    const uint32_t sr = decoder.sample_rate();
    const uint32_t ch = decoder.channels();
    if (sr == 0u || ch == 0u) {
        return std::nullopt;
    }
    const bool is_float_pcm = decoder.meta().is_float_pcm;
    const float clip_thresh = is_float_pcm ? 1.00001f : 0.9999f;
    const float probe_max_abs = is_float_pcm ? 1.0e6f : 0.99999f;

    // 100 ms step blocks (400 ms window = sum of 4 consecutive 100 ms sub-blocks)
    const uint32_t sub_block_len = std::max(1u, sr / 10u);
    std::vector<double> sub_block_mean_sq;

    // TT-DR 3-second blocks per channel
    const uint32_t dr_block_len = std::max(1u, sr * 3u);
    std::vector<std::vector<double>> dr_rms_blocks(ch);
    std::vector<std::vector<double>> dr_peak_blocks(ch);

    // True peak + clipping + effective bit-depth quantization probe
    float tp_max_peak = 0.0f;
    std::vector<float> tp_ch_max_peak(ch, 0.0f);
    uint64_t clipped_samples = 0u;
    std::vector<float> ch_sample_peak(ch, 0.0f);
    std::vector<double> ch_sum_sq(ch, 0.0);
    double total_lr_dot = 0.0;
    double min_block_corr = 1.0;
    bool has_active_corr_block = false;
    std::vector<uint64_t> ch_clipped_samples(ch, 0u);
    uint64_t total_frames_seen = 0u;
    std::vector<double> raw_clip_times;
    std::vector<uint8_t> raw_clip_masks;
    double last_clip_sec = -1.0;
    BitDepthProbe bit_probe{};

    // Fine waveform sub-bins (~25 ms each, resampled to <= 1200 bins at end for VBR-safe alignment)
    const uint32_t wave_sub_len = std::max(128u, sr / 40u);
    float wave_pk_acc = 0.0f;
    double wave_sq_acc = 0.0;
    uint32_t wave_count = 0u;
    std::vector<float> raw_wave_peak;
    std::vector<float> raw_wave_rms;

    // Spectrum envelope: exact same Hann FFT window as live TMR1 (4096 <=96k, 8192 >96k)
    // with 50% continuous overlap (capped at ~16,000 frames on multi-hour files) so transient
    // peaks are never missed and live curves stay strictly aligned with peak envelopes.
    const uint32_t env_window = (sr > 96000u) ? 8192u : 4096u;
    const uint32_t env_bins = env_window / 2u + 1u;
    uint32_t env_hop = env_window / 2u;
    const uint64_t est_total = static_cast<uint64_t>(std::max<int64_t>(0, decoder.total_samples()));
    if (est_total > static_cast<uint64_t>(env_hop) * 16000ULL) {
        env_hop = static_cast<uint32_t>(est_total / 16000ULL);
    }
    const dsp::WindowData env_win = dsp::make_window(WindowFunction::Hann, env_window, 8.6f);
    const dsp::detail::FftR2cPlan* env_plan = dsp::detail::FftPlanCache::instance().get_r2c(env_window);

    std::vector<float> peak_spec(env_bins, 0.0f);
    std::vector<float> peak_side_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<float> peak_left_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<float> peak_right_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<double> avg_spec_acc(env_bins, 0.0);
    std::vector<double> side_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    std::vector<double> left_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    std::vector<double> right_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    uint64_t avg_spec_frames = 0u;

    const float env_inv_gc = static_cast<float>(1.0 / std::max(env_win.coherent_gain, 1e-12));
    const float env_inv_gc_sq = env_inv_gc * env_inv_gc;
    const float env_inv_gc_two_sq = 4.0f * env_inv_gc_sq;

    // Unified 3-second (dr_block_len) streaming unit pipeline:
    // - Tracks >= 6 s spawn [2..6] BELOW_NORMAL worker threads with O(1) bounded queue RAM.
    // - Short tracks (< 6 s) execute the exact same `process_unit()` inline with 0 extra threads,
    //   eliminating duplicate sequential DSP code while guaranteeing 100% EBU R128 / TT-DR parity.
    const uint32_t unit_frames = dr_block_len;
    const uint32_t num_workers = std::clamp<uint32_t>(std::thread::hardware_concurrency() / 2u, 2u, 6u);
    const bool use_parallel =
        (num_workers >= 2u) &&
        (unit_frames > 0u) &&
        (est_total >= static_cast<uint64_t>(unit_frames) * 2ULL) &&
        (dr_block_len % sub_block_len == 0u);

    {
        const uint32_t preroll_cap = std::max<uint32_t>(
            std::max<uint32_t>(sub_block_len, env_window),
            static_cast<uint32_t>(TruePeakDetector::kTaps));
        const double inv_sr = 1.0 / static_cast<double>(sr);
        const uint64_t unit_probe_cap = use_parallel
            ? std::max<uint64_t>(8192ULL, BitDepthProbe::kMaxSamples / 4ULL)
            : BitDepthProbe::kMaxSamples;

        struct MetricsWorkUnit {
            uint64_t unit_index = 0u;
            uint64_t start_frame = 0u;
            uint32_t preroll_len = 0u;
            uint32_t owned_len = 0u;
            bool is_last = false;
            std::vector<std::vector<float>> planes;
        };

        struct MetricsUnitResult {
            uint64_t unit_index = 0u;
            uint64_t owned_frames = 0u;
            float tp_max_peak = 0.0f;
            std::vector<float> tp_ch_max_peak;
            std::vector<float> ch_sample_peak;
            std::vector<double> ch_sum_sq;
            double lr_dot = 0.0;
            double min_block_corr = 1.0;
            bool has_active_corr_block = false;
            uint64_t clipped_samples = 0u;
            std::vector<uint64_t> ch_clipped_samples;
            std::vector<double> clip_times;
            std::vector<uint8_t> clip_masks;
            BitDepthProbe bit_probe{};
            std::vector<double> sub_block_mean_sq;
            std::vector<std::vector<double>> dr_rms_blocks;
            std::vector<std::vector<double>> dr_peak_blocks;
            std::vector<float> wave_peak;
            std::vector<float> wave_rms;
            float wave_tail_pk = 0.0f;
            double wave_tail_sq = 0.0;
            uint32_t wave_tail_count = 0u;
            std::vector<float> peak_spec;
            std::vector<float> peak_side_spec;
            std::vector<float> peak_left_spec;
            std::vector<float> peak_right_spec;
            std::vector<double> avg_spec_acc;
            std::vector<double> side_spec_acc;
            std::vector<double> left_spec_acc;
            std::vector<double> right_spec_acc;
            uint64_t avg_spec_frames = 0u;
        };

        auto process_unit = [&](const MetricsWorkUnit& u) -> MetricsUnitResult {
            MetricsUnitResult r{};
            r.unit_index = u.unit_index;
            r.owned_frames = u.owned_len;
            r.tp_ch_max_peak.assign(ch, 0.0f);
            r.ch_sample_peak.assign(ch, 0.0f);
            r.ch_sum_sq.assign(ch, 0.0);
            r.ch_clipped_samples.assign(ch, 0u);
            r.dr_rms_blocks.resize(ch);
            r.dr_peak_blocks.resize(ch);
            r.peak_spec.assign(env_bins, 0.0f);
            r.avg_spec_acc.assign(env_bins, 0.0);
            if (ch >= 2u) {
                r.peak_side_spec.assign(env_bins, 0.0f);
                r.peak_left_spec.assign(env_bins, 0.0f);
                r.peak_right_spec.assign(env_bins, 0.0f);
                r.side_spec_acc.assign(env_bins, 0.0);
                r.left_spec_acc.assign(env_bins, 0.0);
                r.right_spec_acc.assign(env_bins, 0.0);
            }

            std::vector<Biquad> w_shelf(ch, make_k_weight_shelf(static_cast<double>(sr)));
            std::vector<Biquad> w_hp(ch, make_k_weight_highpass(static_cast<double>(sr)));
            TruePeakDetector w_tp(ch);

            // Warm up K-weighting IIR (~100 ms) and 24-tap TruePeak FIR on preroll history
            const uint32_t kw_warm = std::min<uint32_t>(u.preroll_len, sub_block_len);
            const uint32_t tp_warm = std::min<uint32_t>(u.preroll_len, static_cast<uint32_t>(TruePeakDetector::kTaps));
            const uint32_t kw_beg = u.preroll_len - kw_warm;
            const uint32_t tp_beg = u.preroll_len - tp_warm;
            for (uint32_t c = 0; c < ch; ++c) {
                const float* pc = u.planes[c].data();
                Biquad sh = w_shelf[c];
                Biquad hpf = w_hp[c];
                for (uint32_t i = kw_beg; i < u.preroll_len; ++i) {
                    (void)hpf.process(sh.process(static_cast<double>(pc[i])));
                }
                w_shelf[c] = sh;
                w_hp[c] = hpf;
                for (uint32_t i = tp_beg; i < u.preroll_len; ++i) {
                    w_tp.push(c, pc[i]);
                }
            }
            if (tp_warm > 0u) {
                w_tp.reset_peaks();
            }

            double w_last_clip_sec = -1.0;
            uint32_t w_sub_count = 0u;
            uint32_t w_dr_count = 0u;
            uint32_t w_wave_count = 0u;
            float w_wave_pk = 0.0f;
            double w_wave_sq = 0.0;
            uint32_t probe_tick = static_cast<uint32_t>(u.start_frame % BitDepthProbe::kStride);

            if (ch == 2u) {
                const float* p0 = u.planes[0].data() + u.preroll_len;
                const float* p1 = u.planes[1].data() + u.preroll_len;
                Biquad sh0 = w_shelf[0], sh1 = w_shelf[1];
                Biquad hp0 = w_hp[0], hp1 = w_hp[1];
                float pk0 = 0.0f, pk1 = 0.0f;
                double sq0 = 0.0, sq1 = 0.0;
                double lr_dot = 0.0;
                double sub_lr = 0.0, sub_l2 = 0.0, sub_r2 = 0.0;
                uint64_t cl0 = 0u, cl1 = 0u;
                double se0 = 0.0, se1 = 0.0;
                double dsq0 = 0.0, dsq1 = 0.0;
                double dpk0 = 0.0, dpk1 = 0.0;

                for (uint32_t i = 0; i < u.owned_len; ++i) {
                    if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                        return r;
                    }
                    const float s0 = p0[i];
                    const float s1 = p1[i];
                    const float a0 = std::abs(s0);
                    const float a1 = std::abs(s1);
                    if (a0 > pk0) pk0 = a0;
                    if (a1 > pk1) pk1 = a1;

                    uint8_t frame_clip_mask = 0u;
                    if (a0 >= clip_thresh) {
                        ++r.clipped_samples;
                        ++cl0;
                        frame_clip_mask |= 1u;
                    }
                    if (a1 >= clip_thresh) {
                        ++r.clipped_samples;
                        ++cl1;
                        frame_clip_mask |= 2u;
                    }

                    const bool do_probe = (probe_tick == 0u);
                    if (++probe_tick == BitDepthProbe::kStride) probe_tick = 0u;
                    if (do_probe && r.bit_probe.nonzero_samples < unit_probe_cap) {
                        r.bit_probe.probe_sample(s0, a0, probe_max_abs);
                        r.bit_probe.probe_sample(s1, a1, probe_max_abs);
                    }

                    w_tp.push(0u, s0);
                    w_tp.push(1u, s1);

                    const double ds0 = static_cast<double>(s0);
                    const double ds1 = static_cast<double>(s1);
                    const double kw0 = hp0.process(sh0.process(ds0));
                    const double kw1 = hp1.process(sh1.process(ds1));
                    se0 += kw0 * kw0;
                    se1 += kw1 * kw1;

                    const double d20 = ds0 * ds0;
                    const double d21 = ds1 * ds1;
                    const double dlr = ds0 * ds1;
                    dsq0 += d20;
                    dsq1 += d21;
                    sq0 += d20;
                    sq1 += d21;
                    lr_dot += dlr;
                    sub_lr += dlr;
                    sub_l2 += d20;
                    sub_r2 += d21;
                    const double ads0 = static_cast<double>(a0);
                    const double ads1 = static_cast<double>(a1);
                    if (ads0 > dpk0) dpk0 = ads0;
                    if (ads1 > dpk1) dpk1 = ads1;

                    if (frame_clip_mask != 0u) {
                        const double t_sec = static_cast<double>(u.start_frame + i) * inv_sr;
                        if (w_last_clip_sec < 0.0 || (t_sec - w_last_clip_sec) >= 0.10) {
                            r.clip_times.push_back(t_sec);
                            r.clip_masks.push_back(frame_clip_mask);
                            w_last_clip_sec = t_sec;
                        } else if (!r.clip_masks.empty()) {
                            r.clip_masks.back() |= frame_clip_mask;
                        }
                    }

                    const float frame_peak = (a0 > a1) ? a0 : a1;
                    if (frame_peak > w_wave_pk) w_wave_pk = frame_peak;
                    const double mono = 0.5 * (ds0 + ds1);
                    w_wave_sq += mono * mono;
                    ++w_wave_count;
                    if (w_wave_count >= wave_sub_len) {
                        r.wave_peak.push_back(std::min(1.0f, w_wave_pk));
                        r.wave_rms.push_back(
                            std::min(1.0f, static_cast<float>(std::sqrt(w_wave_sq / static_cast<double>(w_wave_count)))));
                        w_wave_pk = 0.0f;
                        w_wave_sq = 0.0;
                        w_wave_count = 0u;
                    }

                    ++w_sub_count;
                    if (w_sub_count >= sub_block_len) {
                        const double inv_sc = 1.0 / static_cast<double>(w_sub_count);
                        r.sub_block_mean_sq.push_back((se0 + se1) * inv_sc);
                        se0 = 0.0;
                        se1 = 0.0;
                        const double active_thresh = 1e-10 * static_cast<double>(w_sub_count);
                        if (sub_l2 > active_thresh && sub_r2 > active_thresh) {
                            const double bc = std::clamp(sub_lr / std::sqrt(sub_l2 * sub_r2), -1.0, 1.0);
                            if (!r.has_active_corr_block || bc < r.min_block_corr) {
                                r.min_block_corr = bc;
                                r.has_active_corr_block = true;
                            }
                        }
                        sub_lr = 0.0;
                        sub_l2 = 0.0;
                        sub_r2 = 0.0;
                        w_sub_count = 0u;
                    }

                    ++w_dr_count;
                    if (w_dr_count >= dr_block_len) {
                        const double inv_dr = 2.0 / static_cast<double>(w_dr_count);
                        r.dr_rms_blocks[0].push_back(std::sqrt(dsq0 * inv_dr));
                        r.dr_peak_blocks[0].push_back(dpk0);
                        r.dr_rms_blocks[1].push_back(std::sqrt(dsq1 * inv_dr));
                        r.dr_peak_blocks[1].push_back(dpk1);
                        dsq0 = 0.0;
                        dsq1 = 0.0;
                        dpk0 = 0.0;
                        dpk1 = 0.0;
                        w_dr_count = 0u;
                    }
                }

                r.ch_sample_peak[0] = pk0;
                r.ch_sample_peak[1] = pk1;
                r.ch_sum_sq[0] = sq0;
                r.ch_sum_sq[1] = sq1;
                r.lr_dot = lr_dot;
                r.ch_clipped_samples[0] = cl0;
                r.ch_clipped_samples[1] = cl1;
            } else {
                const float inv_ch = 1.0f / static_cast<float>(ch);
                std::vector<double> w_se(ch, 0.0);
                std::vector<double> w_dsq(ch, 0.0);
                std::vector<double> w_dpk(ch, 0.0);
                double sub_lr = 0.0, sub_l2 = 0.0, sub_r2 = 0.0;

                for (uint32_t i = 0; i < u.owned_len; ++i) {
                    if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                        return r;
                    }
                    const bool do_probe = (probe_tick == 0u);
                    if (++probe_tick == BitDepthProbe::kStride) probe_tick = 0u;
                    float mono = 0.0f;
                    float frame_peak = 0.0f;
                    uint8_t frame_clip_mask = 0u;
                    const uint32_t src_i = u.preroll_len + i;

                    for (uint32_t c = 0; c < ch; ++c) {
                        const float s = u.planes[c][src_i];
                        mono += s * inv_ch;
                        const float abs_s = std::abs(s);
                        if (abs_s > r.ch_sample_peak[c]) r.ch_sample_peak[c] = abs_s;
                        if (abs_s > frame_peak) frame_peak = abs_s;

                        if (abs_s >= clip_thresh) {
                            ++r.clipped_samples;
                            ++r.ch_clipped_samples[c];
                            frame_clip_mask |= (c == 0u ? 1u : c == 1u ? 2u : 3u);
                        }
                        if (do_probe && r.bit_probe.nonzero_samples < unit_probe_cap) {
                            r.bit_probe.probe_sample(s, abs_s, probe_max_abs);
                        }

                        w_tp.push(c, s);

                        const double kw = w_hp[c].process(w_shelf[c].process(static_cast<double>(s)));
                        w_se[c] += kw * kw;

                        const double ds = static_cast<double>(s);
                        const double ds2 = ds * ds;
                        w_dsq[c] += ds2;
                        r.ch_sum_sq[c] += ds2;
                        const double ads = std::abs(ds);
                        if (ads > w_dpk[c]) w_dpk[c] = ads;
                    }
                    if (ch >= 2u) {
                        const double dl = static_cast<double>(u.planes[0][src_i]);
                        const double dr = static_cast<double>(u.planes[1][src_i]);
                        const double dlr = dl * dr;
                        r.lr_dot += dlr;
                        sub_lr += dlr;
                        sub_l2 += dl * dl;
                        sub_r2 += dr * dr;
                    }

                    if (frame_clip_mask != 0u) {
                        const double t_sec = static_cast<double>(u.start_frame + i) * inv_sr;
                        if (w_last_clip_sec < 0.0 || (t_sec - w_last_clip_sec) >= 0.10) {
                            r.clip_times.push_back(t_sec);
                            r.clip_masks.push_back(frame_clip_mask);
                            w_last_clip_sec = t_sec;
                        } else if (!r.clip_masks.empty()) {
                            r.clip_masks.back() |= frame_clip_mask;
                        }
                    }

                    if (frame_peak > w_wave_pk) w_wave_pk = frame_peak;
                    w_wave_sq += static_cast<double>(mono) * static_cast<double>(mono);
                    ++w_wave_count;
                    if (w_wave_count >= wave_sub_len) {
                        r.wave_peak.push_back(std::min(1.0f, w_wave_pk));
                        r.wave_rms.push_back(
                            std::min(1.0f, static_cast<float>(std::sqrt(w_wave_sq / static_cast<double>(w_wave_count)))));
                        w_wave_pk = 0.0f;
                        w_wave_sq = 0.0;
                        w_wave_count = 0u;
                    }

                    ++w_sub_count;
                    if (w_sub_count >= sub_block_len) {
                        double weighted_sum = 0.0;
                        for (uint32_t c = 0; c < ch; ++c) {
                            const double mean_sq = w_se[c] / static_cast<double>(w_sub_count);
                            w_se[c] = 0.0;
                            if (ch >= 6u && c == 3u) continue;
                            const bool is_surround = (ch == 5u) ? (c == 3u || c == 4u) : (ch >= 6u && c >= 4u);
                            const double g = is_surround ? 1.41 : 1.0;
                            weighted_sum += g * mean_sq;
                        }
                        r.sub_block_mean_sq.push_back(weighted_sum);
                        if (ch >= 2u) {
                            const double active_thresh = 1e-10 * static_cast<double>(w_sub_count);
                            if (sub_l2 > active_thresh && sub_r2 > active_thresh) {
                                const double bc = std::clamp(sub_lr / std::sqrt(sub_l2 * sub_r2), -1.0, 1.0);
                                if (!r.has_active_corr_block || bc < r.min_block_corr) {
                                    r.min_block_corr = bc;
                                    r.has_active_corr_block = true;
                                }
                            }
                            sub_lr = 0.0;
                            sub_l2 = 0.0;
                            sub_r2 = 0.0;
                        }
                        w_sub_count = 0u;
                    }

                    ++w_dr_count;
                    if (w_dr_count >= dr_block_len) {
                        for (uint32_t c = 0; c < ch; ++c) {
                            const double rms = std::sqrt(2.0 * w_dsq[c] / static_cast<double>(w_dr_count));
                            r.dr_rms_blocks[c].push_back(rms);
                            r.dr_peak_blocks[c].push_back(w_dpk[c]);
                            w_dsq[c] = 0.0;
                            w_dpk[c] = 0.0;
                        }
                        w_dr_count = 0u;
                    }
                }
            }

            if (u.is_last) {
                w_tp.flush();
            }
            r.tp_max_peak = w_tp.max_peak;
            r.tp_ch_max_peak = std::move(w_tp.ch_max_peak);
            r.wave_tail_pk = w_wave_pk;
            r.wave_tail_sq = w_wave_sq;
            r.wave_tail_count = w_wave_count;

            // Parallel Spectrum Envelope Hann FFT: every window m with win_end in (start_frame, end_frame]
            // lies contiguously inside u.planes thanks to preroll_len >= env_window (zero memmove!).
            if (!cancel_flag.load(std::memory_order_relaxed)) {
                auto& w_fft_bufs = dsp::detail::thread_fft_buffers();
                w_fft_bufs.ensure(env_window);
                std::vector<std::array<float, 2>> w_fft_l(ch >= 2u ? env_bins : 0u);
                std::vector<float> mono_win(ch != 2u ? env_window : 0u);

                auto run_fft_slice = [&](const float* samples, size_t avail) {
                    const size_t copy_len = std::min<size_t>(avail, env_win.weights.size());
                    for (size_t k = 0; k < copy_len; ++k) {
                        w_fft_bufs.in[k] = samples[k] * env_win.weights[k];
                    }
                    if (copy_len < env_window) {
                        std::memset(w_fft_bufs.in + copy_len, 0, (env_window - copy_len) * sizeof(float));
                    }
                    env_plan->execute(w_fft_bufs);
                };

                auto eval_env_at = [&](size_t off, size_t avail) {
                    if (ch == 2u) {
                        run_fft_slice(u.planes[0].data() + off, avail);
                        std::memcpy(
                            w_fft_l.data(), w_fft_bufs.out, static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
                        run_fft_slice(u.planes[1].data() + off, avail);
                        dsp::detail::accumulate_stereo_env(
                            w_fft_l.data(),
                            w_fft_bufs.out,
                            env_bins,
                            env_inv_gc_sq,
                            env_inv_gc_two_sq,
                            r.peak_spec.data(),
                            r.avg_spec_acc.data(),
                            r.peak_side_spec.data(),
                            r.side_spec_acc.data(),
                            r.peak_left_spec.data(),
                            r.left_spec_acc.data(),
                            r.peak_right_spec.data(),
                            r.right_spec_acc.data());
                    } else {
                        const float inv_ch = 1.0f / static_cast<float>(ch);
                        const size_t n = std::min<size_t>(avail, env_window);
                        for (size_t k = 0; k < n; ++k) {
                            float acc = 0.0f;
                            for (uint32_t c = 0; c < ch; ++c) {
                                acc += u.planes[c][off + k];
                            }
                            mono_win[k] = acc * inv_ch;
                        }
                        run_fft_slice(mono_win.data(), n);
                        for (uint32_t k = 0; k < env_bins; ++k) {
                            const float sc_sq = (k == 0u || k + 1u == env_bins) ? env_inv_gc_sq : env_inv_gc_two_sq;
                            const float re = w_fft_bufs.out[k][0];
                            const float im = w_fft_bufs.out[k][1];
                            const float p = (re * re + im * im) * sc_sq;
                            if (p > r.peak_spec[k]) r.peak_spec[k] = p;
                            r.avg_spec_acc[k] += static_cast<double>(p);
                        }
                        if (ch > 2u) {
                            run_fft_slice(u.planes[0].data() + off, avail);
                            std::memcpy(
                                w_fft_l.data(),
                                w_fft_bufs.out,
                                static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
                            run_fft_slice(u.planes[1].data() + off, avail);
                            dsp::detail::accumulate_stereo_env(
                                w_fft_l.data(),
                                w_fft_bufs.out,
                                env_bins,
                                env_inv_gc_sq,
                                env_inv_gc_two_sq,
                                nullptr,
                                nullptr,
                                r.peak_side_spec.data(),
                                r.side_spec_acc.data(),
                                r.peak_left_spec.data(),
                                r.left_spec_acc.data(),
                                r.peak_right_spec.data(),
                                r.right_spec_acc.data());
                        }
                    }
                    ++r.avg_spec_frames;
                };

                const uint64_t end_frame = u.start_frame + u.owned_len;
                const uint64_t buf_base = u.start_frame - u.preroll_len;
                const uint64_t m0 =
                    (u.start_frame < env_window) ? 0ULL : ((u.start_frame - env_window) / env_hop + 1ULL);
                uint64_t m = m0;
                for (; ; ++m) {
                    if ((m & 31u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                        return r;
                    }
                    const uint64_t win_start = m * static_cast<uint64_t>(env_hop);
                    const uint64_t win_end = win_start + env_window;
                    if (win_end > end_frame) break;
                    if (win_start >= buf_base) {
                        eval_env_at(static_cast<size_t>(win_start - buf_base), env_window);
                    }
                }
                if (u.is_last) {
                    const uint64_t next_start = m * static_cast<uint64_t>(env_hop);
                    if (next_start < end_frame && next_start >= buf_base) {
                        const size_t tail_len = static_cast<size_t>(end_frame - next_start);
                        if (tail_len > 0u && (m == 0ULL || tail_len >= env_window / 4u)) {
                            eval_env_at(static_cast<size_t>(next_start - buf_base), tail_len);
                        }
                    }
                }
            }

            return r;
        };

        std::mutex q_mutex;
        std::condition_variable cv_not_empty;
        std::condition_variable cv_not_full;
        std::deque<MetricsWorkUnit> work_queue;
        const size_t max_queue = static_cast<size_t>(num_workers) + 2u;
        bool producer_done = false;

        std::mutex res_mutex;
        std::vector<MetricsUnitResult> unit_results;

        std::vector<std::thread> workers;
        if (use_parallel) {
            workers.reserve(num_workers);
            for (uint32_t w = 0; w < num_workers; ++w) {
                workers.emplace_back([&]() {
#ifdef _WIN32
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
                    while (true) {
                        MetricsWorkUnit unit;
                        {
                            std::unique_lock<std::mutex> lk(q_mutex);
                            cv_not_empty.wait(lk, [&]() {
                                return !work_queue.empty() || producer_done || cancel_flag.load(std::memory_order_acquire);
                            });
                            if (cancel_flag.load(std::memory_order_acquire)) {
                                cv_not_full.notify_all();
                                return;
                            }
                            if (work_queue.empty()) {
                                return;
                            }
                            unit = std::move(work_queue.front());
                            work_queue.pop_front();
                        }
                        cv_not_full.notify_one();

                        MetricsUnitResult res = process_unit(unit);
                        if (cancel_flag.load(std::memory_order_acquire)) {
                            cv_not_full.notify_all();
                            return;
                        }
                        {
                            std::lock_guard<std::mutex> lk(res_mutex);
                            unit_results.push_back(std::move(res));
                        }
                    }
                });
            }
        }

        // Rolling channel buffer holding [preroll | pending owned samples]
        std::vector<std::vector<float>> pending_planes(ch);
        uint32_t cur_preroll = 0u;
        uint64_t next_start_frame = 0u;
        uint64_t next_unit_index = 0u;

        auto push_unit = [&](uint32_t take_owned, bool is_last) -> bool {
            MetricsWorkUnit unit{};
            unit.unit_index = next_unit_index++;
            unit.start_frame = next_start_frame;
            unit.preroll_len = cur_preroll;
            unit.owned_len = take_owned;
            unit.is_last = is_last;
            unit.planes.resize(ch);
            const size_t total_copy = static_cast<size_t>(cur_preroll) + static_cast<size_t>(take_owned);
            for (uint32_t c = 0; c < ch; ++c) {
                unit.planes[c].resize(total_copy);
                std::memcpy(unit.planes[c].data(), pending_planes[c].data(), total_copy * sizeof(float));
            }

            if (!is_last) {
                const uint32_t keep_preroll = static_cast<uint32_t>(std::min<size_t>(total_copy, preroll_cap));
                const size_t drop_front = total_copy - keep_preroll;
                for (uint32_t c = 0; c < ch; ++c) {
                    const size_t rem = pending_planes[c].size() - drop_front;
                    std::memmove(pending_planes[c].data(), pending_planes[c].data() + drop_front, rem * sizeof(float));
                    pending_planes[c].resize(rem);
                }
                cur_preroll = keep_preroll;
            } else {
                for (uint32_t c = 0; c < ch; ++c) {
                    pending_planes[c].clear();
                }
                cur_preroll = 0u;
            }
            next_start_frame += take_owned;

            if (!use_parallel) {
                unit_results.push_back(process_unit(unit));
                return !cancel_flag.load(std::memory_order_acquire);
            }

            {
                std::unique_lock<std::mutex> lk(q_mutex);
                cv_not_full.wait(lk, [&]() {
                    return work_queue.size() < max_queue || cancel_flag.load(std::memory_order_acquire);
                });
                if (cancel_flag.load(std::memory_order_acquire)) {
                    return false;
                }
                work_queue.push_back(std::move(unit));
            }
            cv_not_empty.notify_one();
            return true;
        };

        auto stream_producer = [&](const std::vector<std::vector<float>>& planes, uint32_t count) -> bool {
            if (cancel_flag.load(std::memory_order_acquire)) return false;
            for (uint32_t c = 0; c < ch; ++c) {
                const size_t prev = pending_planes[c].size();
                pending_planes[c].resize(prev + count);
                std::memcpy(pending_planes[c].data() + prev, planes[c].data(), static_cast<size_t>(count) * sizeof(float));
            }
            // Keep >= 1 sample lookahead so we always know cleanly which unit is the final EOF unit
            while (pending_planes[0].size() > static_cast<size_t>(cur_preroll) + static_cast<size_t>(unit_frames)) {
                if (!push_unit(unit_frames, false)) return false;
            }
            return !cancel_flag.load(std::memory_order_acquire);
        };

        std::function<void(double)> scaled_progress;
        if (progress_cb) {
            scaled_progress = [&](double ratio) { progress_cb(ratio * 0.96); };
        }
        const bool decoded_ok = decoder.visit_all_chunks(stream_producer, scaled_progress);
        bool ok = decoded_ok && !cancel_flag.load(std::memory_order_acquire);
        if (ok) {
            const size_t rem_owned =
                (pending_planes[0].size() > cur_preroll) ? (pending_planes[0].size() - cur_preroll) : 0u;
            if (rem_owned > 0u) {
                ok = push_unit(static_cast<uint32_t>(rem_owned), true);
            }
        }

        {
            std::lock_guard<std::mutex> lk(q_mutex);
            producer_done = true;
        }
        cv_not_empty.notify_all();
        for (auto& t : workers) {
            if (t.joinable()) t.join();
        }

        if (!ok || cancel_flag.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        if (progress_cb) {
            progress_cb(1.0);
        }

        // Strict chronological reduction across all units
        std::sort(
            unit_results.begin(),
            unit_results.end(),
            [](const MetricsUnitResult& a, const MetricsUnitResult& b) { return a.unit_index < b.unit_index; });

        for (auto& ur : unit_results) {
            total_frames_seen += ur.owned_frames;
            if (ur.tp_max_peak > tp_max_peak) tp_max_peak = ur.tp_max_peak;
            for (uint32_t c = 0; c < ch; ++c) {
                if (ur.tp_ch_max_peak[c] > tp_ch_max_peak[c]) tp_ch_max_peak[c] = ur.tp_ch_max_peak[c];
                if (ur.ch_sample_peak[c] > ch_sample_peak[c]) ch_sample_peak[c] = ur.ch_sample_peak[c];
                ch_sum_sq[c] += ur.ch_sum_sq[c];
                ch_clipped_samples[c] += ur.ch_clipped_samples[c];
                dr_rms_blocks[c].insert(
                    dr_rms_blocks[c].end(), ur.dr_rms_blocks[c].begin(), ur.dr_rms_blocks[c].end());
                dr_peak_blocks[c].insert(
                    dr_peak_blocks[c].end(), ur.dr_peak_blocks[c].begin(), ur.dr_peak_blocks[c].end());
            }
            clipped_samples += ur.clipped_samples;
            total_lr_dot += ur.lr_dot;
            if (ur.has_active_corr_block) {
                if (!has_active_corr_block || ur.min_block_corr < min_block_corr) {
                    min_block_corr = ur.min_block_corr;
                    has_active_corr_block = true;
                }
            }

            for (size_t i = 0; i < ur.clip_times.size(); ++i) {
                const double t_sec = ur.clip_times[i];
                const uint8_t mask = ur.clip_masks[i];
                if (last_clip_sec < 0.0 || (t_sec - last_clip_sec) >= 0.10) {
                    raw_clip_times.push_back(t_sec);
                    raw_clip_masks.push_back(mask);
                    last_clip_sec = t_sec;
                } else if (!raw_clip_masks.empty()) {
                    raw_clip_masks.back() |= mask;
                }
            }

            if (bit_probe.nonzero_samples < BitDepthProbe::kMaxSamples) {
                bit_probe.nonzero_samples += ur.bit_probe.nonzero_samples;
                bit_probe.sub24_float_samples += ur.bit_probe.sub24_float_samples;
                for (size_t b = 0; b < bit_probe.bit_counts.size(); ++b) {
                    bit_probe.bit_counts[b] += ur.bit_probe.bit_counts[b];
                }
            }

            sub_block_mean_sq.insert(
                sub_block_mean_sq.end(), ur.sub_block_mean_sq.begin(), ur.sub_block_mean_sq.end());
            raw_wave_peak.insert(raw_wave_peak.end(), ur.wave_peak.begin(), ur.wave_peak.end());
            raw_wave_rms.insert(raw_wave_rms.end(), ur.wave_rms.begin(), ur.wave_rms.end());
            if (ur.wave_tail_count > 0u) {
                if (ur.wave_tail_pk > wave_pk_acc) wave_pk_acc = ur.wave_tail_pk;
                wave_sq_acc += ur.wave_tail_sq;
                wave_count += ur.wave_tail_count;
                if (wave_count >= wave_sub_len) {
                    raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
                    raw_wave_rms.push_back(
                        std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
                    wave_pk_acc = 0.0f;
                    wave_sq_acc = 0.0;
                    wave_count = 0u;
                }
            }

            avg_spec_frames += ur.avg_spec_frames;
            for (uint32_t k = 0; k < env_bins; ++k) {
                if (ur.peak_spec[k] > peak_spec[k]) peak_spec[k] = ur.peak_spec[k];
                avg_spec_acc[k] += ur.avg_spec_acc[k];
            }
            if (ch >= 2u) {
                for (uint32_t k = 0; k < env_bins; ++k) {
                    if (ur.peak_side_spec[k] > peak_side_spec[k]) peak_side_spec[k] = ur.peak_side_spec[k];
                    if (ur.peak_left_spec[k] > peak_left_spec[k]) peak_left_spec[k] = ur.peak_left_spec[k];
                    if (ur.peak_right_spec[k] > peak_right_spec[k]) peak_right_spec[k] = ur.peak_right_spec[k];
                    side_spec_acc[k] += ur.side_spec_acc[k];
                    left_spec_acc[k] += ur.left_spec_acc[k];
                    right_spec_acc[k] += ur.right_spec_acc[k];
                }
            }
        }
    }

    AudioMetrics m{};
    m.doc_id = doc_id;
    m.is_float_pcm = is_float_pcm;
    m.clipped_samples = clipped_samples;
    m.nonfinite_samples = decoder.nonfinite_samples();
    m.true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp_max_peak, 1e-8));
    m.channel_metrics.resize(ch);
    double total_sum_sq = 0.0;
    double max_sample_peak_lin = 0.0;
    const double frames_denom = static_cast<double>(std::max<uint64_t>(1u, total_frames_seen));
    for (uint32_t c = 0; c < ch; ++c) {
        m.channel_metrics[c].true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp_ch_max_peak[c], 1e-8));
        m.channel_metrics[c].sample_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_sample_peak[c], 1e-8));
        m.channel_metrics[c].rms_dbfs =
            20.0 * std::log10(std::max<double>(std::sqrt(ch_sum_sq[c] / frames_denom), 1e-8));
        m.channel_metrics[c].clipped_samples = ch_clipped_samples[c];
        total_sum_sq += ch_sum_sq[c];
        if (static_cast<double>(ch_sample_peak[c]) > max_sample_peak_lin) {
            max_sample_peak_lin = static_cast<double>(ch_sample_peak[c]);
        }
    }
    const double total_rms_lin = std::sqrt(total_sum_sq / std::max<double>(1.0, frames_denom * static_cast<double>(ch)));
    m.rms_dbfs = 20.0 * std::log10(std::max(total_rms_lin, 1e-8));
    const double max_sample_peak_db = 20.0 * std::log10(std::max(max_sample_peak_lin, 1e-8));
    m.sample_peak_dbfs = max_sample_peak_db;
    m.crest_db = std::max(0.0, max_sample_peak_db - m.rms_dbfs);

    // Integrated LUFS (ITU-R BS.1770-4) and Dynamic Range (TT-DR 20%)
    m.integrated_lufs = compute_bs1770_lufs_from_subblocks(sub_block_mean_sq);
    m.dr_score = compute_tt_dr(dr_rms_blocks, dr_peak_blocks).value_or(0.0);
    if (ch >= 2u && ch_sum_sq[0] > 1e-14 && ch_sum_sq[1] > 1e-14) {
        m.phase_correlation = std::clamp(total_lr_dot / std::sqrt(ch_sum_sq[0] * ch_sum_sq[1]), -1.0, 1.0);
        m.min_phase_correlation = has_active_corr_block ? min_block_corr : m.phase_correlation;
    } else {
        m.phase_correlation = 1.0;
        m.min_phase_correlation = 1.0;
    }

    // Convert linear-power peak envelopes to dBFS once after full scan (monotone -> bit-identical peak!)
    constexpr float kMinPowF = 1e-16f;
    constexpr double kMinPowD = 1e-16;
    for (uint32_t k = 0; k < env_bins; ++k) {
        peak_spec[k] = 10.0f * std::log10(std::max(peak_spec[k], kMinPowF));
    }
    if (ch >= 2u && peak_side_spec.size() == env_bins) {
        for (uint32_t k = 0; k < env_bins; ++k) {
            peak_side_spec[k] = 10.0f * std::log10(std::max(peak_side_spec[k], kMinPowF));
            peak_left_spec[k] = 10.0f * std::log10(std::max(peak_left_spec[k], kMinPowF));
            peak_right_spec[k] = 10.0f * std::log10(std::max(peak_right_spec[k], kMinPowF));
        }
    }

    m.authenticity = analyze_audio_authenticity(decoder.meta(), sr, peak_spec, bit_probe);

    m.peak_spectrum_db = std::move(peak_spec);
    if (ch >= 2u && peak_side_spec.size() == env_bins) {
        m.peak_side_spectrum_db = std::move(peak_side_spec);
        m.peak_left_spectrum_db = std::move(peak_left_spec);
        m.peak_right_spectrum_db = std::move(peak_right_spec);
    }
    m.avg_spectrum_db.resize(env_bins, kDbMin);
    if (avg_spec_frames > 0u) {
        // Welch linear-power RMS average (matches compute_selection_metrics & Parseval energy conservation)
        const double inv = 1.0 / static_cast<double>(avg_spec_frames);
        for (uint32_t k = 0; k < env_bins; ++k) {
            m.avg_spectrum_db[k] = static_cast<float>(10.0 * std::log10(std::max(avg_spec_acc[k] * inv, kMinPowD)));
        }
        if (ch >= 2u && side_spec_acc.size() == env_bins) {
            m.side_spectrum_db.resize(env_bins, kDbMin);
            m.left_spectrum_db.resize(env_bins, kDbMin);
            m.right_spectrum_db.resize(env_bins, kDbMin);
            for (uint32_t k = 0; k < env_bins; ++k) {
                m.side_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(side_spec_acc[k] * inv, kMinPowD)));
                m.left_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(left_spec_acc[k] * inv, kMinPowD)));
                m.right_spectrum_db[k] =
                    static_cast<float>(10.0 * std::log10(std::max(right_spec_acc[k] * inv, kMinPowD)));
            }
        }
    }

    // Flush trailing partial waveform bin and downsample to <= 1200 bins
    if (wave_count > 0u) {
        raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
        raw_wave_rms.push_back(
            std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
    }
    if (!raw_wave_peak.empty()) {
        constexpr size_t kMaxWaveBins = 1200u;
        const size_t src_n = raw_wave_peak.size();
        const size_t dst_n = std::min(src_n, kMaxWaveBins);
        m.waveform_peak.resize(dst_n, 0.0f);
        m.waveform_rms.resize(dst_n, 0.0f);
        for (size_t b = 0; b < dst_n; ++b) {
            const size_t s0 = (b * src_n) / dst_n;
            const size_t s1 = std::max(s0 + 1u, ((b + 1u) * src_n) / dst_n);
            float pk = 0.0f;
            double sq_sum = 0.0;
            for (size_t j = s0; j < s1 && j < src_n; ++j) {
                if (raw_wave_peak[j] > pk) pk = raw_wave_peak[j];
                const double r = static_cast<double>(raw_wave_rms[j]);
                sq_sum += r * r;
            }
            m.waveform_peak[b] = pk;
            m.waveform_rms[b] =
                static_cast<float>(std::sqrt(sq_sum / static_cast<double>(std::max<size_t>(1u, s1 - s0))));
        }
    }

    // EBU R128 Short-Term Loudness (3.0 s sliding window = 30 x 100 ms sub-blocks) + EBU Tech 3342 LRA
    if (!sub_block_mean_sq.empty()) {
        const size_t n_sub = sub_block_mean_sq.size();
        const size_t win_sub = 30u;  // 3.0 s
        const size_t stride = std::max<size_t>(2u, (n_sub + 599u) / 600u);  // >= 0.2 s step, <= 600 points
        m.short_term_step_sec = static_cast<double>(stride) * 0.1;
        m.short_term_lufs.reserve((n_sub + stride - 1u) / stride);

        std::vector<double> prefix(n_sub + 1u, 0.0);
        for (size_t i = 0; i < n_sub; ++i) {
            prefix[i + 1u] = prefix[i] + sub_block_mean_sq[i];
        }
        for (size_t center = 0; center < n_sub; center += stride) {
            const size_t lo = (center >= win_sub / 2u) ? (center - win_sub / 2u) : 0u;
            const size_t hi = std::min(n_sub, lo + win_sub);
            const double mean_z = (prefix[hi] - prefix[lo]) / static_cast<double>(std::max<size_t>(1u, hi - lo));
            const float st_lufs =
                static_cast<float>(std::max(-70.0, -0.691 + 10.0 * std::log10(std::max(mean_z, 1e-12))));
            m.short_term_lufs.push_back(st_lufs);
        }

        if (const auto lra = compute_ebu_lra(sub_block_mean_sq)) {
            m.loudness_range_lu = *lra;
        }
    }

    // Uniformly cap navigable clipped-transient timestamps at 256 events across full song
    if (!raw_clip_times.empty()) {
        constexpr size_t kMaxClipEvents = 256u;
        if (raw_clip_times.size() <= kMaxClipEvents) {
            m.clipped_times_sec = std::move(raw_clip_times);
            m.clipped_channel_masks = std::move(raw_clip_masks);
        } else {
            m.clipped_times_sec.reserve(kMaxClipEvents);
            m.clipped_channel_masks.reserve(kMaxClipEvents);
            const double step = static_cast<double>(raw_clip_times.size() - 1u) / static_cast<double>(kMaxClipEvents - 1u);
            for (size_t k = 0; k < kMaxClipEvents; ++k) {
                const size_t idx = std::min(
                    raw_clip_times.size() - 1u,
                    static_cast<size_t>(std::llround(step * static_cast<double>(k))));
                m.clipped_times_sec.push_back(raw_clip_times[idx]);
                m.clipped_channel_masks.push_back(idx < raw_clip_masks.size() ? raw_clip_masks[idx] : 3u);
            }
        }
    }

    return m;
}

}  // namespace tonemap
