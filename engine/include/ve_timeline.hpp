/* Timeline data model, keyframe automation, compositor and project state. */
#ifndef VE_TIMELINE_HPP
#define VE_TIMELINE_HPP

#include "ve_api.h"
#include "ve_gpu.hpp"
#include "ve_json.hpp"
#include "ve_memory.hpp"
#include "ve_media.hpp"
#include <map>
#include <string>
#include <vector>

namespace ve {

struct Keyframe { double time = 0, value = 0; };

class PropertyMap {
public:
    std::map<std::string, double> num;
    std::map<std::string, std::string> str;
    std::map<std::string, std::vector<Keyframe>> keys;

    void set(const std::string &k, double v) { num[k] = v; }
    void set_str(const std::string &k, const std::string &v) { str[k] = v; }
    double get(const std::string &k, double time, double def) const;
    std::string get_str(const std::string &k, const std::string &def = "") const;
    void add_keyframe(const std::string &k, double time, double value);
    void clear_keyframes(const std::string &k) { keys.erase(k); }
    Json to_json(double time = 0) const;
};

struct Clip {
    ve_id id = 0;
    std::string media_id;
    int track = 0;
    double start = 0, duration = 1, offset = 0, speed = 1.0;
    PropertyMap props;
    std::vector<EffectInstance> effects;
    Json to_json(double time = 0) const;
};

struct Track {
    ve_track_kind kind = VE_TRACK_VIDEO;
    std::string name;
    bool muted = false, hidden = false, locked = false;
    double volume = 1.0;
    Json to_json() const;
};

class Project {
public:
    std::string name = "Untitled Project";
    ve_profile profile{1280, 720, 24.0, 44100, 2};
    std::vector<Track> tracks;
    std::vector<Clip> clips;
    double master_gain = 1.0;

    Project();
    double duration() const;
    Clip *find(ve_id id);
    const Clip *find(ve_id id) const;
    ve_id add_clip(const std::string &media_id, int track, double start, double offset, double duration);
    bool remove_clip(ve_id id);
    bool move_clip(ve_id id, int track, double start);
    bool trim_clip(ve_id id, double start, double duration, double offset);
    ve_id split_clip(ve_id id, double at);
    ve_id duplicate_clip(ve_id id);
    void add_track(ve_track_kind kind, const std::string &name);

    void push_undo();
    bool undo();
    bool redo();
    void clear_history() { undo_.clear(); redo_.clear(); }

    Frame render_video(const std::function<std::shared_ptr<MediaSource>(const std::string &)> &resolver,
                       double time, int w, int h, double *decode_ms = nullptr,
                       const LuaEffectFn &lua_hook = nullptr, void *lua_state = nullptr) const;
    Json to_json(const std::function<std::string(const std::string &)> &media_name,
                 double playhead = 0) const;
    bool load_json(const Json &j);

private:
    struct Snapshot {
        std::string name;
        ve_profile profile;
        std::vector<Track> tracks;
        std::vector<Clip> clips;
        double master_gain;
    };
    Snapshot capture() const;
    void restore(const Snapshot &s);
    std::vector<Snapshot> undo_, redo_;
    ve_id next_id_ = 1;
};

} // namespace ve
#endif
