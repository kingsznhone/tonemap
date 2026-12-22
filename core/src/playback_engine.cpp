#include "tonemap/playback_engine.hpp"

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

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr size_t kRingCapacityFrames = 32768;  // Power of two
constexpr size_t kRingMask = kRingCapacityFrames - 1;

struct StereoBiquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float z1[2] = {0.0f, 0.0f};
    float z2[2] = {0.0f, 0.0f};

    void reset() noexcept {
        z1[0] = z1[1] = 0.0f;
        z2[0] = z2[1] = 0.0f;
    }

    void set_highpass(double fs, double fc, double q) noexcept {
        const double clamped = std::clamp(fc, 10.0, fs * 0.48);
        const double w0 = 2.0 * kPi * clamped / fs;
        const double cos_w = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = static_cast<float>(((1.0 + cos_w) * 0.5) / a0);
        b1 = static_cast<float>((-(1.0 + cos_w)) / a0);
        b2 = static_cast<float>(((1.0 + cos_w) * 0.5) / a0);
        a1 = static_cast<float>((-2.0 * cos_w) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
    }

    void set_lowpass(double fs, double fc, double q) noexcept {
        const double clamped = std::clamp(fc, 20.0, fs * 0.48);
        const double w0 = 2.0 * kPi * clamped / fs;
        const double cos_w = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = static_cast<float>(((1.0 - cos_w) * 0.5) / a0);
        b1 = static_cast<float>((1.0 - cos_w) / a0);
        b2 = static_cast<float>(((1.0 - cos_w) * 0.5) / a0);
        a1 = static_cast<float>((-2.0 * cos_w) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
    }

    inline float process(int ch, float x) noexcept {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }
};

struct RingSlot {
    float l = 0.0f;
    float r = 0.0f;
    int64_t sample_pos = 0;
    uint64_t epoch = 0;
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

    // Audio-thread-only filter & epoch state (2nd / 4th / 8th-order Butterworth = 12 / 24 / 48 dB/oct)
    uint32_t audio_bp_version = 0;
    uint64_t audio_epoch = 0;
    bool audio_bp_active = false;
    uint32_t audio_bp_stages = 2;
    std::array<StereoBiquad, 4> hp{};
    std::array<StereoBiquad, 4> lp{};

    // Feeder thread state (NEVER acquires ctrl_mutex -> strictly deadlock-free!)
    std::atomic<bool> feeder_stop{false};
    std::atomic<bool> seek_pending{false};
    std::atomic<int64_t> seek_target_sample{0};
    std::atomic<bool> loop_enabled{false};
    std::atomic<bool> has_selection{false};
    std::atomic<int64_t> loop_start_sample{0};
    std::atomic<int64_t> loop_end_sample{0};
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

        const uint64_t cur_epoch = self->seek_epoch.load(std::memory_order_acquire);
        if (cur_epoch != self->audio_epoch) {
            self->audio_epoch = cur_epoch;
            for (auto& s : self->hp) s.reset();
            for (auto& s : self->lp) s.reset();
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
                static constexpr double kQ12[1] = {0.70710678};
                static constexpr double kQ24[2] = {0.54119610, 1.30656296};
                static constexpr double kQ48[4] = {0.50979558, 0.60134489, 0.89997622, 2.56291545};
                const double* qs = kQ24;
                uint32_t stages = 2;
                if (slope <= 12u) {
                    qs = kQ12;
                    stages = 1;
                } else if (slope >= 48u) {
                    qs = kQ48;
                    stages = 4;
                }
                if (stages != self->audio_bp_stages) {
                    for (auto& s : self->hp) s.reset();
                    for (auto& s : self->lp) s.reset();
                    self->audio_bp_stages = stages;
                }
                for (uint32_t k = 0; k < stages; ++k) {
                    self->hp[k].set_highpass(fs, lo, qs[k]);
                    self->lp[k].set_lowpass(fs, hi, qs[k]);
                }
            } else {
                for (auto& s : self->hp) s.reset();
                for (auto& s : self->lp) s.reset();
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
            std::memset(out, 0, static_cast<size_t>(frameCount) * 2 * sizeof(float));
            return;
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
            float l = slot.l;
            float ri = slot.r;
            if (bp) {
                const uint32_t stages = self->audio_bp_stages;
                for (uint32_t k = 0; k < stages; ++k) {
                    l = self->hp[k].process(0, l);
                    ri = self->hp[k].process(1, ri);
                }
                for (uint32_t k = 0; k < stages; ++k) {
                    l = self->lp[k].process(0, l);
                    ri = self->lp[k].process(1, ri);
                }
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
            out[produced * 2 + 0] = out_l * gain;
            out[produced * 2 + 1] = out_r * gain;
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
        seek_pending.store(false, std::memory_order_release);
        feeder_stop.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(wake_mutex);
            primed_epoch = 0;
        }

        feeder_thread = std::thread(
            [this, dec = std::move(dec), doc_id = std::move(doc_id), sr, pos = initial_pos, active_epoch = initial_epoch]() mutable {
            constexpr size_t kBlockFrames = 1024;
            constexpr size_t kPrimeFrames = 2048;
            std::vector<float> tmp(kBlockFrames * 2, 0.0f);
            auto last_sync = std::chrono::steady_clock::now();
            bool prev_playing = false;
            size_t epoch_fed_frames = 0;

            while (!feeder_stop.load(std::memory_order_acquire)) {
                const uint64_t latest_epoch = seek_epoch.load(std::memory_order_acquire);
                if (seek_pending.exchange(false, std::memory_order_acq_rel) || active_epoch != latest_epoch) {
                    active_epoch = seek_epoch.load(std::memory_order_acquire);
                    pos = std::max<int64_t>(0, seek_target_sample.load(std::memory_order_acquire));
                    reached_eof.store(false, std::memory_order_release);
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
                const size_t free_space = (kRingCapacityFrames - 1) - used;

                if (free_space < kBlockFrames || reached_eof.load(std::memory_order_acquire)) {
                    if (reached_eof.load(std::memory_order_acquire)) {
                        notify_primed(active_epoch);
                    }
                    std::unique_lock<std::mutex> lk(wake_mutex);
                    feeder_cv.wait_for(lk, std::chrono::milliseconds(5), [&] {
                        return feeder_stop.load(std::memory_order_acquire) ||
                            seek_pending.load(std::memory_order_acquire) ||
                            seek_epoch.load(std::memory_order_acquire) != active_epoch;
                    });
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
                            pos = loop_s;
                        }
                        to_read = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(kBlockFrames), loop_e - pos));
                    } else if (pos < loop_e) {
                        to_read = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(kBlockFrames), loop_e - pos));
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
                            seek_epoch.load(std::memory_order_acquire) != active_epoch;
                    });
                    continue;
                }

                size_t cur_w = w;
                for (size_t i = 0; i < got; ++i) {
                    RingSlot& slot = ring[cur_w & kRingMask];
                    slot.l = tmp[i * 2 + 0];
                    slot.r = tmp[i * 2 + 1];
                    slot.sample_pos = pos + static_cast<int64_t>(i);
                    slot.epoch = active_epoch;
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

    bool selection_changed = false;
    if (selection_range.has_value() && selection_range->second > selection_range->first + 0.01) {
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

    if (doc_changed || !impl_->feeder_thread.joinable()) {
        impl_->playing.store(false, std::memory_order_release);
        impl_->reached_eof.store(false, std::memory_order_release);
        const uint64_t new_epoch = impl_->seek_epoch.fetch_add(1, std::memory_order_acq_rel) + 1u;
        impl_->active_doc_id = doc_id;
        impl_->decoder = decoder;
        impl_->start_feeder_locked(decoder, doc_id, sr, target_sample, new_epoch);
        impl_->wait_until_primed(new_epoch);
        impl_->playing.store(true, std::memory_order_release);
    } else if (start_sec.has_value() || truly_at_eof || (was_playing && (selection_changed || loop_changed))) {
        // Flush any speculatively pre-buffered loop-wrap or EOF slots ahead of played_sample_pos
        // so Esc / selection edits / R toggles take effect instantaneously (< 20 ms), never 400 ms late.
        impl_->reanchor_from_sample_locked(target_sample, true);
    } else {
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
        // Flush any speculatively pre-buffered loop-wrap or EOF tail ahead of the real playhead
        // so pressing R mid-playback takes effect immediately, even within the last 400 ms.
        const int64_t cur_pos = impl_->played_sample_pos.load(std::memory_order_acquire);
        impl_->reanchor_from_sample_locked(cur_pos, true);
    }
    return true;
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
