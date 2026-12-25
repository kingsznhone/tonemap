#pragma once

#include "tonemap/audio_decoder.hpp"
#include "tonemap/audio_metrics.hpp"
#include "tonemap/dsp.hpp"
#include "tonemap/engine.hpp"
#include "tonemap/playback_engine.hpp"
#include "vulkan/vulkan_compute.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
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

namespace engine_detail {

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

class TileLruCache {
public:
    using WireBytesPtr = std::shared_ptr<const std::vector<uint8_t>>;

    explicit TileLruCache(size_t max_bytes) : max_bytes_(max_bytes) {}

    WireBytesPtr get(const TileCacheKey& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = map_.find(key);
        if (it == map_.end()) return nullptr;
        list_.splice(list_.begin(), list_, it->second);
        return it->second->second;
    }

    void put(const TileCacheKey& key, WireBytesPtr wire_bytes) {
        if (!wire_bytes) return;
        std::lock_guard<std::mutex> lock(mutex_);
        const size_t bytes = wire_bytes->size();
        auto it = map_.find(key);
        if (it != map_.end()) {
            current_bytes_ -= it->second->second->size();
            list_.erase(it->second);
            map_.erase(it);
        }
        list_.emplace_front(key, std::move(wire_bytes));
        map_[key] = list_.begin();
        current_bytes_ += bytes;
        while (current_bytes_ > max_bytes_ && list_.size() > 1) {
            auto& back = list_.back();
            current_bytes_ -= back.second->size();
            map_.erase(back.first);
            list_.pop_back();
        }
    }

    void set_max_bytes(size_t max_bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        max_bytes_ = std::max<size_t>(max_bytes, 32ULL * 1024 * 1024);
        while (current_bytes_ > max_bytes_ && list_.size() > 1) {
            auto& back = list_.back();
            current_bytes_ -= back.second->size();
            map_.erase(back.first);
            list_.pop_back();
        }
    }

    void evict_document(const std::string& doc_id) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = list_.begin(); it != list_.end();) {
            if (it->first.doc_id == doc_id) {
                current_bytes_ -= it->second->size();
                map_.erase(it->first);
                it = list_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        list_.clear();
        map_.clear();
        current_bytes_ = 0;
    }

private:
    size_t max_bytes_;
    size_t current_bytes_ = 0;
    std::mutex mutex_;
    using ListType = std::list<std::pair<TileCacheKey, WireBytesPtr>>;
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

struct WaveBucket {
    float mn = 0.0f;
    float mx = 0.0f;
    float rms = 0.0f;
};

struct WaveMipmapLevel {
    uint64_t bin_samples = 64;
    std::vector<WaveBucket> lane0;
    std::vector<WaveBucket> lane1;
};

struct WaveMipmapCache {
    std::mutex mutex;
    bool valid = false;
    uint32_t stream_index = 0;
    ChannelMode channel_mode = ChannelMode::MonoMix;
    uint8_t lanes = 1;
    std::vector<WaveMipmapLevel> levels;

    void clear() {
        valid = false;
        levels.clear();
    }
};

struct DocumentState {
    std::string doc_id;
    std::shared_ptr<AudioDecoder> decoder;
    std::mutex state_mutex;
    SpectrogramConfig config{};
    uint64_t config_hash = 0;
    std::vector<LodInfo> lod_levels;
    std::atomic<uint32_t> active_generation{1};
    std::atomic<uint32_t> view_generation{0};
    std::atomic<int32_t> view_lod{-1};
    std::atomic<uint32_t> view_min_tx{0};
    std::atomic<uint32_t> view_max_tx{std::numeric_limits<uint32_t>::max()};
    std::atomic<bool> closed{false};
    std::thread metrics_thread;
    SelectionFullBandCache selection_cache;
    WaveMipmapCache wave_mipmap;

    ~DocumentState() {
        closed.store(true, std::memory_order_release);
        if (metrics_thread.joinable()) {
            metrics_thread.join();
        }
    }
};

}  // namespace engine_detail

struct Engine::Impl {
    size_t pcm_cache_bytes;
    engine_detail::TileLruCache tile_cache;
    PlaybackEngine playback;

    std::mutex cb_mutex;
    EngineCallbacks callbacks;

    std::mutex docs_mutex;
    std::unordered_map<std::string, std::shared_ptr<engine_detail::DocumentState>> docs;
    std::atomic<uint64_t> next_doc_num{1};
    std::atomic<uint32_t> next_generation{1};
    std::mutex prewarm_mutex;
    bool prewarm_started = false;
    std::thread gpu_prewarm_thread;
    std::atomic<bool> shutting_down{false};
    // Declared LAST so C++ reverse-order destruction always stops & joins tile workers
    // before docs_mutex, docs, tile_cache, or callbacks are destroyed.
    engine_detail::WorkerPool tile_pool;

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
        std::vector<std::shared_ptr<engine_detail::DocumentState>> to_close;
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

        // 3. Join async Vulkan prewarm and background metrics threads, and release GPU PCM caches.
        std::thread prewarm_to_join;
        {
            std::lock_guard<std::mutex> lock(prewarm_mutex);
            prewarm_to_join = std::move(gpu_prewarm_thread);
        }
        if (prewarm_to_join.joinable()) {
            prewarm_to_join.join();
        }
        for (auto& doc : to_close) {
            if (doc->metrics_thread.joinable()) {
                doc->metrics_thread.join();
            }
            if (doc->decoder) {
                dsp::vk::invalidate_pcm_cache(doc->decoder->instance_id());
            }
        }
    }

    ~Impl() {
        shutdown();
    }

    std::shared_ptr<engine_detail::DocumentState> find_doc(const std::string& doc_id) {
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

        if (generation_id != doc->active_generation.load(std::memory_order_acquire)) {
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

        const engine_detail::TileCacheKey key{doc_id, cfg_hash, lod, tile_x};
        if (auto cached = tile_cache.get(key)) {
            std::vector<uint8_t> bytes = *cached;
            if (bytes.size() >= 8u) {
                bytes[4] = static_cast<uint8_t>(generation_id & 0xFFu);
                bytes[5] = static_cast<uint8_t>((generation_id >> 8) & 0xFFu);
                bytes[6] = static_cast<uint8_t>((generation_id >> 16) & 0xFFu);
                bytes[7] = static_cast<uint8_t>((generation_id >> 24) & 0xFFu);
            }
            return {TileStatus::Ok, std::move(bytes)};
        }

        auto is_tile_obsolete = [&doc, generation_id, lod, tile_x]() noexcept -> bool {
            if (lod == 0u) return false;  // Overview LOD 0 is always retained
            if (doc->view_generation.load(std::memory_order_acquire) != generation_id) return false;
            const int32_t cur_lod = doc->view_lod.load(std::memory_order_relaxed);
            if (cur_lod < 0) return false;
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
                   is_tile_obsolete();
        };

        auto rendered = dsp::compute_tile(*doc->decoder, cfg, lods, generation_id, lod, tile_x, is_cancelled);
        if (!rendered.has_value()) {
            return {is_cancelled() ? TileStatus::Cancelled : TileStatus::NotFound, {}};
        }

        auto serialized = rendered->stereo_pan.empty()
            ? serialize_tile(rendered->header, rendered->quantized_db)
            : serialize_stereo_tile(rendered->header, rendered->quantized_db, rendered->stereo_pan);
        tile_cache.put(key, std::make_shared<const std::vector<uint8_t>>(serialized));
        return {TileStatus::Ok, std::move(serialized)};
    }
};

}  // namespace tonemap
