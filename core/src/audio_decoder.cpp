#include "tonemap/audio_decoder.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libswresample/swresample.h>
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

namespace tonemap {

namespace {

struct FormatContextDeleter {
    void operator()(AVFormatContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avformat_close_input(&ctx);
        }
    }
};

struct CodecContextDeleter {
    void operator()(AVCodecContext* ctx) const noexcept {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

struct FrameDeleter {
    void operator()(AVFrame* frame) const noexcept {
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
    }
};

struct PacketDeleter {
    void operator()(AVPacket* pkt) const noexcept {
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
    }
};

struct SwrContextDeleter {
    void operator()(SwrContext* swr) const noexcept {
        if (swr != nullptr) {
            swr_free(&swr);
        }
    }
};

using FormatContextPtr = std::unique_ptr<AVFormatContext, FormatContextDeleter>;
using CodecContextPtr = std::unique_ptr<AVCodecContext, CodecContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;
using SwrContextPtr = std::unique_ptr<SwrContext, SwrContextDeleter>;

std::string av_err_string(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

std::string get_dict_tag(const AVDictionary* dict, const char* key) {
    if (dict == nullptr) return {};
    const AVDictionaryEntry* e = av_dict_get(dict, key, nullptr, AV_DICT_IGNORE_SUFFIX);
    return (e != nullptr && e->value != nullptr) ? std::string(e->value) : std::string{};
}

uint32_t infer_bit_depth(const AVCodecParameters* par) noexcept {
    if (par == nullptr) return 0;
    if (par->bits_per_raw_sample > 0) {
        return static_cast<uint32_t>(par->bits_per_raw_sample);
    }
    if (par->bits_per_coded_sample > 0) {
        return static_cast<uint32_t>(par->bits_per_coded_sample);
    }
    const int bps = av_get_bits_per_sample(par->codec_id);
    return bps > 0 ? static_cast<uint32_t>(bps) : 0u;
}

bool is_float_sample_fmt(AVSampleFormat fmt) noexcept {
    return fmt == AV_SAMPLE_FMT_FLT || fmt == AV_SAMPLE_FMT_FLTP ||
           fmt == AV_SAMPLE_FMT_DBL || fmt == AV_SAMPLE_FMT_DBLP;
}

bool is_float_pcm_codec(AVCodecID cid, AVSampleFormat sample_fmt) noexcept {
    switch (cid) {
        case AV_CODEC_ID_PCM_F16LE:
        case AV_CODEC_ID_PCM_F24LE:
        case AV_CODEC_ID_PCM_F32BE:
        case AV_CODEC_ID_PCM_F32LE:
        case AV_CODEC_ID_PCM_F64BE:
        case AV_CODEC_ID_PCM_F64LE:
            return true;
        case AV_CODEC_ID_WAVPACK:
            return is_float_sample_fmt(sample_fmt);
        default:
            return false;
    }
}

}  // namespace

struct AudioDecoder::Impl {
    std::string path;
    FormatContextPtr fmt_ctx;
    CodecContextPtr codec_ctx;
    SwrContextPtr swr_ctx;
    FramePtr frame;
    PacketPtr packet;
    int active_stream_index = -1;
    bool seq_eof = false;
    int64_t seq_decoded_samples = 0;
    bool seq_sanitize_float = false;
    std::vector<float> seq_last_valid;

    // Persistent random-access seek decoder (guarded by seek_mutex_) so coarse overview tiles
    // on multi-hour recordings never re-open/re-probe the file or block on sequential metrics decode.
    FormatContextPtr seek_fmt_ctx;
    CodecContextPtr seek_codec_ctx;
    SwrContextPtr seek_swr_ctx;
    FramePtr seek_frame;
    PacketPtr seek_packet;
    int seek_stream_index = -1;
    int64_t seek_cursor_sample = -1;
    bool seek_is_pcm_like = false;
    bool seek_sanitize_float = false;
    std::vector<float> seek_last_valid;

    void reset_seek_context() noexcept {
        seek_packet.reset();
        seek_frame.reset();
        seek_swr_ctx.reset();
        seek_codec_ctx.reset();
        seek_fmt_ctx.reset();
        seek_stream_index = -1;
        seek_cursor_sample = -1;
        seek_is_pcm_like = false;
        seek_sanitize_float = false;
        seek_last_valid.clear();
    }

    bool ensure_seek_context(uint32_t expected_sr, uint32_t expected_ch) {
        if (seek_fmt_ctx && seek_codec_ctx && seek_swr_ctx && seek_stream_index == active_stream_index) {
            return true;
        }
        reset_seek_context();
        if (path.empty() || active_stream_index < 0) return false;

        AVFormatContext* raw_fmt = nullptr;
        if (avformat_open_input(&raw_fmt, path.c_str(), nullptr, nullptr) < 0 || raw_fmt == nullptr) {
            return false;
        }
        FormatContextPtr fmt(raw_fmt);
        if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
            return false;
        }
        if (static_cast<unsigned>(active_stream_index) >= fmt->nb_streams) {
            return false;
        }

        AVStream* st = fmt->streams[active_stream_index];
        const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec) return false;

        CodecContextPtr cctx(avcodec_alloc_context3(dec));
        if (!cctx || avcodec_parameters_to_context(cctx.get(), st->codecpar) < 0 ||
            avcodec_open2(cctx.get(), dec, nullptr) < 0) {
            return false;
        }

        AVChannelLayout in_layout{};
        if (cctx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&in_layout, &cctx->ch_layout);
        } else {
            av_channel_layout_default(&in_layout, static_cast<int>(expected_ch));
        }
        SwrContext* raw_swr = nullptr;
        const int rc = swr_alloc_set_opts2(
            &raw_swr,
            &in_layout, AV_SAMPLE_FMT_FLTP, static_cast<int>(expected_sr),
            &in_layout, cctx->sample_fmt, cctx->sample_rate,
            0, nullptr);
        av_channel_layout_uninit(&in_layout);
        if (rc < 0 || !raw_swr) return false;
        SwrContextPtr swr(raw_swr);
        if (swr_init(swr.get()) < 0) return false;

        const AVCodecID cid = st->codecpar->codec_id;
        seek_is_pcm_like = (cid >= AV_CODEC_ID_FIRST_AUDIO && cid < AV_CODEC_ID_ADPCM_IMA_QT) ||
            cid == AV_CODEC_ID_FLAC || cid == AV_CODEC_ID_ALAC || cid == AV_CODEC_ID_WAVPACK;
        seek_sanitize_float = is_float_sample_fmt(cctx->sample_fmt);
        seek_last_valid.assign(expected_ch, 0.0f);
        seek_fmt_ctx = std::move(fmt);
        seek_codec_ctx = std::move(cctx);
        seek_swr_ctx = std::move(swr);
        seek_frame.reset(av_frame_alloc());
        seek_packet.reset(av_packet_alloc());
        seek_stream_index = active_stream_index;
        seek_cursor_sample = -1;
        return true;
    }

    struct PreparedStream {
        int stream_index = -1;
        CodecContextPtr codec_ctx;
        SwrContextPtr swr_ctx;
        FramePtr frame;
        PacketPtr packet;
        uint32_t sample_rate = 0;
        uint32_t channels = 0;
        bool sanitize_float = false;
    };

    bool prepare_stream(int stream_idx, PreparedStream& out, std::string* err) const {
        if (!fmt_ctx || stream_idx < 0 || static_cast<unsigned>(stream_idx) >= fmt_ctx->nb_streams) {
            if (err) *err = "Invalid audio stream index";
            return false;
        }

        AVStream* stream = fmt_ctx->streams[stream_idx];
        if (stream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
            if (err) *err = "Selected stream is not an audio stream";
            return false;
        }
        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            if (err) *err = "Unsupported audio codec";
            return false;
        }

        CodecContextPtr ctx(avcodec_alloc_context3(decoder));
        if (!ctx) {
            if (err) *err = "Failed to allocate AVCodecContext";
            return false;
        }

        int rc = avcodec_parameters_to_context(ctx.get(), stream->codecpar);
        if (rc < 0) {
            if (err) *err = "avcodec_parameters_to_context failed: " + av_err_string(rc);
            return false;
        }

        ctx->thread_count = 0;  // let FFmpeg decide
        rc = avcodec_open2(ctx.get(), decoder, nullptr);
        if (rc < 0) {
            if (err) *err = "avcodec_open2 failed: " + av_err_string(rc);
            return false;
        }

        const int nb_ch = ctx->ch_layout.nb_channels > 0 ? ctx->ch_layout.nb_channels : 1;
        if (ctx->sample_rate <= 0 || ctx->sample_rate > 2822400) {
            if (err) *err = "Invalid or unsupported sample rate: " + std::to_string(ctx->sample_rate);
            return false;
        }
        if (nb_ch <= 0 || nb_ch > 64) {
            if (err) *err = "Invalid or unsupported channel count: " + std::to_string(nb_ch);
            return false;
        }
        if (ctx->sample_fmt == AV_SAMPLE_FMT_NONE) {
            if (err) *err = "Unsupported or unknown audio sample format";
            return false;
        }

        AVChannelLayout in_layout{};
        if (ctx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&in_layout, &ctx->ch_layout);
        } else {
            av_channel_layout_default(&in_layout, nb_ch);
        }

        AVChannelLayout out_layout{};
        av_channel_layout_copy(&out_layout, &in_layout);

        SwrContext* raw_swr = nullptr;
        rc = swr_alloc_set_opts2(
            &raw_swr,
            &out_layout,
            AV_SAMPLE_FMT_FLTP,
            ctx->sample_rate,
            &in_layout,
            ctx->sample_fmt,
            ctx->sample_rate,
            0,
            nullptr);
        av_channel_layout_uninit(&in_layout);
        av_channel_layout_uninit(&out_layout);

        if (rc < 0 || raw_swr == nullptr) {
            if (err) *err = "swr_alloc_set_opts2 failed: " + av_err_string(rc);
            return false;
        }

        SwrContextPtr swr(raw_swr);
        rc = swr_init(swr.get());
        if (rc < 0) {
            if (err) *err = "swr_init failed: " + av_err_string(rc);
            return false;
        }

        FramePtr new_frame(av_frame_alloc());
        PacketPtr new_packet(av_packet_alloc());
        if (!new_frame || !new_packet) {
            if (err) *err = "Failed to allocate AVFrame/AVPacket";
            return false;
        }

        out.stream_index = stream_idx;
        out.sample_rate = static_cast<uint32_t>(ctx->sample_rate);
        out.channels = static_cast<uint32_t>(nb_ch);
        out.sanitize_float = is_float_sample_fmt(ctx->sample_fmt);
        out.codec_ctx = std::move(ctx);
        out.swr_ctx = std::move(swr);
        out.frame = std::move(new_frame);
        out.packet = std::move(new_packet);
        return true;
    }

    void commit_stream(PreparedStream&& prep) noexcept {
        codec_ctx = std::move(prep.codec_ctx);
        swr_ctx = std::move(prep.swr_ctx);
        frame = std::move(prep.frame);
        packet = std::move(prep.packet);
        active_stream_index = prep.stream_index;
        seq_eof = false;
        seq_decoded_samples = 0;
        seq_sanitize_float = prep.sanitize_float;
        seq_last_valid.assign(static_cast<size_t>(prep.channels), 0.0f);

        // Seek back to start for clean sequential decoding
        av_seek_frame(fmt_ctx.get(), active_stream_index, 0, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(codec_ctx.get());
    }

    /// Validates an AVFrame before swr_convert so malformed/corrupt streams that switch
    /// sample format, channel count, or emit null planes mid-stream never crash libswresample.
    static bool is_frame_compatible(
        const AVFrame* f,
        const AVCodecContext* cctx,
        uint32_t expected_ch) noexcept {
        if (!f || !cctx || f->nb_samples <= 0 || f->nb_samples > 1048576) return false;
        if (!f->extended_data) return false;
        const int f_ch = f->ch_layout.nb_channels;
        if (f_ch > 0 && static_cast<uint32_t>(f_ch) != expected_ch) return false;
        if (f->format != AV_SAMPLE_FMT_NONE && f->format != static_cast<int>(cctx->sample_fmt)) return false;
        if (f->sample_rate > 0 && cctx->sample_rate > 0 && f->sample_rate != cctx->sample_rate) return false;
        if (av_sample_fmt_is_planar(cctx->sample_fmt)) {
            for (uint32_t c = 0; c < expected_ch; ++c) {
                if (f->extended_data[c] == nullptr) return false;
            }
        } else if (f->extended_data[0] == nullptr) {
            return false;
        }
        return true;
    }

    /// Converts an AVFrame to planar float32, repairs any NaN/±Inf samples via neighbor
    /// interpolation, and appends to `dst_planes`.
    int convert_frame_append(
        AVFrame* f,
        uint32_t nb_ch,
        std::vector<std::vector<float>>& dst_planes,
        uint64_t* repaired_out = nullptr) {
        if (!is_frame_compatible(f, codec_ctx.get(), nb_ch)) return 0;
        if (dst_planes.size() < nb_ch) return 0;
        const int out_samples = swr_get_out_samples(swr_ctx.get(), f->nb_samples);
        if (out_samples <= 0 || out_samples > 2097152) return 0;

        std::vector<std::vector<float>> tmp(nb_ch, std::vector<float>(static_cast<size_t>(out_samples)));
        std::vector<uint8_t*> out_ptrs(nb_ch);
        for (uint32_t c = 0; c < nb_ch; ++c) {
            out_ptrs[c] = reinterpret_cast<uint8_t*>(tmp[c].data());
        }

        const int converted = swr_convert(
            swr_ctx.get(),
            out_ptrs.data(),
            out_samples,
            const_cast<const uint8_t**>(f->extended_data),
            f->nb_samples);
        if (converted <= 0) return 0;

        if (seq_sanitize_float) {
            if (seq_last_valid.size() < nb_ch) seq_last_valid.resize(nb_ch, 0.0f);
            uint64_t rep = 0u;
            for (uint32_t c = 0; c < nb_ch; ++c) {
                rep += sanitize_float_samples(tmp[c].data(), static_cast<size_t>(converted), seq_last_valid[c]);
            }
            if (repaired_out && rep > 0u) *repaired_out += rep;
        }

        for (uint32_t c = 0; c < nb_ch; ++c) {
            dst_planes[c].insert(dst_planes[c].end(), tmp[c].begin(), tmp[c].begin() + converted);
        }
        return converted;
    }
};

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

std::shared_ptr<const PcmChunk> AudioDecoder::decode_chunk_by_seek(uint64_t chunk_index) {
    std::lock_guard<std::mutex> slock(seek_mutex_);
    const uint32_t sr = sample_rate_.load(std::memory_order_acquire);
    const uint32_t ch = channels_.load(std::memory_order_acquire);
    const uint32_t chunk_sz = chunk_samples_.load(std::memory_order_acquire);
    if (sr == 0 || ch == 0 || chunk_sz == 0) {
        return nullptr;
    }
    if (!impl_->ensure_seek_context(sr, ch)) {
        return nullptr;
    }

    AVFormatContext* fmt = impl_->seek_fmt_ctx.get();
    AVCodecContext* cctx = impl_->seek_codec_ctx.get();
    SwrContext* swr = impl_->seek_swr_ctx.get();
    AVStream* st = fmt->streams[impl_->seek_stream_index];
    AVFrame* frame = impl_->seek_frame.get();
    AVPacket* pkt = impl_->seek_packet.get();

    const int64_t target_start = static_cast<int64_t>(chunk_index) * static_cast<int64_t>(chunk_sz);
    const int64_t target_end = target_start + static_cast<int64_t>(chunk_sz);
    const double tb = av_q2d(st->time_base);
    const int64_t stream_start_ts = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;

    // Seek only when the persistent decoder cursor is not already right at target_start
    const bool need_seek = (impl_->seek_cursor_sample < 0) ||
        (impl_->seek_cursor_sample > target_start) ||
        (target_start - impl_->seek_cursor_sample > static_cast<int64_t>(sr));
    if (need_seek) {
        const double preroll_sec = impl_->seek_is_pcm_like ? 0.02 : 0.35;
        const double seek_sec = std::max(0.0, static_cast<double>(target_start) / static_cast<double>(sr) - preroll_sec);
        if (tb > 0.0) {
            const int64_t seek_ts = stream_start_ts + static_cast<int64_t>(seek_sec / tb);
            av_seek_frame(fmt, impl_->seek_stream_index, seek_ts, AVSEEK_FLAG_BACKWARD);
        }
        avcodec_flush_buffers(cctx);
        (void)swr_convert(swr, nullptr, 0, nullptr, 0);
        impl_->seek_cursor_sample = -1;
        std::fill(impl_->seek_last_valid.begin(), impl_->seek_last_valid.end(), 0.0f);
    }

    auto chunk = std::make_shared<PcmChunk>();
    chunk->chunk_index = chunk_index;
    chunk->start_sample = target_start;
    chunk->channels = ch;
    chunk->planes.assign(ch, std::vector<float>(chunk_sz, 0.0f));
    uint32_t filled = 0;

    int64_t current_sample = impl_->seek_cursor_sample;
    bool done = false;

    auto write_converted = [&](std::vector<std::vector<float>>& tmp, int conv) {
        if (conv <= 0) return;
        if (impl_->seek_sanitize_float) {
            if (impl_->seek_last_valid.size() < ch) {
                impl_->seek_last_valid.resize(ch, 0.0f);
            }
            uint64_t rep = 0u;
            for (uint32_t c = 0; c < ch; ++c) {
                rep += sanitize_float_samples(
                    tmp[c].data(), static_cast<size_t>(conv), impl_->seek_last_valid[c]);
            }
            if (rep > 0u) {
                nonfinite_samples_.fetch_add(rep, std::memory_order_relaxed);
            }
        }
        const int64_t frame_end = current_sample + conv;
        const int64_t copy_start = std::max(current_sample, target_start);
        const int64_t copy_end = std::min(frame_end, target_end);
        if (copy_end > copy_start) {
            const size_t src_off = static_cast<size_t>(copy_start - current_sample);
            const size_t dst_off = static_cast<size_t>(copy_start - target_start);
            const size_t n = static_cast<size_t>(copy_end - copy_start);
            for (uint32_t c = 0; c < ch; ++c) {
                std::memcpy(chunk->planes[c].data() + dst_off, tmp[c].data() + src_off, n * sizeof(float));
            }
            filled = std::max(filled, static_cast<uint32_t>(dst_off + n));
        }
        current_sample = frame_end;
        if (current_sample >= target_end) {
            done = true;
        }
    };

    auto drain_frames = [&](int64_t pkt_pts) {
        while (avcodec_receive_frame(cctx, frame) == 0) {
            if (current_sample < 0) {
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(frame->best_effort_timestamp - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
                } else if (pkt_pts != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(pkt_pts - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
                } else {
                    current_sample = target_start;
                }
            }

            if (!Impl::is_frame_compatible(frame, cctx, ch)) {
                av_frame_unref(frame);
                continue;
            }
            const int out_s = swr_get_out_samples(swr, frame->nb_samples);
            if (out_s > 0 && out_s <= 2097152) {
                std::vector<std::vector<float>> tmp(ch, std::vector<float>(static_cast<size_t>(out_s)));
                std::vector<uint8_t*> ptrs(ch);
                for (uint32_t c = 0; c < ch; ++c) {
                    ptrs[c] = reinterpret_cast<uint8_t*>(tmp[c].data());
                }
                const int conv = swr_convert(
                    swr, ptrs.data(), out_s,
                    const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
                write_converted(tmp, conv);
            }
            av_frame_unref(frame);
            if (done) break;
        }
    };

    while (!done && av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == impl_->seek_stream_index) {
            const int64_t pkt_pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
            if (avcodec_send_packet(cctx, pkt) == 0) {
                drain_frames(pkt_pts);
            }
        }
        av_packet_unref(pkt);
    }

    // Flush trailing buffered codec and swresample frames on EOF so compressed streams
    // (MP3/AAC/Opus/FLAC) do not drop their final samples.
    bool flushed_eof = false;
    if (!done) {
        flushed_eof = true;
        if (avcodec_send_packet(cctx, nullptr) == 0) {
            drain_frames(AV_NOPTS_VALUE);
        }
        const int64_t delayed = swr_get_delay(swr, static_cast<int64_t>(sr));
        if (!done && delayed > 0 && current_sample >= 0) {
            const int out_s = static_cast<int>(std::min<int64_t>(delayed + 64, 16384));
            std::vector<std::vector<float>> tmp(ch, std::vector<float>(static_cast<size_t>(out_s)));
            std::vector<uint8_t*> ptrs(ch);
            for (uint32_t c = 0; c < ch; ++c) {
                ptrs[c] = reinterpret_cast<uint8_t*>(tmp[c].data());
            }
            const int conv = swr_convert(swr, ptrs.data(), out_s, nullptr, 0);
            write_converted(tmp, conv);
        }
        // Reset drained persistent codec context so subsequent seeks never hit AVERROR_EOF.
        avcodec_flush_buffers(cctx);
    }

    impl_->seek_cursor_sample = flushed_eof ? -1 : current_sample;
    chunk->sample_count = filled;
    for (uint32_t c = 0; c < ch; ++c) {
        chunk->planes[c].resize(filled);
    }

    if (filled > 0) {
        std::lock_guard<std::mutex> clock(cache_mutex_);
        insert_chunk_locked(chunk);
    }
    return chunk;
}

bool AudioDecoder::decode_window_by_seek(
    int64_t start_sample,
    size_t count,
    ChannelMode mode,
    uint32_t channel_index,
    std::vector<float>& out) {
    std::lock_guard<std::mutex> slock(seek_mutex_);
    const uint32_t sr = sample_rate_.load(std::memory_order_acquire);
    const uint32_t ch = channels_.load(std::memory_order_acquire);
    if (sr == 0 || ch == 0) {
        return false;
    }
    if (!impl_->ensure_seek_context(sr, ch)) {
        return false;
    }

    AVFormatContext* fmt = impl_->seek_fmt_ctx.get();
    AVCodecContext* cctx = impl_->seek_codec_ctx.get();
    SwrContext* swr = impl_->seek_swr_ctx.get();
    AVStream* st = fmt->streams[impl_->seek_stream_index];
    AVFrame* frame = impl_->seek_frame.get();
    AVPacket* pkt = impl_->seek_packet.get();

    const int64_t req_end = start_sample + static_cast<int64_t>(count);
    const int64_t clamped_start = std::max<int64_t>(0, start_sample);
    const double tb = av_q2d(st->time_base);
    const int64_t stream_start_ts = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;

    const bool need_seek = (impl_->seek_cursor_sample < 0) ||
        (impl_->seek_cursor_sample > clamped_start) ||
        (clamped_start - impl_->seek_cursor_sample > static_cast<int64_t>(sr / 2u));
    if (need_seek) {
        const double preroll_sec = impl_->seek_is_pcm_like ? 0.005 : 0.25;
        const double seek_sec = std::max(0.0, static_cast<double>(clamped_start) / static_cast<double>(sr) - preroll_sec);
        if (tb > 0.0) {
            const int64_t seek_ts = stream_start_ts + static_cast<int64_t>(seek_sec / tb);
            if (av_seek_frame(fmt, impl_->seek_stream_index, seek_ts, AVSEEK_FLAG_BACKWARD) < 0) {
                impl_->seek_cursor_sample = -1;
                return false;
            }
        }
        avcodec_flush_buffers(cctx);
        // Reset any buffered samples in SwrContext after a seek discontinuity.
        (void)swr_convert(swr, nullptr, 0, nullptr, 0);
        impl_->seek_cursor_sample = -1;
        std::fill(impl_->seek_last_valid.begin(), impl_->seek_last_valid.end(), 0.0f);
    }

    constexpr float kHalf = 0.5f;
    int64_t current_sample = impl_->seek_cursor_sample;
    size_t filled_samples = 0;
    bool done = false;

    auto write_converted = [&](std::vector<std::vector<float>>& tmp, int conv) {
        if (conv <= 0) return;
        if (impl_->seek_sanitize_float) {
            if (impl_->seek_last_valid.size() < ch) {
                impl_->seek_last_valid.resize(ch, 0.0f);
            }
            for (uint32_t c = 0; c < ch; ++c) {
                (void)sanitize_float_samples(
                    tmp[c].data(), static_cast<size_t>(conv), impl_->seek_last_valid[c]);
            }
        }
        const int64_t frame_end = current_sample + conv;
        const int64_t overlap_start = std::max(start_sample, current_sample);
        const int64_t overlap_end = std::min(req_end, frame_end);
        if (overlap_end > overlap_start) {
            const size_t src_off = static_cast<size_t>(overlap_start - current_sample);
            const size_t dst_off = static_cast<size_t>(overlap_start - start_sample);
            const size_t n = static_cast<size_t>(overlap_end - overlap_start);
            if (ch == 1) {
                if (mode != ChannelMode::Side) {
                    std::memcpy(out.data() + dst_off, tmp[0].data() + src_off, n * sizeof(float));
                }
            } else {
                switch (mode) {
                    case ChannelMode::Left:
                        std::memcpy(out.data() + dst_off, tmp[0].data() + src_off, n * sizeof(float));
                        break;
                    case ChannelMode::Right:
                        std::memcpy(out.data() + dst_off, tmp[std::min(1u, ch - 1u)].data() + src_off, n * sizeof(float));
                        break;
                    case ChannelMode::Mid:
                        for (size_t i = 0; i < n; ++i) {
                            out[dst_off + i] = (tmp[0][src_off + i] + tmp[1][src_off + i]) * kHalf;
                        }
                        break;
                    case ChannelMode::Side:
                        for (size_t i = 0; i < n; ++i) {
                            out[dst_off + i] = (tmp[0][src_off + i] - tmp[1][src_off + i]) * kHalf;
                        }
                        break;
                    case ChannelMode::ChannelIndex: {
                        const uint32_t ci = std::min(channel_index, ch - 1u);
                        std::memcpy(out.data() + dst_off, tmp[ci].data() + src_off, n * sizeof(float));
                        break;
                    }
                    case ChannelMode::MonoMix:
                    default: {
                        const float sc = 1.0f / static_cast<float>(ch);
                        for (size_t i = 0; i < n; ++i) {
                            float sum = 0.0f;
                            for (uint32_t c = 0; c < ch; ++c) sum += tmp[c][src_off + i];
                            out[dst_off + i] = sum * sc;
                        }
                        break;
                    }
                }
            }
            filled_samples += n;
        }
        current_sample = frame_end;
        if (current_sample >= req_end) {
            done = true;
        }
    };

    auto drain_frames = [&](int64_t pkt_pts) {
        while (avcodec_receive_frame(cctx, frame) == 0) {
            if (current_sample < 0) {
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(frame->best_effort_timestamp - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
                } else if (pkt_pts != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(pkt_pts - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
                } else {
                    current_sample = clamped_start;
                }
            }

            if (!Impl::is_frame_compatible(frame, cctx, ch)) {
                av_frame_unref(frame);
                continue;
            }
            const int out_s = swr_get_out_samples(swr, frame->nb_samples);
            if (out_s > 0 && out_s <= 2097152) {
                std::vector<std::vector<float>> tmp(ch, std::vector<float>(static_cast<size_t>(out_s)));
                std::vector<uint8_t*> ptrs(ch);
                for (uint32_t c = 0; c < ch; ++c) {
                    ptrs[c] = reinterpret_cast<uint8_t*>(tmp[c].data());
                }
                const int conv = swr_convert(
                    swr, ptrs.data(), out_s,
                    const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
                write_converted(tmp, conv);
            }
            av_frame_unref(frame);
            if (done) break;
        }
    };

    while (!done && av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == impl_->seek_stream_index) {
            const int64_t pkt_pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
            if (avcodec_send_packet(cctx, pkt) == 0) {
                drain_frames(pkt_pts);
            }
        }
        av_packet_unref(pkt);
    }

    // Flush delayed codec and swresample frames when reaching stream EOF before req_end.
    bool flushed_eof = false;
    if (!done) {
        flushed_eof = true;
        if (avcodec_send_packet(cctx, nullptr) == 0) {
            drain_frames(AV_NOPTS_VALUE);
        }
        const int64_t delayed = swr_get_delay(swr, static_cast<int64_t>(sr));
        if (!done && delayed > 0 && current_sample >= 0) {
            const int out_s = static_cast<int>(std::min<int64_t>(delayed + 64, 16384));
            std::vector<std::vector<float>> tmp(ch, std::vector<float>(static_cast<size_t>(out_s)));
            std::vector<uint8_t*> ptrs(ch);
            for (uint32_t c = 0; c < ch; ++c) {
                ptrs[c] = reinterpret_cast<uint8_t*>(tmp[c].data());
            }
            const int conv = swr_convert(swr, ptrs.data(), out_s, nullptr, 0);
            write_converted(tmp, conv);
        }
        avcodec_flush_buffers(cctx);
    }

    // Validate actual sample coverage: if sparse seek yielded zero samples or missed a large
    // portion of the expected in-bounds range (e.g. FLAC timestamp-seek failure near EOF),
    // report failure so read_mono() falls back to safe sequential/chunk decoding.
    const int64_t total_est = total_samples_.load(std::memory_order_acquire);
    const int64_t avail_end = (total_est > 0) ? std::min(req_end, total_est) : req_end;
    const size_t expected_samples = (avail_end > clamped_start)
        ? static_cast<size_t>(avail_end - clamped_start)
        : 0u;
    if (expected_samples > 0 &&
        (filled_samples == 0 ||
         (filled_samples < expected_samples &&
          (expected_samples - filled_samples) > std::max<size_t>(256u, expected_samples / 8u)))) {
        impl_->seek_cursor_sample = -1;
        out.assign(count, 0.0f);
        return false;
    }

    impl_->seek_cursor_sample = flushed_eof ? -1 : current_sample;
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

bool AudioDecoder::stream_stereo_range_isolated(
    int64_t start_sample,
    uint64_t num_frames,
    const std::atomic<bool>* cancel_flag,
    const std::function<bool(const float* interleaved, size_t frames)>& visitor) const {
    const uint32_t snap_sr = sample_rate_.load(std::memory_order_acquire);
    const uint32_t snap_ch = channels_.load(std::memory_order_acquire);
    if (num_frames == 0u || snap_sr == 0u || snap_ch == 0u || !impl_ || impl_->path.empty()) {
        return false;
    }
    const int stream_idx = static_cast<int>(active_stream_index_.load(std::memory_order_acquire));
    if (stream_idx < 0) return false;
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) return false;

    AVFormatContext* raw_fmt = nullptr;
    if (avformat_open_input(&raw_fmt, impl_->path.c_str(), nullptr, nullptr) < 0 || raw_fmt == nullptr) {
        return false;
    }
    FormatContextPtr fmt(raw_fmt);
    if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
        return false;
    }
    if (static_cast<unsigned>(stream_idx) >= fmt->nb_streams) {
        return false;
    }

    AVStream* st = fmt->streams[stream_idx];
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return false;

    CodecContextPtr cctx(avcodec_alloc_context3(dec));
    if (!cctx || avcodec_parameters_to_context(cctx.get(), st->codecpar) < 0 ||
        avcodec_open2(cctx.get(), dec, nullptr) < 0) {
        return false;
    }

    AVChannelLayout in_layout{};
    if (cctx->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&in_layout, &cctx->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, static_cast<int>(snap_ch));
    }
    const uint32_t iso_ch = static_cast<uint32_t>(std::max(0, in_layout.nb_channels));
    const uint32_t iso_sr = (cctx->sample_rate > 0) ? static_cast<uint32_t>(cctx->sample_rate) : snap_sr;
    if (iso_ch == 0u || iso_sr == 0u) {
        av_channel_layout_uninit(&in_layout);
        return false;
    }

    SwrContext* raw_swr = nullptr;
    const int rc = swr_alloc_set_opts2(
        &raw_swr,
        &in_layout, AV_SAMPLE_FMT_FLTP, static_cast<int>(iso_sr),
        &in_layout, cctx->sample_fmt, cctx->sample_rate,
        0, nullptr);
    av_channel_layout_uninit(&in_layout);
    if (rc < 0 || !raw_swr) return false;
    SwrContextPtr swr(raw_swr);
    if (swr_init(swr.get()) < 0) return false;

    FramePtr frame(av_frame_alloc());
    PacketPtr pkt(av_packet_alloc());
    if (!frame || !pkt) return false;

    const int64_t target_start = std::max<int64_t>(0, start_sample);
    const int64_t target_end = target_start + static_cast<int64_t>(num_frames);
    const double tb = av_q2d(st->time_base);
    const int64_t stream_start_ts = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : 0;

    if (target_start > 0 && tb > 0.0) {
        const bool pcm_like = (st->codecpar->codec_id >= AV_CODEC_ID_FIRST_AUDIO &&
            st->codecpar->codec_id < AV_CODEC_ID_ADPCM_IMA_QT);
        const double preroll_sec = pcm_like ? 0.02 : 0.35;
        const double seek_sec = std::max(
            0.0, static_cast<double>(target_start) / static_cast<double>(iso_sr) - preroll_sec);
        const int64_t seek_ts = stream_start_ts + static_cast<int64_t>(seek_sec / tb);
        av_seek_frame(fmt.get(), stream_idx, seek_ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(cctx.get());
    }

    constexpr size_t kEmitFrames = 65536u;
    std::vector<float> emit_buf;
    emit_buf.reserve(kEmitFrames * 2u);
    std::vector<std::vector<float>> tmp_planes(iso_ch);
    std::vector<uint8_t*> ptrs(iso_ch);
    const bool iso_sanitize_float = is_float_sample_fmt(cctx->sample_fmt);
    std::vector<float> iso_last_valid(iso_ch, 0.0f);

    int64_t current_sample = (target_start == 0) ? 0 : -1;
    bool cancelled = false;
    bool done = false;

    auto flush_emit = [&]() -> bool {
        if (emit_buf.empty()) return true;
        const size_t nf = emit_buf.size() / 2u;
        const bool keep_going = visitor(emit_buf.data(), nf);
        emit_buf.clear();
        return keep_going;
    };

    auto emit_converted = [&](int conv) {
        if (conv <= 0) return;
        if (iso_sanitize_float) {
            for (uint32_t c = 0; c < iso_ch; ++c) {
                (void)sanitize_float_samples(
                    tmp_planes[c].data(), static_cast<size_t>(conv), iso_last_valid[c]);
            }
        }
        const int64_t frame_end = current_sample + conv;
        const int64_t copy_start = std::max(current_sample, target_start);
        const int64_t copy_end = std::min(frame_end, target_end);
        if (copy_end > copy_start) {
            const size_t src_off = static_cast<size_t>(copy_start - current_sample);
            const size_t n = static_cast<size_t>(copy_end - copy_start);
            const float* l = tmp_planes[0].data() + src_off;
            const float* r = (iso_ch > 1u ? tmp_planes[1].data() : tmp_planes[0].data()) + src_off;
            size_t pos = 0u;
            while (pos < n) {
                const size_t avail_slots = kEmitFrames - (emit_buf.size() / 2u);
                const size_t take = std::min(avail_slots, n - pos);
                const size_t old_sz = emit_buf.size();
                emit_buf.resize(old_sz + take * 2u);
                float* dst = emit_buf.data() + old_sz;
                for (size_t i = 0; i < take; ++i) {
                    dst[i * 2u + 0u] = l[pos + i];
                    dst[i * 2u + 1u] = r[pos + i];
                }
                pos += take;
                if (emit_buf.size() / 2u >= kEmitFrames) {
                    if ((cancel_flag && cancel_flag->load(std::memory_order_acquire)) || !flush_emit()) {
                        cancelled = true;
                        break;
                    }
                }
            }
        }
        current_sample = frame_end;
        if (current_sample >= target_end) {
            done = true;
        }
    };

    auto drain_frames = [&](int64_t pkt_pts) {
        while (!done && !cancelled && avcodec_receive_frame(cctx.get(), frame.get()) == 0) {
            if (current_sample < 0) {
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(frame->best_effort_timestamp - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(
                        0, static_cast<int64_t>(std::llround(t * static_cast<double>(iso_sr))));
                } else if (pkt_pts != AV_NOPTS_VALUE && tb > 0.0) {
                    const double t = static_cast<double>(pkt_pts - stream_start_ts) * tb;
                    current_sample = std::max<int64_t>(
                        0, static_cast<int64_t>(std::llround(t * static_cast<double>(iso_sr))));
                } else {
                    current_sample = target_start;
                }
            }

            if (!Impl::is_frame_compatible(frame.get(), cctx.get(), iso_ch)) {
                av_frame_unref(frame.get());
                continue;
            }
            const int out_s = swr_get_out_samples(swr.get(), frame->nb_samples);
            if (out_s > 0 && out_s <= 2097152) {
                for (uint32_t c = 0; c < iso_ch; ++c) {
                    if (tmp_planes[c].size() < static_cast<size_t>(out_s)) {
                        tmp_planes[c].resize(static_cast<size_t>(out_s));
                    }
                    ptrs[c] = reinterpret_cast<uint8_t*>(tmp_planes[c].data());
                }
                const int conv = swr_convert(
                    swr.get(), ptrs.data(), out_s,
                    const_cast<const uint8_t**>(frame->extended_data), frame->nb_samples);
                emit_converted(conv);
            }
            av_frame_unref(frame.get());
        }
    };

    while (!done && !cancelled && av_read_frame(fmt.get(), pkt.get()) >= 0) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
            cancelled = true;
            av_packet_unref(pkt.get());
            break;
        }
        if (pkt->stream_index == stream_idx) {
            const int64_t pkt_pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
            if (avcodec_send_packet(cctx.get(), pkt.get()) == 0) {
                drain_frames(pkt_pts);
            }
        }
        av_packet_unref(pkt.get());
    }

    // Flush trailing buffered codec and swresample frames on EOF.
    if (!done && !cancelled) {
        if (avcodec_send_packet(cctx.get(), nullptr) == 0) {
            drain_frames(AV_NOPTS_VALUE);
        }
        const int64_t delayed = swr_get_delay(swr.get(), static_cast<int64_t>(iso_sr));
        if (!done && !cancelled && delayed > 0 && current_sample >= 0) {
            const int out_s = static_cast<int>(std::min<int64_t>(delayed + 64, 16384));
            for (uint32_t c = 0; c < iso_ch; ++c) {
                if (tmp_planes[c].size() < static_cast<size_t>(out_s)) {
                    tmp_planes[c].resize(static_cast<size_t>(out_s));
                }
                ptrs[c] = reinterpret_cast<uint8_t*>(tmp_planes[c].data());
            }
            const int conv = swr_convert(swr.get(), ptrs.data(), out_s, nullptr, 0);
            emit_converted(conv);
        }
    }

    if (!cancelled) {
        if (!flush_emit()) {
            cancelled = true;
        }
    }
    return !cancelled;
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
