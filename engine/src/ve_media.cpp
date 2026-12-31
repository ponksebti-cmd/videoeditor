#include "ve_media.hpp"
#include "ve_api.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <lua.h>
#include <luajit.h>
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace ve {

ve_media_info MediaInfo::to_c() const {
    ve_media_info out{};
    snprintf(out.id, sizeof(out.id), "%s", id.c_str());
    snprintf(out.name, sizeof(out.name), "%s", name.c_str());
    snprintf(out.path, sizeof(out.path), "%s", path.c_str());
    snprintf(out.kind, sizeof(out.kind), "%s", kind.c_str());
    snprintf(out.codec, sizeof(out.codec), "%s", codec.c_str());
    out.duration = duration;
    out.width = width;
    out.height = height;
    out.fps = fps;
    out.sample_rate = sample_rate;
    out.channels = channels;
    out.has_video = has_video ? 1 : 0;
    out.has_audio = has_audio ? 1 : 0;
    return out;
}

std::string ffmpeg_version_string() {
    return std::to_string(LIBAVCODEC_VERSION_MAJOR) + "." +
           std::to_string(LIBAVCODEC_VERSION_MINOR) + "." +
           std::to_string(LIBAVCODEC_VERSION_MICRO);
}

std::string luajit_version_string() {
    return LUAJIT_VERSION;
}

static std::string codec_name(const AVCodecParameters *par) {
    const AVCodecDescriptor *d = avcodec_descriptor_get(par->codec_id);
    return d ? d->name : "unknown";
}

static double stream_duration(AVFormatContext *fmt, AVStream *st) {
    if (!st) return 0;
    if (st->duration != AV_NOPTS_VALUE && st->time_base.den > 0)
        return (double)st->duration * av_q2d(st->time_base);
    if (fmt->duration != AV_NOPTS_VALUE)
        return (double)fmt->duration / AV_TIME_BASE;
    return 0;
}

bool probe_file(const std::string &path, MediaInfo &out) {
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return false;
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        avformat_close_input(&fmt);
        return false;
    }
    out = MediaInfo{};
    out.path = path;
    out.name = fs::path(path).filename().string();
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        AVStream *st = fmt->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !out.has_video) {
            out.has_video = true;
            out.width = st->codecpar->width;
            out.height = st->codecpar->height;
            out.fps = st->avg_frame_rate.den ? av_q2d(st->avg_frame_rate) : 25.0;
            out.codec = codec_name(st->codecpar);
            out.duration = std::max(out.duration, stream_duration(fmt, st));
        } else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && !out.has_audio) {
            out.has_audio = true;
            out.sample_rate = st->codecpar->sample_rate;
            out.channels = st->codecpar->ch_layout.nb_channels;
            if (out.codec.empty()) out.codec = codec_name(st->codecpar);
            out.duration = std::max(out.duration, stream_duration(fmt, st));
        }
    }
    if (out.duration <= 0 && fmt->duration != AV_NOPTS_VALUE)
        out.duration = (double)fmt->duration / AV_TIME_BASE;
    if (out.has_audio && !out.has_video) out.kind = "audio";
    else if (out.has_video && (out.fps <= 1.0 || out.duration <= 0.05)) out.kind = "image";
    else out.kind = "video";
    avformat_close_input(&fmt);
    return true;
}

std::shared_ptr<MediaSource> MediaSource::open(const std::string &path, const std::string &id) {
    auto p = std::shared_ptr<MediaSource>(new MediaSource());
    if (!p->open_file(path, id)) return nullptr;
    return p;
}

bool MediaSource::open_file(const std::string &path, const std::string &id) {
    if (avformat_open_input(&fmt_, path.c_str(), nullptr, nullptr) < 0) return false;
    if (avformat_find_stream_info(fmt_, nullptr) < 0) {
        avformat_close_input(&fmt_);
        return false;
    }
    if (!probe_file(path, info_)) {
        avformat_close_input(&fmt_);
        return false;
    }
    info_.id = id;
    for (unsigned i = 0; i < fmt_->nb_streams; ++i) {
        AVStream *st = fmt_->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && vstream_ < 0) vstream_ = (int)i;
        else if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && astream_ < 0) astream_ = (int)i;
    }
    return true;
}

MediaSource::~MediaSource() {
    cache_.clear();
    if (sws_) sws_freeContext(sws_);
    if (swr_) swr_free(&swr_);
    if (vctx_) avcodec_free_context(&vctx_);
    if (actx_) avcodec_free_context(&actx_);
    if (fmt_) avformat_close_input(&fmt_);
}

void MediaSource::reset_video_decoder() {
    if (vctx_) avcodec_free_context(&vctx_);
    vctx_ = nullptr;
    last_video_pts_ = -1e9;
    last_seek_us_ = INT64_MIN;
    cache_.clear();
}

void MediaSource::reset_audio_decoder() {
    if (actx_) avcodec_free_context(&actx_);
    actx_ = nullptr;
    if (swr_) swr_free(&swr_);
    swr_ = nullptr;
    swr_rate_ = 0;
    last_audio_pts_ = -1e9;
}

bool MediaSource::ensure_video_ctx() {
    if (vctx_) return true;
    if (vstream_ < 0) return false;
    const AVCodec *codec = avcodec_find_decoder(fmt_->streams[vstream_]->codecpar->codec_id);
    if (!codec) return false;
    vctx_ = avcodec_alloc_context3(codec);
    if (!vctx_) return false;
    if (avcodec_parameters_to_context(vctx_, fmt_->streams[vstream_]->codecpar) < 0) {
        avcodec_free_context(&vctx_); return false;
    }
    vctx_->thread_count = 2;
    if (avcodec_open2(vctx_, codec, nullptr) < 0) {
        avcodec_free_context(&vctx_); return false;
    }
    return true;
}

bool MediaSource::ensure_audio_ctx() {
    if (actx_) return true;
    if (astream_ < 0) return false;
    const AVCodec *codec = avcodec_find_decoder(fmt_->streams[astream_]->codecpar->codec_id);
    if (!codec) return false;
    actx_ = avcodec_alloc_context3(codec);
    if (!actx_) return false;
    if (avcodec_parameters_to_context(actx_, fmt_->streams[astream_]->codecpar) < 0) {
        avcodec_free_context(&actx_); return false;
    }
    if (avcodec_open2(actx_, codec, nullptr) < 0) {
        avcodec_free_context(&actx_); return false;
    }
    return true;
}

static double frame_pts_sec(AVFrame *f, AVStream *st) {
    int64_t pts = f->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) pts = f->pts;
    if (pts == AV_NOPTS_VALUE) return 0;
    return (double)pts * av_q2d(st->time_base);
}

Frame MediaSource::video_at(double time_sec, int out_w, int out_h) {
    std::lock_guard<std::mutex> lk(mu_);
    if (vstream_ < 0 || !ensure_video_ctx()) return Frame{};
    out_w = std::max(1, out_w); out_h = std::max(1, out_h);
    if (info_.kind == "audio") return Frame{};
    double dur = info_.duration > 0 ? info_.duration : 1e9;
    if (info_.kind == "image") time_sec = 0;
    else time_sec = std::clamp(time_sec, 0.0, std::max(0.0, dur - 1e-4));

    int64_t key = (int64_t)std::llround(time_sec * 1000.0);
    auto it = cache_.find(key);
    if (it != cache_.end() && it->second.width == out_w && it->second.height == out_h)
        return it->second;

    Frame f = decode_video(time_sec, out_w, out_h);
    if (f.valid()) {
        if (cache_.size() > 24) {
            // Drop a non-adjacent entry
            auto far = cache_.begin();
            for (auto k = cache_.begin(); k != cache_.end(); ++k)
                if (std::llabs(k->first - key) > std::llabs(far->first - key)) far = k;
            cache_.erase(far);
        }
        cache_[key] = f;
    }
    return f;
}

Frame MediaSource::decode_video(double time_sec, int out_w, int out_h) {
    AVStream *st = fmt_->streams[vstream_];
    double tbase = av_q2d(st->time_base);
    int64_t target = (int64_t)(time_sec / std::max(1e-9, tbase));
    int64_t seek_us = (int64_t)(time_sec * AV_TIME_BASE);

    // Seek only when the target is behind our decoder position or far ahead.
    bool need_seek = (last_video_pts_ < -1e8) ||
                     (time_sec < last_video_pts_ - 0.05) ||
                     (time_sec > last_video_pts_ + 2.0) ||
                     (last_seek_us_ != INT64_MIN && seek_us < last_seek_us_ - AV_TIME_BASE);
    if (need_seek) {
        int64_t min_ts = std::max<int64_t>(0, seek_us - 2 * (int64_t)AV_TIME_BASE);
        if (avformat_seek_file(fmt_, vstream_, min_ts, seek_us, seek_us, AVSEEK_FLAG_BACKWARD) >= 0) {
            avcodec_flush_buffers(vctx_);
            last_video_pts_ = -1e9;
            last_seek_us_ = seek_us;
        }
    }

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    Frame result;
    int max_steps = 400;
    double best_err = 1e9;
    Frame best_frame;

    while (max_steps-- > 0) {
        int ret = avcodec_receive_frame(vctx_, frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            ret = av_read_frame(fmt_, pkt);
            if (ret < 0) break;
            if (pkt->stream_index == vstream_) {
                avcodec_send_packet(vctx_, pkt);
            }
            av_packet_unref(pkt);
            continue;
        }
        if (ret < 0) break;
        double pts = frame_pts_sec(frame, st);
        last_video_pts_ = pts;
        double err = std::fabs(pts - time_sec);
        if (err < best_err) {
            // Scale to RGBA
            if (!sws_ || sws_w_ != frame->width || sws_h_ != frame->height ||
                sws_out_w_ != out_w || sws_out_h_ != out_h) {
                if (sws_) sws_freeContext(sws_);
                sws_ = sws_getContext(frame->width, frame->height,
                                      (AVPixelFormat)frame->format,
                                      out_w, out_h, AV_PIX_FMT_RGBA,
                                      SWS_BILINEAR, nullptr, nullptr, nullptr);
                sws_w_ = frame->width; sws_h_ = frame->height;
                sws_out_w_ = out_w; sws_out_h_ = out_h;
            }
            if (sws_) {
                result = make_frame(out_w, out_h);
                result.pts_us = (int64_t)(pts * 1e6);
                uint8_t *dst[4] = {result.pixels(), nullptr, nullptr, nullptr};
                int dst_stride[4] = {out_w * 4, 0, 0, 0};
                sws_scale(sws_, frame->data, frame->linesize, 0, frame->height,
                          dst, dst_stride);
                best_err = err;
                best_frame = result;
            }
        }
        av_frame_unref(frame);
        if (pts >= target && err < 0.02) break;
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return best_frame;
}

bool MediaSource::audio_range(double start, double duration, int sample_rate,
                              std::vector<float> &left, std::vector<float> &right) {
    std::lock_guard<std::mutex> lk(mu_);
    if (astream_ < 0 || !ensure_audio_ctx()) return false;
    int wanted = std::max(0, (int)std::llround(duration * sample_rate));
    left.assign(wanted, 0.0f);
    right.assign(wanted, 0.0f);
    if (wanted == 0) return true;

    AVStream *st = fmt_->streams[astream_];
    int64_t start_us = (int64_t)(std::max(0.0, start) * AV_TIME_BASE);
    bool need_seek = (last_audio_pts_ < -1e8) ||
                     (start < last_audio_pts_ - 0.25) ||
                     (start > last_audio_pts_ + 4.0) ||
                     (last_seek_us_ != INT64_MIN && start_us < last_seek_us_ - AV_TIME_BASE);
    if (need_seek) {
        int64_t min_ts = std::max<int64_t>(0, start_us - 2 * (int64_t)AV_TIME_BASE);
        if (avformat_seek_file(fmt_, astream_, min_ts, start_us, start_us, AVSEEK_FLAG_BACKWARD) >= 0) {
            avcodec_flush_buffers(actx_);
            last_audio_pts_ = -1e9;
            last_seek_us_ = start_us;
        }
    }
    AVChannelLayout out_layout;
    av_channel_layout_default(&out_layout, 2);
    if (!swr_ || swr_rate_ != sample_rate) {
        if (swr_) swr_free(&swr_);
        AVChannelLayout in_layout = actx_->ch_layout;
        if (swr_alloc_set_opts2(&swr_, &out_layout, AV_SAMPLE_FMT_FLT, sample_rate,
                                &in_layout, (AVSampleFormat)actx_->sample_fmt, actx_->sample_rate,
                                0, nullptr) < 0) swr_ = nullptr;
        if (swr_) swr_init(swr_);
        swr_rate_ = sample_rate;
    }
    if (!swr_) return false;

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    int written = 0;
    int steps = 1200;
    while (written < wanted && steps-- > 0) {
        int ret = avcodec_receive_frame(actx_, frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            ret = av_read_frame(fmt_, pkt);
            if (ret < 0) break;
            if (pkt->stream_index == astream_) avcodec_send_packet(actx_, pkt);
            av_packet_unref(pkt);
            continue;
        }
        if (ret < 0) break;
        double pts = frame_pts_sec(frame, st);
        last_audio_pts_ = pts;
        int out_samples = (int)av_rescale_rnd(swr_get_delay(swr_, actx_->sample_rate) + frame->nb_samples,
                                              sample_rate, actx_->sample_rate, AV_ROUND_UP);
        std::vector<float> buf((size_t)out_samples * 2);
        uint8_t *planes[2] = { (uint8_t *)buf.data(), (uint8_t *)(buf.data() + out_samples) };
        int got = swr_convert(swr_, planes, out_samples,
                              (const uint8_t **)frame->extended_data, frame->nb_samples);
        if (got > 0) {
            int offset = (int)std::llround((pts - start) * sample_rate);
            if (offset < 0) {
                got += offset; // skip samples before start
                if (got <= 0) { av_frame_unref(frame); continue; }
                const float *src = buf.data();
                for (int i = 0; i < got && written < wanted; ++i) {
                    left[written] = src[(-offset + i) * 2];
                    right[written] = src[(-offset + i) * 2 + 1];
                    ++written;
                }
            } else {
                for (int i = 0; i < got && offset + i < wanted; ++i) {
                    if (offset + i >= 0) {
                        left[offset + i] = buf[i * 2];
                        right[offset + i] = buf[i * 2 + 1];
                    }
                }
                written = std::max(written, std::min(wanted, offset + got));
            }
        }
        av_frame_unref(frame);
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return written > 0;
}

std::vector<uint8_t> encode_jpeg(const uint8_t *rgba, int w, int h, int quality) {
    std::vector<uint8_t> out;
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
    if (!codec) return out;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) return out;
    ctx->width = w; ctx->height = h;
    ctx->pix_fmt = AV_PIX_FMT_YUVJ420P;
    ctx->time_base = {1, 25};
    ctx->global_quality = FF_QP2LAMBDA * std::clamp(quality, 10, 100);
    if (avcodec_open2(ctx, codec, nullptr) < 0) { avcodec_free_context(&ctx); return out; }
    AVFrame *f = av_frame_alloc();
    f->format = ctx->pix_fmt; f->width = w; f->height = h;
    av_frame_get_buffer(f, 0);
    SwsContext *sws = sws_getContext(w, h, AV_PIX_FMT_RGBA, w, h, AV_PIX_FMT_YUVJ420P,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);
    const uint8_t *src[4] = {rgba, nullptr, nullptr, nullptr};
    int src_stride[4] = {w * 4, 0, 0, 0};
    sws_scale(sws, src, src_stride, 0, h, f->data, f->linesize);
    sws_freeContext(sws);
    AVPacket *pkt = av_packet_alloc();
    if (avcodec_send_frame(ctx, f) >= 0 && avcodec_receive_packet(ctx, pkt) >= 0) {
        out.assign(pkt->data, pkt->data + pkt->size);
    }
    av_packet_free(&pkt);
    av_frame_free(&f);
    avcodec_free_context(&ctx);
    return out;
}

std::vector<uint8_t> MediaSource::thumbnail(int w, int h) {
    Frame f = video_at(std::min(1.0, info_.duration * 0.35), w, h);
    if (!f.valid()) return {};
    return encode_jpeg(f.pixels(), w, h, 78);
}

std::vector<float> MediaSource::waveform(int buckets) {
    std::vector<float> out(buckets, 0.0f);
    if (!info_.has_audio || info_.duration <= 0) return out;
    int sr = 8000;
    std::vector<float> L, R;
    audio_range(0, info_.duration, sr, L, R);
    for (int i = 0; i < buckets; ++i) {
        size_t a = (size_t)((double)i / buckets * L.size());
        size_t b = (size_t)((double)(i + 1) / buckets * L.size());
        float peak = 0;
        for (size_t k = a; k < b && k < L.size(); ++k)
            peak = std::max(peak, std::max(std::fabs(L[k]), std::fabs(R[k])));
        out[i] = peak;
    }
    return out;
}

/* ---------------------------------------------------------------------------
 * Procedural sample clip generator: synthesizes real MP4 (mpeg4 + aac) files
 * using FFmpeg's encoding pipeline. Used for instant demo media.
 * ------------------------------------------------------------------------- */
static inline float hash2(float x, float y) {
    float s = std::sin(x * 12.9898f + y * 78.233f) * 43758.5453f;
    return s - std::floor(s);
}

static void synth_frame(uint8_t *rgba, int w, int h, double t, const std::string &kind) {
    for (int y = 0; y < h; ++y) {
        float v = (float)y / h;
        for (int x = 0; x < w; ++x) {
            float u = (float)x / w;
            float r = 0, g = 0, b = 0;
            if (kind == "neon") {
                // Retro neon tunnel / horizon grid
                float cx = u - 0.5f, cy = v - 0.5f;
                float d = std::sqrt(cx * cx + cy * cy) + 0.001f;
                float ang = std::atan2(cy, cx);
                float rings = std::sin(18.0f / d - t * 4.0f);
                float spokes = std::sin(ang * 12.0f + t * 1.2f);
                float glow = std::pow(std::max(0.0f, rings * 0.5f + 0.5f), 6.0f) * 0.9f +
                             std::pow(std::max(0.0f, spokes * 0.5f + 0.5f), 12.0f) * 0.45f;
                float horizon = std::exp(-std::fabs(v - 0.5f) * 12.0f);
                r = glow * (0.25f + 0.75f * horizon) + 0.04f + 0.15f * horizon;
                g = glow * (0.7f + 0.3f * std::sin(t)) + 0.02f + 0.08f * horizon;
                b = glow * 1.0f + 0.12f + 0.25f * (1.0f - v);
            } else if (kind == "sunset") {
                // Sunset over wireframe mountains
                float sun_d = std::hypot((u - 0.5f) * 1.4f, v - 0.42f);
                float sun = std::clamp((0.22f - sun_d) / 0.03f, 0.0f, 1.0f);
                float sky = std::pow(1.0f - v, 1.6f);
                float bands = std::sin(v * 70.0f - t * 2.0f) * 0.04f;
                float ridge = 0.62f + 0.06f * std::sin(u * 9.0f + 0.7f) +
                              0.03f * std::sin(u * 23.0f) + 0.02f * std::sin(u * 51.0f);
                float land = v > ridge ? 1.0f : 0.0f;
                float grid = land ? (float)std::pow(std::max(0.0f, (float)std::sin((v - ridge) * 60.0f + t)), 8.0f) * 0.5f : 0.0f;
                r = sky * 0.95f + sun * 0.4f + bands - land * 0.55f + grid * 0.9f;
                g = sky * 0.35f + sun * 0.18f + bands * 0.5f - land * 0.42f + grid * 0.35f;
                b = (1.0f - sky) * 0.35f + sun * 0.05f - land * 0.25f + grid * 0.75f;
            } else if (kind == "plasma") {
                float a = std::sin(u * 8.0f + t * 1.3f) + std::sin(v * 7.0f - t * 0.9f);
                float b2 = std::sin((u + v) * 6.0f + t * 0.7f) +
                           std::sin(std::hypot(u - 0.5f, v - 0.5f) * 16.0f - t * 2.0f);
                r = 0.5f + 0.5f * std::sin(a * 1.6f);
                g = 0.5f + 0.5f * std::sin(b2 * 1.4f + 2.0f);
                b = 0.5f + 0.5f * std::sin((a + b2) * 1.1f + 4.0f);
            } else if (kind == "bars") {
                // Audio spectrum animated bars
                float col = std::floor(u * 28.0f);
                float amp = 0.15f + 0.75f * std::fabs(std::sin(col * 0.73f + t * 5.0f) *
                                                     std::cos(col * 0.21f - t * 2.3f));
                float bar = (1.0f - v) < amp ? 1.0f : 0.0f;
                float cap = std::fabs((1.0f - v) - amp) < 0.015f ? 1.0f : 0.0f;
                r = bar * (0.15f + 0.35f * (1.0f - v)) + cap * 0.8f + 0.03f;
                g = bar * (0.75f - 0.2f * v) + cap * 0.9f + 0.03f;
                b = bar * (0.85f - 0.4f * (1.0f - v)) + cap * 0.7f + 0.07f;
            } else {
                // "aurora" flowing ribbons + stars
                float wave = 0.5f + 0.18f * std::sin(u * 5.0f + t * 0.8f) +
                             0.1f * std::sin(u * 11.0f - t * 1.5f);
                float ribbon = std::exp(-std::fabs(v - wave) * 14.0f);
                float ribbon2 = std::exp(-std::fabs(v - wave - 0.13f) * 20.0f);
                float star = hash2(std::floor(u * 160.0f), std::floor(v * 90.0f));
                float twinkle = star > 0.992f ? (0.5f + 0.5f * std::sin(t * 6.0f + star * 40.0f)) : 0.0f;
                r = 0.02f + ribbon * 0.18f + ribbon2 * 0.5f + twinkle;
                g = 0.04f + ribbon * 0.85f + ribbon2 * 0.25f + twinkle;
                b = 0.10f + ribbon * 0.75f + ribbon2 * 0.9f + twinkle;
            }
            size_t idx = ((size_t)y * w + x) * 4;
            rgba[idx + 0] = (uint8_t)(std::clamp(r, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 1] = (uint8_t)(std::clamp(g, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 2] = (uint8_t)(std::clamp(b, 0.0f, 1.0f) * 255.0f);
            rgba[idx + 3] = 255;
        }
    }
}

MediaInfo generate_sample(const std::string &root, const std::string &kind,
                          const std::string &name, double duration) {
    MediaInfo info;
    int W = 640, H = 360, FPS = 24, SR = 44100;
    duration = std::clamp(duration, 0.5, 60.0);
    auto dir = fs::path(root) / "media";
    fs::create_directories(dir);
    std::string safe = name;
    for (char &c : safe) if (!isalnum((unsigned char)c) && c != '-' && c != '_') c = '_';
    std::string path = (dir / (safe + ".mp4")).string();

    AVFormatContext *fmt = nullptr;
    if (avformat_alloc_output_context2(&fmt, nullptr, "mp4", path.c_str()) < 0 || !fmt)
        return info;
    const AVOutputFormat *ofmt = fmt->oformat;

    // Video stream (mpeg4)
    AVStream *vst = avformat_new_stream(fmt, nullptr);
    const AVCodec *vcodec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    AVCodecContext *vctx = avcodec_alloc_context3(vcodec);
    vctx->codec_id = AV_CODEC_ID_MPEG4;
    vctx->width = W; vctx->height = H;
    vctx->pix_fmt = AV_PIX_FMT_YUV420P;
    vctx->time_base = {1, FPS};
    vctx->framerate = {FPS, 1};
    vctx->bit_rate = 1400000;
    vctx->gop_size = 12;
    if (ofmt->flags & AVFMT_GLOBALHEADER) vctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(vctx, vcodec, nullptr) < 0) {
        avcodec_free_context(&vctx); avformat_free_context(fmt); return info;
    }
    avcodec_parameters_from_context(vst->codecpar, vctx);
    vst->time_base = vctx->time_base;

    // Audio stream (aac) — only create the stream if the encoder opens cleanly
    AVStream *ast = nullptr;
    AVCodecContext *actx = nullptr;
    bool have_audio = false;
    if (const AVCodec *acodec = avcodec_find_encoder(AV_CODEC_ID_AAC)) {
        AVCodecContext *candidate = avcodec_alloc_context3(acodec);
        candidate->codec_id = AV_CODEC_ID_AAC;
        candidate->sample_rate = SR;
        av_channel_layout_default(&candidate->ch_layout, 2);
        candidate->sample_fmt = AV_SAMPLE_FMT_FLTP;
        candidate->bit_rate = 128000;
        if (ofmt->flags & AVFMT_GLOBALHEADER) candidate->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(candidate, acodec, nullptr) >= 0) {
            ast = avformat_new_stream(fmt, nullptr);
            avcodec_parameters_from_context(ast->codecpar, candidate);
            ast->time_base = candidate->time_base;
            actx = candidate;
            have_audio = true;
        } else {
            avcodec_free_context(&candidate);
        }
    }

    if (avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 ||
        avformat_write_header(fmt, nullptr) < 0) {
        if (have_audio) avcodec_free_context(&actx);
        avcodec_free_context(&vctx); avformat_free_context(fmt); return info;
    }

    AVFrame *vframe = av_frame_alloc();
    vframe->format = AV_PIX_FMT_YUV420P; vframe->width = W; vframe->height = H;
    av_frame_get_buffer(vframe, 0);
    SwsContext *sws = sws_getContext(W, H, AV_PIX_FMT_RGBA, W, H, AV_PIX_FMT_YUV420P,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);
    auto rgba = make_frame(W, H);
    int total_frames = (int)std::llround(duration * FPS);

    for (int i = 0; i < total_frames; ++i) {
        double t = (double)i / FPS;
        synth_frame(rgba.pixels(), W, H, t, kind);
        const uint8_t *src[4] = {rgba.pixels(), nullptr, nullptr, nullptr};
        int stride[4] = {W * 4, 0, 0, 0};
        sws_scale(sws, src, stride, 0, H, vframe->data, vframe->linesize);
        vframe->pts = i;
        if (avcodec_send_frame(vctx, vframe) >= 0) {
            AVPacket *pkt = av_packet_alloc();
            while (avcodec_receive_packet(vctx, pkt) >= 0) {
                av_packet_rescale_ts(pkt, vctx->time_base, vst->time_base);
                pkt->stream_index = vst->index;
                av_interleaved_write_frame(fmt, pkt);
                av_packet_unref(pkt);
            }
            av_packet_free(&pkt);
        }
    }
    sws_freeContext(sws);
    av_frame_free(&vframe);

    if (have_audio) {
        int total_samples = (int)std::llround(duration * SR);
        int frame_size = actx->frame_size > 0 ? actx->frame_size : 1024;
        AVFrame *aframe = av_frame_alloc();
        aframe->format = AV_SAMPLE_FMT_FLTP;
        aframe->sample_rate = SR;
        av_channel_layout_copy(&aframe->ch_layout, &actx->ch_layout);
        aframe->nb_samples = frame_size;
        av_frame_get_buffer(aframe, 0);
        int base_freq = kind == "sunset" ? 196 : (kind == "plasma" ? 261.6 : (kind == "bars" ? 146.8 : 220));
        for (int off = 0; off < total_samples; off += frame_size) {
            int n = std::min(frame_size, total_samples - off);
            av_frame_make_writable(aframe);
            aframe->nb_samples = n;
            aframe->pts = off;
            float *L = (float *)aframe->data[0];
            float *R = (float *)aframe->data[1];
            double t = (double)off / SR;
            for (int j = 0; j < n; ++j) {
                double tt = t + (double)j / SR;
                double env = std::min(1.0, tt * 2.0) * std::min(1.0, (duration - tt) * 2.0);
                double chord = std::sin(2 * M_PI * base_freq * tt) * 0.30 +
                               std::sin(2 * M_PI * base_freq * 1.25 * tt) * 0.20 +
                               std::sin(2 * M_PI * base_freq * 1.5 * tt) * 0.15;
                double beat = std::pow(std::max(0.0, std::cos(2 * M_PI * 1.5 * tt)), 8.0) *
                              std::sin(2 * M_PI * 70.0 * tt) * 0.35;
                float v = (float)(env * (chord * (0.7 + 0.3 * std::sin(tt * 0.8)) + beat) * 0.55);
                L[j] = v;
                R[j] = v * (0.9f + 0.1f * (float)std::sin(tt * 1.7));
            }
            if (avcodec_send_frame(actx, aframe) >= 0) {
                AVPacket *pkt = av_packet_alloc();
                while (avcodec_receive_packet(actx, pkt) >= 0) {
                    av_packet_rescale_ts(pkt, actx->time_base, ast->time_base);
                    pkt->stream_index = ast->index;
                    av_interleaved_write_frame(fmt, pkt);
                    av_packet_unref(pkt);
                }
                av_packet_free(&pkt);
            }
        }
        av_frame_free(&aframe);
        avcodec_send_frame(actx, nullptr);
        AVPacket *pkt = av_packet_alloc();
        while (avcodec_receive_packet(actx, pkt) >= 0) {
            av_packet_rescale_ts(pkt, actx->time_base, ast->time_base);
            pkt->stream_index = ast->index;
            av_interleaved_write_frame(fmt, pkt);
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        avcodec_free_context(&actx);
    }
    avcodec_send_frame(vctx, nullptr);
    AVPacket *pkt = av_packet_alloc();
    while (avcodec_receive_packet(vctx, pkt) >= 0) {
        av_packet_rescale_ts(pkt, vctx->time_base, vst->time_base);
        pkt->stream_index = vst->index;
        av_interleaved_write_frame(fmt, pkt);
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    av_write_trailer(fmt);
    avcodec_free_context(&vctx);
    avio_closep(&fmt->pb);
    avformat_free_context(fmt);

    if (probe_file(path, info)) {
        info.id = safe;
        info.name = name;
        info.kind = "video";
    }
    return info;
}

} // namespace ve
