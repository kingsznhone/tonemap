#include "tonemap/audio_metrics.hpp"
#include "tonemap/biquad.hpp"
#include "tonemap/dsp.hpp"
#include "dsp/dsp_internal.hpp"
#include "metrics/metrics_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace tonemap {

using metrics::detail::Biquad;
using metrics::detail::TruePeakDetector;
using metrics::detail::compute_bs1770_lufs_from_subblocks;
using metrics::detail::compute_ebu_lra;
using metrics::detail::compute_tt_dr;
using metrics::detail::make_k_weight_highpass;
using metrics::detail::make_k_weight_shelf;

std::optional<SelectionMetrics> compute_selection_metrics(
    AudioDecoder& decoder,
    const std::string& doc_id,
    double start_sec,
    double end_sec,
    double bp_low_hz,
    double bp_high_hz,
    uint32_t bp_slope_db,
    SelectionFullBandCache* fullband_cache,
    const std::atomic<bool>* cancel_flag) {
    auto is_cancelled = [&]() noexcept -> bool {
        return cancel_flag != nullptr && cancel_flag->load(std::memory_order_acquire);
    };
    if (is_cancelled()) return std::nullopt;
    const uint32_t sr = decoder.sample_rate();
    const uint32_t raw_ch = decoder.channels();
    if (sr == 0u || raw_ch == 0u) return std::nullopt;
    const uint32_t stream_index = decoder.active_stream_index();

    const bool is_stereo = raw_ch >= 2u;
    const uint32_t eff_ch = is_stereo ? 2u : 1u;
    const bool is_float_pcm = decoder.meta().is_float_pcm;
    const float clip_thresh = is_float_pcm ? 1.00001f : 0.9999f;
    const int64_t total_samples = decoder.total_samples();
    if (total_samples <= 0) return std::nullopt;

    const double t0 = std::min(start_sec, end_sec);
    const double t1 = std::max(start_sec, end_sec);
    const int64_t s0 = std::clamp<int64_t>(
        static_cast<int64_t>(std::llround(t0 * static_cast<double>(sr))), 0, total_samples);
    const int64_t s1 = std::clamp<int64_t>(
        static_cast<int64_t>(std::llround(t1 * static_cast<double>(sr))), 0, total_samples);
    if (s1 <= s0) return std::nullopt;

    const uint64_t sel_frames = static_cast<uint64_t>(s1 - s0);
    const double nyquist = 0.5 * static_cast<double>(sr);
    const bool has_bp = (bp_high_hz > 1.0 && bp_high_hz > bp_low_hz + 1.0);
    const double eff_bp_lo = std::clamp(bp_low_hz, 0.0, nyquist);
    const double eff_bp_hi = std::clamp(bp_high_hz, eff_bp_lo, nyquist);
    const uint32_t sub_block_len = std::max(1u, sr / 10u);  // 100 ms sub-blocks

    const uint64_t total_sub_blocks = sel_frames / static_cast<uint64_t>(sub_block_len);
    const bool large_file_isolated = decoder.exceeds_pcm_cache();
    const bool use_parallel =
        (sel_frames >= 262144u) && !large_file_isolated && (total_sub_blocks >= 8u);
    const uint32_t num_workers = use_parallel
        ? std::clamp<uint32_t>(std::thread::hardware_concurrency() / 2u, 2u, 6u)
        : 1u;

    // Build [rel_beg, rel_end) segment bounds aligned strictly to 100 ms sub_block_len boundaries
    std::vector<std::pair<uint64_t, uint64_t>> segments;
    segments.reserve(num_workers);
    for (uint32_t w = 0; w < num_workers; ++w) {
        const uint64_t b0 = (total_sub_blocks * w) / num_workers;
        const uint64_t b1 = (total_sub_blocks * (w + 1u)) / num_workers;
        const uint64_t rel_beg = b0 * static_cast<uint64_t>(sub_block_len);
        const uint64_t rel_end = (w + 1u == num_workers) ? sel_frames : (b1 * static_cast<uint64_t>(sub_block_len));
        if (rel_end > rel_beg) {
            segments.emplace_back(rel_beg, rel_end);
        }
    }
    const size_t n_seg = segments.size();

    // Helper: configure & warm up Butterworth bandpass (+ optional post-BP K-weighting & TruePeak) before seg_s0
    auto init_bp_at = [&](int64_t seg_s0,
                          bool warmup_downstream,
                          std::array<Biquad, 2>* out_bp_shelf,
                          std::array<Biquad, 2>* out_bp_hp,
                          TruePeakDetector* out_bp_tp) -> StereoBandpassFilter {
        StereoBandpassFilter f{};
        f.configure(static_cast<double>(sr), std::max(10.0, eff_bp_lo), eff_bp_hi, bp_slope_db, true);
        const double preroll_sec = std::clamp(3.0 / std::max(20.0, eff_bp_lo), 0.02, 0.20);
        const int64_t min_pre = warmup_downstream ? static_cast<int64_t>(sub_block_len) : 0;
        const int64_t preroll_frames = std::min<int64_t>(
            seg_s0,
            std::max<int64_t>(
                min_pre,
                std::min<int64_t>(32768, static_cast<int64_t>(std::llround(preroll_sec * static_cast<double>(sr))))));
        if (preroll_frames > 0 && !is_cancelled()) {
            std::vector<float> pre;
            size_t got = 0u;
            if (large_file_isolated) {
                pre.reserve(static_cast<size_t>(preroll_frames) * 2u);
                decoder.stream_stereo_range_isolated(
                    seg_s0 - preroll_frames,
                    static_cast<uint64_t>(preroll_frames),
                    cancel_flag,
                    [&](const float* data, size_t n) {
                        pre.insert(pre.end(), data, data + n * 2u);
                        return true;
                    });
                got = pre.size() / 2u;
            } else {
                pre.assign(static_cast<size_t>(preroll_frames) * 2u, 0.0f);
                got = decoder.read_stereo_interleaved(
                    seg_s0 - preroll_frames, static_cast<size_t>(preroll_frames), pre.data());
            }
            const size_t kw_start = (got > sub_block_len) ? (got - sub_block_len) : 0u;
            const size_t tp_start = (got > 16u) ? (got - 16u) : 0u;
            for (size_t i = 0; i < got; ++i) {
                float l = pre[i * 2u];
                float r = pre[i * 2u + 1u];
                f.process_frame(l, r);
                if (warmup_downstream && i >= kw_start && out_bp_shelf && out_bp_hp) {
                    (void)(*out_bp_hp)[0].process((*out_bp_shelf)[0].process(static_cast<double>(l)));
                    if (is_stereo) {
                        (void)(*out_bp_hp)[1].process((*out_bp_shelf)[1].process(static_cast<double>(r)));
                    }
                }
                if (warmup_downstream && i >= tp_start && out_bp_tp) {
                    out_bp_tp->push(0u, l);
                    if (is_stereo) out_bp_tp->push(1u, r);
                }
            }
            if (warmup_downstream && out_bp_tp) {
                out_bp_tp->reset_peaks();
            }
        }
        return f;
    };

    // Fast path: if [s0, s1) matches cached full-band metrics (e.g., Alt+Drag sweeping only
    // the frequency band bounds), reuse full-band LUFS/LRA/DR/TruePeak/spectrum & skip all 512 FFTs!
    if (fullband_cache != nullptr) {
        bool hit = false;
        SelectionMetrics cached_out{};
        std::vector<double> cached_parseval;
        double cached_total_pow = 0.0;
        uint32_t cached_fft_size = 0u;
        {
            std::lock_guard<std::mutex> lock(fullband_cache->mutex);
            if (fullband_cache->valid &&
                fullband_cache->stream_index == stream_index &&
                fullband_cache->s0 == s0 &&
                fullband_cache->s1 == s1) {
                hit = true;
                cached_out = fullband_cache->base_metrics;
                cached_parseval = fullband_cache->parseval_bins;
                cached_total_pow = fullband_cache->total_spec_pow;
                cached_fft_size = fullband_cache->fft_size;
            }
        }
        if (hit) {
            cached_out.doc_id = doc_id;
            cached_out.has_freq_band = false;
            cached_out.bp_low_hz = 0.0;
            cached_out.bp_high_hz = 0.0;
            cached_out.band_energy_pct_box = 0.0;
            cached_out.band_lufs = -70.0;
            cached_out.band_true_peak_dbfs = -160.0;
            cached_out.band_rms_dbfs = -160.0;
            cached_out.band_phase_correlation = 1.0;

            if (!has_bp) {
                return cached_out;
            }

            // Recompute bandpass box energy percentage in O(bins) from cached Parseval bins
            if (!cached_parseval.empty() && cached_fft_size > 0u && cached_total_pow > 1e-16) {
                const double bin_hz = static_cast<double>(sr) / static_cast<double>(cached_fft_size);
                double box_pow = 0.0;
                for (size_t k = 1u; k < cached_parseval.size(); ++k) {
                    const double hz = static_cast<double>(k) * bin_hz;
                    if (hz >= eff_bp_lo && hz <= eff_bp_hi) {
                        box_pow += cached_parseval[k];
                    }
                }
                cached_out.band_energy_pct_box = std::clamp(100.0 * box_pow / cached_total_pow, 0.0, 100.0);
            }

            // Parallel bandpass-only time-domain pass (skips full-band 8x TruePeak, DR, K-weight, and all FFTs)
            struct BpWorkerResult {
                std::vector<double> bp_sub_block_mean_sq;
                double bp_total_kw_energy = 0.0;
                double bp_sum_sq = 0.0;
                double bp_lr_dot = 0.0;
                double bp_l2 = 0.0;
                double bp_r2 = 0.0;
                float bp_max_peak = 0.0f;
                uint64_t frames_done = 0u;
            };
            std::vector<BpWorkerResult> bp_res(n_seg);

            auto run_bp_seg = [&](size_t wi) {
                const uint64_t rel_beg = segments[wi].first;
                const uint64_t rel_end = segments[wi].second;
                const uint64_t seg_len = rel_end - rel_beg;
                const int64_t seg_s0 = s0 + static_cast<int64_t>(rel_beg);

                std::array<Biquad, 2> bp_shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
                std::array<Biquad, 2> bp_hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
                TruePeakDetector bp_tp(eff_ch);
                StereoBandpassFilter bp_filter = init_bp_at(seg_s0, wi > 0u, &bp_shelf, &bp_hp, &bp_tp);

                std::array<double, 2> bp_sub_energy{0.0, 0.0};
                uint32_t bp_sub_count = 0u;
                auto& r = bp_res[wi];
                r.bp_sub_block_mean_sq.reserve(static_cast<size_t>(seg_len / sub_block_len) + 2u);

                uint64_t local_done = 0u;
                auto process_bp_chunk = [&](const float* data, size_t got) -> bool {
                    if (is_cancelled()) return false;
                    for (size_t i = 0; i < got; ++i) {
                        float bl = data[i * 2u];
                        float br = data[i * 2u + 1u];
                        bp_filter.process_frame(bl, br);
                        const double dbl = static_cast<double>(bl);
                        r.bp_sum_sq += dbl * dbl;
                        bp_tp.push(0u, bl);
                        const double bkw0 = bp_hp[0].process(bp_shelf[0].process(dbl));
                        const double bkw0_2 = bkw0 * bkw0;
                        bp_sub_energy[0] += bkw0_2;
                        r.bp_total_kw_energy += bkw0_2;
                        if (is_stereo) {
                            const double dbr = static_cast<double>(br);
                            r.bp_sum_sq += dbr * dbr;
                            r.bp_lr_dot += dbl * dbr;
                            r.bp_l2 += dbl * dbl;
                            r.bp_r2 += dbr * dbr;
                            bp_tp.push(1u, br);
                            const double bkw1 = bp_hp[1].process(bp_shelf[1].process(dbr));
                            const double bkw1_2 = bkw1 * bkw1;
                            bp_sub_energy[1] += bkw1_2;
                            r.bp_total_kw_energy += bkw1_2;
                        }
                        ++bp_sub_count;
                        if (bp_sub_count >= sub_block_len) {
                            const double inv_sc = 1.0 / static_cast<double>(bp_sub_count);
                            r.bp_sub_block_mean_sq.push_back(
                                (bp_sub_energy[0] + (is_stereo ? bp_sub_energy[1] : 0.0)) * inv_sc);
                            bp_sub_energy[0] = 0.0;
                            bp_sub_energy[1] = 0.0;
                            bp_sub_count = 0u;
                        }
                    }
                    local_done += got;
                    return !is_cancelled();
                };

                if (large_file_isolated && n_seg == 1u) {
                    decoder.stream_stereo_range_isolated(seg_s0, seg_len, cancel_flag, process_bp_chunk);
                } else {
                    constexpr size_t kChunkFrames = 65536u;
                    std::vector<float> buf(kChunkFrames * 2u, 0.0f);
                    while (local_done < seg_len && !is_cancelled()) {
                        const size_t req = static_cast<size_t>(std::min<uint64_t>(kChunkFrames, seg_len - local_done));
                        const size_t got = decoder.read_stereo_interleaved(
                            seg_s0 + static_cast<int64_t>(local_done), req, buf.data());
                        if (got == 0u) break;
                        if (!process_bp_chunk(buf.data(), got)) break;
                    }
                }
                if (wi + 1u == n_seg && local_done > 0u) {
                    bp_tp.flush();
                }
                r.bp_max_peak = bp_tp.max_peak;
                r.frames_done = local_done;
            };

            if (n_seg == 1u) {
                run_bp_seg(0u);
            } else {
                std::vector<std::thread> threads;
                threads.reserve(n_seg - 1u);
                for (size_t wi = 1u; wi < n_seg; ++wi) {
                    threads.emplace_back(run_bp_seg, wi);
                }
                run_bp_seg(0u);
                for (auto& th : threads) th.join();
            }
            if (is_cancelled()) return std::nullopt;

            std::vector<double> bp_sub_block_mean_sq;
            double bp_total_kw_energy = 0.0;
            double bp_sum_sq = 0.0;
            double bp_lr_dot = 0.0;
            double bp_l2 = 0.0;
            double bp_r2 = 0.0;
            float bp_max_peak = 0.0f;
            uint64_t frames_done = 0u;
            for (const auto& r : bp_res) {
                bp_sub_block_mean_sq.insert(
                    bp_sub_block_mean_sq.end(), r.bp_sub_block_mean_sq.begin(), r.bp_sub_block_mean_sq.end());
                bp_total_kw_energy += r.bp_total_kw_energy;
                bp_sum_sq += r.bp_sum_sq;
                bp_lr_dot += r.bp_lr_dot;
                bp_l2 += r.bp_l2;
                bp_r2 += r.bp_r2;
                if (r.bp_max_peak > bp_max_peak) bp_max_peak = r.bp_max_peak;
                frames_done += r.frames_done;
            }

            if (frames_done > 0u) {
                cached_out.has_freq_band = true;
                cached_out.bp_low_hz = eff_bp_lo;
                cached_out.bp_high_hz = eff_bp_hi;
                cached_out.band_lufs =
                    compute_bs1770_lufs_from_subblocks(bp_sub_block_mean_sq, bp_total_kw_energy, frames_done);
                cached_out.band_true_peak_dbfs = 20.0 * std::log10(std::max<double>(bp_max_peak, 1e-8));
                const double bp_rms_lin = std::sqrt(bp_sum_sq / static_cast<double>(frames_done * eff_ch));
                cached_out.band_rms_dbfs = 20.0 * std::log10(std::max(bp_rms_lin, 1e-8));
                cached_out.band_phase_correlation =
                    (is_stereo && bp_l2 > 1e-14 && bp_r2 > 1e-14)
                        ? std::clamp(bp_lr_dot / std::sqrt(bp_l2 * bp_r2), -1.0, 1.0)
                        : 1.0;
            }
            return cached_out;
        }
    }

    // Pre-schedule up to 512 uniformly spaced FFT windows to run inline across worker chunks
    const uint32_t fft_size = (sr > 96000u) ? 8192u : 4096u;
    const uint32_t bins = fft_size / 2u + 1u;
    const auto win = dsp::make_window(WindowFunction::Hann, fft_size, 8.6f);
    const double inv_gc = 1.0 / std::max<double>(win.coherent_gain, 1e-12);
    const double inv_gc_sq = inv_gc * inv_gc;
    const double inv_gc_two_sq = 4.0 * inv_gc_sq;
    double sum_w2 = 0.0;
    for (float w : win.weights) {
        sum_w2 += static_cast<double>(w) * static_cast<double>(w);
    }
    const double parseval_scale = 1.0 / std::max(1e-12, static_cast<double>(fft_size) * sum_w2);
    const dsp::detail::FftR2cPlan* plan = dsp::detail::FftPlanCache::instance().get_r2c(fft_size);

    constexpr size_t kMaxSpecFrames = 512u;
    size_t n_frames = 1u;
    if (sel_frames > fft_size) {
        const uint64_t hop = fft_size / 2u;
        const uint64_t natural = 1u + (sel_frames - fft_size) / hop;
        n_frames = static_cast<size_t>(std::min<uint64_t>(natural, kMaxSpecFrames));
    }
    const size_t req_len = static_cast<size_t>(std::min<uint64_t>(fft_size, sel_frames));
    std::vector<uint64_t> fft_starts(n_frames, 0u);
    if (n_frames > 1u && sel_frames > fft_size) {
        for (size_t f = 0; f < n_frames; ++f) {
            const double frac = static_cast<double>(f) / static_cast<double>(n_frames - 1u);
            fft_starts[f] = static_cast<uint64_t>(std::llround(frac * static_cast<double>(sel_frames - fft_size)));
        }
    }

    struct SelWorkerResult {
        uint64_t frames_done = 0u;
        std::vector<double> sub_block_mean_sq;
        double total_kw_energy = 0.0;
        float sample_peak = 0.0f;
        double sum_sq = 0.0;
        uint64_t clipped_samples = 0u;
        float tp_max_peak = 0.0f;
        std::array<float, 2> ch_tp_peak{0.0f, 0.0f};
        std::array<float, 2> ch_sample_peak{0.0f, 0.0f};
        std::array<double, 2> ch_sum_sq{0.0, 0.0};
        std::array<uint64_t, 2> ch_clipped{0u, 0u};
        double lr_dot = 0.0;
        double min_block_corr = 1.0;
        bool has_active_corr_block = false;

        // Per-100ms DR sub-block summaries (30 consecutive sub-blocks merge into exact 3.0 s TT-DR blocks)
        std::array<std::vector<double>, 2> sub_dr_sq;
        std::array<std::vector<double>, 2> sub_dr_peak;
        std::vector<uint32_t> sub_dr_frames;

        // Bandpass metrics
        std::vector<double> bp_sub_block_mean_sq;
        double bp_total_kw_energy = 0.0;
        double bp_sum_sq = 0.0;
        double bp_lr_dot = 0.0;
        double bp_l2 = 0.0;
        double bp_r2 = 0.0;
        float bp_tp_max_peak = 0.0f;

        // Spectrum accumulators
        size_t valid_frames = 0u;
        std::vector<double> mid_pow_acc;
        std::vector<double> side_pow_acc;
        std::vector<double> left_pow_acc;
        std::vector<double> right_pow_acc;
        std::vector<double> total_parseval_acc;
    };

    std::vector<SelWorkerResult> wres(n_seg);

    auto run_full_seg = [&](size_t wi) {
        const uint64_t rel_beg = segments[wi].first;
        const uint64_t rel_end = segments[wi].second;
        const uint64_t seg_len = rel_end - rel_beg;
        const int64_t seg_s0 = s0 + static_cast<int64_t>(rel_beg);

        auto& r = wres[wi];
        const size_t est_subs = static_cast<size_t>(seg_len / sub_block_len) + 2u;
        r.sub_block_mean_sq.reserve(est_subs);
        r.sub_dr_frames.reserve(est_subs);
        r.sub_dr_sq[0].reserve(est_subs);
        r.sub_dr_peak[0].reserve(est_subs);
        if (is_stereo) {
            r.sub_dr_sq[1].reserve(est_subs);
            r.sub_dr_peak[1].reserve(est_subs);
        }
        if (has_bp) {
            r.bp_sub_block_mean_sq.reserve(est_subs);
        }

        r.mid_pow_acc.assign(bins, 0.0);
        r.total_parseval_acc.assign(bins, 0.0);
        if (is_stereo) {
            r.side_pow_acc.assign(bins, 0.0);
            r.left_pow_acc.assign(bins, 0.0);
            r.right_pow_acc.assign(bins, 0.0);
        }

        std::array<Biquad, 2> shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
        std::array<Biquad, 2> hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
        TruePeakDetector tp(eff_ch);

        // Warm up K-weighting IIR (~100 ms) and TruePeak FIR (16 samples) for interior parallel workers
        if (wi > 0u && seg_s0 > 0) {
            const int64_t pre_n = std::min<int64_t>(seg_s0, static_cast<int64_t>(sub_block_len));
            std::vector<float> pre(static_cast<size_t>(pre_n) * 2u, 0.0f);
            const size_t got = decoder.read_stereo_interleaved(seg_s0 - pre_n, static_cast<size_t>(pre_n), pre.data());
            const size_t tp_start = (got > 16u) ? (got - 16u) : 0u;
            for (size_t i = 0; i < got; ++i) {
                const float l = pre[i * 2u];
                const float rr = pre[i * 2u + 1u];
                (void)hp[0].process(shelf[0].process(static_cast<double>(l)));
                if (is_stereo) (void)hp[1].process(shelf[1].process(static_cast<double>(rr)));
                if (i >= tp_start) {
                    tp.push(0u, l);
                    if (is_stereo) tp.push(1u, rr);
                }
            }
            tp.reset_peaks();
        }

        std::array<Biquad, 2> bp_shelf{make_k_weight_shelf(sr), make_k_weight_shelf(sr)};
        std::array<Biquad, 2> bp_hp{make_k_weight_highpass(sr), make_k_weight_highpass(sr)};
        TruePeakDetector bp_tp(eff_ch);
        StereoBandpassFilter bp_filter{};
        if (has_bp) {
            bp_filter = init_bp_at(seg_s0, wi > 0u, &bp_shelf, &bp_hp, &bp_tp);
        }

        std::array<double, 2> sub_energy{0.0, 0.0};
        std::array<double, 2> sub_dr_sq_acc{0.0, 0.0};
        std::array<double, 2> sub_dr_pk_acc{0.0, 0.0};
        double sub_lr_acc = 0.0;
        uint32_t sub_count = 0u;

        std::array<double, 2> bp_sub_energy{0.0, 0.0};
        uint32_t bp_sub_count = 0u;

        auto& fft_bufs = dsp::detail::thread_fft_buffers();
        fft_bufs.ensure(fft_size);
        std::vector<std::array<float, 2>> fft_l(bins);
        std::vector<float> splice_pcm(static_cast<size_t>(fft_size) * 2u, 0.0f);
        std::vector<float> prev_tail;
        uint64_t prev_tail_start = 0u;
        size_t prev_tail_len = 0u;

        auto accumulate_fft_window = [&](const float* interleaved_src, size_t valid_samples) {
            const size_t copy_n = std::min<size_t>(valid_samples, fft_size);
            auto run_r2c = [&](size_t ch_stride_offset) {
                for (size_t k = 0; k < copy_n; ++k) {
                    fft_bufs.in[k] = interleaved_src[k * 2u + ch_stride_offset] * win.weights[k];
                }
                if (copy_n < fft_size) {
                    std::memset(fft_bufs.in + copy_n, 0, (fft_size - copy_n) * sizeof(float));
                }
                plan->execute(fft_bufs);
            };

            if (is_stereo) {
                run_r2c(0u);
                std::memcpy(fft_l.data(), fft_bufs.out, static_cast<size_t>(bins) * sizeof(std::array<float, 2>));
                run_r2c(1u);
                for (uint32_t k = 0; k < bins; ++k) {
                    const double sc_sq = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
                    const double p_wt = ((k == 0u || k + 1u == bins) ? 1.0 : 2.0) * parseval_scale;
                    const double l_re = static_cast<double>(fft_l[k][0]);
                    const double l_im = static_cast<double>(fft_l[k][1]);
                    const double r_re = static_cast<double>(fft_bufs.out[k][0]);
                    const double r_im = static_cast<double>(fft_bufs.out[k][1]);
                    const double m_re = 0.5 * (l_re + r_re);
                    const double m_im = 0.5 * (l_im + r_im);
                    const double s_re = 0.5 * (l_re - r_re);
                    const double s_im = 0.5 * (l_im - r_im);

                    const double p_l = l_re * l_re + l_im * l_im;
                    const double p_r = r_re * r_re + r_im * r_im;
                    const double p_m = m_re * m_re + m_im * m_im;
                    const double p_s = s_re * s_re + s_im * s_im;

                    r.mid_pow_acc[k] += p_m * sc_sq;
                    r.side_pow_acc[k] += p_s * sc_sq;
                    r.left_pow_acc[k] += p_l * sc_sq;
                    r.right_pow_acc[k] += p_r * sc_sq;
                    r.total_parseval_acc[k] += 0.5 * (p_l + p_r) * p_wt;
                }
            } else {
                run_r2c(0u);
                for (uint32_t k = 0; k < bins; ++k) {
                    const double sc_sq = (k == 0u || k + 1u == bins) ? inv_gc_sq : inv_gc_two_sq;
                    const double p_wt = ((k == 0u || k + 1u == bins) ? 1.0 : 2.0) * parseval_scale;
                    const double re = static_cast<double>(fft_bufs.out[k][0]);
                    const double im = static_cast<double>(fft_bufs.out[k][1]);
                    const double p = re * re + im * im;
                    r.mid_pow_acc[k] += p * sc_sq;
                    r.total_parseval_acc[k] += p * p_wt;
                }
            }
            ++r.valid_frames;
        };

        // Locate FFT windows assigned to this worker: [rel_beg, rel_end)
        size_t next_fft = static_cast<size_t>(
            std::lower_bound(fft_starts.begin(), fft_starts.end(), rel_beg) - fft_starts.begin());
        const size_t end_fft = static_cast<size_t>(
            std::lower_bound(fft_starts.begin(), fft_starts.end(), rel_end) - fft_starts.begin());

        uint64_t local_done = 0u;
        auto process_full_chunk = [&](const float* data, size_t got) -> bool {
            if (is_cancelled()) return false;
            const uint64_t chunk_start = rel_beg + local_done;
            const uint64_t chunk_end = chunk_start + got;

            for (size_t i = 0; i < got; ++i) {
                const float l = data[i * 2u];
                const float rr = data[i * 2u + 1u];

                // Channel 0
                {
                    const float al = std::abs(l);
                    if (al > r.sample_peak) r.sample_peak = al;
                    if (al > r.ch_sample_peak[0]) r.ch_sample_peak[0] = al;
                    if (al >= clip_thresh) {
                        ++r.clipped_samples;
                        ++r.ch_clipped[0];
                    }
                    const double dl = static_cast<double>(l);
                    const double dl2 = dl * dl;
                    r.sum_sq += dl2;
                    r.ch_sum_sq[0] += dl2;
                    sub_dr_sq_acc[0] += dl2;
                    if (static_cast<double>(al) > sub_dr_pk_acc[0]) sub_dr_pk_acc[0] = static_cast<double>(al);
                    tp.push(0u, l);
                    const double kw = hp[0].process(shelf[0].process(dl));
                    const double kw2 = kw * kw;
                    sub_energy[0] += kw2;
                    r.total_kw_energy += kw2;
                }
                // Channel 1 (stereo only)
                if (is_stereo) {
                    const float ar = std::abs(rr);
                    if (ar > r.sample_peak) r.sample_peak = ar;
                    if (ar > r.ch_sample_peak[1]) r.ch_sample_peak[1] = ar;
                    if (ar >= clip_thresh) {
                        ++r.clipped_samples;
                        ++r.ch_clipped[1];
                    }
                    const double dr = static_cast<double>(rr);
                    const double dr2 = dr * dr;
                    const double dlr = static_cast<double>(l) * dr;
                    r.sum_sq += dr2;
                    r.ch_sum_sq[1] += dr2;
                    r.lr_dot += dlr;
                    sub_lr_acc += dlr;
                    sub_dr_sq_acc[1] += dr2;
                    if (static_cast<double>(ar) > sub_dr_pk_acc[1]) sub_dr_pk_acc[1] = static_cast<double>(ar);
                    tp.push(1u, rr);
                    const double kw = hp[1].process(shelf[1].process(dr));
                    const double kw2 = kw * kw;
                    sub_energy[1] += kw2;
                    r.total_kw_energy += kw2;
                }

                ++sub_count;
                if (sub_count >= sub_block_len) {
                    const double inv_sc = 1.0 / static_cast<double>(sub_count);
                    r.sub_block_mean_sq.push_back((sub_energy[0] + (is_stereo ? sub_energy[1] : 0.0)) * inv_sc);
                    sub_energy[0] = 0.0;
                    sub_energy[1] = 0.0;

                    r.sub_dr_frames.push_back(sub_count);
                    if (is_stereo) {
                        const double active_thresh = 1e-10 * static_cast<double>(sub_count);
                        if (sub_dr_sq_acc[0] > active_thresh && sub_dr_sq_acc[1] > active_thresh) {
                            const double bc = std::clamp(
                                sub_lr_acc / std::sqrt(sub_dr_sq_acc[0] * sub_dr_sq_acc[1]), -1.0, 1.0);
                            if (!r.has_active_corr_block || bc < r.min_block_corr) {
                                r.min_block_corr = bc;
                                r.has_active_corr_block = true;
                            }
                        }
                        sub_lr_acc = 0.0;
                    }
                    r.sub_dr_sq[0].push_back(sub_dr_sq_acc[0]);
                    r.sub_dr_peak[0].push_back(sub_dr_pk_acc[0]);
                    sub_dr_sq_acc[0] = 0.0;
                    sub_dr_pk_acc[0] = 0.0;
                    if (is_stereo) {
                        r.sub_dr_sq[1].push_back(sub_dr_sq_acc[1]);
                        r.sub_dr_peak[1].push_back(sub_dr_pk_acc[1]);
                        sub_dr_sq_acc[1] = 0.0;
                        sub_dr_pk_acc[1] = 0.0;
                    }
                    sub_count = 0u;
                }

                if (has_bp) {
                    float bl = l;
                    float br = rr;
                    bp_filter.process_frame(bl, br);
                    const double dbl = static_cast<double>(bl);
                    r.bp_sum_sq += dbl * dbl;
                    bp_tp.push(0u, bl);
                    const double bkw0 = bp_hp[0].process(bp_shelf[0].process(dbl));
                    const double bkw0_2 = bkw0 * bkw0;
                    bp_sub_energy[0] += bkw0_2;
                    r.bp_total_kw_energy += bkw0_2;
                    if (is_stereo) {
                        const double dbr = static_cast<double>(br);
                        r.bp_sum_sq += dbr * dbr;
                        r.bp_lr_dot += dbl * dbr;
                        r.bp_l2 += dbl * dbl;
                        r.bp_r2 += dbr * dbr;
                        bp_tp.push(1u, br);
                        const double bkw1 = bp_hp[1].process(bp_shelf[1].process(dbr));
                        const double bkw1_2 = bkw1 * bkw1;
                        bp_sub_energy[1] += bkw1_2;
                        r.bp_total_kw_energy += bkw1_2;
                    }
                    ++bp_sub_count;
                    if (bp_sub_count >= sub_block_len) {
                        const double inv_sc = 1.0 / static_cast<double>(bp_sub_count);
                        r.bp_sub_block_mean_sq.push_back(
                            (bp_sub_energy[0] + (is_stereo ? bp_sub_energy[1] : 0.0)) * inv_sc);
                        bp_sub_energy[0] = 0.0;
                        bp_sub_energy[1] = 0.0;
                        bp_sub_count = 0u;
                    }
                }
            }

            // Inline spectrum FFT sampling directly off the streamed chunk
            while (next_fft < end_fft && fft_starts[next_fft] + req_len <= chunk_end) {
                const uint64_t w_start = fft_starts[next_fft];
                if (w_start >= chunk_start) {
                    const size_t off = static_cast<size_t>(w_start - chunk_start);
                    accumulate_fft_window(data + off * 2u, req_len);
                } else if (prev_tail_len > 0u && w_start >= prev_tail_start) {
                    const size_t prev_off = static_cast<size_t>(w_start - prev_tail_start);
                    const size_t from_prev = static_cast<size_t>(chunk_start - w_start);
                    const size_t from_cur = req_len - from_prev;
                    if (prev_off + from_prev <= prev_tail_len && from_cur <= got) {
                        std::memcpy(
                            splice_pcm.data(),
                            prev_tail.data() + prev_off * 2u,
                            from_prev * 2u * sizeof(float));
                        std::memcpy(
                            splice_pcm.data() + from_prev * 2u,
                            data,
                            from_cur * 2u * sizeof(float));
                        accumulate_fft_window(splice_pcm.data(), req_len);
                    }
                }
                ++next_fft;
            }

            if (next_fft < end_fft && fft_starts[next_fft] < chunk_end) {
                const uint64_t need_from = fft_starts[next_fft];
                if (need_from >= chunk_start) {
                    const size_t keep_off = static_cast<size_t>(need_from - chunk_start);
                    prev_tail.assign(data + keep_off * 2u, data + got * 2u);
                    prev_tail_start = need_from;
                    prev_tail_len = got - keep_off;
                } else {
                    prev_tail.insert(prev_tail.end(), data, data + got * 2u);
                    prev_tail_len += got;
                }
            } else {
                prev_tail_len = 0u;
            }

            local_done += got;
            return !is_cancelled();
        };

        if (large_file_isolated && n_seg == 1u) {
            decoder.stream_stereo_range_isolated(seg_s0, seg_len, cancel_flag, process_full_chunk);
        } else {
            constexpr size_t kChunkFrames = 65536u;
            std::vector<float> buf(kChunkFrames * 2u, 0.0f);
            while (local_done < seg_len && !is_cancelled()) {
                const size_t req = static_cast<size_t>(std::min<uint64_t>(kChunkFrames, seg_len - local_done));
                const size_t got = decoder.read_stereo_interleaved(
                    seg_s0 + static_cast<int64_t>(local_done), req, buf.data());
                if (got == 0u) break;
                if (!process_full_chunk(buf.data(), got)) break;
            }
        }

        // Handle any assigned FFT window whose tail crosses into the next parallel segment
        // (or truncated near EOF on isolated large-file streams).
        if (large_file_isolated) {
            if (!is_cancelled() && prev_tail_len > 0u) {
                while (next_fft < end_fft) {
                    const uint64_t w_start = fft_starts[next_fft];
                    if (w_start >= prev_tail_start && w_start < prev_tail_start + prev_tail_len) {
                        const size_t off = static_cast<size_t>(w_start - prev_tail_start);
                        const size_t avail = std::min<size_t>(req_len, prev_tail_len - off);
                        if (avail > 0u && (r.valid_frames == 0u || avail >= req_len / 4u)) {
                            accumulate_fft_window(prev_tail.data() + off * 2u, avail);
                        }
                    }
                    ++next_fft;
                }
            }
        } else {
            while (next_fft < end_fft && !is_cancelled()) {
                const uint64_t w_start = fft_starts[next_fft];
                const size_t got_w = decoder.read_stereo_interleaved(
                    s0 + static_cast<int64_t>(w_start), req_len, splice_pcm.data());
                if (got_w > 0u) {
                    accumulate_fft_window(splice_pcm.data(), got_w);
                }
                ++next_fft;
            }
        }

        if (wi + 1u == n_seg && local_done > 0u) {
            tp.flush();
            if (has_bp) bp_tp.flush();
        }
        r.frames_done = local_done;
        r.tp_max_peak = tp.max_peak;
        for (uint32_t c = 0; c < eff_ch; ++c) r.ch_tp_peak[c] = tp.ch_max_peak[c];
        r.bp_tp_max_peak = bp_tp.max_peak;
    };

    if (n_seg == 1u) {
        run_full_seg(0u);
    } else {
        std::vector<std::thread> threads;
        threads.reserve(n_seg - 1u);
        for (size_t wi = 1u; wi < n_seg; ++wi) {
            threads.emplace_back(run_full_seg, wi);
        }
        run_full_seg(0u);
        for (auto& th : threads) th.join();
    }
    if (is_cancelled()) return std::nullopt;

    // Reduce worker results in exact chronological order
    uint64_t frames_done = 0u;
    std::vector<double> sub_block_mean_sq;
    double total_kw_energy = 0.0;
    float sample_peak = 0.0f;
    double sum_sq = 0.0;
    uint64_t clipped_samples = 0u;
    float tp_max_peak = 0.0f;
    std::array<float, 2> ch_tp_peak{0.0f, 0.0f};
    std::array<float, 2> ch_sample_peak{0.0f, 0.0f};
    std::array<double, 2> ch_sum_sq{0.0, 0.0};
    std::array<uint64_t, 2> ch_clipped{0u, 0u};
    double total_lr_dot = 0.0;
    double min_block_corr = 1.0;
    bool has_active_corr_block = false;

    std::array<std::vector<double>, 2> all_sub_dr_sq;
    std::array<std::vector<double>, 2> all_sub_dr_pk;
    std::vector<uint32_t> all_sub_dr_frames;

    std::vector<double> bp_sub_block_mean_sq;
    double bp_total_kw_energy = 0.0;
    double bp_sum_sq = 0.0;
    double bp_lr_dot = 0.0;
    double bp_l2 = 0.0;
    double bp_r2 = 0.0;
    float bp_tp_max_peak = 0.0f;

    size_t valid_frames = 0u;
    std::vector<double> mid_pow_acc(bins, 0.0);
    std::vector<double> side_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> left_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> right_pow_acc(is_stereo ? bins : 0u, 0.0);
    std::vector<double> total_parseval_acc(bins, 0.0);

    for (const auto& r : wres) {
        frames_done += r.frames_done;
        sub_block_mean_sq.insert(sub_block_mean_sq.end(), r.sub_block_mean_sq.begin(), r.sub_block_mean_sq.end());
        total_kw_energy += r.total_kw_energy;
        if (r.sample_peak > sample_peak) sample_peak = r.sample_peak;
        sum_sq += r.sum_sq;
        clipped_samples += r.clipped_samples;
        total_lr_dot += r.lr_dot;
        if (r.has_active_corr_block) {
            if (!has_active_corr_block || r.min_block_corr < min_block_corr) {
                min_block_corr = r.min_block_corr;
                has_active_corr_block = true;
            }
        }
        if (r.tp_max_peak > tp_max_peak) tp_max_peak = r.tp_max_peak;
        for (uint32_t c = 0; c < eff_ch; ++c) {
            if (r.ch_tp_peak[c] > ch_tp_peak[c]) ch_tp_peak[c] = r.ch_tp_peak[c];
            if (r.ch_sample_peak[c] > ch_sample_peak[c]) ch_sample_peak[c] = r.ch_sample_peak[c];
            ch_sum_sq[c] += r.ch_sum_sq[c];
            ch_clipped[c] += r.ch_clipped[c];
            all_sub_dr_sq[c].insert(all_sub_dr_sq[c].end(), r.sub_dr_sq[c].begin(), r.sub_dr_sq[c].end());
            all_sub_dr_pk[c].insert(all_sub_dr_pk[c].end(), r.sub_dr_peak[c].begin(), r.sub_dr_peak[c].end());
        }
        all_sub_dr_frames.insert(all_sub_dr_frames.end(), r.sub_dr_frames.begin(), r.sub_dr_frames.end());

        if (has_bp) {
            bp_sub_block_mean_sq.insert(
                bp_sub_block_mean_sq.end(), r.bp_sub_block_mean_sq.begin(), r.bp_sub_block_mean_sq.end());
            bp_total_kw_energy += r.bp_total_kw_energy;
            bp_sum_sq += r.bp_sum_sq;
            bp_lr_dot += r.bp_lr_dot;
            bp_l2 += r.bp_l2;
            bp_r2 += r.bp_r2;
            if (r.bp_tp_max_peak > bp_tp_max_peak) bp_tp_max_peak = r.bp_tp_max_peak;
        }

        valid_frames += r.valid_frames;
        for (uint32_t k = 0; k < bins; ++k) {
            mid_pow_acc[k] += r.mid_pow_acc[k];
            total_parseval_acc[k] += r.total_parseval_acc[k];
            if (is_stereo) {
                side_pow_acc[k] += r.side_pow_acc[k];
                left_pow_acc[k] += r.left_pow_acc[k];
                right_pow_acc[k] += r.right_pow_acc[k];
            }
        }
    }

    if (frames_done == 0u) return std::nullopt;

    // Group every 30 consecutive 100 ms sub-blocks into exact 3.0 s TT-DR blocks
    std::array<std::vector<double>, 2> dr_rms_blocks;
    std::array<std::vector<double>, 2> dr_peak_blocks;
    constexpr size_t kSubsPerDrBlock = 30u;
    const size_t num_dr_blocks = all_sub_dr_frames.size() / kSubsPerDrBlock;
    for (size_t b = 0; b < num_dr_blocks; ++b) {
        const size_t base = b * kSubsPerDrBlock;
        uint64_t blk_frames = 0u;
        for (size_t j = 0; j < kSubsPerDrBlock; ++j) blk_frames += all_sub_dr_frames[base + j];
        if (blk_frames == 0u) continue;
        const double inv_bf = 1.0 / static_cast<double>(blk_frames);
        for (uint32_t c = 0; c < eff_ch; ++c) {
            double sq_sum = 0.0;
            double pk_max = 0.0;
            for (size_t j = 0; j < kSubsPerDrBlock; ++j) {
                sq_sum += all_sub_dr_sq[c][base + j];
                if (all_sub_dr_pk[c][base + j] > pk_max) pk_max = all_sub_dr_pk[c][base + j];
            }
            // Standard TT-DR uses AES17 sine-calibrated RMS: sqrt(2 * mean(x^2))
            dr_rms_blocks[c].push_back(std::sqrt(2.0 * sq_sum * inv_bf));
            dr_peak_blocks[c].push_back(pk_max);
        }
    }

    SelectionMetrics out{};
    out.doc_id = doc_id;
    out.start_sec = static_cast<double>(s0) / static_cast<double>(sr);
    out.end_sec = static_cast<double>(s0 + static_cast<int64_t>(frames_done)) / static_cast<double>(sr);
    out.duration_sec = static_cast<double>(frames_done) / static_cast<double>(sr);
    out.sample_rate = sr;
    out.channels = raw_ch;
    out.nyquist_hz = nyquist;

    out.integrated_lufs = compute_bs1770_lufs_from_subblocks(sub_block_mean_sq, total_kw_energy, frames_done);
    out.true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp_max_peak, 1e-8));
    out.sample_peak_dbfs = 20.0 * std::log10(std::max<double>(sample_peak, 1e-8));
    const double rms_lin = std::sqrt(sum_sq / static_cast<double>(frames_done * eff_ch));
    out.rms_dbfs = 20.0 * std::log10(std::max(rms_lin, 1e-8));
    out.crest_db = std::max(0.0, out.sample_peak_dbfs - out.rms_dbfs);
    out.is_float_pcm = is_float_pcm;
    out.clipped_samples = clipped_samples;
    if (is_stereo && ch_sum_sq[0] > 1e-14 && ch_sum_sq[1] > 1e-14) {
        out.phase_correlation = std::clamp(total_lr_dot / std::sqrt(ch_sum_sq[0] * ch_sum_sq[1]), -1.0, 1.0);
        out.min_phase_correlation = has_active_corr_block ? min_block_corr : out.phase_correlation;
    } else {
        out.phase_correlation = 1.0;
        out.min_phase_correlation = 1.0;
    }

    out.channel_metrics.resize(eff_ch);
    const double frames_d = static_cast<double>(std::max<uint64_t>(1u, frames_done));
    for (uint32_t c = 0; c < eff_ch; ++c) {
        out.channel_metrics[c].true_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_tp_peak[c], 1e-8));
        out.channel_metrics[c].sample_peak_dbfs = 20.0 * std::log10(std::max<double>(ch_sample_peak[c], 1e-8));
        out.channel_metrics[c].rms_dbfs =
            20.0 * std::log10(std::max<double>(std::sqrt(ch_sum_sq[c] / frames_d), 1e-8));
        out.channel_metrics[c].clipped_samples = ch_clipped[c];
    }

    // Selection EBU Tech 3342 LRA (>= 3.0 s) and TT-DR (>= 1 full 3.0 s block); leave -1.0 sentinel if too short
    if (const auto lra = compute_ebu_lra(sub_block_mean_sq)) {
        out.loudness_range_lu = *lra;
    }
    if (const auto dr = compute_tt_dr(
            std::span(dr_rms_blocks).first(eff_ch),
            std::span(dr_peak_blocks).first(eff_ch))) {
        out.dr_score = *dr;
    }

    if (has_bp) {
        out.has_freq_band = true;
        out.bp_low_hz = eff_bp_lo;
        out.bp_high_hz = eff_bp_hi;
        out.band_lufs = compute_bs1770_lufs_from_subblocks(bp_sub_block_mean_sq, bp_total_kw_energy, frames_done);
        out.band_true_peak_dbfs = 20.0 * std::log10(std::max<double>(bp_tp_max_peak, 1e-8));
        const double bp_rms_lin = std::sqrt(bp_sum_sq / static_cast<double>(frames_done * eff_ch));
        out.band_rms_dbfs = 20.0 * std::log10(std::max(bp_rms_lin, 1e-8));
        out.band_phase_correlation =
            (is_stereo && bp_l2 > 1e-14 && bp_r2 > 1e-14)
                ? std::clamp(bp_lr_dot / std::sqrt(bp_l2 * bp_r2), -1.0, 1.0)
                : 1.0;
    }

    out.avg_spectrum_db.resize(bins, kDbMin);
    if (is_stereo) {
        out.side_spectrum_db.resize(bins, kDbMin);
        out.left_spectrum_db.resize(bins, kDbMin);
        out.right_spectrum_db.resize(bins, kDbMin);
    }

    std::vector<double> parseval_bins(bins, 0.0);
    double total_spec_pow = 0.0;

    if (valid_frames > 0u) {
        const double inv_f = 1.0 / static_cast<double>(valid_frames);
        const double bin_hz = static_cast<double>(sr) / static_cast<double>(fft_size);
        constexpr double kMinPow = 1e-16;

        std::array<double, 5> band_pow{};
        double box_pow = 0.0;

        for (uint32_t k = 0; k < bins; ++k) {
            out.avg_spectrum_db[k] = static_cast<float>(
                10.0 * std::log10(std::max(mid_pow_acc[k] * inv_f, kMinPow)));
            if (is_stereo) {
                out.side_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(side_pow_acc[k] * inv_f, kMinPow)));
                out.left_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(left_pow_acc[k] * inv_f, kMinPow)));
                out.right_spectrum_db[k] = static_cast<float>(
                    10.0 * std::log10(std::max(right_pow_acc[k] * inv_f, kMinPow)));
            }

            if (k == 0u) continue;  // exclude DC offset from acoustic energy shares
            const double hz = static_cast<double>(k) * bin_hz;
            const double p_bin = total_parseval_acc[k] * inv_f;
            parseval_bins[k] = p_bin;
            total_spec_pow += p_bin;

            if (hz >= 20.0 && hz < 60.0) band_pow[0] += p_bin;
            else if (hz >= 60.0 && hz < 250.0) band_pow[1] += p_bin;
            else if (hz >= 250.0 && hz < 2000.0) band_pow[2] += p_bin;
            else if (hz >= 2000.0 && hz < 8000.0) band_pow[3] += p_bin;
            else if (hz >= 8000.0 && hz <= 20000.0) band_pow[4] += p_bin;

            if (has_bp && hz >= eff_bp_lo && hz <= eff_bp_hi) {
                box_pow += p_bin;
            }
        }

        const double five_band_sum =
            band_pow[0] + band_pow[1] + band_pow[2] + band_pow[3] + band_pow[4];
        for (size_t b = 0; b < 5u; ++b) {
            out.band_energy_pct[b] = (five_band_sum > 1e-16)
                ? (100.0 * band_pow[b] / five_band_sum)
                : 0.0;
            out.band_energy_db[b] = (band_pow[b] > 1e-16)
                ? (10.0 * std::log10(band_pow[b]))
                : -160.0;
        }
        if (has_bp) {
            out.band_energy_pct_box = (total_spec_pow > 1e-16)
                ? std::clamp(100.0 * box_pow / total_spec_pow, 0.0, 100.0)
                : 0.0;
        }
    }

    if (fullband_cache != nullptr) {
        std::lock_guard<std::mutex> lock(fullband_cache->mutex);
        fullband_cache->valid = true;
        fullband_cache->stream_index = stream_index;
        fullband_cache->s0 = s0;
        fullband_cache->s1 = s1;
        fullband_cache->fft_size = fft_size;
        fullband_cache->base_metrics = out;
        fullband_cache->parseval_bins = std::move(parseval_bins);
        fullband_cache->total_spec_pow = total_spec_pow;
    }

    return out;
}

}  // namespace tonemap
