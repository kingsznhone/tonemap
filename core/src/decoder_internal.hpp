#pragma once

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
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace tonemap {

namespace decoder_detail {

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

inline std::string av_err_string(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

inline std::string get_dict_tag(const AVDictionary* dict, const char* key) {
    if (dict == nullptr) return {};
    const AVDictionaryEntry* e = av_dict_get(dict, key, nullptr, AV_DICT_IGNORE_SUFFIX);
    return (e != nullptr && e->value != nullptr) ? std::string(e->value) : std::string{};
}

inline uint32_t infer_bit_depth(const AVCodecParameters* par) noexcept {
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

inline bool is_float_sample_fmt(AVSampleFormat fmt) noexcept {
    return fmt == AV_SAMPLE_FMT_FLT || fmt == AV_SAMPLE_FMT_FLTP ||
           fmt == AV_SAMPLE_FMT_DBL || fmt == AV_SAMPLE_FMT_DBLP;
}

inline bool is_float_pcm_codec(AVCodecID cid, AVSampleFormat sample_fmt) noexcept {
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

inline int64_t resolve_frame_sample_pos(
    const AVFrame* frame,
    int64_t pkt_pts,
    int64_t stream_start_ts,
    double tb,
    uint32_t sr,
    int64_t fallback_sample) noexcept {
    if (frame && frame->best_effort_timestamp != AV_NOPTS_VALUE && tb > 0.0) {
        const double t = static_cast<double>(frame->best_effort_timestamp - stream_start_ts) * tb;
        return std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
    }
    if (pkt_pts != AV_NOPTS_VALUE && tb > 0.0) {
        const double t = static_cast<double>(pkt_pts - stream_start_ts) * tb;
        return std::max<int64_t>(0, static_cast<int64_t>(std::llround(t * static_cast<double>(sr))));
    }
    return fallback_sample;
}

}  // namespace decoder_detail

struct AudioDecoder::Impl {
    std::string path;
    decoder_detail::FormatContextPtr fmt_ctx;
    decoder_detail::CodecContextPtr codec_ctx;
    decoder_detail::SwrContextPtr swr_ctx;
    decoder_detail::FramePtr frame;
    decoder_detail::PacketPtr packet;
    int active_stream_index = -1;
    bool seq_eof = false;
    int64_t seq_decoded_samples = 0;
    bool seq_sanitize_float = false;
    std::vector<float> seq_last_valid;

    // Persistent random-access seek decoder (guarded by seek_mutex_) so coarse overview tiles
    // on multi-hour recordings never re-open/re-probe the file or block on sequential metrics decode.
    decoder_detail::FormatContextPtr seek_fmt_ctx;
    decoder_detail::CodecContextPtr seek_codec_ctx;
    decoder_detail::SwrContextPtr seek_swr_ctx;
    decoder_detail::FramePtr seek_frame;
    decoder_detail::PacketPtr seek_packet;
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
        decoder_detail::FormatContextPtr fmt(raw_fmt);
        if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
            return false;
        }
        if (static_cast<unsigned>(active_stream_index) >= fmt->nb_streams) {
            return false;
        }

        AVStream* st = fmt->streams[active_stream_index];
        const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec) return false;

        decoder_detail::CodecContextPtr cctx(avcodec_alloc_context3(dec));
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
        decoder_detail::SwrContextPtr swr(raw_swr);
        if (swr_init(swr.get()) < 0) return false;

        const AVCodecID cid = st->codecpar->codec_id;
        seek_is_pcm_like = (cid >= AV_CODEC_ID_FIRST_AUDIO && cid < AV_CODEC_ID_ADPCM_IMA_QT) ||
            cid == AV_CODEC_ID_FLAC || cid == AV_CODEC_ID_ALAC || cid == AV_CODEC_ID_WAVPACK;
        seek_sanitize_float = decoder_detail::is_float_sample_fmt(cctx->sample_fmt);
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
        decoder_detail::CodecContextPtr codec_ctx;
        decoder_detail::SwrContextPtr swr_ctx;
        decoder_detail::FramePtr frame;
        decoder_detail::PacketPtr packet;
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

        decoder_detail::CodecContextPtr ctx(avcodec_alloc_context3(decoder));
        if (!ctx) {
            if (err) *err = "Failed to allocate AVCodecContext";
            return false;
        }

        int rc = avcodec_parameters_to_context(ctx.get(), stream->codecpar);
        if (rc < 0) {
            if (err) *err = "avcodec_parameters_to_context failed: " + decoder_detail::av_err_string(rc);
            return false;
        }

        ctx->thread_count = 0;  // let FFmpeg decide
        rc = avcodec_open2(ctx.get(), decoder, nullptr);
        if (rc < 0) {
            if (err) *err = "avcodec_open2 failed: " + decoder_detail::av_err_string(rc);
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
            if (err) *err = "swr_alloc_set_opts2 failed: " + decoder_detail::av_err_string(rc);
            return false;
        }

        decoder_detail::SwrContextPtr swr(raw_swr);
        rc = swr_init(swr.get());
        if (rc < 0) {
            if (err) *err = "swr_init failed: " + decoder_detail::av_err_string(rc);
            return false;
        }

        decoder_detail::FramePtr new_frame(av_frame_alloc());
        decoder_detail::PacketPtr new_packet(av_packet_alloc());
        if (!new_frame || !new_packet) {
            if (err) *err = "Failed to allocate AVFrame/AVPacket";
            return false;
        }

        out.stream_index = stream_idx;
        out.sample_rate = static_cast<uint32_t>(ctx->sample_rate);
        out.channels = static_cast<uint32_t>(nb_ch);
        out.sanitize_float = decoder_detail::is_float_sample_fmt(ctx->sample_fmt);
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

}  // namespace tonemap
