#include "decoder_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace tonemap {

using decoder_detail::CodecContextPtr;
using decoder_detail::FormatContextPtr;
using decoder_detail::FramePtr;
using decoder_detail::PacketPtr;
using decoder_detail::SwrContextPtr;
using decoder_detail::is_float_sample_fmt;
using decoder_detail::resolve_frame_sample_pos;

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
                current_sample = resolve_frame_sample_pos(frame, pkt_pts, stream_start_ts, tb, sr, target_start);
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
                current_sample = resolve_frame_sample_pos(frame, pkt_pts, stream_start_ts, tb, sr, clamped_start);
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
                current_sample = resolve_frame_sample_pos(frame.get(), pkt_pts, stream_start_ts, tb, iso_sr, target_start);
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

}  // namespace tonemap
