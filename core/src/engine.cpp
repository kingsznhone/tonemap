#include "engine_internal.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tonemap {

using engine_detail::DocumentState;

Engine::Engine(size_t pcm_cache_bytes, size_t tile_cache_bytes)
    : impl_(std::make_unique<Impl>(pcm_cache_bytes, tile_cache_bytes)) {}

Engine::~Engine() {
    // Drain & join all background threads BEFORE std::unique_ptr<Impl>::~unique_ptr()
    // resets impl_ to nullptr (libc++ nulls the stored pointer prior to invoking delete).
    if (impl_) {
        impl_->shutdown();
    }
}

void Engine::shutdown() {
    if (impl_) {
        impl_->shutdown();
    }
    dsp::vk::shutdown();
}

void Engine::set_callbacks(EngineCallbacks callbacks) {
    Impl* impl = impl_.get();
    {
        std::lock_guard<std::mutex> lock(impl->cb_mutex);
        impl->callbacks = std::move(callbacks);
    }
    impl->playback.set_sync_callback([impl](const PlaybackClockAnchor& anchor) {
        std::function<void(const PlaybackClockAnchor&)> cb;
        {
            std::lock_guard<std::mutex> lock(impl->cb_mutex);
            cb = impl->callbacks.on_playback_sync;
        }
        if (cb) cb(anchor);
    });
}

std::optional<AudioDocumentMeta> Engine::open_document(
    const std::string& utf8_path,
    std::string* error_out,
    bool compute_metrics_bg) {
    if (impl_->shutting_down.load(std::memory_order_acquire)) {
        if (error_out) *error_out = "Engine is shutting down";
        return std::nullopt;
    }
    if (utf8_path.empty()) {
        if (error_out) *error_out = "Empty file path";
        return std::nullopt;
    }

    auto decoder = std::make_shared<AudioDecoder>(impl_->pcm_cache_bytes);
    if (!decoder->open(utf8_path, error_out)) {
        return std::nullopt;
    }

    auto doc = std::make_shared<DocumentState>();
    doc->doc_id = "doc-" + std::to_string(impl_->next_doc_num.fetch_add(1, std::memory_order_relaxed));
    doc->decoder = decoder;

    SpectrogramConfig default_cfg{};
    default_cfg.stream_index = decoder->active_stream_index();
    default_cfg.window_size = default_stft_window_size(decoder->sample_rate());
    doc->config = sanitize_config(default_cfg);
    doc->config_hash = hash_spectrogram_config(doc->config);
    doc->lod_levels = dsp::build_lod_pyramid(decoder->total_samples(), decoder->sample_rate(), doc->config);

    const uint32_t init_gen = impl_->next_generation.fetch_add(1, std::memory_order_relaxed);
    doc->active_generation.store(init_gen, std::memory_order_release);

    AudioDocumentMeta meta = decoder->meta();
    meta.doc_id = doc->doc_id;
    meta.initial_generation_id = init_gen;
    meta.lod_levels = doc->lod_levels;

    {
        std::lock_guard<std::mutex> lock(impl_->docs_mutex);
        if (impl_->shutting_down.load(std::memory_order_acquire)) {
            if (error_out) *error_out = "Engine is shutting down";
            return std::nullopt;
        }
        impl_->docs[doc->doc_id] = doc;
        if (compute_metrics_bg) {
            Impl* impl = impl_.get();
            doc->metrics_thread = std::thread([impl, doc]() {
                auto progress_fn = [impl, id = doc->doc_id](double ratio) {
                    if (impl->shutting_down.load(std::memory_order_acquire)) return;
                    std::function<void(const std::string&, double)> cb;
                    {
                        std::lock_guard<std::mutex> cb_lock(impl->cb_mutex);
                        cb = impl->callbacks.on_progress;
                    }
                    if (cb) cb(id, ratio);
                };

                auto metrics = compute_audio_metrics(*doc->decoder, doc->doc_id, doc->closed, progress_fn);
                if (metrics.has_value() && !doc->closed.load(std::memory_order_acquire) &&
                    !impl->shutting_down.load(std::memory_order_acquire)) {
                    std::function<void(const AudioMetrics&)> cb;
                    {
                        std::lock_guard<std::mutex> cb_lock(impl->cb_mutex);
                        cb = impl->callbacks.on_metrics;
                    }
                    if (cb) cb(*metrics);
                }
            });
        }
    }

    return meta;
}

std::optional<ConfigureResult> Engine::configure(
    const std::string& doc_id,
    const SpectrogramConfig& raw_config,
    std::string* error_out) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) {
        if (error_out) *error_out = "Document not found";
        return std::nullopt;
    }

    const SpectrogramConfig cfg = sanitize_config(raw_config);

    std::lock_guard<std::mutex> lock(doc->state_mutex);
    if (cfg.stream_index != doc->config.stream_index) {
        impl_->playback.stop_if_document(doc_id);
        {
            std::lock_guard<std::mutex> sc_lock(doc->selection_cache.mutex);
            doc->selection_cache.valid = false;
            doc->selection_cache.parseval_bins.clear();
        }
        {
            std::lock_guard<std::mutex> wm_lock(doc->wave_mipmap.mutex);
            doc->wave_mipmap.clear();
        }
        if (!doc->decoder->select_stream(cfg.stream_index, error_out)) {
            return std::nullopt;
        }
        dsp::vk::invalidate_pcm_cache(doc->decoder->instance_id());
    }

    const uint32_t new_gen = impl_->next_generation.fetch_add(1, std::memory_order_relaxed);
    doc->config = cfg;
    doc->config_hash = hash_spectrogram_config(cfg);
    doc->lod_levels = dsp::build_lod_pyramid(doc->decoder->total_samples(), doc->decoder->sample_rate(), cfg);
    doc->active_generation.store(new_gen, std::memory_order_release);
    doc->view_generation.store(0u, std::memory_order_release);
    doc->view_lod.store(-1, std::memory_order_release);

    ConfigureResult res{};
    res.generation_id = new_gen;
    res.lod_levels = doc->lod_levels;
    return res;
}

std::optional<AudioDocumentMeta> Engine::select_stream(
    const std::string& doc_id,
    uint32_t stream_index,
    std::string* error_out) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) {
        if (error_out) *error_out = "Document not found";
        return std::nullopt;
    }

    std::lock_guard<std::mutex> lock(doc->state_mutex);
    if (stream_index != doc->config.stream_index) {
        impl_->playback.stop_if_document(doc_id);
        {
            std::lock_guard<std::mutex> sc_lock(doc->selection_cache.mutex);
            doc->selection_cache.valid = false;
            doc->selection_cache.parseval_bins.clear();
        }
        {
            std::lock_guard<std::mutex> wm_lock(doc->wave_mipmap.mutex);
            doc->wave_mipmap.clear();
        }
        if (!doc->decoder->select_stream(stream_index, error_out)) {
            return std::nullopt;
        }
        dsp::vk::invalidate_pcm_cache(doc->decoder->instance_id());
        doc->config.stream_index = stream_index;
        doc->config_hash = hash_spectrogram_config(doc->config);
        doc->lod_levels = dsp::build_lod_pyramid(doc->decoder->total_samples(), doc->decoder->sample_rate(), doc->config);
    }

    AudioDocumentMeta meta = doc->decoder->meta();
    meta.doc_id = doc_id;
    meta.initial_generation_id = doc->active_generation.load(std::memory_order_acquire);
    meta.lod_levels = doc->lod_levels;
    return meta;
}

void Engine::set_active_viewport(
    const std::string& doc_id,
    uint32_t generation_id,
    int32_t lod,
    uint32_t min_tx,
    uint32_t max_tx) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) return;
    if (generation_id != doc->active_generation.load(std::memory_order_acquire)) return;

    doc->view_lod.store(lod, std::memory_order_relaxed);
    doc->view_min_tx.store(min_tx, std::memory_order_relaxed);
    doc->view_max_tx.store(max_tx, std::memory_order_relaxed);
    doc->view_generation.store(generation_id, std::memory_order_release);
}

TileResult Engine::render_tile(
    const std::string& doc_id,
    uint32_t generation_id,
    uint32_t lod,
    uint32_t tile_x) {
    return impl_->render_tile(doc_id, generation_id, lod, tile_x);
}

void Engine::render_tile_async(
    const std::string& doc_id,
    uint32_t generation_id,
    uint32_t lod,
    uint32_t tile_x,
    std::function<void(TileResult)> on_complete) {
    Impl* impl = impl_.get();
    if (impl->shutting_down.load(std::memory_order_acquire)) {
        if (on_complete) on_complete({TileStatus::Cancelled, {}});
        return;
    }
    impl->tile_pool.enqueue([impl, doc_id, generation_id, lod, tile_x, cb = std::move(on_complete)]() mutable {
        TileResult res = impl->shutting_down.load(std::memory_order_acquire)
            ? TileResult{TileStatus::Cancelled, {}}
            : impl->render_tile(doc_id, generation_id, lod, tile_x);
        if (cb) {
            cb(std::move(res));
        }
    });
}

bool Engine::close_document(const std::string& doc_id) {
    impl_->playback.stop_if_document(doc_id);

    std::shared_ptr<DocumentState> doc;
    {
        std::lock_guard<std::mutex> lock(impl_->docs_mutex);
        auto it = impl_->docs.find(doc_id);
        if (it == impl_->docs.end()) return false;
        doc = std::move(it->second);
        impl_->docs.erase(it);
    }

    doc->closed.store(true, std::memory_order_release);
    if (doc->metrics_thread.joinable()) {
        doc->metrics_thread.join();
    }
    if (doc->decoder) {
        dsp::vk::invalidate_pcm_cache(doc->decoder->instance_id());
    }
    impl_->tile_cache.evict_document(doc_id);
    return true;
}

std::optional<AudioMetrics> Engine::compute_metrics_sync(const std::string& doc_id) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc) return std::nullopt;
    std::atomic<bool> never_cancel{false};
    return compute_audio_metrics(*doc->decoder, doc_id, never_cancel);
}

std::optional<SelectionMetrics> Engine::analyze_selection(
    const std::string& doc_id,
    double start_sec,
    double end_sec,
    double bp_low_hz,
    double bp_high_hz,
    uint32_t bp_slope_db,
    const std::atomic<bool>* cancel_flag) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) return std::nullopt;
    const std::atomic<bool>* eff_cancel = (cancel_flag != nullptr) ? cancel_flag : &doc->closed;
    return compute_selection_metrics(
        *doc->decoder, doc_id, start_sec, end_sec, bp_low_hz, bp_high_hz, bp_slope_db, &doc->selection_cache, eff_cancel);
}

ComputeBackendInfo Engine::compute_backend_info() const {
    return dsp::compute_backend_info();
}

std::vector<ComputeBackendInfo> Engine::available_compute_backends() const {
    return dsp::available_compute_backends();
}

ComputeBackendInfo Engine::set_compute_preference(ComputePreference pref) {
    dsp::set_compute_preference(pref);
    const auto info = dsp::compute_backend_info();
    if (info.kind == ComputeBackendKind::VulkanDiscrete) {
        impl_->tile_cache.set_max_bytes(256ULL * 1024 * 1024);
    } else if (info.kind == ComputeBackendKind::VulkanIntegrated) {
        impl_->tile_cache.set_max_bytes(384ULL * 1024 * 1024);
    } else {
        impl_->tile_cache.set_max_bytes(1024ULL * 1024 * 1024);
    }
    impl_->tile_cache.clear();
    return info;
}

ComputePreference Engine::compute_preference() const noexcept {
    return dsp::compute_preference();
}

void Engine::prewarm_compute_backend() {
    std::lock_guard<std::mutex> lock(impl_->prewarm_mutex);
    if (impl_->prewarm_started || impl_->shutting_down.load(std::memory_order_acquire)) return;
    impl_->prewarm_started = true;
    Impl* impl = impl_.get();
    impl_->gpu_prewarm_thread = std::thread([impl]() {
        dsp::prewarm_cpu_plans();
        dsp::vk::prewarm();
        if (impl->shutting_down.load(std::memory_order_acquire)) return;
        // Hardware Vulkan GPUs recompute 512-col tiles in a few ms, so tighten the C++
        // tile cache budget to save ~640–768 MB RAM while keeping 1 GB on CPU-only systems.
        const auto info = dsp::compute_backend_info();
        if (info.kind == ComputeBackendKind::VulkanDiscrete) {
            impl->tile_cache.set_max_bytes(256ULL * 1024 * 1024);
        } else if (info.kind == ComputeBackendKind::VulkanIntegrated) {
            impl->tile_cache.set_max_bytes(384ULL * 1024 * 1024);
        }
    });
}

PlaybackClockAnchor Engine::playback_play(
    const std::string& doc_id,
    std::optional<double> start_sec,
    std::optional<std::pair<double, double>> selection_range,
    std::optional<bool> loop_enabled) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc) return PlaybackClockAnchor{};
    return impl_->playback.play(doc_id, doc->decoder, start_sec, selection_range, loop_enabled);
}

PlaybackClockAnchor Engine::playback_pause(const std::string& doc_id) {
    return impl_->playback.pause(doc_id);
}

PlaybackClockAnchor Engine::playback_seek(const std::string& doc_id, double time_sec) {
    return impl_->playback.seek(doc_id, time_sec);
}

bool Engine::playback_set_loop_enabled(const std::string& doc_id, bool enabled) {
    return impl_->playback.set_loop_enabled(doc_id, enabled);
}

PlaybackClockAnchor Engine::playback_set_selection_range(const std::string& doc_id, double start_sec, double end_sec) {
    return impl_->playback.set_selection_range(doc_id, start_sec, end_sec);
}

bool Engine::playback_set_bandpass(const std::string& doc_id, bool enabled, double low_hz, double high_hz, uint32_t slope_db) {
    return impl_->playback.set_bandpass(doc_id, enabled, low_hz, high_hz, slope_db);
}

void Engine::playback_set_channel_mode(ChannelMode mode) {
    impl_->playback.set_channel_mode(mode);
}

void Engine::playback_set_volume(float gain) {
    impl_->playback.set_volume(gain);
}

}  // namespace tonemap
