/* Engine instance: owns the C++ subsystems and glues the C API together. */
#ifndef VE_ENGINE_HPP
#define VE_ENGINE_HPP

#include "ve_api.h"
#include "ve_audio.hpp"
#include "ve_http.hpp"
#include "ve_json.hpp"
#include "ve_lua.hpp"
#include "ve_ui.hpp"
#include "ve_media.hpp"
#include "ve_memory.hpp"
#include "ve_timeline.hpp"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>

struct ve_engine {
    std::string root;
    mutable std::recursive_mutex mu; // recursive: Lua effect callbacks re-enter bindings
    std::unique_ptr<ve::Project> project;
    std::unique_ptr<ve::LuaVM> lua;
    std::unique_ptr<ve::HttpServer> http;
    std::unique_ptr<ve::NativeUI> ui;
    bool ui_mode = false;      // native window loop owns the main thread
    int ui_flavor = 0;         // 0 native window, 1 headless remote display
    std::map<std::string, std::shared_ptr<ve::MediaSource>> media;
    std::map<std::string, ve::MediaInfo> media_info;
    ve::AudioMixer mixer;
    ve::Arena arena{1 << 20};

    double playhead = 0;
    bool playing = false;
    int lua_output_ref = 0;
    std::string lua_output;

    struct ExportJob {
        std::atomic<bool> active{false};
        std::atomic<bool> cancel{false};
        std::atomic<double> progress{0};
        std::string status = "idle", path, error;
    } export_job;

    double render_ms = 0, decode_ms = 0, audio_ms = 0;
    int frames_rendered = 0;

    std::shared_ptr<ve::MediaSource> resolver(const std::string &id) {
        auto it = media.find(id);
        return it == media.end() ? nullptr : it->second;
    }
    ve::Json state_json();
    ve::Json media_json();
    ve::Json catalog_json();
    bool import_media(const std::string &path, std::string *out_id);
    bool scan_media();
};

struct ve_project {
    ve_engine *engine;
};

#endif
