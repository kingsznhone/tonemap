#include "tonemap/playback_engine.hpp"
#include "tonemap/biquad.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#include <miniaudio.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <thread>
#include <vector>

namespace tonemap {

namespace {

double monotonic_ms() noexcept {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

constexpr size_t kRingCapacityFrames = 32768;  // Power of two
constexpr size_t kRingMask = kRingCapacityFrames - 1;

struct RingSlot {
    float l = 0.0f;
    float r = 0.0f;
    int64_t sample_pos = 0;
    uint64_t epoch = 0;
    uint32_t wrap_seq = 0;
};

}  // namespace

struct PlaybackEngine::Impl {
    // Control mutex (NEVER acquired on the real-time audio callback thread!)
    mutable std::mutex ctrl_mutex;
    std::string active_doc_id;
    std::shared_ptr<AudioDecoder> decoder;
    uint32_t sample_rate = 48000;
    bool device_initialized = false;
    ma_device device{};

    // Lock-free SPSC ring buffer (Producer = feeder thread, Consumer = miniaudio callback)
    std::array<RingSlot, kRingCapacityFrames> ring{};
    std::atomic<size_t> ring_read{0};
    std::atomic<size_t> ring_write{0};

    // Atomic state shared with audio callback (zero locks)
    std::atomic<bool> playing{false};
    std::atomic<uint64_t> seek_epoch{1};
    std::atomic<int64_t> played_sample_pos{0};
    std::atomic<float> volume{1.0f};
    std::atomic<uint8_t> channel_mode{static_cast<uint8_t>(ChannelMode::MonoMix)};
    std::atomic<bool> reached_eof{false};

    // Bandpass solo filter parameters (atomic snapshot; bp_doc_id guarded by ctrl_mutex)
    std::string bp_doc_id;
    std::atomic<bool> bp_enabled{false};
    std::atomic<double> bp_low_hz{20.0};
    std::atomic<double> bp_high_hz{20000.0};
    std::atomic<uint32_t> bp_slope_db{24};
    std::atomic<uint32_t> bp_version{0};

    // Audio-thread-only filter, epoch & anti-click ramp state (2nd / 4th / 8th-order Butterworth)
    uint32_t audio_bp_version = 0;
    uint64_t audio_epoch = 0;
    uint32_t audio_wrap_seq = 0;
    bool audio_has_wrap_seq = false;
    bool audio_bp_active = false;
    bool audio_was_playing = false;
    uint32_t audio_fade_pos = 0;
    uint32_t audio_fade_len = 0;
    StereoBandpassFilter bp_filter{};

    // Feeder thread state (NEVER acquires ctrl_mutex -> strictly deadlock-free!)
    std::atomic<bool> feeder_stop{false};
    std::atomic<bool> seek_pending{false};
    std::atomic<bool> wake_ping{false};
    std::atomic<int64_t> seek_target_sample{0};
    std::atomic<bool> loop_enabled{false};
    std::atomic<bool> has_selection{false};
    std::atomic<int64_t> loop_start_sample{0};
    std::atomic<int64_t> loop_end_sample{0};
    std::atomic<uint32_t> feeder_wrap_seq{0};
    std::atomic<uint32_t> played_wrap_seq{0};
    std::mutex wake_mutex;
    std::condition_variable feeder_cv;
    std::condition_variable prime_cv;
    uint64_t primed_epoch = 0;
    std::thread feeder_thread;

    // Sync callback
    mutable std::mutex sync_mutex;
    SyncCallback sync_cb;

    static void audio_callback(ma_device* pDevice, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(pDevice->pUserData);
        auto* out = static_cast<float*>(pOutput);
        if (self == nullptr || out == nullptr) {
            return;
        }

        const uint32_t ramp_frames = std::max<uint32_t>(64u, pDevice->sampleRate / 200u);  // ~5 ms anti-click ramp
        const uint64_t cur_epoch = self->seek_epoch.load(std::memory_order_acquire);
        if (cur_epoch != self->audio_epoch) {
            self->audio_epoch = cur_epoch;
            self->audio_wrap_seq = 0;
            self->audio_has_wrap_seq = false;
            self->bp_filter.reset();
            self->audio_fade_pos = 0;
            self->audio_fade_len = ramp_frames;
        }

        // Check bandpass filter update (lock-free)
        const uint32_t ver = self->bp_version.load(std::memory_order_acquire);
        if (ver != self->audio_bp_version) {
            self->audio_bp_version = ver;
            self->audio_bp_active = self->bp_enabled.load(std::memory_order_relaxed);
            if (self->audio_bp_active) {
                const double fs = static_cast<double>(pDevice->sampleRate);
                const double lo = self->bp_low_hz.load(std::memory_order_relaxed);
                const double hi = self->bp_high_hz.load(std::memory_order_relaxed);
                const uint32_t slope = self->bp_slope_db.load(std::memory_order_relaxed);
                self->bp_filter.configure(fs, lo, hi, slope);
            } else {
                self->bp_filter.reset();
            }
        }

        // Always drain stale-epoch slots from the ring (sole consumer -> SPSC race-free!)
        size_t r = self->ring_read.load(std::memory_order_relaxed);
        const size_t w = self->ring_write.load(std::memory_order_acquire);
        while (r != w && self->ring[r & kRingMask].epoch != cur_epoch) {
            ++r;
        }

        if (!self->playing.load(std::memory_order_acquire)) {
            self->ring_read.store(r, std::memory_order_release);
            self->audio_was_playing = false;
            std::memset(out, 0, static_cast<size_t>(frameCount) * 2 * sizeof(float));
            return;
        }

        if (!self->audio_was_playing) {
            self->audio_was_playing = true;
            self->audio_fade_pos = 0;
            self->audio_fade_len = ramp_frames;
        }

        const float gain = self->volume.load(std::memory_order_relaxed);
        const auto ch_mode = static_cast<ChannelMode>(self->channel_mode.load(std::memory_order_relaxed));
        const bool bp = self->audio_bp_active;
        int64_t last_pos = self->played_sample_pos.load(std::memory_order_relaxed);
        bool advanced = false;

        ma_uint32 produced = 0;
        while (produced < frameCount && r != w) {
            const RingSlot& slot = self->ring[r & kRingMask];
            if (slot.epoch != cur_epoch) {
                ++r;
                continue;
            }
            if (self->audio_has_wrap_seq && slot.wrap_seq != self->audio_wrap_seq) {
                if (!self->loop_enabled.load(std::memory_order_acquire)) {
                    // Loop was turned OFF after the feeder speculatively wrapped past loop_e / EOF.
                    // Stop cleanly right at the boundary without playing wrapped samples or glitching before it.
                    self->reached_eof.store(true, std::memory_order_release);
                    self->playing.store(false, std::memory_order_release);
                    break;
                }
            }
            self->audio_has_wrap_seq = true;
            self->audio_wrap_seq = slot.wrap_seq;
            self->played_wrap_seq.store(slot.wrap_seq, std::memory_order_release);
            float l = slot.l;
            float ri = slot.r;
            if (bp) {
                self->bp_filter.process_frame(l, ri);
            }
            float out_l = l;
            float out_r = ri;
            switch (ch_mode) {
                case ChannelMode::Left:
                    out_l = l;
                    out_r = l;
                    break;
                case ChannelMode::Right:
                    out_l = ri;
                    out_r = ri;
                    break;
                case ChannelMode::Mid: {
                    const float m = 0.5f * (l + ri);
                    out_l = m;
                    out_r = m;
                    break;
                }
                case ChannelMode::Side: {
                    const float s = 0.5f * (l - ri);
                    out_l = s;
                    out_r = s;
                    break;
                }
                case ChannelMode::MonoMix:
                case ChannelMode::StereoPan:
                default:
                    break;
            }
            float ramp = 1.0f;
            if (self->audio_fade_pos < self->audio_fade_len) {
                ++self->audio_fade_pos;
                ramp = static_cast<float>(self->audio_fade_pos) / static_cast<float>(self->audio_fade_len);
            }
            const float eff_gain = gain * ramp;
            out[produced * 2 + 0] = out_l * eff_gain;
            out[produced * 2 + 1] = out_r * eff_gain;
            last_pos = slot.sample_pos;
            advanced = true;
            ++r;
            ++produced;
        }

        self->ring_read.store(r, std::memory_order_release);
        // Only publish last_pos if no newer seek superseded cur_epoch while we were mixing
        if (advanced && self->seek_epoch.load(std::memory_order_acquire) == cur_epoch) {
            self->played_sample_pos.store(last_pos, std::memory_order_release);
        }

        if (produced < frameCount) {
            std::memset(out + produced * 2, 0, static_cast<size_t>(frameCount - produced) * 2 * sizeof(float));
            if (self->reached_eof.load(std::memory_order_acquire) &&
                self->seek_epoch.load(std::memory_order_acquire) == cur_epoch) {
                self->playing.store(false, std::memory_order_release);
            }
        }
    }

    void reset_session_state_locked() {
        bp_doc_id.clear();
        bp_enabled.store(false, std::memory_order_relaxed);
        bp_version.fetch_add(1, std::memory_order_release);
        has_selection.store(false, std::memory_order_release);
        loop_start_sample.store(0, std::memory_order_release);
        loop_end_sample.store(0, std::memory_order_release);
        played_sample_pos.store(0, std::memory_order_release);
        reached_eof.store(false, std::memory_order_release);
    }

    void stop_device_locked() {
        playing.store(false, std::memory_order_release);
        feeder_stop.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            feeder_cv.notify_all();
            prime_cv.notify_all();
        }
        if (feeder_thread.joinable()) {
            feeder_thread.join();
        }
        if (device_initialized) {
            ma_device_uninit(&device);
            device_initialized = false;
        }
        ring_read.store(0, std::memory_order_relaxed);
        ring_write.store(0, std::memory_order_relaxed);
        reached_eof.store(false, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            primed_epoch = 0;
        }
    }

    bool ensure_device_locked(uint32_t sr) {
        if (device_initialized && sample_rate == sr) {
            return true;
        }
        stop_device_locked();

        sample_rate = std::max(8000u, sr);
        ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
        cfg.playback.format = ma_format_f32;
        cfg.playback.channels = 2;
        cfg.sampleRate = sample_rate;
        cfg.dataCallback = &Impl::audio_callback;
        cfg.pUserData = this;

        if (ma_device_init(nullptr, &cfg, &device) != MA_SUCCESS) {
            return false;
        }
        if (ma_device_start(&device) != MA_SUCCESS) {
            ma_device_uninit(&device);
            return false;
        }
        device_initialized = true;
        return true;
    }

    void notify_primed(uint64_t ep) {
        std::lock_guard<std::mutex> lk(wake_mutex);
        if (ep > primed_epoch) {
            primed_epoch = ep;
            prime_cv.notify_all();
        }
    }

    void wait_until_primed(uint64_t target_epoch) {
        std::unique_lock<std::mutex> lk(wake_mutex);
        prime_cv.wait_for(lk, std::chrono::milliseconds(1500), [&] {
            return primed_epoch >= target_epoch || feeder_stop.load(std::memory_order_acquire);
        });
    }

    void wake_feeder() {
        wake_ping.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lk(wake_mutex);
        feeder_cv.notify_all();
    }

    void start_feeder_locked(std::shared_ptr<AudioDecoder> dec, std::string doc_id, uint32_t sr, int64_t initial_pos, uint64_t initial_epoch) {
        feeder_stop.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            feeder_cv.notify_all();
            prime_cv.notify_all();
        }
        if (feeder_thread.joinable()) {
            feeder_thread.join();
        }

        reached_eof.store(false, std::memory_order_release);
        played_sample_pos.store(initial_pos, std::memory_order_release);
        feeder_wrap_seq.store(0, std::memory_order_release);
        played_wrap_seq.store(0, std::memory_order_release);
        seek_pending.store(false, std::memory_order_release);
        wake_ping.store(false, std::memory_order_release);
        feeder_stop.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            primed_epoch = 0;
        }

        feeder_thread = std::thread(
            [this, dec = std::move(dec), doc_id = std::move(doc_id), sr, pos = initial_pos, active_epoch = initial_epoch]() mutable {
            constexpr size_t kBlockFrames = 1024;
            constexpr size_t kPrimeFrames = 2048;
            // Cap lookahead cushion to ~125 ms (>= 3072 frames) so speculative reads stay tight
            // while keeping ample headroom against OS scheduling jitter.
            const size_t target_fill = std::clamp<size_t>(
                static_cast<size_t>(sr / 8u),
                kPrimeFrames + kBlockFrames,
                kRingCapacityFrames - 1u);
            std::vector<float> tmp(kBlockFrames * 2, 0.0f);
            auto last_sync = std::chrono::steady_clock::now();
            bool prev_playing = false;
            size_t epoch_fed_frames = 0;
            uint32_t cur_wrap_seq = 0;

            while (!feeder_stop.load(std::memory_order_acquire)) {
                const uint64_t latest_epoch = seek_epoch.load(std::memory_order_acquire);
                if (seek_pending.exchange(false, std::memory_order_acq_rel) || active_epoch != latest_epoch) {
                    active_epoch = seek_epoch.load(std::memory_order_acquire);
                    pos = std::max<int64_t>(0, seek_target_sample.load(std::memory_order_acquire));
                    reached_eof.store(false, std::memory_order_release);
                    cur_wrap_seq = 0;
                    feeder_wrap_seq.store(0, std::memory_order_release);
                    played_wrap_seq.store(0, std::memory_order_release);
                    epoch_fed_frames = 0;
                    last_sync = std::chrono::steady_clock::now();
                }

                const bool is_playing = playing.load(std::memory_order_acquire);
                const auto now = std::chrono::steady_clock::now();

                // Emit 500ms calibration anchor while playing, and an immediate stop anchor when natural EOF ends playback.
                const bool eof_stopped = prev_playing && !is_playing && reached_eof.load(std::memory_order_acquire);
                if (((is_playing && epoch_fed_frames >= kPrimeFrames && (now - last_sync) >= std::chrono::milliseconds(500)) ||
                     eof_stopped) &&
                    seek_epoch.load(std::memory_order_acquire) == active_epoch) {
                    last_sync = now;
                    emit_sync_direct(doc_id, sr);
                }
                prev_playing = is_playing;

                const size_t w = ring_write.load(std::memory_order_relaxed);
                const size_t r = ring_read.load(std::memory_order_acquire);
                const size_t used = w - r;
                const size_t free_space = (used < target_fill) ? (target_fill - used) : 0u;

                if (free_space < kBlockFrames || reached_eof.load(std::memory_order_acquire)) {
                    if (reached_eof.load(std::memory_order_acquire)) {
                        notify_primed(active_epoch);
                    }
                    std::unique_lock<std::mutex> lk(wake_mutex);
                    feeder_cv.wait_for(lk, std::chrono::milliseconds(5), [&] {
                        return feeder_stop.load(std::memory_order_acquire) ||
                            seek_pending.load(std::memory_order_acquire) ||
                            wake_ping.load(std::memory_order_acquire) ||
                            seek_epoch.load(std::memory_order_acquire) != active_epoch;
                    });
                    wake_ping.store(false, std::memory_order_release);
                    continue;
                }

                const bool loop = loop_enabled.load(std::memory_order_acquire);
                const bool sel = has_selection.load(std::memory_order_acquire);
                const int64_t loop_s = loop_start_sample.load(std::memory_order_acquire);
                const int64_t loop_e = loop_end_sample.load(std::memory_order_acquire);
                const bool valid_sel = sel && loop_e > loop_s;

                size_t to_read = kBlockFrames;
                if (valid_sel) {
                    if (loop) {
                        if (pos >= loop_e || pos < loop_s) {
                            if (epoch_fed_frames > 0) {
                                ++cur_wrap_seq;
                                feeder_wrap_seq.store(cur_wrap_seq, std::memory_order_release);
                            }
                            pos = loop_s;
                        }
                        to_read = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(kBlockFrames), loop_e - pos));
                    } else if (pos < loop_e) {
                        to_read = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(kBlockFrames), loop_e - pos));
                    } else {
                        reached_eof.store(true, std::memory_order_release);
                        notify_primed(active_epoch);
                        continue;
                    }
                }

                const size_t got = dec->read_stereo_interleaved(pos, to_read, tmp.data());
                // Discard decoded block immediately if a newer seek arrived while decoding!
                if (seek_epoch.load(std::memory_order_acquire) != active_epoch) {
                    continue;
                }

                if (got == 0) {
                    if (loop) {
                        const int64_t wrap_target = valid_sel ? loop_s : 0;
                        if (pos != wrap_target) {
                            if (epoch_fed_frames > 0) {
                                ++cur_wrap_seq;
                                feeder_wrap_seq.store(cur_wrap_seq, std::memory_order_release);
                            }
                            pos = wrap_target;
                            continue;
                        }
                    }
                    reached_eof.store(true, std::memory_order_release);
                    notify_primed(active_epoch);
                    std::unique_lock<std::mutex> lk(wake_mutex);
                    feeder_cv.wait_for(lk, std::chrono::milliseconds(10), [&] {
                        return feeder_stop.load(std::memory_order_acquire) ||
                            seek_pending.load(std::memory_order_acquire) ||
                            wake_ping.load(std::memory_order_acquire) ||
                            seek_epoch.load(std::memory_order_acquire) != active_epoch;
                    });
                    wake_ping.store(false, std::memory_order_release);
                    continue;
                }

                size_t cur_w = w;
                for (size_t i = 0; i < got; ++i) {
                    RingSlot& slot = ring[cur_w & kRingMask];
                    slot.l = tmp[i * 2 + 0];
                    slot.r = tmp[i * 2 + 1];
                    slot.sample_pos = pos + static_cast<int64_t>(i);
                    slot.epoch = active_epoch;
                    slot.wrap_seq = cur_wrap_seq;
                    ++cur_w;
                }
                ring_write.store(cur_w, std::memory_order_release);
                pos += static_cast<int64_t>(got);
                epoch_fed_frames += got;
                if (epoch_fed_frames >= kPrimeFrames) {
                    notify_primed(active_epoch);
                }

                if (valid_sel && pos >= loop_e && (pos - static_cast<int64_t>(got)) < loop_e) {
                    if (loop) {
                        ++cur_wrap_seq;
                        feeder_wrap_seq.store(cur_wrap_seq, std::memory_order_release);
                        pos = loop_s;
                        emit_sync_direct(doc_id, sr);
                    } else {
                        reached_eof.store(true, std::memory_order_release);
                        notify_primed(active_epoch);
                    }
                }
            }
        });
    }

    void reanchor_from_sample_locked(int64_t target_sample, bool should_play) {
        playing.store(false, std::memory_order_release);
        reached_eof.store(false, std::memory_order_release);
        seek_target_sample.store(target_sample, std::memory_order_release);
        const uint64_t new_epoch = seek_epoch.fetch_add(1, std::memory_order_acq_rel) + 1u;
        seek_pending.store(true, std::memory_order_release);
        played_sample_pos.store(target_sample, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            feeder_cv.notify_all();
        }
        if (should_play) {
            wait_until_primed(new_epoch);
            playing.store(true, std::memory_order_release);
        }
    }

    PlaybackClockAnchor make_anchor_nolock(const std::string& doc_id, uint32_t sr) const {
        PlaybackClockAnchor a{};
        a.doc_id = doc_id;
        a.playing = playing.load(std::memory_order_acquire);
        const int64_t s = played_sample_pos.load(std::memory_order_acquire);
        a.audio_time_sec = sr > 0 ? static_cast<double>(s) / static_cast<double>(sr) : 0.0;
        a.host_mono_ms = monotonic_ms();
        a.playback_rate = 1.0;
        return a;
    }

    void emit_sync_direct(const std::string& doc_id, uint32_t sr) const {
        SyncCallback cb;
        {
            std::lock_guard<std::mutex> lock(sync_mutex);
            cb = sync_cb;
        }
        if (cb && !doc_id.empty()) {
            cb(make_anchor_nolock(doc_id, sr));
        }
    }
};

PlaybackEngine::PlaybackEngine() : impl_(std::make_unique<Impl>()) {}

PlaybackEngine::~PlaybackEngine() {
    stop();
}

void PlaybackEngine::set_sync_callback(SyncCallback cb) {
    std::lock_guard<std::mutex> lock(impl_->sync_mutex);
    impl_->sync_cb = std::move(cb);
}

PlaybackClockAnchor PlaybackEngine::play(
    const std::string& doc_id,
    std::shared_ptr<AudioDecoder> decoder,
    std::optional<double> start_sec,
    std::optional<std::pair<double, double>> selection_range,
    std::optional<bool> loop_enabled_opt) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (!decoder || decoder->sample_rate() == 0) {
        return impl_->make_anchor_nolock(doc_id, impl_->sample_rate);
    }

    const uint32_t sr = decoder->sample_rate();
    const bool doc_changed = (impl_->active_doc_id != doc_id) || (impl_->decoder != decoder);

    if (!impl_->ensure_device_locked(sr)) {
        return impl_->make_anchor_nolock(doc_id, sr);
    }

    if (doc_changed) {
        // Preserve bandpass if it was explicitly armed for THIS document immediately prior to first play
        // (e.g. Alt+Drag box-select solo calls setBandpass(docId, true, ...) then play(docId)).
        // Otherwise clear any stale bandpass belonging to a previous document.
        if (impl_->bp_doc_id != doc_id) {
            impl_->bp_doc_id.clear();
            impl_->bp_enabled.store(false, std::memory_order_relaxed);
            impl_->bp_version.fetch_add(1, std::memory_order_release);
        }
        impl_->has_selection.store(false, std::memory_order_release);
        impl_->loop_start_sample.store(0, std::memory_order_release);
        impl_->loop_end_sample.store(0, std::memory_order_release);
    }

    const bool was_playing = impl_->playing.load(std::memory_order_acquire);
    const bool prev_has_sel = impl_->has_selection.load(std::memory_order_acquire);
    const int64_t prev_loop_s = impl_->loop_start_sample.load(std::memory_order_acquire);
    const int64_t prev_loop_e = impl_->loop_end_sample.load(std::memory_order_acquire);
    const bool prev_loop = impl_->loop_enabled.load(std::memory_order_acquire);

    // Minimum A-B selection duration shared with the web frontend (25 ms; 1 ms rounding slack).
    constexpr double kMinSelectionSpanSec = 0.024;
    bool selection_changed = false;
    if (selection_range.has_value() && selection_range->second > selection_range->first + kMinSelectionSpanSec) {
        const int64_t new_s = std::max<int64_t>(0, static_cast<int64_t>(std::llround(selection_range->first * static_cast<double>(sr))));
        const int64_t new_e = std::max<int64_t>(1, static_cast<int64_t>(std::llround(selection_range->second * static_cast<double>(sr))));
        impl_->loop_start_sample.store(new_s, std::memory_order_release);
        impl_->loop_end_sample.store(new_e, std::memory_order_release);
        impl_->has_selection.store(true, std::memory_order_release);
        selection_changed = (!prev_has_sel || prev_loop_s != new_s || prev_loop_e != new_e);
    } else if (selection_range.has_value()) {
        impl_->has_selection.store(false, std::memory_order_release);
        selection_changed = prev_has_sel;
    }

    bool loop_changed = false;
    if (loop_enabled_opt.has_value()) {
        impl_->loop_enabled.store(*loop_enabled_opt, std::memory_order_release);
        loop_changed = (prev_loop != *loop_enabled_opt);
    }

    // Only treat EOF as reached if audio playback has actually drained & stopped.
    // While still playing, the feeder thread may have speculatively hit loop_e ~400 ms ahead
    // and set reached_eof=true; clearing selection or toggling loop must re-anchor from the
    // real played_sample_pos instead of jumping back to 0!
    const bool truly_at_eof = !was_playing && impl_->reached_eof.load(std::memory_order_acquire);
    int64_t target_sample = impl_->played_sample_pos.load(std::memory_order_acquire);
    if (start_sec.has_value()) {
        target_sample = std::max<int64_t>(0, static_cast<int64_t>(std::llround(*start_sec * static_cast<double>(sr))));
    } else if (doc_changed || truly_at_eof) {
        target_sample = impl_->has_selection.load(std::memory_order_acquire)
            ? impl_->loop_start_sample.load(std::memory_order_acquire)
            : 0;
    }

    // Keep played_sample_pos and the returned anchor consistent with feeder_thread's loop clamp
    // so clicking outside an active looped selection never flashes the playhead out of range.
    if (impl_->has_selection.load(std::memory_order_acquire) &&
        impl_->loop_enabled.load(std::memory_order_acquire)) {
        const int64_t ls = impl_->loop_start_sample.load(std::memory_order_acquire);
        const int64_t le = impl_->loop_end_sample.load(std::memory_order_acquire);
        if (le > ls && (target_sample < ls || target_sample >= le)) {
            target_sample = ls;
        }
    }

    const int64_t cur_played_pos = impl_->played_sample_pos.load(std::memory_order_acquire);
    const bool need_jump = (target_sample != cur_played_pos);
    const bool ring_wrapped =
        impl_->feeder_wrap_seq.load(std::memory_order_acquire) !=
        impl_->played_wrap_seq.load(std::memory_order_acquire);

    if (doc_changed || !impl_->feeder_thread.joinable()) {
        impl_->playing.store(false, std::memory_order_release);
        impl_->reached_eof.store(false, std::memory_order_release);
        const uint64_t new_epoch = impl_->seek_epoch.fetch_add(1, std::memory_order_acq_rel) + 1u;
        impl_->active_doc_id = doc_id;
        impl_->decoder = decoder;
        impl_->start_feeder_locked(decoder, doc_id, sr, target_sample, new_epoch);
        impl_->wait_until_primed(new_epoch);
        impl_->playing.store(true, std::memory_order_release);
    } else if (start_sec.has_value() || truly_at_eof || (was_playing && need_jump) ||
               (was_playing && selection_changed && ring_wrapped)) {
        // Re-anchor only when jumping positions, restarting from EOF, or clearing/editing a
        // selection whose lookahead already wrapped past loop_e into stale loop_s samples.
        impl_->reanchor_from_sample_locked(target_sample, true);
    } else {
        if (was_playing && (selection_changed || loop_changed)) {
            // Seamlessly resume feeding past a speculative EOF (e.g. Esc near selection end
            // with loop OFF) without pausing playback or resetting filters!
            if (impl_->reached_eof.load(std::memory_order_acquire)) {
                impl_->reached_eof.store(false, std::memory_order_release);
            }
            impl_->wake_feeder();
        }
        impl_->playing.store(true, std::memory_order_release);
    }

    return impl_->make_anchor_nolock(doc_id, sr);
}

PlaybackClockAnchor PlaybackEngine::pause(const std::string& doc_id) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (impl_->active_doc_id == doc_id || doc_id.empty()) {
        impl_->playing.store(false, std::memory_order_release);
    }
    return impl_->make_anchor_nolock(impl_->active_doc_id, impl_->sample_rate);
}

PlaybackClockAnchor PlaybackEngine::seek(const std::string& doc_id, double time_sec) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (impl_->active_doc_id == doc_id && impl_->decoder) {
        const bool was_playing = impl_->playing.load(std::memory_order_acquire);
        int64_t target = std::max<int64_t>(
            0, static_cast<int64_t>(std::llround(time_sec * static_cast<double>(impl_->sample_rate))));
        if (impl_->has_selection.load(std::memory_order_acquire) &&
            impl_->loop_enabled.load(std::memory_order_acquire)) {
            const int64_t ls = impl_->loop_start_sample.load(std::memory_order_acquire);
            const int64_t le = impl_->loop_end_sample.load(std::memory_order_acquire);
            if (le > ls && (target < ls || target >= le)) {
                target = ls;
            }
        }
        impl_->playing.store(false, std::memory_order_release);
        impl_->reached_eof.store(false, std::memory_order_release);
        impl_->seek_target_sample.store(target, std::memory_order_release);
        const uint64_t new_epoch = impl_->seek_epoch.fetch_add(1, std::memory_order_acq_rel) + 1u;
        impl_->seek_pending.store(true, std::memory_order_release);
        impl_->played_sample_pos.store(target, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(impl_->wake_mutex);
            impl_->feeder_cv.notify_all();
        }
        if (was_playing) {
            impl_->wait_until_primed(new_epoch);
            impl_->playing.store(true, std::memory_order_release);
        }
    }
    return impl_->make_anchor_nolock(impl_->active_doc_id, impl_->sample_rate);
}

void PlaybackEngine::stop_if_document(const std::string& doc_id) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (impl_->active_doc_id == doc_id) {
        impl_->stop_device_locked();
        impl_->reset_session_state_locked();
        impl_->active_doc_id.clear();
        impl_->decoder.reset();
    }
}

void PlaybackEngine::stop() {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    impl_->stop_device_locked();
    impl_->reset_session_state_locked();
    impl_->active_doc_id.clear();
    impl_->decoder.reset();
}

bool PlaybackEngine::set_loop_enabled(const std::string& doc_id, bool enabled) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (!doc_id.empty() && !impl_->active_doc_id.empty() && impl_->active_doc_id != doc_id) {
        return false;
    }
    const bool prev = impl_->loop_enabled.exchange(enabled, std::memory_order_acq_rel);
    if (prev != enabled && impl_->feeder_thread.joinable() &&
        impl_->playing.load(std::memory_order_acquire)) {
        if (enabled) {
            const bool valid_sel = impl_->has_selection.load(std::memory_order_acquire);
            const int64_t ls = impl_->loop_start_sample.load(std::memory_order_acquire);
            const int64_t le = impl_->loop_end_sample.load(std::memory_order_acquire);
            const int64_t cur_pos = impl_->played_sample_pos.load(std::memory_order_acquire);
            if (valid_sel && le > ls && (cur_pos < ls || cur_pos >= le)) {
                // Playhead is outside the active A-B selection: jump into selection start.
                impl_->reanchor_from_sample_locked(ls, true);
                return true;
            }
            // If feeder already stopped at loop_e or track EOF ahead of the playhead,
            // clear reached_eof and wake it so it appends looped audio seamlessly with zero dropout.
            if (impl_->reached_eof.load(std::memory_order_acquire)) {
                impl_->reached_eof.store(false, std::memory_order_release);
            }
        }
        // Never flush/mute the SPSC ring buffer when toggling loop in-range!
        // Any already-wrapped future slots are gated sample-accurately in audio_callback via wrap_seq.
        impl_->wake_feeder();
    }
    return true;
}

PlaybackClockAnchor PlaybackEngine::set_selection_range(const std::string& doc_id, double start_sec, double end_sec) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (impl_->active_doc_id != doc_id || !impl_->decoder || impl_->sample_rate == 0) {
        return impl_->make_anchor_nolock(impl_->active_doc_id, impl_->sample_rate);
    }
    const uint32_t sr = impl_->sample_rate;
    constexpr double kMinSelectionSpanSec = 0.024;
    if (end_sec <= start_sec + kMinSelectionSpanSec) {
        return impl_->make_anchor_nolock(doc_id, sr);
    }

    const int64_t new_s = std::max<int64_t>(0, static_cast<int64_t>(std::llround(start_sec * static_cast<double>(sr))));
    const int64_t new_e = std::max<int64_t>(new_s + 1, static_cast<int64_t>(std::llround(end_sec * static_cast<double>(sr))));
    impl_->loop_start_sample.store(new_s, std::memory_order_release);
    impl_->loop_end_sample.store(new_e, std::memory_order_release);
    impl_->has_selection.store(true, std::memory_order_release);

    if (impl_->feeder_thread.joinable() && impl_->playing.load(std::memory_order_acquire)) {
        const int64_t cur_pos = impl_->played_sample_pos.load(std::memory_order_acquire);
        const bool outside = (cur_pos < new_s || cur_pos >= new_e);
        if (outside) {
            // Dragged selection moved completely away from current playhead: jump seamlessly into new range.
            impl_->reanchor_from_sample_locked(new_s, true);
        } else if (impl_->reached_eof.load(std::memory_order_acquire)) {
            // Non-loop playback previously pre-buffered EOF at the old right edge; resume feeding forward seamlessly.
            impl_->reached_eof.store(false, std::memory_order_release);
            impl_->wake_feeder();
        }
    }

    return impl_->make_anchor_nolock(doc_id, sr);
}

bool PlaybackEngine::set_bandpass(const std::string& doc_id, bool enabled, double low_hz, double high_hz, uint32_t slope_db) {
    std::lock_guard<std::mutex> lock(impl_->ctrl_mutex);
    if (!doc_id.empty() && !impl_->active_doc_id.empty() && impl_->active_doc_id != doc_id) {
        return false;
    }
    const double lo = std::max(10.0, std::min(low_hz, high_hz));
    const double hi = std::max(lo + 20.0, std::max(low_hz, high_hz));
    const uint32_t clamped_slope = (slope_db <= 12u) ? 12u : ((slope_db >= 48u) ? 48u : 24u);
    impl_->bp_doc_id = enabled ? doc_id : std::string{};
    impl_->bp_enabled.store(enabled, std::memory_order_relaxed);
    impl_->bp_low_hz.store(lo, std::memory_order_relaxed);
    impl_->bp_high_hz.store(hi, std::memory_order_relaxed);
    impl_->bp_slope_db.store(clamped_slope, std::memory_order_relaxed);
    impl_->bp_version.fetch_add(1, std::memory_order_release);
    return true;
}

void PlaybackEngine::set_channel_mode(ChannelMode mode) {
    impl_->channel_mode.store(static_cast<uint8_t>(mode), std::memory_order_release);
}

void PlaybackEngine::set_volume(float gain) {
    impl_->volume.store(std::clamp(gain, 0.0f, 2.0f), std::memory_order_release);
}

bool PlaybackEngine::is_bandpass_enabled() const noexcept {
    return impl_->bp_enabled.load(std::memory_order_acquire);
}

bool PlaybackEngine::is_loop_enabled() const noexcept {
    return impl_->loop_enabled.load(std::memory_order_acquire);
}

}  // namespace tonemap
