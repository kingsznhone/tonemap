#include "decoder_internal.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace tonemap {

using decoder_detail::FormatContextPtr;
using decoder_detail::av_err_string;
using decoder_detail::get_dict_tag;
using decoder_detail::infer_bit_depth;
using decoder_detail::is_float_pcm_codec;

namespace {
std::atomic<uint64_t> g_next_decoder_instance_id{1};
}

AudioDecoder::AudioDecoder(size_t max_cache_bytes)
    : impl_(std::make_unique<Impl>()),
      instance_id_(g_next_decoder_instance_id.fetch_add(1, std::memory_order_relaxed)),
      max_cache_bytes_(max_cache_bytes) {}

AudioDecoder::~AudioDecoder() = default;

bool AudioDecoder::open(const std::string& utf8_path, std::string* error_out) {
    static std::once_flag av_log_once;
    std::call_once(av_log_once, []() { av_log_set_level(AV_LOG_ERROR); });

    std::lock_guard<std::mutex> dlock(decode_mutex_);
    std::lock_guard<std::mutex> slock(seek_mutex_);
    std::lock_guard<std::mutex> clock(cache_mutex_);

    impl_->reset_seek_context();
    lru_list_.clear();
    lru_map_.clear();
    current_cache_bytes_ = 0;
    next_seq_chunk_ = 0;
    seq_residual_.clear();
    nonfinite_samples_.store(0u, std::memory_order_release);

    AVFormatContext* raw_fmt = nullptr;
    int rc = avformat_open_input(&raw_fmt, utf8_path.c_str(), nullptr, nullptr);
    if (rc < 0 || raw_fmt == nullptr) {
        if (error_out) *error_out = "Failed to open audio file: " + av_err_string(rc);
        return false;
    }

    FormatContextPtr fmt(raw_fmt);
    rc = avformat_find_stream_info(fmt.get(), nullptr);
    if (rc < 0) {
        if (error_out) *error_out = "Failed to probe stream info: " + av_err_string(rc);
        return false;
    }

    meta_ = AudioDocumentMeta{};
    meta_.file_path = utf8_path;
    meta_.title = get_dict_tag(fmt->metadata, "title");
    meta_.artist = get_dict_tag(fmt->metadata, "artist");
    meta_.album = get_dict_tag(fmt->metadata, "album");

    int default_stream = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        AVStream* st = fmt->streams[i];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        if (default_stream < 0) default_stream = static_cast<int>(i);

        StreamInfo info{};
        info.index = i;
        const AVCodecDescriptor* desc = avcodec_descriptor_get(st->codecpar->codec_id);
        info.codec = (desc != nullptr && desc->name != nullptr) ? desc->name : "unknown";
        info.sample_rate = static_cast<uint32_t>(std::max(0, st->codecpar->sample_rate));
        info.channels = static_cast<uint32_t>(std::max(0, st->codecpar->ch_layout.nb_channels));
        info.bit_depth = infer_bit_depth(st->codecpar);
        info.is_float_pcm = is_float_pcm_codec(
            st->codecpar->codec_id, static_cast<AVSampleFormat>(st->codecpar->format));
        info.bitrate = st->codecpar->bit_rate > 0
            ? static_cast<uint64_t>(st->codecpar->bit_rate)
            : (fmt->bit_rate > 0 ? static_cast<uint64_t>(fmt->bit_rate) : 0ULL);
        info.language = get_dict_tag(st->metadata, "language");
        info.title = get_dict_tag(st->metadata, "title");
        meta_.streams.push_back(std::move(info));
    }

    if (default_stream < 0 || meta_.streams.empty()) {
        if (error_out) *error_out = "No audio stream found in file";
        return false;
    }

    impl_->path = utf8_path;
    impl_->fmt_ctx = std::move(fmt);

    Impl::PreparedStream prep{};
    if (!impl_->prepare_stream(default_stream, prep, error_out)) {
        return false;
    }
    const uint32_t new_sr = prep.sample_rate;
    const uint32_t new_ch = prep.channels;
    impl_->commit_stream(std::move(prep));

    AVStream* active = impl_->fmt_ctx->streams[default_stream];
    double dur = 0.0;
    if (active->duration != AV_NOPTS_VALUE && active->duration > 0) {
        dur = static_cast<double>(active->duration) * av_q2d(active->time_base);
    } else if (impl_->fmt_ctx->duration != AV_NOPTS_VALUE && impl_->fmt_ctx->duration > 0) {
        dur = static_cast<double>(impl_->fmt_ctx->duration) / static_cast<double>(AV_TIME_BASE);
    }

    if (!std::isfinite(dur) || dur < 0.0) dur = 0.0;
    meta_.sample_rate = new_sr;
    meta_.channels = new_ch;
    meta_.duration_sec = dur;
    const AVCodecDescriptor* desc = avcodec_descriptor_get(active->codecpar->codec_id);
    meta_.codec = (desc != nullptr && desc->name != nullptr) ? desc->name : "unknown";
    meta_.bit_depth = infer_bit_depth(active->codecpar);
    meta_.is_float_pcm = is_float_pcm_codec(
        active->codecpar->codec_id, impl_->codec_ctx ? impl_->codec_ctx->sample_fmt : AV_SAMPLE_FMT_NONE);
    for (auto& s : meta_.streams) {
        if (s.index == static_cast<uint32_t>(default_stream)) {
            s.is_float_pcm = meta_.is_float_pcm;
            break;
        }
    }
    meta_.bitrate = active->codecpar->bit_rate > 0
        ? static_cast<uint64_t>(active->codecpar->bit_rate)
        : (impl_->fmt_ctx->bit_rate > 0 ? static_cast<uint64_t>(impl_->fmt_ctx->bit_rate) : 0ULL);

    const uint32_t new_chunk_samples = std::clamp(new_sr * 10u, 1u, 1920000u);  // 10 seconds per chunk (capped for malformed high SR)
    const double raw_est = dur * static_cast<double>(new_sr);
    const int64_t est_samples = (std::isfinite(raw_est) && raw_est >= 1.0 && raw_est < 1.0e14)
        ? static_cast<int64_t>(std::llround(raw_est))
        : 1;

    seq_residual_.assign(new_ch, {});
    sample_rate_.store(new_sr, std::memory_order_release);
    channels_.store(new_ch, std::memory_order_release);
    chunk_samples_.store(new_chunk_samples, std::memory_order_release);
    total_samples_.store(est_samples, std::memory_order_release);
    active_stream_index_.store(static_cast<uint32_t>(default_stream), std::memory_order_release);
    return true;
}

bool AudioDecoder::select_stream(uint32_t stream_index, std::string* error_out) {
    std::lock_guard<std::mutex> dlock(decode_mutex_);
    std::lock_guard<std::mutex> slock(seek_mutex_);
    std::lock_guard<std::mutex> clock(cache_mutex_);

    if (impl_->active_stream_index == static_cast<int>(stream_index) && impl_->codec_ctx) {
        return true;
    }

    // Prepare the new stream in temporary FFmpeg contexts first so any failure leaves
    // the currently active stream, caches, and metadata completely intact.
    Impl::PreparedStream prep{};
    if (!impl_->prepare_stream(static_cast<int>(stream_index), prep, error_out)) {
        return false;
    }

    const uint32_t new_sr = prep.sample_rate;
    const uint32_t new_ch = prep.channels;
    impl_->commit_stream(std::move(prep));

    impl_->reset_seek_context();
    lru_list_.clear();
    lru_map_.clear();
    current_cache_bytes_ = 0;
    next_seq_chunk_ = 0;
    seq_residual_.assign(new_ch, {});
    nonfinite_samples_.store(0u, std::memory_order_release);

    AVStream* active = impl_->fmt_ctx->streams[stream_index];
    double dur = 0.0;
    if (active->duration != AV_NOPTS_VALUE && active->duration > 0) {
        dur = static_cast<double>(active->duration) * av_q2d(active->time_base);
    } else if (impl_->fmt_ctx->duration != AV_NOPTS_VALUE && impl_->fmt_ctx->duration > 0) {
        dur = static_cast<double>(impl_->fmt_ctx->duration) / static_cast<double>(AV_TIME_BASE);
    }
    if (!std::isfinite(dur) || dur < 0.0) dur = 0.0;

    meta_.sample_rate = new_sr;
    meta_.channels = new_ch;
    meta_.duration_sec = dur;
    const AVCodecDescriptor* desc = avcodec_descriptor_get(active->codecpar->codec_id);
    meta_.codec = (desc != nullptr && desc->name != nullptr) ? desc->name : "unknown";
    meta_.bit_depth = infer_bit_depth(active->codecpar);
    meta_.is_float_pcm = is_float_pcm_codec(
        active->codecpar->codec_id, impl_->codec_ctx ? impl_->codec_ctx->sample_fmt : AV_SAMPLE_FMT_NONE);
    for (auto& s : meta_.streams) {
        if (s.index == stream_index) {
            s.is_float_pcm = meta_.is_float_pcm;
            break;
        }
    }
    meta_.bitrate = active->codecpar->bit_rate > 0
        ? static_cast<uint64_t>(active->codecpar->bit_rate)
        : (impl_->fmt_ctx->bit_rate > 0 ? static_cast<uint64_t>(impl_->fmt_ctx->bit_rate) : 0ULL);

    const uint32_t new_chunk_samples = std::clamp(new_sr * 10u, 1u, 1920000u);
    const double raw_est = dur * static_cast<double>(new_sr);
    const int64_t est_samples = (std::isfinite(raw_est) && raw_est >= 1.0 && raw_est < 1.0e14)
        ? static_cast<int64_t>(std::llround(raw_est))
        : 1;

    sample_rate_.store(new_sr, std::memory_order_release);
    channels_.store(new_ch, std::memory_order_release);
    chunk_samples_.store(new_chunk_samples, std::memory_order_release);
    total_samples_.store(est_samples, std::memory_order_release);
    active_stream_index_.store(stream_index, std::memory_order_release);
    return true;
}

void AudioDecoder::insert_chunk_locked(std::shared_ptr<PcmChunk> chunk) {
    const uint64_t idx = chunk->chunk_index;
    const size_t bytes = chunk->memory_bytes();

    auto it = lru_map_.find(idx);
    if (it != lru_map_.end()) {
        current_cache_bytes_ -= it->second->second->memory_bytes();
        lru_list_.erase(it->second);
        lru_map_.erase(it);
    }

    lru_list_.emplace_front(idx, std::move(chunk));
    lru_map_[idx] = lru_list_.begin();
    current_cache_bytes_ += bytes;
    evict_if_needed_locked();
}

void AudioDecoder::evict_if_needed_locked() {
    while (current_cache_bytes_ > max_cache_bytes_ && lru_list_.size() > 2) {
        auto& back = lru_list_.back();
        current_cache_bytes_ -= back.second->memory_bytes();
        lru_map_.erase(back.first);
        lru_list_.pop_back();
    }
}

bool AudioDecoder::decode_sequential_until(uint64_t target_chunk) {
    // Caller must hold decode_mutex_
    if (impl_->seq_eof) {
        return false;
    }

    const uint32_t ch = channels_.load(std::memory_order_acquire);
    const uint32_t chunk_sz = chunk_samples_.load(std::memory_order_acquire);
    if (ch == 0 || chunk_sz == 0 || seq_residual_.size() < ch) {
        return false;
    }

    while (next_seq_chunk_ <= target_chunk && !impl_->seq_eof) {
        constexpr uint32_t kMaxConsecutiveEmptyPackets = 4096u;
        uint32_t empty_packets = 0;
        while (seq_residual_[0].size() < chunk_sz && !impl_->seq_eof) {
            int rc = av_read_frame(impl_->fmt_ctx.get(), impl_->packet.get());
            if (rc < 0) {
                // Flush decoder
                avcodec_send_packet(impl_->codec_ctx.get(), nullptr);
                while (avcodec_receive_frame(impl_->codec_ctx.get(), impl_->frame.get()) == 0) {
                    uint64_t rep = 0u;
                    impl_->seq_decoded_samples +=
                        impl_->convert_frame_append(impl_->frame.get(), ch, seq_residual_, &rep);
                    if (rep > 0u) nonfinite_samples_.fetch_add(rep, std::memory_order_relaxed);
                    av_frame_unref(impl_->frame.get());
                }
                impl_->seq_eof = true;
                total_samples_.store(impl_->seq_decoded_samples, std::memory_order_release);
                break;
            }

            const size_t before_sz = seq_residual_[0].size();
            const bool is_active_stream = (impl_->packet->stream_index == impl_->active_stream_index);
            if (is_active_stream) {
                if (avcodec_send_packet(impl_->codec_ctx.get(), impl_->packet.get()) == 0) {
                    while (avcodec_receive_frame(impl_->codec_ctx.get(), impl_->frame.get()) == 0) {
                        uint64_t rep = 0u;
                        impl_->seq_decoded_samples +=
                            impl_->convert_frame_append(impl_->frame.get(), ch, seq_residual_, &rep);
                        if (rep > 0u) nonfinite_samples_.fetch_add(rep, std::memory_order_relaxed);
                        av_frame_unref(impl_->frame.get());
                    }
                }
            }
            av_packet_unref(impl_->packet.get());
            if (is_active_stream) {
                if (seq_residual_[0].size() > before_sz) {
                    empty_packets = 0;
                } else if (++empty_packets >= kMaxConsecutiveEmptyPackets) {
                    // Guard against malformed streams that spin endlessly on corrupt active-stream packets.
                    impl_->seq_eof = true;
                    total_samples_.store(std::max<int64_t>(1, impl_->seq_decoded_samples), std::memory_order_release);
                    break;
                }
            }
        }

        const size_t avail = seq_residual_[0].size();
        if (avail == 0) {
            break;
        }

        const uint32_t take = static_cast<uint32_t>(std::min<size_t>(avail, chunk_sz));
        auto chunk = std::make_shared<PcmChunk>();
        chunk->chunk_index = next_seq_chunk_;
        chunk->start_sample = static_cast<int64_t>(next_seq_chunk_) * static_cast<int64_t>(chunk_sz);
        chunk->sample_count = take;
        chunk->channels = ch;
        chunk->planes.resize(ch);

        for (uint32_t c = 0; c < ch; ++c) {
            chunk->planes[c].assign(seq_residual_[c].begin(), seq_residual_[c].begin() + take);
            seq_residual_[c].erase(seq_residual_[c].begin(), seq_residual_[c].begin() + take);
        }

        {
            std::lock_guard<std::mutex> clock(cache_mutex_);
            insert_chunk_locked(std::move(chunk));
        }
        ++next_seq_chunk_;
    }

    return true;
}

std::shared_ptr<const PcmChunk> AudioDecoder::get_or_decode_chunk(uint64_t chunk_index) {
    {
        std::lock_guard<std::mutex> clock(cache_mutex_);
        auto it = lru_map_.find(chunk_index);
        if (it != lru_map_.end()) {
            lru_list_.splice(lru_list_.begin(), lru_list_, it->second);
            return it->second->second;
        }
    }

    // For multi-hour recordings (> 512 MB PCM), jump directly via the persistent seek decoder whenever
    // the requested chunk is far ahead or metrics_thread is busy on decode_mutex_.
    // For normal songs fitting in the 512 MB PCM cache, share the single sequential decode pass so we
    // never open a second FFmpeg decoder and decode the whole song twice on cold load!
    bool use_seek = false;
    const bool large_file = exceeds_pcm_cache();
    {
        std::unique_lock<std::mutex> dlock(decode_mutex_, std::defer_lock);
        const bool locked = large_file ? dlock.try_lock() : (dlock.lock(), true);
        if (locked) {
            {
                std::lock_guard<std::mutex> clock(cache_mutex_);
                auto it = lru_map_.find(chunk_index);
                if (it != lru_map_.end()) {
                    lru_list_.splice(lru_list_.begin(), lru_list_, it->second);
                    return it->second->second;
                }
            }
            if (!impl_->seq_eof && chunk_index >= next_seq_chunk_ &&
                (!large_file || chunk_index <= next_seq_chunk_ + 2u)) {
                decode_sequential_until(chunk_index);
                std::lock_guard<std::mutex> clock(cache_mutex_);
                auto it = lru_map_.find(chunk_index);
                return (it != lru_map_.end()) ? it->second->second : nullptr;
            }
            if (chunk_index < next_seq_chunk_ || !impl_->seq_eof) {
                use_seek = true;
            }
        } else {
            // Sequential metrics decode is active on a huge file; use the independent persistent seek decoder!
            use_seek = true;
        }
    }

    if (use_seek) {
        return decode_chunk_by_seek(chunk_index);
    }

    return nullptr;
}

void AudioDecoder::read_mono(
    int64_t start_sample,
    size_t count,
    ChannelMode mode,
    uint32_t channel_index,
    std::vector<float>& out) {
    out.assign(count, 0.0f);
    const uint32_t chunk_sz = chunk_samples_.load(std::memory_order_acquire);
    if (count == 0 || chunk_sz == 0 || channels() == 0) return;

    const int64_t req_end = start_sample + static_cast<int64_t>(count);
    if (req_end <= 0) return;

    const int64_t clamped_start = std::max<int64_t>(0, start_sample);
    const uint64_t first_chunk = static_cast<uint64_t>(clamped_start / static_cast<int64_t>(chunk_sz));
    const uint64_t last_chunk = static_cast<uint64_t>((req_end - 1) / static_cast<int64_t>(chunk_sz));

    // Fast direct sparse seek on huge multi-hour files (> 512 MB PCM) when requesting a short window
    // whose chunks are not cached: avoids decoding full 10-second chunks or thrashing the LRU cache!
    if (count <= 65536u && exceeds_pcm_cache()) {
        bool all_cached = true;
        {
            std::lock_guard<std::mutex> clock(cache_mutex_);
            for (uint64_t ci = first_chunk; ci <= last_chunk; ++ci) {
                if (lru_map_.find(ci) == lru_map_.end()) {
                    all_cached = false;
                    break;
                }
            }
        }
        if (!all_cached) {
            if (decode_window_by_seek(start_sample, count, mode, channel_index, out)) {
                return;
            }
        }
    }

    constexpr float kHalf = 0.5f;

    for (uint64_t ci = first_chunk; ci <= last_chunk; ++ci) {
        auto chunk = get_or_decode_chunk(ci);
        if (!chunk || chunk->sample_count == 0 || chunk->planes.empty()) break;

        const uint32_t num_ch = static_cast<uint32_t>(chunk->planes.size());
        const int64_t valid_count = std::min<int64_t>(
            static_cast<int64_t>(chunk->sample_count),
            static_cast<int64_t>(chunk->planes[0].size()));
        if (valid_count <= 0) break;

        const int64_t chunk_start = chunk->start_sample;
        const int64_t chunk_end = chunk_start + valid_count;

        const int64_t overlap_start = std::max(start_sample, chunk_start);
        const int64_t overlap_end = std::min(req_end, chunk_end);
        if (overlap_end <= overlap_start) continue;

        const size_t src_off = static_cast<size_t>(overlap_start - chunk_start);
        const size_t dst_off = static_cast<size_t>(overlap_start - start_sample);
        const size_t n = static_cast<size_t>(overlap_end - overlap_start);

        if (num_ch == 1u) {
            const float* p0 = chunk->planes[0].data() + src_off;
            if (mode == ChannelMode::Side) {
                // Mono has zero side component
                continue;
            }
            std::memcpy(out.data() + dst_off, p0, n * sizeof(float));
        } else {
            switch (mode) {
                case ChannelMode::Left: {
                    std::memcpy(out.data() + dst_off, chunk->planes[0].data() + src_off, n * sizeof(float));
                    break;
                }
                case ChannelMode::Right: {
                    const uint32_t rc = std::min(1u, num_ch - 1u);
                    std::memcpy(out.data() + dst_off, chunk->planes[rc].data() + src_off, n * sizeof(float));
                    break;
                }
                case ChannelMode::Mid: {
                    const float* l = chunk->planes[0].data() + src_off;
                    const float* r = chunk->planes[1].data() + src_off;
                    float* dst = out.data() + dst_off;
                    for (size_t i = 0; i < n; ++i) {
                        dst[i] = (l[i] + r[i]) * kHalf;
                    }
                    break;
                }
                case ChannelMode::Side: {
                    const float* l = chunk->planes[0].data() + src_off;
                    const float* r = chunk->planes[1].data() + src_off;
                    float* dst = out.data() + dst_off;
                    for (size_t i = 0; i < n; ++i) {
                        dst[i] = (l[i] - r[i]) * kHalf;
                    }
                    break;
                }
                case ChannelMode::ChannelIndex: {
                    const uint32_t c = std::min(channel_index, num_ch - 1u);
                    std::memcpy(out.data() + dst_off, chunk->planes[c].data() + src_off, n * sizeof(float));
                    break;
                }
                case ChannelMode::MonoMix:
                default: {
                    const float scale = 1.0f / static_cast<float>(num_ch);
                    float* dst = out.data() + dst_off;
                    for (size_t i = 0; i < n; ++i) {
                        float sum = 0.0f;
                        for (uint32_t c = 0; c < num_ch; ++c) {
                            sum += chunk->planes[c][src_off + i];
                        }
                        dst[i] = sum * scale;
                    }
                    break;
                }
            }
        }
    }
}

size_t AudioDecoder::read_stereo_interleaved(int64_t start_sample, size_t count, float* out_interleaved) {
    const uint32_t chunk_sz = chunk_samples_.load(std::memory_order_acquire);
    if (count == 0 || chunk_sz == 0 || channels() == 0 || out_interleaved == nullptr) {
        return 0;
    }
    std::memset(out_interleaved, 0, count * 2 * sizeof(float));

    const int64_t req_end = start_sample + static_cast<int64_t>(count);
    if (req_end <= 0) return 0;

    const int64_t clamped_start = std::max<int64_t>(0, start_sample);
    const uint64_t first_chunk = static_cast<uint64_t>(clamped_start / static_cast<int64_t>(chunk_sz));
    const uint64_t last_chunk = static_cast<uint64_t>((req_end - 1) / static_cast<int64_t>(chunk_sz));

    size_t max_written = 0;
    for (uint64_t ci = first_chunk; ci <= last_chunk; ++ci) {
        auto chunk = get_or_decode_chunk(ci);
        if (!chunk || chunk->sample_count == 0 || chunk->planes.empty()) break;

        const size_t num_ch = chunk->planes.size();
        const int64_t valid_count = std::min<int64_t>(
            static_cast<int64_t>(chunk->sample_count),
            static_cast<int64_t>(chunk->planes[0].size()));
        if (valid_count <= 0) break;

        const int64_t chunk_start = chunk->start_sample;
        const int64_t chunk_end = chunk_start + valid_count;

        const int64_t overlap_start = std::max(start_sample, chunk_start);
        const int64_t overlap_end = std::min(req_end, chunk_end);
        if (overlap_end <= overlap_start) continue;

        const size_t src_off = static_cast<size_t>(overlap_start - chunk_start);
        const size_t dst_off = static_cast<size_t>(overlap_start - start_sample);
        const size_t n = static_cast<size_t>(overlap_end - overlap_start);

        const float* l = chunk->planes[0].data() + src_off;
        const float* r = (num_ch > 1u ? chunk->planes[1].data() : chunk->planes[0].data()) + src_off;

        for (size_t i = 0; i < n; ++i) {
            out_interleaved[(dst_off + i) * 2 + 0] = l[i];
            out_interleaved[(dst_off + i) * 2 + 1] = r[i];
        }
        max_written = std::max(max_written, dst_off + n);
    }
    return max_written;
}

bool AudioDecoder::visit_all_chunks(
    const std::function<bool(const std::vector<std::vector<float>>& planes, uint32_t count)>& visitor,
    const std::function<void(double decoded_ratio)>& progress_cb) {
    if (chunk_samples_.load(std::memory_order_acquire) == 0 || channels() == 0) return false;

    const int64_t est_total = std::max<int64_t>(1, total_samples());
    uint64_t ci = 0;
    int64_t processed = 0;
    while (true) {
        auto chunk = get_or_decode_chunk(ci);
        if (!chunk || chunk->sample_count == 0) break;

        if (!visitor(chunk->planes, chunk->sample_count)) {
            return false;  // cancelled
        }
        processed += chunk->sample_count;
        if (progress_cb) {
            const double ratio = std::clamp(
                static_cast<double>(processed) / static_cast<double>(std::max<int64_t>(est_total, processed)),
                0.0, 1.0);
            progress_cb(ratio);
        }
        ++ci;
    }
    if (progress_cb) {
        progress_cb(1.0);
    }
    return true;
}

}  // namespace tonemap
