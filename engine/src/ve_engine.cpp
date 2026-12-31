#include "ve_engine.hpp"
#include "ve_gpu.hpp"

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>

namespace fs = std::filesystem;

using namespace ve;

/* ---- Lua effect hook ------------------------------------------------------- */
static LuaEffectFn make_lua_hook(ve_engine *e) {
    return [e](uint8_t *rgba, int w, int h, double time,
               const std::map<std::string, double> &params, void *ref) {
        if (e->lua)
            e->lua->apply_lua_effect(rgba, w, h, time, params,
                                     (int)(intptr_t)ref);
    };
}

/* ---- Media library --------------------------------------------------------- */
static bool supported_ext(const std::string &p) {
    static const char *exts[] = {".mp4", ".mov", ".mkv", ".webm", ".avi", ".m4v",
                                 ".mp3", ".wav", ".ogg", ".flac", ".m4a",
                                 ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"};
    std::string e = fs::path(p).extension().string();
    std::transform(e.begin(), e.end(), e.begin(), ::tolower);
    for (const char *x : exts) if (e == x) return true;
    return false;
}

bool ve_engine::import_media(const std::string &path, std::string *out_id) {
    MediaInfo info;
    if (!probe_file(path, info)) return false;
    if (info.id.empty()) {
        std::string base = fs::path(path).stem().string();
        std::string id;
        for (char c : base) id += (isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '-';
        if (id.empty()) id = "media";
        info.id = id;
    }
    info.path = path;
    if (info.name.empty()) info.name = fs::path(path).filename().string();
    auto src = MediaSource::open(path, info.id);
    if (!src) return false;
    media[info.id] = src;
    media_info[info.id] = info;
    if (out_id) *out_id = info.id;
    return true;
}

bool ve_engine::scan_media() {
    fs::path dir = fs::path(root) / "media";
    std::error_code ec;
    fs::create_directories(dir, ec);
    bool changed = false;
    for (const auto &entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) continue;
        std::string p = entry.path().string();
        if (!supported_ext(p)) continue;
        MediaInfo info;
        if (!probe_file(p, info)) continue;
        if (info.id.empty()) {
            std::string base = entry.path().stem().string();
            std::string id;
            for (char c : base) id += (isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '-';
            info.id = id.empty() ? "media" : id;
        }
        if (media.find(info.id) == media.end()) {
            auto src = MediaSource::open(p, info.id);
            if (src) {
                info.path = p;
                if (info.name.empty()) info.name = entry.path().filename().string();
                media[info.id] = src;
                media_info[info.id] = info;
                changed = true;
            }
        }
    }
    return changed;
}

Json ve_engine::media_json() {
    Json arr = Json::array();
    for (const auto &kv : media_info) {
        const auto &m = kv.second;
        Json j = Json::object();
        j["id"] = m.id; j["name"] = m.name; j["path"] = m.path; j["kind"] = m.kind;
        j["codec"] = m.codec; j["duration"] = m.duration; j["width"] = m.width;
        j["height"] = m.height; j["fps"] = m.fps; j["sample_rate"] = m.sample_rate;
        j["channels"] = m.channels; j["has_video"] = m.has_video; j["has_audio"] = m.has_audio;
        arr.push(j);
    }
    return arr;
}

Json ve_engine::catalog_json() {
    Json arr = Json::array();
    for (const auto &d : GpuProcessor::instance().catalog()) {
        Json j = Json::object();
        j["id"] = d.id; j["name"] = d.name; j["category"] = d.category;
        j["description"] = d.description;
        Json ps = Json::array();
        for (const auto &p : d.params) {
            Json pj = Json::object();
            pj["name"] = p.name; pj["label"] = p.label;
            pj["min"] = p.min; pj["max"] = p.max; pj["def"] = p.def; pj["step"] = p.step;
            ps.push(pj);
        }
        j["params"] = ps;
        arr.push(j);
    }
    return arr;
}

Json ve_engine::state_json() {
    Json j = project->to_json(
        [this](const std::string &id) {
            auto it = media_info.find(id);
            return it == media_info.end() ? id : it->second.name;
        }, playhead);
    j["playhead"] = playhead;
    j["playing"] = playing;
    j["media"] = media_json();
    j["effects_catalog"] = catalog_json();
    j["ui"] = lua ? lua->export_ui_config() : Json::object();
    j["plugins"] = lua ? lua->plugins() : Json::array();
    ve_stats s{};
    ve_engine_stats(this, &s);
    Json st = Json::object();
    st["render_ms"] = s.render_ms; st["decode_ms"] = s.decode_ms;
    st["audio_ms"] = s.audio_ms; st["frames_rendered"] = s.frames_rendered;
    st["cache_entries"] = s.cache_entries; st["pool_bytes"] = (double)s.pool_bytes;
    st["gpu_backend"] = s.gpu_backend; st["audio_backend"] = s.audio_backend;
    st["ffmpeg_version"] = s.ffmpeg_version; st["luajit_version"] = s.luajit_version;
    j["stats"] = st;
    j["export"] = Json::object();
    j["export"]["active"] = export_job.active.load();
    j["export"]["progress"] = export_job.progress.load();
    j["export"]["status"] = export_job.status;
    j["export"]["path"] = export_job.path;
    j["export"]["error"] = export_job.error;
    return j;
}

/* ---- Audio segments from project ------------------------------------------- */
static std::vector<AudioSegment> build_audio_segments(const Project &p) {
    std::vector<AudioSegment> segs;
    for (size_t ti = 0; ti < p.tracks.size(); ++ti) {
        const auto &tr = p.tracks[ti];
        if (tr.kind != VE_TRACK_AUDIO || tr.muted) continue;
        for (const auto &c : p.clips) {
            if (c.track != (int)ti) continue;
            AudioSegment s;
            s.media_id = c.media_id;
            s.timeline_start = c.start;
            s.media_offset = c.offset;
            s.duration = c.duration;
            s.gain = c.props.get("gain", c.start, 1.0) * tr.volume;
            s.fade_in = c.props.get("fade_in", c.start, 0.0);
            s.fade_out = c.props.get("fade_out", c.start, 0.0);
            s.pan = c.props.get("pan", c.start, 0.0);
            s.speed = c.speed;
            segs.push_back(s);
        }
    }
    return segs;
}

/* ---- Export (background FFmpeg encode) -------------------------------------- */
static void export_worker(ve_engine *e, std::string path, int w, int h) {
    auto &job = e->export_job;
    job.status = "encoding";
    job.error.clear();
    job.progress = 0;

    const AVOutputFormat *ofmt = av_guess_format("mp4", path.c_str(), nullptr);
    if (!ofmt) { job.error = "unsupported output format"; job.active = false; job.status = "error"; return; }
    AVFormatContext *fmt = nullptr;
    if (avformat_alloc_output_context2(&fmt, ofmt, nullptr, path.c_str()) < 0) {
        job.error = "cannot create output context"; job.active = false; job.status = "error"; return;
    }

    double fps = e->project->profile.fps > 0 ? e->project->profile.fps : 24;
    int sr = e->project->profile.sample_rate > 0 ? e->project->profile.sample_rate : 44100;
    double duration = e->project->duration();
    if (duration <= 0) duration = 1;
    int total_frames = std::max(1, (int)std::llround(duration * fps));

    // Video encoder
    const AVCodec *vcodec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    AVCodecContext *vctx = avcodec_alloc_context3(vcodec);
    vctx->codec_id = AV_CODEC_ID_MPEG4;
    vctx->width = w; vctx->height = h;
    vctx->pix_fmt = AV_PIX_FMT_YUV420P;
    vctx->time_base = {1, (int)fps};
    vctx->framerate = {(int)fps, 1};
    vctx->bit_rate = 4000000;
    vctx->gop_size = 12;
    if (ofmt->flags & AVFMT_GLOBALHEADER) vctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(vctx, vcodec, nullptr) < 0) {
        job.error = "video encoder failed"; job.active = false; job.status = "error";
        avcodec_free_context(&vctx); avformat_free_context(fmt); return;
    }
    AVStream *vst = avformat_new_stream(fmt, nullptr);
    avcodec_parameters_from_context(vst->codecpar, vctx);
    vst->time_base = vctx->time_base;

    // Audio encoder
    const AVCodec *acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    AVCodecContext *actx = nullptr;
    AVStream *ast = nullptr;
    if (acodec) {
        actx = avcodec_alloc_context3(acodec);
        actx->codec_id = AV_CODEC_ID_AAC;
        actx->sample_rate = sr;
        av_channel_layout_default(&actx->ch_layout, 2);
        actx->sample_fmt = AV_SAMPLE_FMT_FLTP;
        actx->bit_rate = 160000;
        if (ofmt->flags & AVFMT_GLOBALHEADER) actx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(actx, acodec, nullptr) >= 0) {
            ast = avformat_new_stream(fmt, nullptr);
            avcodec_parameters_from_context(ast->codecpar, actx);
            ast->time_base = actx->time_base;
        } else {
            avcodec_free_context(&actx); actx = nullptr;
        }
    }

    if (avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0 ||
        avformat_write_header(fmt, nullptr) < 0) {
        job.error = "cannot open output file"; job.active = false; job.status = "error";
        if (actx) avcodec_free_context(&actx);
        avcodec_free_context(&vctx); avformat_free_context(fmt); return;
    }

    SwsContext *sws = sws_getContext(w, h, AV_PIX_FMT_RGBA, w, h, AV_PIX_FMT_YUV420P,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);
    AVFrame *vframe = av_frame_alloc();
    vframe->format = AV_PIX_FMT_YUV420P; vframe->width = w; vframe->height = h;
    av_frame_get_buffer(vframe, 0);

    auto drain = [&](AVCodecContext *ctx, AVStream *st) {
        AVPacket *pkt = av_packet_alloc();
        while (avcodec_receive_packet(ctx, pkt) >= 0) {
            av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
            pkt->stream_index = st->index;
            av_interleaved_write_frame(fmt, pkt);
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    };

    // Audio: mix whole timeline once, stream in encoder-sized chunks
    std::vector<float> mixL, mixR;
    {
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        auto segs = build_audio_segments(*e->project);
        auto resolver = [e](const std::string &id) { return e->resolver(id); };
        e->mixer.mix(segs, 0, duration, sr, mixL, mixR, resolver, e->project->master_gain);
    }
    int audio_sent = 0;
    int audio_frame_size = actx ? (actx->frame_size > 0 ? actx->frame_size : 1024) : 1024;
    AVFrame *aframe = nullptr;
    if (actx) {
        aframe = av_frame_alloc();
        aframe->format = AV_SAMPLE_FMT_FLTP;
        aframe->sample_rate = sr;
        av_channel_layout_copy(&aframe->ch_layout, &actx->ch_layout);
        aframe->nb_samples = audio_frame_size;
        av_frame_get_buffer(aframe, 0);
    }

    for (int i = 0; i < total_frames; ++i) {
        if (job.cancel.load()) break;
        double t = (double)i / fps;
        Frame frame;
        {
            std::lock_guard<std::recursive_mutex> lk(e->mu);
            frame = e->project->render_video(
                [e](const std::string &id) { return e->resolver(id); },
                t, w, h, nullptr, make_lua_hook(e), nullptr);
        }
        const uint8_t *src[4] = {frame.pixels(), nullptr, nullptr, nullptr};
        int stride[4] = {w * 4, 0, 0, 0};
        sws_scale(sws, src, stride, 0, h, vframe->data, vframe->linesize);
        vframe->pts = i;
        if (avcodec_send_frame(vctx, vframe) >= 0) drain(vctx, vst);

        if (actx) {
            int samples_per_frame = (int)std::llround(sr / fps);
            while (audio_sent + audio_frame_size <= (int)mixL.size() &&
                   audio_sent < (i + 1) * samples_per_frame) {
                av_frame_make_writable(aframe);
                aframe->nb_samples = audio_frame_size;
                aframe->pts = audio_sent;
                std::memcpy(aframe->data[0], mixL.data() + audio_sent, audio_frame_size * sizeof(float));
                std::memcpy(aframe->data[1], mixR.data() + audio_sent, audio_frame_size * sizeof(float));
                if (avcodec_send_frame(actx, aframe) >= 0) drain(actx, ast);
                audio_sent += audio_frame_size;
            }
        }
        job.progress = (double)(i + 1) / total_frames;
    }

    if (actx && !job.cancel.load()) {
        int remaining = (int)mixL.size() - audio_sent;
        if (remaining > 0) {
            av_frame_make_writable(aframe);
            aframe->nb_samples = remaining;
            aframe->pts = audio_sent;
            std::memcpy(aframe->data[0], mixL.data() + audio_sent, remaining * sizeof(float));
            std::memcpy(aframe->data[1], mixR.data() + audio_sent, remaining * sizeof(float));
            if (avcodec_send_frame(actx, aframe) >= 0) drain(actx, ast);
        }
        avcodec_send_frame(actx, nullptr);
        drain(actx, ast);
    }
    avcodec_send_frame(vctx, nullptr);
    drain(vctx, vst);

    if (!job.cancel.load()) {
        av_write_trailer(fmt);
        job.status = "done";
        job.progress = 1.0;
    } else {
        job.status = "cancelled";
    }
    if (aframe) av_frame_free(&aframe);
    if (actx) avcodec_free_context(&actx);
    sws_freeContext(sws);
    av_frame_free(&vframe);
    avcodec_free_context(&vctx);
    avio_closep(&fmt->pb);
    avformat_free_context(fmt);
    job.active = false;
}

/* ---- C API ------------------------------------------------------------------ */
extern "C" {

ve_engine *ve_engine_create(const char *root_dir) {
    auto *e = new ve_engine();
    e->root = root_dir && *root_dir ? root_dir : ".";
    e->project = std::make_unique<Project>();
    e->lua = std::make_unique<LuaVM>(e);
    std::string err;
    if (!e->lua->init(&err)) {
        fprintf(stderr, "[lumen] Lua init warning: %s\n", err.c_str());
    }
    e->scan_media();
    // First run: generate demo media + a starter timeline so the app is alive
    if (e->media.empty()) {
        const char *kinds[] = {"neon", "sunset", "plasma", "bars", "aurora"};
        const char *names[] = {"Neon Grid", "Sunset Coast", "Plasma Flow", "Color Bars", "Aurora Sky"};
        for (int i = 0; i < 5; ++i) {
            auto info = generate_sample(e->root, kinds[i], names[i], 6.0);
            if (!info.id.empty()) {
                auto src = MediaSource::open(info.path, info.id);
                if (src) { e->media[info.id] = src; e->media_info[info.id] = info; }
            }
        }
    }
    if (e->project->clips.empty() && !e->media_info.empty()) {
        double t = 0;
        int idx = 0;
        for (const auto &kv : e->media_info) {
            if (kv.second.kind != "video") continue;
            e->project->add_clip(kv.first, 1, t, 0, std::min(6.0, kv.second.duration));
            t += std::min(6.0, kv.second.duration);
            if (++idx >= 3) break;
        }
        if (idx > 0) e->project->name = "Welcome — Lumen Demo";
        // Starter clips are the baseline, not an undoable edit.
        e->project->clear_history();
    }
    return e;
}

void ve_engine_destroy(ve_engine *e) {
    if (!e) return;
    ve_engine_stop(e);
    delete e;
}

int ve_engine_start(ve_engine *e, int port) {
    if (!e) return VE_ERR_INVALID;
    e->http = std::make_unique<HttpServer>(e, port);
    std::string err;
    if (!e->http->start(&err)) {
        fprintf(stderr, "[lumen] HTTP start failed: %s\n", err.c_str());
        return VE_ERR_IO;
    }
    return VE_OK;
}

void ve_engine_stop(ve_engine *e) {
    if (!e) return;
    e->export_job.cancel = true;
    if (e->http) { e->http->stop(); e->http.reset(); }
}

int ve_engine_port(const ve_engine *e) { return e && e->http ? e->http->port() : 0; }
const char *ve_engine_root(const ve_engine *e) { return e ? e->root.c_str() : ""; }

void ve_engine_stats(const ve_engine *e, ve_stats *out) {
    if (!e || !out) return;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    out->render_ms = e->render_ms;
    out->decode_ms = e->decode_ms;
    out->audio_ms = e->audio_ms;
    out->frames_rendered = e->frames_rendered;
    out->cache_entries = 0;
    for (const auto &kv : e->media) out->cache_entries += (int)kv.second->cache_size();
    out->pool_bytes = FramePool::instance().pool_bytes();
    // backend_name()/version helpers return by value: keep them alive in
    // thread-local storage so the returned pointers stay valid.
    static thread_local std::string gpu, audio, ff, lj;
    gpu = GpuProcessor::instance().backend_name();
    audio = e->mixer.backend_name();
    ff = ffmpeg_version_string();
    lj = luajit_version_string();
    out->gpu_backend = gpu.c_str();
    out->audio_backend = audio.c_str();
    out->ffmpeg_version = ff.c_str();
    out->luajit_version = lj.c_str();
}

/* ---- Media ------------------------------------------------------------------ */
int ve_media_scan(ve_engine *e) {
    if (!e) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    e->scan_media();
    return VE_OK;
}

int ve_media_import(ve_engine *e, const char *path, char *out_id, size_t out_len) {
    if (!e || !path) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    std::string id;
    if (!e->import_media(path, &id)) return VE_ERR_DECODE;
    if (out_id && out_len) snprintf(out_id, out_len, "%s", id.c_str());
    return VE_OK;
}

int ve_media_info_by_id(ve_engine *e, const char *id, ve_media_info *out) {
    if (!e || !id || !out) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto it = e->media_info.find(id);
    if (it == e->media_info.end()) return VE_ERR_NOT_FOUND;
    *out = it->second.to_c();
    return VE_OK;
}

int ve_media_count(ve_engine *e) {
    if (!e) return 0;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    return (int)e->media_info.size();
}

int ve_media_nth(ve_engine *e, int index, ve_media_info *out) {
    if (!e || !out || index < 0) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    int i = 0;
    for (const auto &kv : e->media_info) {
        if (i++ == index) { *out = kv.second.to_c(); return VE_OK; }
    }
    return VE_ERR_NOT_FOUND;
}

int ve_media_generate(ve_engine *e, const char *kind, const char *name, double duration) {
    if (!e || !kind) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto info = generate_sample(e->root, kind, name ? name : "Generated", duration > 0 ? duration : 6.0);
    if (info.id.empty()) return VE_ERR_ENCODE;
    auto src = MediaSource::open(info.path, info.id);
    if (!src) return VE_ERR_DECODE;
    e->media[info.id] = src;
    e->media_info[info.id] = info;
    return VE_OK;
}

int ve_media_thumbnail(ve_engine *e, const char *id, int w, int h,
                       uint8_t **out_data, int *out_len) {
    if (!e || !id || !out_data || !out_len) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto src = e->resolver(id);
    if (!src) return VE_ERR_NOT_FOUND;
    auto jpg = src->thumbnail(w > 0 ? w : 320, h > 0 ? h : 180);
    if (jpg.empty()) return VE_ERR_DECODE;
    *out_data = (uint8_t *)malloc(jpg.size());
    memcpy(*out_data, jpg.data(), jpg.size());
    *out_len = (int)jpg.size();
    return VE_OK;
}

/* ---- Project ---------------------------------------------------------------- */
ve_project *ve_project_create(ve_engine *e) {
    if (!e) return nullptr;
    return new ve_project{e};
}
void ve_project_destroy(ve_project *p) { delete p; }

int ve_project_set_profile(ve_project *p, int w, int h, double fps, int sample_rate) {
    if (!p || w <= 0 || h <= 0) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    p->engine->project->profile.width = w;
    p->engine->project->profile.height = h;
    p->engine->project->profile.fps = fps > 0 ? fps : 24;
    p->engine->project->profile.sample_rate = sample_rate > 0 ? sample_rate : 44100;
    return VE_OK;
}

ve_profile ve_project_profile(const ve_project *p) {
    ve_profile pr{1280, 720, 24, 44100, 2};
    if (!p) return pr;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    const auto &x = p->engine->project->profile;
    pr.width = x.width; pr.height = x.height; pr.fps = x.fps;
    pr.sample_rate = x.sample_rate; pr.channels = x.channels;
    return pr;
}

double ve_project_duration(const ve_project *p) {
    if (!p) return 0;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->duration();
}

int ve_project_add_track(ve_project *p, ve_track_kind kind, const char *name) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    p->engine->project->add_track(kind, name ? name : "Track");
    return VE_OK;
}
int ve_project_track_count(const ve_project *p) {
    if (!p) return 0;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return (int)p->engine->project->tracks.size();
}
int ve_project_track_kind(const ve_project *p, int index) {
    if (!p) return 0;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    const auto &t = p->engine->project->tracks;
    if (index < 0 || index >= (int)t.size()) return 0;
    return (int)t[index].kind;
}

ve_id ve_project_add_clip(ve_project *p, const char *media_id, int track,
                          double start, double offset, double duration) {
    if (!p || !media_id) return 0;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->add_clip(media_id, track, start, offset, duration);
}
int ve_project_remove_clip(ve_project *p, ve_id id) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->remove_clip(id) ? VE_OK : VE_ERR_NOT_FOUND;
}
int ve_project_move_clip(ve_project *p, ve_id id, int track, double start) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->move_clip(id, track, start) ? VE_OK : VE_ERR_NOT_FOUND;
}
int ve_project_trim_clip(ve_project *p, ve_id id, double start, double duration, double offset) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->trim_clip(id, start, duration, offset) ? VE_OK : VE_ERR_NOT_FOUND;
}
int ve_project_split_clip(ve_project *p, ve_id id, double at) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->split_clip(id, at) ? VE_OK : VE_ERR_NOT_FOUND;
}
int ve_project_duplicate_clip(ve_project *p, ve_id id) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->duplicate_clip(id) ? VE_OK : VE_ERR_NOT_FOUND;
}

int ve_project_set_num(ve_project *p, ve_id id, const char *key, double value) {
    if (!p || !key) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c) return VE_ERR_NOT_FOUND;
    c->props.set(key, value);
    return VE_OK;
}
double ve_project_get_num(ve_project *p, ve_id id, const char *key) {
    if (!p || !key) return 0;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    return c ? c->props.get(key, 0, 0) : 0;
}
int ve_project_set_str(ve_project *p, ve_id id, const char *key, const char *value) {
    if (!p || !key || !value) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c) return VE_ERR_NOT_FOUND;
    c->props.set_str(key, value);
    return VE_OK;
}
const char *ve_project_get_str(ve_project *p, ve_id id, const char *key) {
    if (!p || !key) return "";
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    static thread_local std::string buf;
    buf = c ? c->props.get_str(key) : "";
    return buf.c_str();
}

int ve_project_add_keyframe(ve_project *p, ve_id id, const char *key, double time, double value) {
    if (!p || !key) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c) return VE_ERR_NOT_FOUND;
    c->props.add_keyframe(key, time, value);
    return VE_OK;
}
int ve_project_clear_keyframes(ve_project *p, ve_id id, const char *key) {
    if (!p || !key) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c) return VE_ERR_NOT_FOUND;
    c->props.clear_keyframes(key);
    return VE_OK;
}

int ve_project_add_effect(ve_project *p, ve_id id, const char *effect_id) {
    if (!p || !effect_id) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c) return VE_ERR_NOT_FOUND;
    EffectInstance inst;
    inst.id = effect_id;
    if (const EffectDef *def = GpuProcessor::instance().find(effect_id)) {
        for (const auto &pd : def->params) inst.params[pd.name] = pd.def;
    }
    inst.lua_callback = p->engine->lua ? p->engine->lua->effect_callback_ref(effect_id) : 0;
    c->effects.push_back(inst);
    return VE_OK;
}
int ve_project_remove_effect(ve_project *p, ve_id id, int index) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c || index < 0 || index >= (int)c->effects.size()) return VE_ERR_NOT_FOUND;
    c->effects.erase(c->effects.begin() + index);
    return VE_OK;
}
int ve_project_set_effect_param(ve_project *p, ve_id id, int index, const char *param, double value) {
    if (!p || !param) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c || index < 0 || index >= (int)c->effects.size()) return VE_ERR_NOT_FOUND;
    c->effects[index].params[param] = value;
    return VE_OK;
}
int ve_project_enable_effect(ve_project *p, ve_id id, int index, int enabled) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    auto *c = p->engine->project->find(id);
    if (!c || index < 0 || index >= (int)c->effects.size()) return VE_ERR_NOT_FOUND;
    c->effects[index].enabled = enabled != 0;
    return VE_OK;
}

int ve_project_undo(ve_project *p) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->undo() ? VE_OK : VE_ERR_NOT_FOUND;
}
int ve_project_redo(ve_project *p) {
    if (!p) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(p->engine->mu);
    return p->engine->project->redo() ? VE_OK : VE_ERR_NOT_FOUND;
}

/* ---- Rendering -------------------------------------------------------------- */
int ve_render_rgba(ve_engine *e, ve_project *p, double time,
                   uint8_t *rgba, int width, int height) {
    if (!e || !p || !rgba || width <= 0 || height <= 0) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    double dms = 0;
    auto t0 = std::chrono::steady_clock::now();
    Frame f = e->project->render_video(
        [e](const std::string &id) { return e->resolver(id); },
        time, width, height, &dms, make_lua_hook(e), nullptr);
    auto t1 = std::chrono::steady_clock::now();
    e->render_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    e->decode_ms = dms;
    e->frames_rendered++;
    memcpy(rgba, f.pixels(), (size_t)width * height * 4);
    return VE_OK;
}

int ve_render_jpeg(ve_engine *e, ve_project *p, double time, int width, int height,
                   uint8_t **out_data, int *out_len, int quality) {
    if (!e || !out_data || !out_len || width <= 0 || height <= 0) return VE_ERR_INVALID;
    (void)p; // project ops always target the engine's active project
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    double dms = 0;
    auto t0 = std::chrono::steady_clock::now();
    Frame f = e->project->render_video(
        [e](const std::string &id) { return e->resolver(id); },
        time, width, height, &dms, make_lua_hook(e), nullptr);
    auto t1 = std::chrono::steady_clock::now();
    e->render_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    e->decode_ms = dms;
    e->frames_rendered++;
    auto jpg = encode_jpeg(f.pixels(), width, height, quality > 0 ? quality : 85);
    if (jpg.empty()) return VE_ERR_ENCODE;
    *out_data = (uint8_t *)malloc(jpg.size());
    memcpy(*out_data, jpg.data(), jpg.size());
    *out_len = (int)jpg.size();
    return VE_OK;
}

int ve_render_audio(ve_engine *e, ve_project *p, double start, double duration,
                    int sample_rate, float **out_left, float **out_right, int *out_frames) {
    if (!e || !out_left || !out_right || !out_frames) return VE_ERR_INVALID;
    (void)p;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto t0 = std::chrono::steady_clock::now();
    auto segs = build_audio_segments(*e->project);
    std::vector<float> L, R;
    e->mixer.mix(segs, start, duration, sample_rate, L, R,
                 [e](const std::string &id) { return e->resolver(id); },
                 e->project->master_gain);
    auto t1 = std::chrono::steady_clock::now();
    e->audio_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    *out_frames = (int)L.size();
    *out_left = (float *)malloc(L.size() * sizeof(float));
    *out_right = (float *)malloc(R.size() * sizeof(float));
    memcpy(*out_left, L.data(), L.size() * sizeof(float));
    memcpy(*out_right, R.data(), R.size() * sizeof(float));
    return VE_OK;
}

int ve_render_waveform(ve_engine *e, ve_project *p, const char *media_id,
                       int buckets, float *out_peaks) {
    (void)p;
    if (!e || !media_id || !out_peaks || buckets <= 0) return VE_ERR_INVALID;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto peaks = e->mixer.waveform(media_id, buckets,
                                   [e](const std::string &id) { return e->resolver(id); });
    for (int i = 0; i < buckets && i < (int)peaks.size(); ++i) out_peaks[i] = peaks[i];
    return VE_OK;
}

int ve_export_start(ve_engine *e, ve_project *p, const char *path, int width, int height) {
    if (!e || !path) return VE_ERR_INVALID;
    (void)p;
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    if (e->export_job.active.load()) return VE_ERR_BUSY;
    int w = width > 0 ? width : e->project->profile.width;
    int h = height > 0 ? height : e->project->profile.height;
    e->export_job.active = true;
    e->export_job.cancel = false;
    e->export_job.progress = 0;
    e->export_job.status = "queued";
    e->export_job.path = path;
    std::string out = path;
    std::thread([e, out, w, h] { export_worker(e, out, w, h); }).detach();
    return VE_OK;
}

int ve_export_progress(ve_engine *e, double *progress, char *status, size_t status_len) {
    if (!e) return VE_ERR_INVALID;
    if (progress) *progress = e->export_job.progress.load();
    if (status && status_len) snprintf(status, status_len, "%s", e->export_job.status.c_str());
    return VE_OK;
}

void ve_export_cancel(ve_engine *e) {
    if (e) e->export_job.cancel = true;
}

/* ---- Lua -------------------------------------------------------------------- */
int ve_lua_exec(ve_engine *e, const char *code, char *err, size_t err_len) {
    if (!e || !code || !e->lua) return VE_ERR_INVALID;
    std::string msg;
    bool ok = e->lua->exec(code, &msg);
    if (err && err_len) snprintf(err, err_len, "%s", msg.c_str());
    return ok ? VE_OK : VE_ERR_LUA;
}

int ve_lua_dofile(ve_engine *e, const char *path, char *err, size_t err_len) {
    if (!e || !path || !e->lua) return VE_ERR_INVALID;
    std::string msg;
    bool ok = e->lua->dofile(path, &msg);
    if (err && err_len) snprintf(err, err_len, "%s", msg.c_str());
    return ok ? VE_OK : VE_ERR_LUA;
}

int ve_lua_call(ve_engine *e, const char *function, const char *json_args,
                char *out_json, size_t out_len) {
    if (!e || !function || !e->lua) return VE_ERR_INVALID;
    Json arg = Json::object();
    if (json_args && *json_args) {
        std::string jerr;
        if (!Json::parse(json_args, arg, &jerr)) return VE_ERR_INVALID;
    }
    Json out;
    std::string msg;
    if (!e->lua->call(function, arg, &out, &msg)) return VE_ERR_LUA;
    if (out_json && out_len) snprintf(out_json, out_len, "%s", out.dump().c_str());
    return VE_OK;
}

int ve_lua_reload(ve_engine *e, char *err, size_t err_len) {
    if (!e || !e->lua) return VE_ERR_INVALID;
    std::string msg;
    bool ok = e->lua->reload(&msg);
    if (err && err_len) snprintf(err, err_len, "%s", msg.c_str());
    return ok ? VE_OK : VE_ERR_LUA;
}

void ve_free(void *ptr) { free(ptr); }

} // extern "C"

/* ---- Native GUI C API --------------------------------------------------------- */
int ve_ui_start(ve_engine *e, int w, int h, int force_headless) {
    if (!e) return VE_ERR_INVALID;
    if (!e->ui) e->ui = std::make_unique<ve::NativeUI>(e);
    if (!e->ui->start(w > 0 ? w : 1440, h > 0 ? h : 860, force_headless != 0)) return VE_ERR_IO;
    e->ui_mode = true;
    e->ui_flavor = force_headless ? 1 : 0;
    return VE_OK;
}
int ve_ui_run(ve_engine *e) {
    if (!e || !e->ui) return VE_ERR_INVALID;
    return e->ui->run();
}
void ve_ui_stop(ve_engine *e) {
    if (e && e->ui) { e->ui->stop(); e->ui_mode = false; }
}
int ve_ui_headless(const ve_engine *e) { return e && e->ui && e->ui->headless() ? 1 : 0; }
const char *ve_ui_backend(const ve_engine *e) {
    static thread_local std::string s;
    s = e && e->ui ? e->ui->backend() : "none";
    return s.c_str();
}
int ve_ui_width(const ve_engine *e) { return e && e->ui ? e->ui->width() : 0; }
int ve_ui_height(const ve_engine *e) { return e && e->ui ? e->ui->height() : 0; }
int ve_ui_snapshot_jpeg(ve_engine *e, int quality, uint8_t **out_data, int *out_len) {
    if (!e || !e->ui || !out_data || !out_len) return VE_ERR_INVALID;
    auto jpg = e->ui->snapshot_jpeg(quality > 0 ? quality : 78);
    if (jpg.empty()) return VE_ERR_ENCODE;
    *out_data = (uint8_t *)malloc(jpg.size());
    memcpy(*out_data, jpg.data(), jpg.size());
    *out_len = (int)jpg.size();
    return VE_OK;
}
int ve_ui_event(ve_engine *e, const char *type, float x, float y, int button, const char *text) {
    if (!e || !e->ui || !type) return VE_ERR_INVALID;
    ve::GuiEvent ev;
    ev.type = type; ev.x = x; ev.y = y; ev.button = button;
    if (text) ev.text = text;
    e->ui->push_event(ev);
    return VE_OK;
}
int ve_ui_event_json(ve_engine *e, const char *json) {
    if (!e || !e->ui || !json) return VE_ERR_INVALID;
    ve::Json j;
    if (!ve::Json::parse(json, j)) return VE_ERR_INVALID;
    ve::GuiEvent ev;
    ev.type = j["type"].as_str();
    if (ev.type.empty()) return VE_ERR_INVALID;
    ev.x = (float)j["x"].as_num(0); ev.y = (float)j["y"].as_num(0);
    ev.button = j["button"].as_int(0);
    ev.key = j["key"].as_int(0);
    ev.delta = (float)j["delta"].as_num(0);
    ev.text = j["text"].as_str();
    ev.shift = j["shift"].as_bool(false);
    ev.ctrl = j["ctrl"].as_bool(false);
    e->ui->push_event(ev);
    return VE_OK;
}
