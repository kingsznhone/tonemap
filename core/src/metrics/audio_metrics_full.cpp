#include "tonemap/audio_metrics.hpp"
#include "tonemap/dsp.hpp"
#include "dsp/dsp_internal.hpp"
#include "metrics/metrics_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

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

    // ITU-R BS.1770 K-weighting filters per channel
    std::vector<Biquad> shelf(ch, make_k_weight_shelf(static_cast<double>(sr)));
    std::vector<Biquad> hp(ch, make_k_weight_highpass(static_cast<double>(sr)));

    // 100 ms step blocks (400 ms window = sum of 4 consecutive 100 ms sub-blocks)
    const uint32_t sub_block_len = std::max(1u, sr / 10u);
    std::vector<double> sub_energy(ch, 0.0);
    uint32_t sub_count = 0u;
    std::vector<double> sub_block_mean_sq;

    // TT-DR 3-second blocks per channel
    const uint32_t dr_block_len = std::max(1u, sr * 3u);
    std::vector<double> dr_sq_acc(ch, 0.0);
    std::vector<double> dr_peak_acc(ch, 0.0);
    uint32_t dr_count = 0u;
    std::vector<std::vector<double>> dr_rms_blocks(ch);
    std::vector<std::vector<double>> dr_peak_blocks(ch);

    // True peak + clipping + effective bit-depth quantization probe
    TruePeakDetector tp(ch);
    uint64_t clipped_samples = 0u;
    std::vector<float> ch_sample_peak(ch, 0.0f);
    std::vector<double> ch_sum_sq(ch, 0.0);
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
    auto& env_fft_bufs = dsp::detail::thread_fft_buffers();
    env_fft_bufs.ensure(env_window);

    std::vector<float> peak_spec(env_bins, 0.0f);
    std::vector<float> peak_side_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<float> peak_left_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<float> peak_right_spec(ch >= 2u ? env_bins : 0u, 0.0f);
    std::vector<double> avg_spec_acc(env_bins, 0.0);
    std::vector<double> side_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    std::vector<double> left_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    std::vector<double> right_spec_acc(ch >= 2u ? env_bins : 0u, 0.0);
    uint64_t avg_spec_frames = 0u;
    std::vector<float> env_buf;
    std::vector<float> left_env_buf;
    std::vector<float> right_env_buf;
    std::vector<std::array<float, 2>> fft_l;
    if (ch != 2u) {
        env_buf.reserve(env_window);
    }
    if (ch >= 2u) {
        left_env_buf.reserve(env_window);
        right_env_buf.reserve(env_window);
        fft_l.resize(env_bins);
    }
    uint64_t env_skip_counter = 0u;

    const float env_inv_gc = static_cast<float>(1.0 / std::max(env_win.coherent_gain, 1e-12));
    const float env_inv_gc_sq = env_inv_gc * env_inv_gc;
    const float env_inv_gc_two_sq = 4.0f * env_inv_gc_sq;

    auto execute_r2c_raw = [&](const float* samples, size_t available) {
        const size_t copy_len = std::min<size_t>(available, env_win.weights.size());
        for (size_t k = 0; k < copy_len; ++k) {
            env_fft_bufs.in[k] = samples[k] * env_win.weights[k];
        }
        if (copy_len < env_window) {
            std::memset(env_fft_bufs.in + copy_len, 0, (env_window - copy_len) * sizeof(float));
        }
        env_plan->execute(env_fft_bufs);
    };

    auto process_env_frame = [&]() {
        if (ch == 2u) {
            // Linearity of DFT: Mid = 0.5 * (L + R) and Side = 0.5 * (L - R) are computed
            // directly in the complex frequency domain from just 2 R2C FFTs (L and R) instead of 4,
            // then fused through 8-wide AVX2+FMA dB conversion + peak/avg accumulation.
            execute_r2c_raw(left_env_buf.data(), left_env_buf.size());
            std::memcpy(fft_l.data(), env_fft_bufs.out, static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
            execute_r2c_raw(right_env_buf.data(), right_env_buf.size());

            dsp::detail::accumulate_stereo_env(
                fft_l.data(),
                env_fft_bufs.out,
                env_bins,
                env_inv_gc_sq,
                env_inv_gc_two_sq,
                peak_spec.data(),
                avg_spec_acc.data(),
                peak_side_spec.data(),
                side_spec_acc.data(),
                peak_left_spec.data(),
                left_spec_acc.data(),
                peak_right_spec.data(),
                right_spec_acc.data());
        } else {
            // Linear power accumulation (Welch PSD / RMS energy average) for mono and multichannel mix
            execute_r2c_raw(env_buf.data(), env_buf.size());
            for (uint32_t k = 0; k < env_bins; ++k) {
                const float sc_sq = (k == 0u || k + 1u == env_bins) ? env_inv_gc_sq : env_inv_gc_two_sq;
                const float re = env_fft_bufs.out[k][0];
                const float im = env_fft_bufs.out[k][1];
                const float p = (re * re + im * im) * sc_sq;
                if (p > peak_spec[k]) peak_spec[k] = p;
                avg_spec_acc[k] += static_cast<double>(p);
            }
            if (ch > 2u && left_env_buf.size() >= env_buf.size()) {
                execute_r2c_raw(left_env_buf.data(), left_env_buf.size());
                std::memcpy(
                    fft_l.data(), env_fft_bufs.out, static_cast<size_t>(env_bins) * sizeof(std::array<float, 2>));
                execute_r2c_raw(right_env_buf.data(), right_env_buf.size());

                dsp::detail::accumulate_stereo_env(
                    fft_l.data(),
                    env_fft_bufs.out,
                    env_bins,
                    env_inv_gc_sq,
                    env_inv_gc_two_sq,
                    nullptr,
                    nullptr,
                    peak_side_spec.data(),
                    side_spec_acc.data(),
                    peak_left_spec.data(),
                    left_spec_acc.data(),
                    peak_right_spec.data(),
                    right_spec_acc.data());
            }
        }
        ++avg_spec_frames;
    };

    auto feed_stereo_envelope_block = [&](const float* p0, const float* p1, uint32_t count) {
        uint32_t pos = 0u;
        while (pos < count) {
            if (env_skip_counter > 0u) {
                const uint32_t adv = static_cast<uint32_t>(
                    std::min<uint64_t>(env_skip_counter, static_cast<uint64_t>(count - pos)));
                env_skip_counter -= adv;
                pos += adv;
                continue;
            }
            const size_t need = static_cast<size_t>(env_window) - left_env_buf.size();
            const size_t take = std::min<size_t>(need, static_cast<size_t>(count - pos));
            const size_t prev_sz = left_env_buf.size();
            left_env_buf.resize(prev_sz + take);
            right_env_buf.resize(prev_sz + take);
            std::memcpy(left_env_buf.data() + prev_sz, p0 + pos, take * sizeof(float));
            std::memcpy(right_env_buf.data() + prev_sz, p1 + pos, take * sizeof(float));
            pos += static_cast<uint32_t>(take);

            if (left_env_buf.size() >= env_window) {
                process_env_frame();
                if (env_hop < env_window) {
                    const size_t keep = static_cast<size_t>(env_window - env_hop);
                    std::memmove(left_env_buf.data(), left_env_buf.data() + env_hop, keep * sizeof(float));
                    left_env_buf.resize(keep);
                    std::memmove(right_env_buf.data(), right_env_buf.data() + env_hop, keep * sizeof(float));
                    right_env_buf.resize(keep);
                    env_skip_counter = 0u;
                } else {
                    left_env_buf.clear();
                    right_env_buf.clear();
                    env_skip_counter = env_hop - env_window;
                }
            }
        }
    };

    auto visitor = [&](const std::vector<std::vector<float>>& planes, uint32_t count) -> bool {
        if (cancel_flag.load(std::memory_order_acquire)) {
            return false;
        }

        const double inv_sr = 1.0 / static_cast<double>(sr);

        if (ch == 2u) {
            // Specialized register-resident hot loop for stereo (99% of music files):
            // eliminates indirect planes[c][i], inner channel loop, and per-sample env_buf push_back.
            const float* p0 = planes[0].data();
            const float* p1 = planes[1].data();
            Biquad sh0 = shelf[0], sh1 = shelf[1];
            Biquad hp0 = hp[0], hp1 = hp[1];
            float pk0 = ch_sample_peak[0], pk1 = ch_sample_peak[1];
            double sq0 = ch_sum_sq[0], sq1 = ch_sum_sq[1];
            uint64_t cl0 = ch_clipped_samples[0], cl1 = ch_clipped_samples[1];
            double se0 = sub_energy[0], se1 = sub_energy[1];
            double dsq0 = dr_sq_acc[0], dsq1 = dr_sq_acc[1];
            double dpk0 = dr_peak_acc[0], dpk1 = dr_peak_acc[1];
            uint32_t probe_tick = 0u;

            for (uint32_t i = 0; i < count; ++i) {
                if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                    return false;
                }
                const float s0 = p0[i];
                const float s1 = p1[i];
                const float a0 = std::abs(s0);
                const float a1 = std::abs(s1);
                if (a0 > pk0) pk0 = a0;
                if (a1 > pk1) pk1 = a1;

                uint8_t frame_clip_mask = 0u;
                if (a0 >= clip_thresh) {
                    ++clipped_samples;
                    ++cl0;
                    frame_clip_mask |= 1u;
                }
                if (a1 >= clip_thresh) {
                    ++clipped_samples;
                    ++cl1;
                    frame_clip_mask |= 2u;
                }

                // Quantization bit-depth probe (prime stride 1/17 avoids phase aliasing on 1/3/6 kHz tones,
                // bounded at 512k nonzero samples)
                const bool do_probe = (probe_tick == 0u);
                if (++probe_tick == BitDepthProbe::kStride) probe_tick = 0u;
                if (do_probe && bit_probe.nonzero_samples < BitDepthProbe::kMaxSamples) {
                    bit_probe.probe_sample(s0, a0, probe_max_abs);
                    bit_probe.probe_sample(s1, a1, probe_max_abs);
                }

                tp.push(0u, s0);
                tp.push(1u, s1);

                const double ds0 = static_cast<double>(s0);
                const double ds1 = static_cast<double>(s1);
                const double kw0 = hp0.process(sh0.process(ds0));
                const double kw1 = hp1.process(sh1.process(ds1));
                se0 += kw0 * kw0;
                se1 += kw1 * kw1;

                const double d20 = ds0 * ds0;
                const double d21 = ds1 * ds1;
                dsq0 += d20;
                dsq1 += d21;
                sq0 += d20;
                sq1 += d21;
                const double ads0 = static_cast<double>(a0);
                const double ads1 = static_cast<double>(a1);
                if (ads0 > dpk0) dpk0 = ads0;
                if (ads1 > dpk1) dpk1 = ads1;

                if (frame_clip_mask != 0u) {
                    const double t_sec = static_cast<double>(total_frames_seen) * inv_sr;
                    if (last_clip_sec < 0.0 || (t_sec - last_clip_sec) >= 0.10) {
                        raw_clip_times.push_back(t_sec);
                        raw_clip_masks.push_back(frame_clip_mask);
                        last_clip_sec = t_sec;
                    } else if (!raw_clip_masks.empty()) {
                        raw_clip_masks.back() |= frame_clip_mask;
                    }
                }
                ++total_frames_seen;

                const float frame_peak = (a0 > a1) ? a0 : a1;
                if (frame_peak > wave_pk_acc) wave_pk_acc = frame_peak;
                const double mono = 0.5 * (ds0 + ds1);
                wave_sq_acc += mono * mono;
                ++wave_count;
                if (wave_count >= wave_sub_len) {
                    raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
                    raw_wave_rms.push_back(
                        std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
                    wave_pk_acc = 0.0f;
                    wave_sq_acc = 0.0;
                    wave_count = 0u;
                }

                ++sub_count;
                if (sub_count >= sub_block_len) {
                    const double inv_sc = 1.0 / static_cast<double>(sub_count);
                    sub_block_mean_sq.push_back((se0 + se1) * inv_sc);
                    se0 = 0.0;
                    se1 = 0.0;
                    sub_count = 0u;
                }

                ++dr_count;
                if (dr_count >= dr_block_len) {
                    const double inv_dr = 2.0 / static_cast<double>(dr_count);
                    dr_rms_blocks[0].push_back(std::sqrt(dsq0 * inv_dr));
                    dr_peak_blocks[0].push_back(dpk0);
                    dr_rms_blocks[1].push_back(std::sqrt(dsq1 * inv_dr));
                    dr_peak_blocks[1].push_back(dpk1);
                    dsq0 = 0.0;
                    dsq1 = 0.0;
                    dpk0 = 0.0;
                    dpk1 = 0.0;
                    dr_count = 0u;
                }
            }

            shelf[0] = sh0;
            shelf[1] = sh1;
            hp[0] = hp0;
            hp[1] = hp1;
            ch_sample_peak[0] = pk0;
            ch_sample_peak[1] = pk1;
            ch_sum_sq[0] = sq0;
            ch_sum_sq[1] = sq1;
            ch_clipped_samples[0] = cl0;
            ch_clipped_samples[1] = cl1;
            sub_energy[0] = se0;
            sub_energy[1] = se1;
            dr_sq_acc[0] = dsq0;
            dr_sq_acc[1] = dsq1;
            dr_peak_acc[0] = dpk0;
            dr_peak_acc[1] = dpk1;

            // Block-level memcpy envelope feeding + AVX2 FFT/accumulation (zero per-sample push_back!)
            feed_stereo_envelope_block(p0, p1, count);
            return !cancel_flag.load(std::memory_order_acquire);
        }

        const float inv_ch = 1.0f / static_cast<float>(ch);
        uint32_t probe_tick = 0u;
        for (uint32_t i = 0; i < count; ++i) {
            if ((i & 4095u) == 0u && cancel_flag.load(std::memory_order_relaxed)) {
                return false;
            }
            const bool do_probe = (probe_tick == 0u);
            if (++probe_tick == BitDepthProbe::kStride) probe_tick = 0u;
            float mono = 0.0f;
            float frame_peak = 0.0f;
            uint8_t frame_clip_mask = 0u;
            for (uint32_t c = 0; c < ch; ++c) {
                const float s = planes[c][i];
                mono += s * inv_ch;
                const float abs_s = std::abs(s);
                if (abs_s > ch_sample_peak[c]) ch_sample_peak[c] = abs_s;
                if (abs_s > frame_peak) frame_peak = abs_s;

                // Clipping / Over-0dBFS check
                if (abs_s >= clip_thresh) {
                    ++clipped_samples;
                    ++ch_clipped_samples[c];
                    frame_clip_mask |= (c == 0u ? 1u : c == 1u ? 2u : 3u);
                }

                // Effective bit depth quantization probe (prime stride 1/17, bounded at 512k samples)
                if (do_probe && bit_probe.nonzero_samples < BitDepthProbe::kMaxSamples) {
                    bit_probe.probe_sample(s, abs_s, probe_max_abs);
                }

                // 8x True Peak
                tp.push(c, s);

                // K-weighted energy (skip LFE channel 3 in 5.1 if > 3 channels)
                const double kw = hp[c].process(shelf[c].process(static_cast<double>(s)));
                sub_energy[c] += kw * kw;

                // DR stats & per-channel RMS
                const double ds = static_cast<double>(s);
                const double ds2 = ds * ds;
                dr_sq_acc[c] += ds2;
                ch_sum_sq[c] += ds2;
                const double ads = std::abs(ds);
                if (ads > dr_peak_acc[c]) dr_peak_acc[c] = ads;
            }

            if (frame_clip_mask != 0u) {
                const double t_sec = static_cast<double>(total_frames_seen) * inv_sr;
                if (last_clip_sec < 0.0 || (t_sec - last_clip_sec) >= 0.10) {
                    raw_clip_times.push_back(t_sec);
                    raw_clip_masks.push_back(frame_clip_mask);
                    last_clip_sec = t_sec;
                } else if (!raw_clip_masks.empty()) {
                    raw_clip_masks.back() |= frame_clip_mask;
                }
            }
            ++total_frames_seen;

            if (frame_peak > wave_pk_acc) wave_pk_acc = frame_peak;
            wave_sq_acc += static_cast<double>(mono) * static_cast<double>(mono);
            ++wave_count;
            if (wave_count >= wave_sub_len) {
                raw_wave_peak.push_back(std::min(1.0f, wave_pk_acc));
                raw_wave_rms.push_back(
                    std::min(1.0f, static_cast<float>(std::sqrt(wave_sq_acc / static_cast<double>(wave_count)))));
                wave_pk_acc = 0.0f;
                wave_sq_acc = 0.0;
                wave_count = 0u;
            }

            ++sub_count;
            if (sub_count >= sub_block_len) {
                double weighted_sum = 0.0;
                for (uint32_t c = 0; c < ch; ++c) {
                    const double mean_sq = sub_energy[c] / static_cast<double>(sub_count);
                    sub_energy[c] = 0.0;
                    if (ch >= 6u && c == 3u) continue;
                    const bool is_surround = (ch == 5u) ? (c == 3u || c == 4u) : (ch >= 6u && c >= 4u);
                    const double g = is_surround ? 1.41 : 1.0;
                    weighted_sum += g * mean_sq;
                }
                sub_block_mean_sq.push_back(weighted_sum);
                sub_count = 0u;
            }

            ++dr_count;
            if (dr_count >= dr_block_len) {
                for (uint32_t c = 0; c < ch; ++c) {
                    const double rms = std::sqrt(2.0 * dr_sq_acc[c] / static_cast<double>(dr_count));
                    dr_rms_blocks[c].push_back(rms);
                    dr_peak_blocks[c].push_back(dr_peak_acc[c]);
                    dr_sq_acc[c] = 0.0;
                    dr_peak_acc[c] = 0.0;
                }
                dr_count = 0u;
            }

            // Envelope spectrum sampling (mono + multichannel L/R)
            if (env_skip_counter == 0u) {
                env_buf.push_back(mono);
                if (ch > 2u) {
                    left_env_buf.push_back(planes[0][i]);
                    right_env_buf.push_back(planes[1][i]);
                }
                if (env_buf.size() >= env_window) {
                    process_env_frame();
                    if (env_hop < env_window) {
                        const size_t keep = static_cast<size_t>(env_window - env_hop);
                        std::memmove(env_buf.data(), env_buf.data() + env_hop, keep * sizeof(float));
                        env_buf.resize(keep);
                        if (ch > 2u) {
                            std::memmove(left_env_buf.data(), left_env_buf.data() + env_hop, keep * sizeof(float));
                            left_env_buf.resize(keep);
                            std::memmove(right_env_buf.data(), right_env_buf.data() + env_hop, keep * sizeof(float));
                            right_env_buf.resize(keep);
                        }
                        env_skip_counter = 0u;
                    } else {
                        env_buf.clear();
                        left_env_buf.clear();
                        right_env_buf.clear();
                        env_skip_counter = env_hop - env_window;
                    }
                }
            } else {
                --env_skip_counter;
            }
        }
        return !cancel_flag.load(std::memory_order_acquire);
    };

    if (!decoder.visit_all_chunks(visitor, progress_cb)) {
        return std::nullopt;
    }

    // Drain TruePeakDetector's 12-sample half-FIR delay at stream EOF.
    tp.flush();

    // Flush short files (< env_window) or final trailing tail so peak/avg envelopes never miss end transients
    const size_t tail_len = (ch == 2u) ? left_env_buf.size() : env_buf.size();
    if (tail_len > 0u && (avg_spec_frames == 0u || tail_len >= env_window / 4u)) {
        if (ch != 2u) {
            env_buf.resize(env_window, 0.0f);
        }
        if (ch >= 2u) {
            left_env_buf.resize(env_window, 0.0f);
            right_env_buf.resize(env_window, 0.0f);
        }
        process_env_frame();
    }

    AudioMetrics m{};
    m.doc_id = doc_id;
    m.is_float_pcm = is_float_pcm;
    m.clipped_samples = clipped_samples;
    m.nonfinite_samples = decoder.nonfinite_samples();
    m.true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp.max_peak, 1e-8));
    m.channel_metrics.resize(ch);
    double total_sum_sq = 0.0;
    double max_sample_peak_lin = 0.0;
    const double frames_denom = static_cast<double>(std::max<uint64_t>(1u, total_frames_seen));
    for (uint32_t c = 0; c < ch; ++c) {
        m.channel_metrics[c].true_peak_dbfs = 20.0 * std::log10(std::max<double>(tp.ch_max_peak[c], 1e-8));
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
