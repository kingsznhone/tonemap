#include "tonemap/engine.hpp"
#include "tonemap/biquad.hpp"
#include "tonemap/audio_decoder.hpp"
#include "tonemap/audio_metrics.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/playback_engine.hpp"
#include "vulkan/vulkan_compute.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <list>
#include <mutex>
#include <thread>
#include <unordered_map>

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

namespace {

struct TileCacheKey {
    std::string doc_id;
    uint64_t config_hash = 0;
    uint32_t lod = 0;
    uint32_t tile_x = 0;

    bool operator==(const TileCacheKey& other) const noexcept = default;
};

struct TileCacheKeyHash {
    size_t operator()(const TileCacheKey& k) const noexcept {
        size_t h = std::hash<std::string>{}(k.doc_id);
        h ^= std::hash<uint64_t>{}(k.config_hash) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>{}(k.lod) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        h ^= std::hash<uint32_t>{}(k.tile_x) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};

struct CachedTilePayload {
    TileHeader header{};
    std::vector<uint16_t> quantized_db;
    std::vector<uint8_t> stereo_pan;

    [[nodiscard]] size_t memory_bytes() const noexcept {
        return sizeof(TileHeader) + quantized_db.size() * sizeof(uint16_t) + stereo_pan.size();
    }
};

class TileLruCache {
public:
    explicit TileLruCache(size_t max_bytes) : max_bytes_(max_bytes) {}

    std::shared_ptr<const CachedTilePayload> get(const TileCacheKey& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = map_.find(key);
        if (it == map_.end()) return nullptr;
        list_.splice(list_.begin(), list_, it->second);
        return it->second->second;
    }

    void put(const TileCacheKey& key, std::shared_ptr<CachedTilePayload> payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t bytes = payload->memory_bytes();
        auto it = map_.find(key);
        if (it != map_.end()) {
            current_bytes_ -= it->second->second->memory_bytes();
            list_.erase(it->second);
            map_.erase(it);
        }
        list_.emplace_front(key, std::move(payload));
        map_[key] = list_.begin();
        current_bytes_ += bytes;
        while (current_bytes_ > max_bytes_ && list_.size() > 1) {
            auto& back = list_.back();
            current_bytes_ -= back.second->memory_bytes();
            map_.erase(back.first);
            list_.pop_back();
        }
    }

    void set_max_bytes(size_t max_bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        max_bytes_ = std::max<size_t>(max_bytes, 32ULL * 1024 * 1024);
        while (current_bytes_ > max_bytes_ && list_.size() > 1) {
            auto& back = list_.back();
            current_bytes_ -= back.second->memory_bytes();
            map_.erase(back.first);
            list_.pop_back();
        }
    }

    void evict_document(const std::string& doc_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = list_.begin(); it != list_.end();) {
            if (it->first.doc_id == doc_id) {
                current_bytes_ -= it->second->memory_bytes();
                map_.erase(it->first);
                it = list_.erase(it);
            } else {
                ++it;
            }
        }
    }

private:
    size_t max_bytes_;
    size_t current_bytes_ = 0;
    std::mutex mutex_;
    using ListType = std::list<std::pair<TileCacheKey, std::shared_ptr<CachedTilePayload>>>;
    ListType list_;
    std::unordered_map<TileCacheKey, ListType::iterator, TileCacheKeyHash> map_;
};

class WorkerPool {
public:
    explicit WorkerPool(size_t thread_count) {
        const size_t n = std::max<size_t>(2, thread_count);
        workers_.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            workers_.emplace_back([this]() { worker_loop(); });
        }
    }

    ~WorkerPool() {
        shutdown();
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workers_.clear();
    }

    void enqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            queue_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

private:
    void worker_loop() {
#ifdef _WIN32
        // Keep tile DSP workers below normal priority so heavy 2D-reassignment bursts
        // never starve the Win32 UI thread, WebView2 renderer, or DWM compositor.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this]() { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                // LIFO scheduling ensures the most recently requested (currently visible) tiles
                // compute immediately instead of waiting behind scrolled-off stale drag tiles.
                task = std::move(queue_.back());
                queue_.pop_back();
            }
            if (task) {
                task();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
};

struct DocumentState {
    std::string doc_id;
    std::shared_ptr<AudioDecoder> decoder;
    std::mutex state_mutex;
    SpectrogramConfig config{};
    uint64_t config_hash = 0;
    std::vector<LodInfo> lod_levels;
    std::atomic<uint32_t> active_generation{1};
    std::atomic<uint32_t> min_valid_generation{1};
    std::atomic<uint32_t> view_generation{0};
    std::atomic<int32_t> view_lod{-1};
    std::atomic<uint32_t> view_min_tx{0};
    std::atomic<uint32_t> view_max_tx{std::numeric_limits<uint32_t>::max()};
    std::atomic<int32_t> view_rta_lod{-1};
    std::atomic<bool> closed{false};
    std::thread metrics_thread;
    SelectionFullBandCache selection_cache;

    ~DocumentState() {
        closed.store(true, std::memory_order_release);
        if (metrics_thread.joinable()) {
            metrics_thread.join();
        }
    }
};

}  // namespace

struct Engine::Impl {
    size_t pcm_cache_bytes;
    TileLruCache tile_cache;
    PlaybackEngine playback;

    std::mutex cb_mutex;
    EngineCallbacks callbacks;

    std::mutex docs_mutex;
    std::unordered_map<std::string, std::shared_ptr<DocumentState>> docs;
    std::atomic<uint64_t> next_doc_num{1};
    std::atomic<uint32_t> next_generation{1};
    std::once_flag prewarm_once;
    std::thread gpu_prewarm_thread;
    std::atomic<bool> shutting_down{false};
    // Declared LAST so C++ reverse-order destruction always stops & joins tile workers
    // before docs_mutex, docs, tile_cache, or callbacks are destroyed.
    WorkerPool tile_pool;

    Impl(size_t pcm_bytes, size_t tile_bytes)
        : pcm_cache_bytes(pcm_bytes),
          tile_cache(tile_bytes),
          // Cap worker threads to half of hardware cores (clamped to [2, 6]) to leave ample
          // CPU headroom for WebView2/GPU compositing and bound peak scratch RAM across workers.
          tile_pool(std::clamp<size_t>(std::thread::hardware_concurrency() / 2u, 2u, 6u)) {}

    void shutdown() {
        shutting_down.store(true, std::memory_order_release);
        playback.stop();

        // 1. Mark every open document closed and detach from `docs` FIRST so any in-flight
        //    or queued tile workers abort immediately instead of running full DSP work.
        std::vector<std::shared_ptr<DocumentState>> to_close;
        {
            std::lock_guard<std::mutex> lock(docs_mutex);
            for (auto& [_, doc] : docs) {
                doc->closed.store(true, std::memory_order_release);
                to_close.push_back(doc);
            }
            docs.clear();
        }

        // 2. Stop and join all tile worker threads BEFORE any member state is destroyed.
        tile_pool.shutdown();

        // 3. Join async Vulkan prewarm and background metrics threads.
        if (gpu_prewarm_thread.joinable()) {
            gpu_prewarm_thread.join();
        }
        for (auto& doc : to_close) {
            if (doc->metrics_thread.joinable()) {
                doc->metrics_thread.join();
            }
        }
    }

    ~Impl() {
        shutdown();
    }

    std::shared_ptr<DocumentState> find_doc(const std::string& doc_id) {
        std::lock_guard<std::mutex> lock(docs_mutex);
        auto it = docs.find(doc_id);
        return it != docs.end() ? it->second : nullptr;
    }

    TileResult render_tile(
        const std::string& doc_id,
        uint32_t generation_id,
        uint32_t lod,
        uint32_t tile_x) {
        auto doc = find_doc(doc_id);
        if (!doc || doc->closed.load(std::memory_order_acquire)) {
            return {TileStatus::NotFound, {}};
        }

        if (generation_id < doc->min_valid_generation.load(std::memory_order_acquire) ||
            generation_id != doc->active_generation.load(std::memory_order_acquire)) {
            return {TileStatus::StaleGeneration, {}};
        }

        SpectrogramConfig cfg{};
        uint64_t cfg_hash = 0;
        std::vector<LodInfo> lods;
        {
            std::lock_guard<std::mutex> lock(doc->state_mutex);
            if (generation_id != doc->active_generation.load(std::memory_order_acquire)) {
                return {TileStatus::StaleGeneration, {}};
            }
            cfg = doc->config;
            cfg_hash = doc->config_hash;
            lods = doc->lod_levels;
        }

        const TileCacheKey key{doc_id, cfg_hash, lod, tile_x};
        if (auto cached = tile_cache.get(key)) {
            TileHeader hdr = cached->header;
            hdr.generation_id = generation_id;
            auto bytes = cached->stereo_pan.empty()
                ? serialize_tile(hdr, cached->quantized_db)
                : serialize_stereo_tile(hdr, cached->quantized_db, cached->stereo_pan);
            return {TileStatus::Ok, std::move(bytes)};
        }

        auto is_tile_obsolete = [&doc, generation_id, lod, tile_x]() noexcept -> bool {
            if (lod == 0u) return false;  // Overview LOD 0 is always retained
            if (doc->view_generation.load(std::memory_order_acquire) != generation_id) return false;
            const int32_t cur_lod = doc->view_lod.load(std::memory_order_relaxed);
            if (cur_lod < 0) return false;
            const int32_t rta_lod = doc->view_rta_lod.load(std::memory_order_relaxed);
            if (rta_lod >= 0 && static_cast<uint32_t>(rta_lod) == lod) return false;
            if (static_cast<uint32_t>(cur_lod) != lod) return true;
            const uint32_t lo = doc->view_min_tx.load(std::memory_order_relaxed);
            const uint32_t hi = doc->view_max_tx.load(std::memory_order_relaxed);
            return tile_x < lo || tile_x > hi;
        };

        if (is_tile_obsolete()) {
            return {TileStatus::Cancelled, {}};
        }

        auto is_cancelled = [&doc, generation_id, &is_tile_obsolete]() noexcept -> bool {
            return doc->closed.load(std::memory_order_acquire) ||
                   generation_id != doc->active_generation.load(std::memory_order_acquire) ||
                   generation_id < doc->min_valid_generation.load(std::memory_order_acquire) ||
                   is_tile_obsolete();
        };

        auto rendered = dsp::compute_tile(*doc->decoder, cfg, lods, generation_id, lod, tile_x, is_cancelled);
        if (!rendered.has_value()) {
            return {is_cancelled() ? TileStatus::Cancelled : TileStatus::NotFound, {}};
        }

        auto payload = std::make_shared<CachedTilePayload>();
        payload->header = rendered->header;
        payload->quantized_db = std::move(rendered->quantized_db);
        payload->stereo_pan = std::move(rendered->stereo_pan);

        auto serialized = payload->stereo_pan.empty()
            ? serialize_tile(payload->header, payload->quantized_db)
            : serialize_stereo_tile(payload->header, payload->quantized_db, payload->stereo_pan);
        tile_cache.put(key, std::move(payload));
        return {TileStatus::Ok, std::move(serialized)};
    }
};

Engine::Engine(size_t pcm_cache_bytes, size_t tile_cache_bytes)
    : impl_(std::make_unique<Impl>(pcm_cache_bytes, tile_cache_bytes)) {}

Engine::~Engine() {
    // Drain & join all background threads BEFORE std::unique_ptr<Impl>::~unique_ptr()
    // resets impl_ to nullptr (libc++ nulls the stored pointer prior to invoking delete).
    shutdown();
}

void Engine::shutdown() {
    if (impl_) {
        impl_->shutdown();
    }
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
    doc->min_valid_generation.store(init_gen, std::memory_order_release);

    AudioDocumentMeta meta = decoder->meta();
    meta.doc_id = doc->doc_id;
    meta.initial_generation_id = init_gen;
    meta.lod_levels = doc->lod_levels;

    {
        std::lock_guard<std::mutex> lock(impl_->docs_mutex);
        impl_->docs[doc->doc_id] = doc;
    }

    if (compute_metrics_bg) {
        Impl* impl = impl_.get();
        doc->metrics_thread = std::thread([impl, doc]() {
            auto progress_fn = [impl, id = doc->doc_id](double ratio) {
                if (impl->shutting_down.load(std::memory_order_acquire)) return;
                std::function<void(const std::string&, double)> cb;
                {
                    std::lock_guard<std::mutex> lock(impl->cb_mutex);
                    cb = impl->callbacks.on_progress;
                }
                if (cb) cb(id, ratio);
            };

            auto metrics = compute_audio_metrics(*doc->decoder, doc->doc_id, doc->closed, progress_fn);
            if (metrics.has_value() && !doc->closed.load(std::memory_order_acquire) &&
                !impl->shutting_down.load(std::memory_order_acquire)) {
                std::function<void(const AudioMetrics&)> cb;
                {
                    std::lock_guard<std::mutex> lock(impl->cb_mutex);
                    cb = impl->callbacks.on_metrics;
                }
                if (cb) cb(*metrics);
            }
        });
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
        if (!doc->decoder->select_stream(cfg.stream_index, error_out)) {
            return std::nullopt;
        }
    }

    const uint32_t new_gen = impl_->next_generation.fetch_add(1, std::memory_order_relaxed);
    doc->config = cfg;
    doc->config_hash = hash_spectrogram_config(cfg);
    doc->lod_levels = dsp::build_lod_pyramid(doc->decoder->total_samples(), doc->decoder->sample_rate(), cfg);
    doc->active_generation.store(new_gen, std::memory_order_release);
    doc->min_valid_generation.store(new_gen, std::memory_order_release);
    doc->view_generation.store(0u, std::memory_order_release);
    doc->view_lod.store(-1, std::memory_order_release);
    doc->view_rta_lod.store(-1, std::memory_order_release);
    impl_->playback.set_channel_mode(cfg.channel_mode);

    ConfigureResult res{};
    res.generation_id = new_gen;
    res.lod_levels = doc->lod_levels;
    return res;
}

uint32_t Engine::cancel_before(const std::string& doc_id, uint32_t before_generation_id) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc) return 0;

    uint32_t prev = doc->min_valid_generation.load(std::memory_order_acquire);
    while (prev < before_generation_id &&
           !doc->min_valid_generation.compare_exchange_weak(prev, before_generation_id, std::memory_order_acq_rel)) {
    }
    return before_generation_id > prev ? (before_generation_id - prev) : 0u;
}

void Engine::set_active_viewport(
    const std::string& doc_id,
    uint32_t generation_id,
    int32_t lod,
    uint32_t min_tx,
    uint32_t max_tx,
    int32_t rta_lod) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) return;
    if (generation_id != doc->active_generation.load(std::memory_order_acquire)) return;

    doc->view_lod.store(lod, std::memory_order_relaxed);
    doc->view_min_tx.store(min_tx, std::memory_order_relaxed);
    doc->view_max_tx.store(max_tx, std::memory_order_relaxed);
    doc->view_rta_lod.store(rta_lod, std::memory_order_relaxed);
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

std::vector<uint8_t> Engine::sample_stereo_scope(
    const std::string& doc_id,
    double time_sec,
    uint32_t max_points,
    double bp_low_hz,
    double bp_high_hz,
    uint32_t bp_slope_db) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) return {};

    const uint32_t sr = std::max(1u, doc->decoder->sample_rate());
    const uint32_t pts = std::clamp(max_points, 64u, 16384u);
    // Keep every sample in a 25 ms window, including high-sample-rate sources.
    // The hard cap bounds payloads to 128 KiB for unusually high sample rates.
    const uint32_t window_frames = std::clamp(sr / 40u, 64u, 16384u);
    const int64_t center = static_cast<int64_t>(std::llround(std::max(0.0, time_sec) * static_cast<double>(sr)));
    const int64_t start = std::max<int64_t>(0, center - static_cast<int64_t>(window_frames / 2u));

    const bool use_bp = (bp_high_hz > 1.0 && bp_high_hz > bp_low_hz + 1.0);
    std::vector<float> interleaved;
    size_t read = 0;

    if (use_bp) {
        // Pre-roll the IIR Butterworth bandpass (~3/fc seconds, capped at 16384 frames) so the
        // 25 ms scope window reflects steady-state band-isolated stereo phase with zero startup transient.
        const double preroll_sec = std::clamp(3.0 / std::max(20.0, bp_low_hz), 0.02, 0.16);
        const int64_t preroll_frames = std::min<int64_t>(
            16384, static_cast<int64_t>(std::llround(preroll_sec * static_cast<double>(sr))));
        const int64_t read_start = std::max<int64_t>(0, start - preroll_frames);
        const size_t skip = static_cast<size_t>(start - read_start);
        const size_t total_req = skip + static_cast<size_t>(window_frames);

        std::vector<float> raw(total_req * 2u, 0.0f);
        const size_t got = doc->decoder->read_stereo_interleaved(read_start, total_req, raw.data());
        if (got <= skip) return {};

        StereoBandpassFilter filter;
        filter.configure(static_cast<double>(sr), bp_low_hz, bp_high_hz, bp_slope_db, true);
        for (size_t i = 0; i < got; ++i) {
            filter.process_frame(raw[i * 2u], raw[i * 2u + 1u]);
        }

        read = got - skip;
        interleaved.assign(raw.begin() + static_cast<std::ptrdiff_t>(skip * 2u),
                           raw.begin() + static_cast<std::ptrdiff_t>(got * 2u));
    } else {
        interleaved.assign(static_cast<size_t>(window_frames) * 2u, 0.0f);
        read = doc->decoder->read_stereo_interleaved(start, window_frames, interleaved.data());
        if (read == 0) return {};
    }

    // Normalized L/R cross-correlation and RMS balance across the full window.
    double sum_ll = 0.0;
    double sum_rr = 0.0;
    double sum_lr = 0.0;
    for (size_t i = 0; i < read; ++i) {
        const double l = static_cast<double>(interleaved[i * 2u]);
        const double r = static_cast<double>(interleaved[i * 2u + 1u]);
        sum_ll += l * l;
        sum_rr += r * r;
        sum_lr += l * r;
    }
    const double denom = std::sqrt(sum_ll * sum_rr);
    const float correlation = (denom > 1e-12)
        ? static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0))
        : 0.0f;
    const double energy_sum = sum_ll + sum_rr;
    const float balance = (energy_sum > 1e-12)
        ? static_cast<float>(std::clamp((sum_rr - sum_ll) / energy_sum, -1.0, 1.0))
        : 0.0f;

    const uint32_t out_count = static_cast<uint32_t>(std::min<size_t>(read, pts));
    std::vector<uint8_t> out;
    out.reserve(16 + static_cast<size_t>(out_count) * 8u);

    out.insert(out.end(), kScopeMagic.begin(), kScopeMagic.end());
    append_le_u32(out, out_count);
    append_le_f32(out, correlation);
    append_le_f32(out, balance);

    // Joining strided samples draws chords across missing waveform detail. A limited
    // caller gets a shorter centered trace instead; metering still uses the full window.
    const size_t first = (read - out_count) / 2u;
    for (uint32_t i = 0; i < out_count; ++i) {
        const size_t idx = first + i;
        append_le_f32(out, interleaved[idx * 2u]);
        append_le_f32(out, interleaved[idx * 2u + 1u]);
    }
    return out;
}

std::vector<uint8_t> Engine::sample_stereo_rta(
    const std::string& doc_id,
    double time_sec,
    bool meter_only) {
    auto doc = impl_->find_doc(doc_id);
    if (!doc || doc->closed.load(std::memory_order_acquire)) return {};

    const uint32_t sr = std::max(1u, doc->decoder->sample_rate());
    const bool is_stereo = doc->decoder->channels() >= 2u;
    const uint32_t meter_frames = std::clamp(sr / 40u, 64u, 16384u);
    const uint32_t rta_window = (sr > 96000u) ? 8192u : 4096u;
    const uint32_t read_frames = meter_only ? meter_frames : std::max(rta_window, meter_frames);

    const int64_t center = static_cast<int64_t>(std::llround(std::max(0.0, time_sec) * static_cast<double>(sr)));
    const int64_t raw_start = center - static_cast<int64_t>(read_frames / 2u);
    const size_t lead_pad = (raw_start < 0) ? static_cast<size_t>(-raw_start) : 0u;
    const int64_t fetch_start = std::max<int64_t>(0, raw_start);
    const size_t fetch_count = (lead_pad < read_frames) ? (static_cast<size_t>(read_frames) - lead_pad) : 0u;
    if (fetch_count == 0u) return {};

    std::vector<float> interleaved(static_cast<size_t>(read_frames) * 2u, 0.0f);
    const size_t read = doc->decoder->read_stereo_interleaved(
        fetch_start,
        fetch_count,
        interleaved.data() + lead_pad * 2u);
    if (read == 0u) return {};

    // Measure L/R/Mid Peak + RMS + Correlation + Balance on the centered ~25 ms slice
    const size_t meter_offset = (static_cast<size_t>(read_frames) - static_cast<size_t>(meter_frames)) / 2u;
    const size_t valid_end = lead_pad + read;
    const size_t m_beg = std::max(meter_offset, lead_pad);
    const size_t m_end = std::min(meter_offset + static_cast<size_t>(meter_frames), valid_end);
    const size_t m_count = (m_end > m_beg) ? (m_end - m_beg) : 0u;

    float peak_l = 0.0f;
    float peak_r = 0.0f;
    float peak_m = 0.0f;
    float peak_s = 0.0f;
    double sum_ll = 0.0;
    double sum_rr = 0.0;
    double sum_mm = 0.0;
    double sum_ss = 0.0;
    double sum_lr = 0.0;
    for (size_t i = m_beg; i < m_end; ++i) {
        const float l = interleaved[i * 2u];
        const float r = interleaved[i * 2u + 1u];
        const float m = is_stereo ? (0.5f * (l + r)) : l;
        const float s = is_stereo ? (0.5f * (l - r)) : 0.0f;
        const float al = std::abs(l);
        const float ar = std::abs(r);
        const float am = std::abs(m);
        const float as = std::abs(s);
        if (al > peak_l) peak_l = al;
        if (ar > peak_r) peak_r = ar;
        if (am > peak_m) peak_m = am;
        if (as > peak_s) peak_s = as;
        const double dl = static_cast<double>(l);
        const double dr = static_cast<double>(r);
        const double dm = static_cast<double>(m);
        const double ds = static_cast<double>(s);
        sum_ll += dl * dl;
        sum_rr += dr * dr;
        sum_mm += dm * dm;
        sum_ss += ds * ds;
        sum_lr += dl * dr;
    }

    const double inv_m = (m_count > 0u) ? (1.0 / static_cast<double>(m_count)) : 0.0;
    const float rms_l = static_cast<float>(std::sqrt(sum_ll * inv_m));
    const float rms_r = static_cast<float>(std::sqrt(sum_rr * inv_m));
    const float rms_m = static_cast<float>(std::sqrt(sum_mm * inv_m));
    const float rms_s = static_cast<float>(std::sqrt(sum_ss * inv_m));
    const double denom = std::sqrt(sum_ll * sum_rr);
    const float correlation = (denom > 1e-12)
        ? static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0))
        : 0.0f;
    const double energy_sum = sum_ll + sum_rr;
    const float balance = (energy_sum > 1e-12)
        ? static_cast<float>(std::clamp((sum_rr - sum_ll) / energy_sum, -1.0, 1.0))
        : 0.0f;

    uint32_t flags = (is_stereo ? kRtaFlagStereo : 0u) | kRtaFlagHasSideMeter;
    uint32_t bins = 0u;
    std::vector<float> mid_spec;
    std::vector<float> side_spec;
    std::vector<float> left_spec;
    std::vector<float> right_spec;
    std::vector<float> corr_spec;

    if (!meter_only) {
        flags |= kRtaFlagHasSpectrum;
        SpectrogramConfig rta_cfg{};
        rta_cfg.window_size = rta_window;
        rta_cfg.zero_pad_factor = 1;
        rta_cfg.window_fn = WindowFunction::Hann;
        bins = rta_cfg.num_bins();

        const size_t rta_offset = (static_cast<size_t>(read_frames) - static_cast<size_t>(rta_window)) / 2u;
        if (is_stereo) {
            flags |= kRtaFlagHasCorr;
            std::vector<float> left_buf(rta_window, 0.0f);
            std::vector<float> right_buf(rta_window, 0.0f);
            for (uint32_t i = 0; i < rta_window; ++i) {
                left_buf[i] = interleaved[(rta_offset + i) * 2u];
                right_buf[i] = interleaved[(rta_offset + i) * 2u + 1u];
            }
            auto spectra = dsp::compute_stereo_rta_spectra(left_buf.data(), right_buf.data(), rta_window, rta_cfg);
            mid_spec = std::move(spectra.mid_db);
            side_spec = std::move(spectra.side_db);
            left_spec = std::move(spectra.left_db);
            right_spec = std::move(spectra.right_db);
            corr_spec = std::move(spectra.corr);
        } else {
            std::vector<float> mid_buf(rta_window, 0.0f);
            for (uint32_t i = 0; i < rta_window; ++i) {
                mid_buf[i] = interleaved[(rta_offset + i) * 2u];
            }
            mid_spec = dsp::compute_spectrum_db(mid_buf.data(), rta_window, rta_cfg);
        }
    }

    const size_t curve_count = meter_only ? 0u : (is_stereo ? 4u : 1u);
    const size_t corr_bytes = (!meter_only && is_stereo) ? static_cast<size_t>(bins) : 0u;
    std::vector<uint8_t> out;
    out.reserve(56u + curve_count * static_cast<size_t>(bins) * 2u + corr_bytes);
    out.insert(out.end(), kRtaMagic.begin(), kRtaMagic.end());
    append_le_u32(out, flags);
    append_le_u32(out, bins);
    append_le_f32(out, 0.5f * static_cast<float>(sr));
    append_le_f32(out, peak_l);
    append_le_f32(out, peak_r);
    append_le_f32(out, rms_l);
    append_le_f32(out, rms_r);
    append_le_f32(out, peak_m);
    append_le_f32(out, rms_m);
    append_le_f32(out, correlation);
    append_le_f32(out, balance);
    append_le_f32(out, peak_s);
    append_le_f32(out, rms_s);

    auto append_curve = [&](const std::vector<float>& spec) {
        for (uint32_t k = 0; k < bins; ++k) {
            append_le_u16(out, encode_db(k < spec.size() ? spec[k] : kDbMin));
        }
    };
    if (!meter_only && bins > 0u) {
        append_curve(mid_spec);
        if (is_stereo) {
            append_curve(side_spec);
            append_curve(left_spec);
            append_curve(right_spec);
            for (uint32_t k = 0; k < bins; ++k) {
                const float r = k < corr_spec.size() ? corr_spec[k] : 0.0f;
                const int q = std::clamp(static_cast<int>(std::lround((r + 1.0f) * 127.5f)), 0, 255);
                out.push_back(static_cast<uint8_t>(q));
            }
        }
    }
    return out;
}

ComputeBackendInfo Engine::compute_backend_info() const {
    return dsp::compute_backend_info();
}

void Engine::prewarm_compute_backend() {
    if (impl_->shutting_down.load(std::memory_order_acquire)) return;
    std::call_once(impl_->prewarm_once, [this]() {
        impl_->gpu_prewarm_thread = std::thread([this]() {
            dsp::prewarm_cpu_plans();
            dsp::vk::prewarm();
            if (impl_->shutting_down.load(std::memory_order_acquire)) return;
            // Hardware Vulkan GPUs recompute 512-col tiles in a few ms, so tighten the C++
            // tile cache budget to save ~640–768 MB RAM while keeping 1 GB on CPU-only systems.
            const auto info = dsp::compute_backend_info();
            if (info.kind == ComputeBackendKind::VulkanDiscrete) {
                impl_->tile_cache.set_max_bytes(256ULL * 1024 * 1024);
            } else if (info.kind == ComputeBackendKind::VulkanIntegrated) {
                impl_->tile_cache.set_max_bytes(384ULL * 1024 * 1024);
            }
        });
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
