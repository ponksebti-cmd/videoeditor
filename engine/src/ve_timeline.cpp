#include "ve_timeline.hpp"
#include "ve_media.hpp"
#include "ve_audio.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <cstring>

namespace ve {

double PropertyMap::get(const std::string &k, double time, double def) const {
    auto kit = keys.find(k);
    if (kit != keys.end() && !kit->second.empty()) {
        const auto &v = kit->second;
        if (time <= v.front().time) return v.front().value;
        if (time >= v.back().time) return v.back().value;
        for (size_t i = 0; i + 1 < v.size(); ++i) {
            if (time >= v[i].time && time <= v[i+1].time) {
                double span = v[i+1].time - v[i].time;
                double t = span > 1e-9 ? (time - v[i].time) / span : 0;
                t = t * t * (3 - 2 * t); // smoothstep easing
                return v[i].value + (v[i+1].value - v[i].value) * t;
            }
        }
    }
    auto nit = num.find(k);
    return nit == num.end() ? def : nit->second;
}

std::string PropertyMap::get_str(const std::string &k, const std::string &def) const {
    auto it = str.find(k);
    return it == str.end() ? def : it->second;
}

void PropertyMap::add_keyframe(const std::string &k, double time, double value) {
    auto &v = keys[k];
    for (auto &kf : v) {
        if (std::fabs(kf.time - time) < 1e-4) { kf.value = value; return; }
    }
    v.push_back({time, value});
    std::sort(v.begin(), v.end(), [](const Keyframe &a, const Keyframe &b) { return a.time < b.time; });
}

Json PropertyMap::to_json(double time) const {
    Json j = Json::object();
    for (const auto &kv : num) j[kv.first] = get(kv.first, time, kv.second);
    for (const auto &kv : str) j[kv.first] = kv.second;
    if (!keys.empty()) {
        Json kj = Json::object();
        for (const auto &kv : keys) {
            Json arr = Json::array();
            for (const auto &kf : kv.second) {
                Json p = Json::object();
                p["t"] = kf.time; p["v"] = kf.value;
                arr.push(p);
            }
            kj[kv.first] = arr;
        }
        j["keyframes"] = kj;
    }
    return j;
}

Json Clip::to_json(double time) const {
    Json j = Json::object();
    j["id"] = (double)id;
    j["media_id"] = media_id;
    j["track"] = track;
    j["start"] = start;
    j["duration"] = duration;
    j["offset"] = offset;
    j["speed"] = speed;
    j["props"] = props.to_json(time + start);
    Json fx = Json::array();
    for (const auto &e : effects) {
        Json f = Json::object();
        f["id"] = e.id;
        f["enabled"] = e.enabled;
        Json p = Json::object();
        for (const auto &kv : e.params) p[kv.first] = kv.second;
        f["params"] = p;
        fx.push(f);
    }
    j["effects"] = fx;
    return j;
}

Json Track::to_json() const {
    Json j = Json::object();
    j["kind"] = (int)kind;
    j["name"] = name;
    j["muted"] = muted;
    j["hidden"] = hidden;
    j["locked"] = locked;
    j["volume"] = volume;
    return j;
}

Project::Project() {
    tracks.push_back({VE_TRACK_VIDEO, "V2 · Overlay", false, false, false, 1.0});
    tracks.push_back({VE_TRACK_VIDEO, "V1 · Main", false, false, false, 1.0});
    tracks.push_back({VE_TRACK_AUDIO, "A1 · Music", false, false, false, 1.0});
    tracks.push_back({VE_TRACK_AUDIO, "A2 · SFX", false, false, false, 1.0});
}

double Project::duration() const {
    double d = 0;
    for (const auto &c : clips) d = std::max(d, c.start + c.duration);
    return d;
}

Clip *Project::find(ve_id id) {
    for (auto &c : clips) if (c.id == id) return &c;
    return nullptr;
}
const Clip *Project::find(ve_id id) const {
    for (const auto &c : clips) if (c.id == id) return &c;
    return nullptr;
}

void Project::add_track(ve_track_kind kind, const std::string &name) {
    tracks.push_back({kind, name, false, false, false, 1.0});
}

ve_id Project::add_clip(const std::string &media_id, int track, double start,
                        double offset, double duration) {
    push_undo();
    Clip c;
    c.id = next_id_++;
    c.media_id = media_id;
    c.track = std::clamp(track, 0, std::max(0, (int)tracks.size() - 1));
    c.start = std::max(0.0, start);
    c.offset = std::max(0.0, offset);
    c.duration = std::max(0.05, duration);
    c.props.set("opacity", 1.0);
    c.props.set("scale", 1.0);
    c.props.set("x", 0.0);
    c.props.set("y", 0.0);
    c.props.set("rotation", 0.0);
    c.props.set("blend", 0.0);
    c.props.set("fade_in", 0.0);
    c.props.set("fade_out", 0.0);
    c.props.set("gain", 1.0);
    c.props.set("pan", 0.0);
    clips.push_back(c);
    return c.id;
}

bool Project::remove_clip(ve_id id) {
    for (size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].id == id) { push_undo(); clips.erase(clips.begin() + i); return true; }
    }
    return false;
}

bool Project::move_clip(ve_id id, int track, double start) {
    Clip *c = find(id);
    if (!c) return false;
    push_undo();
    c->track = std::clamp(track, 0, std::max(0, (int)tracks.size() - 1));
    c->start = std::max(0.0, start);
    return true;
}

bool Project::trim_clip(ve_id id, double start, double duration, double offset) {
    Clip *c = find(id);
    if (!c) return false;
    push_undo();
    c->start = std::max(0.0, start);
    c->duration = std::max(0.05, duration);
    c->offset = std::max(0.0, offset);
    return true;
}

ve_id Project::split_clip(ve_id id, double at) {
    Clip *c = find(id);
    if (!c || at <= c->start + 0.02 || at >= c->start + c->duration - 0.02) return 0;
    push_undo();
    Clip b = *c;
    b.id = next_id_++;
    b.start = at;
    b.duration = c->start + c->duration - at;
    b.offset = c->offset + (at - c->start) * c->speed;
    c->duration = at - c->start;
    clips.push_back(b);
    return b.id;
}

ve_id Project::duplicate_clip(ve_id id) {
    Clip *c = find(id);
    if (!c) return 0;
    push_undo();
    Clip b = *c;
    b.id = next_id_++;
    b.start = c->start + c->duration;
    clips.push_back(b);
    return b.id;
}

Project::Snapshot Project::capture() const {
    return Snapshot{name, profile, tracks, clips, master_gain};
}
void Project::restore(const Snapshot &s) {
    name = s.name; profile = s.profile; tracks = s.tracks; clips = s.clips; master_gain = s.master_gain;
    for (const auto &c : clips) next_id_ = std::max(next_id_, c.id + 1);
}
void Project::push_undo() {
    undo_.push_back(capture());
    if (undo_.size() > 60) undo_.erase(undo_.begin());
    redo_.clear();
}
bool Project::undo() {
    if (undo_.empty()) return false;
    redo_.push_back(capture());
    restore(undo_.back());
    undo_.pop_back();
    return true;
}
bool Project::redo() {
    if (redo_.empty()) return false;
    undo_.push_back(capture());
    restore(redo_.back());
    redo_.pop_back();
    return true;
}

static inline void blend_pixel(uint8_t *dst, double r, double g, double b, double a, int mode) {
    double dr = dst[0], dg = dst[1], db = dst[2];
    double sr, sg, sb;
    switch (mode) {
        case 1: // screen
            sr = 1 - (1 - dr/255.0)*(1 - r/255.0);
            sg = 1 - (1 - dg/255.0)*(1 - g/255.0);
            sb = 1 - (1 - db/255.0)*(1 - b/255.0);
            sr *= 255; sg *= 255; sb *= 255; break;
        case 2: // multiply
            sr = dr*r/255.0; sg = dg*g/255.0; sb = db*b/255.0; break;
        case 3: // add
            sr = dr + r; sg = dg + g; sb = db + b; break;
        case 4: // overlay
            sr = (dr/255.0 < 0.5) ? 2*(dr/255.0)*(r/255.0) : 1 - 2*(1-dr/255.0)*(1-r/255.0);
            sg = (dg/255.0 < 0.5) ? 2*(dg/255.0)*(g/255.0) : 1 - 2*(1-dg/255.0)*(1-g/255.0);
            sb = (db/255.0 < 0.5) ? 2*(db/255.0)*(b/255.0) : 1 - 2*(1-db/255.0)*(1-b/255.0);
            sr *= 255; sg *= 255; sb *= 255; break;
        default:
            sr = r; sg = g; sb = b; break;
    }
    dst[0] = (uint8_t)std::clamp(dr + (sr - dr)*a, 0.0, 255.0);
    dst[1] = (uint8_t)std::clamp(dg + (sg - dg)*a, 0.0, 255.0);
    dst[2] = (uint8_t)std::clamp(db + (sb - db)*a, 0.0, 255.0);
    dst[3] = 255;
}

static inline void sample_rgba(const uint8_t *src, int sw, int sh,
                               double u, double v, double &r, double &g, double &b) {
    if (u < 0 || u >= sw - 1 || v < 0 || v >= sh - 1) { r = g = b = 0; return; }
    int x = (int)u, y = (int)v;
    double fx = u - x, fy = v - y;
    size_t i00 = ((size_t)y*sw + x)*4;
    size_t i10 = i00 + 4, i01 = i00 + (size_t)sw*4, i11 = i01 + 4;
    for (int c = 0; c < 3; ++c) {
        double p00 = src[i00+c], p10 = src[i10+c], p01 = src[i01+c], p11 = src[i11+c];
        double top = p00*(1-fx) + p10*fx, bot = p01*(1-fx) + p11*fx;
        double val = top*(1-fy) + bot*fy;
        if (c == 0) r = val; else if (c == 1) g = val; else b = val;
    }
}

Frame Project::render_video(const std::function<std::shared_ptr<MediaSource>(const std::string &)> &resolver,
                            double time, int w, int h, double *decode_ms,
                            const LuaEffectFn &lua_hook, void *lua_state) const {
    Frame canvas = make_frame(w, h);
    std::memset(canvas.pixels(), 8, canvas.bytes()); // dark graphite base
    double dms = 0;

    // Sort video clips by track stack order (lower index = higher/upper layer)
    struct Active { const Clip *clip; int layer; };
    std::vector<Active> active;
    for (size_t ti = 0; ti < tracks.size(); ++ti) {
        if (tracks[ti].kind != VE_TRACK_VIDEO || tracks[ti].hidden) continue;
        for (const auto &c : clips) {
            if (c.track != (int)ti) continue;
            if (time < c.start || time >= c.start + c.duration) continue;
            active.push_back({&c, (int)ti});
        }
    }
    // Render bottom-to-top so upper tracks overlay lower ones
    std::sort(active.begin(), active.end(), [](const Active &a, const Active &b) {
        return a.layer > b.layer;
    });

    Frame temp = make_frame(w, h);
    for (const auto &ac : active) {
        const Clip *c = ac.clip;
        auto media = resolver(c->media_id);
        if (!media || !media->info().has_video) continue;
        double local = (time - c->start) * c->speed + c->offset;
        double t0 = (double)clock();
        Frame src = media->video_at(local, w, h);
        dms += (double)(clock() - t0) / CLOCKS_PER_SEC * 1000.0;
        if (!src.valid()) continue;

        // Effects chain on the decoded clip frame
        if (!c->effects.empty()) {
            GpuProcessor::instance().apply_chain(src.pixels(), temp.pixels(), w, h,
                                                 c->effects, time - c->start, lua_hook, lua_state);
            src = temp;
        }

        double scale = c->props.get("scale", time, 1.0);
        double px = c->props.get("x", time, 0.0) * w * 0.5;
        double py = c->props.get("y", time, 0.0) * h * 0.5;
        double rot = c->props.get("rotation", time, 0.0) * M_PI / 180.0;
        double opacity = c->props.get("opacity", time, 1.0);
        int blend = (int)c->props.get("blend", time, 0.0);
        double fin = c->props.get("fade_in", time, 0.0), fout = c->props.get("fade_out", time, 0.0);
        double local_t = time - c->start;
        if (fin > 1e-4) opacity *= std::clamp(local_t / fin, 0.0, 1.0);
        if (fout > 1e-4) opacity *= std::clamp((c->duration - local_t) / fout, 0.0, 1.0);
        if (opacity <= 0.001) continue;
        bool flip_h = c->props.get("flip_h", time, 0.0) > 0.5;
        bool flip_v = c->props.get("flip_v", time, 0.0) > 0.5;
        double cl = c->props.get("crop_l", time, 0.0), cr = c->props.get("crop_r", time, 0.0);
        double ct = c->props.get("crop_t", time, 0.0), cb = c->props.get("crop_b", time, 0.0);

        double cs = std::cos(rot), sn = std::sin(rot);
        double cx = w * 0.5 + px, cy = h * 0.5 + py;
        double inv_scale = 1.0 / std::max(0.01, scale);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                double dx = (x - cx) * inv_scale, dy = (y - cy) * inv_scale;
                double ux = dx*cs + dy*sn + w*0.5;
                double uy = -dx*sn + dy*cs + h*0.5;
                if (flip_h) ux = w - 1 - ux;
                if (flip_v) uy = h - 1 - uy;
                if (ux < w*cl || ux > w*(1-cr) || uy < h*ct || uy > h*(1-cb)) continue;
                double r, g, b;
                sample_rgba(src.pixels(), w, h, ux, uy, r, g, b);
                blend_pixel(canvas.pixels() + ((size_t)y*w+x)*4, r, g, b, opacity, blend);
            }
        }
    }
    if (decode_ms) *decode_ms = dms;
    return canvas;
}

Json Project::to_json(const std::function<std::string(const std::string &)> &media_name,
                      double playhead) const {
    Json j = Json::object();
    j["name"] = name;
    j["duration"] = duration();
    j["playhead"] = playhead;
    j["master_gain"] = master_gain;
    Json prof = Json::object();
    prof["width"] = profile.width; prof["height"] = profile.height;
    prof["fps"] = profile.fps; prof["sample_rate"] = profile.sample_rate;
    j["profile"] = prof;
    Json tr = Json::array();
    for (const auto &t : tracks) tr.push(t.to_json());
    j["tracks"] = tr;
    Json cl = Json::array();
    for (const auto &c : clips) {
        Json x = c.to_json(playhead);
        x["media_name"] = media_name ? media_name(c.media_id) : c.media_id;
        cl.push(x);
    }
    j["clips"] = cl;
    return j;
}

bool Project::load_json(const Json &j) {
    if (!j.is_obj()) return false;
    push_undo();
    name = j["name"].as_str("Untitled Project");
    master_gain = j["master_gain"].as_num(1.0);
    profile.width = j["profile"]["width"].as_int(1280);
    profile.height = j["profile"]["height"].as_int(720);
    profile.fps = j["profile"]["fps"].as_num(24);
    profile.sample_rate = j["profile"]["sample_rate"].as_int(44100);
    tracks.clear(); clips.clear();
    for (const auto &t : j["tracks"].arr) {
        Track tr;
        tr.kind = (ve_track_kind)t["kind"].as_int(0);
        tr.name = t["name"].as_str("Track");
        tr.muted = t["muted"].as_bool(false);
        tr.hidden = t["hidden"].as_bool(false);
        tr.locked = t["locked"].as_bool(false);
        tr.volume = t["volume"].as_num(1.0);
        tracks.push_back(tr);
    }
    if (tracks.empty()) add_track(VE_TRACK_VIDEO, "V1");
    for (const auto &x : j["clips"].arr) {
        Clip c;
        c.id = (ve_id)x["id"].as_num((double)next_id_);
        next_id_ = std::max(next_id_, c.id + 1);
        c.media_id = x["media_id"].as_str();
        c.track = x["track"].as_int(0);
        c.start = x["start"].as_num(0);
        c.duration = x["duration"].as_num(1);
        c.offset = x["offset"].as_num(0);
        c.speed = x["speed"].as_num(1);
        for (const auto &kv : x["props"].obj) {
            if (kv.first == "keyframes") {
                for (const auto &kk : kv.second.obj)
                    for (const auto &kf : kk.second.arr)
                        c.props.add_keyframe(kk.first, kf["t"].as_num(), kf["v"].as_num());
            } else if (kv.second.is_num()) c.props.set(kv.first, kv.second.num);
            else c.props.set_str(kv.first, kv.second.as_str());
        }
        for (const auto &fx : x["effects"].arr) {
            EffectInstance e;
            e.id = fx["id"].as_str();
            e.enabled = fx["enabled"].as_bool(true);
            for (const auto &pk : fx["params"].obj) e.params[pk.first] = pk.second.as_num();
            c.effects.push_back(e);
        }
        clips.push_back(c);
    }
    return true;
}

} // namespace ve
