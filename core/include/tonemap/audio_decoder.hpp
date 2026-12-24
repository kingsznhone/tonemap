#pragma once

#include "tonemap/types.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace tonemap {

struct PcmChunk {
    uint64_t chunk_index = 0;
    int64_t start_sample = 0;
    uint32_t sample_count = 0;
    uint32_t channels = 0;
    /// Planar float32 PCM: channel c, sample i -> planes[c][i]
    std::vector<std::vector<float>> planes;

    [[nodiscard]] size_t memory_bytes() const noexcept {
        size_t total = 0;
        for (const auto& p : planes) {
            total += p.size() * sizeof(float);
        }
        return total;
    }
};

/// Thread-safe FFmpeg audio decoder with chunked float32 planar PCM LRU cache.
class AudioDecoder {
public:
    explicit AudioDecoder(size_t max_cache_bytes = 512ULL * 1024 * 1024);
    ~AudioDecoder();

    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    [[nodiscard]] bool open(const std::string& utf8_path, std::string* error_out = nullptr);
    [[nodiscard]] bool select_stream(uint32_t stream_index, std::string* error_out = nullptr);

    [[nodiscard]] const AudioDocumentMeta& meta() const noexcept { return meta_; }
    [[nodiscard]] uint64_t instance_id() const noexcept { return instance_id_; }
    [[nodiscard]] uint32_t sample_rate() const noexcept { return sample_rate_.load(std::memory_order_acquire); }
    [[nodiscard]] uint32_t channels() const noexcept { return channels_.load(std::memory_order_acquire); }
    [[nodiscard]] uint32_t active_stream_index() const noexcept {
        return active_stream_index_.load(std::memory_order_acquire);
    }
    [[nodiscard]] int64_t total_samples() const noexcept { return total_samples_.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t nonfinite_samples() const noexcept {
        return nonfinite_samples_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool exceeds_pcm_cache() const noexcept {
        const uint64_t samples = static_cast<uint64_t>(std::max<int64_t>(0, total_samples()));
        const uint64_t ch = static_cast<uint64_t>(std::max<uint32_t>(1u, channels()));
        return samples * ch * sizeof(float) > max_cache_bytes_;
    }

    /// Reads `count` samples starting at `start_sample` (may be negative or past end;
    /// out-of-range samples are zero-filled), mixed according to `channel_mode`.
    void read_mono(
        int64_t start_sample,
        size_t count,
        ChannelMode mode,
        uint32_t channel_index,
        std::vector<float>& out);

    /// Reads interleaved stereo float32 samples (`count * 2` floats) for playback.
    /// Returns number of valid frames read before EOF.
    size_t read_stereo_interleaved(int64_t start_sample, size_t count, float* out_interleaved);

    /// Streams `[start_sample, start_sample + num_frames)` interleaved stereo float32 PCM from
    /// an independent read-only FFmpeg decode context, completely isolated from `decode_mutex_`
    /// and `seek_mutex_` so long-video selection analysis never stalls real-time playback.
    /// Returns true if the range reached completion/EOF, false if cancelled or open failed.
    bool stream_stereo_range_isolated(
        int64_t start_sample,
        uint64_t num_frames,
        const std::atomic<bool>* cancel_flag,
        const std::function<bool(const float* interleaved, size_t frames)>& visitor) const;

    /// Streams through the entire audio track chunk-by-chunk (without thrashing cache)
    /// invoking `visitor(planes, sample_count)` for background metrics computation.
    bool visit_all_chunks(
        const std::function<bool(const std::vector<std::vector<float>>& planes, uint32_t count)>& visitor,
        const std::function<void(double decoded_ratio)>& progress_cb = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::shared_ptr<const PcmChunk> get_or_decode_chunk(uint64_t chunk_index);
    bool decode_sequential_until(uint64_t target_chunk);
    std::shared_ptr<const PcmChunk> decode_chunk_by_seek(uint64_t chunk_index);
    bool decode_window_by_seek(
        int64_t start_sample,
        size_t count,
        ChannelMode mode,
        uint32_t channel_index,
        std::vector<float>& out);
    void insert_chunk_locked(std::shared_ptr<PcmChunk> chunk);
    void evict_if_needed_locked();

    AudioDocumentMeta meta_{};
    uint64_t instance_id_ = 0;
    std::atomic<uint32_t> sample_rate_{0};
    std::atomic<uint32_t> channels_{0};
    std::atomic<uint32_t> chunk_samples_{0};
    std::atomic<uint32_t> active_stream_index_{0};
    std::atomic<int64_t> total_samples_{0};
    std::atomic<uint64_t> nonfinite_samples_{0};

    size_t max_cache_bytes_ = 512ULL * 1024 * 1024;
    size_t current_cache_bytes_ = 0;

    mutable std::mutex cache_mutex_;
    using LruList = std::list<std::pair<uint64_t, std::shared_ptr<PcmChunk>>>;
    LruList lru_list_;
    std::unordered_map<uint64_t, LruList::iterator> lru_map_;

    std::mutex decode_mutex_;
    std::mutex seek_mutex_;
    uint64_t next_seq_chunk_ = 0;
    std::vector<std::vector<float>> seq_residual_;
};

}  // namespace tonemap
