#include "ve_lua.hpp"
#include "ve_engine.hpp"
#include "ve_gpu.hpp"
#include "ve_api.h"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

#include <cstdio>
#include <cstring>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace fs = std::filesystem;

namespace ve {

static ve_engine *engine_of(lua_State *L) {
    lua_getglobal(L, "__ve_engine");
    void *p = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return (ve_engine *)p;
}

static ve::Project *project_of(lua_State *L) {
    auto *e = engine_of(L);
    return e ? e->project.get() : nullptr;
}

static void push_json(lua_State *L, const Json &j) {
    switch (j.type) {
        case Json::Null: lua_pushnil(L); break;
        case Json::Bool: lua_pushboolean(L, j.b ? 1 : 0); break;
        case Json::Number: lua_pushnumber(L, j.num); break;
        case Json::String: lua_pushlstring(L, j.str.data(), j.str.size()); break;
        case Json::Array: {
            lua_newtable(L);
            for (size_t i = 0; i < j.arr.size(); ++i) {
                push_json(L, j.arr[i]);
                lua_rawseti(L, -2, (int)i + 1);
            }
            break;
        }
        case Json::Object: {
            lua_newtable(L);
            for (const auto &kv : j.obj) {
                lua_pushlstring(L, kv.first.data(), kv.first.size());
                push_json(L, kv.second);
                lua_rawset(L, -3);
            }
            break;
        }
    }
}

static Json to_json(lua_State *L, int idx, int depth = 0) {
    if (depth > 24) return Json(nullptr);
    int t = lua_type(L, idx);
    if (t == LUA_TNIL) return Json(nullptr);
    if (t == LUA_TBOOLEAN) return Json(lua_toboolean(L, idx) != 0);
    if (t == LUA_TNUMBER) return Json(lua_tonumber(L, idx));
    if (t == LUA_TSTRING) {
        size_t len = 0;
        const char *s = lua_tolstring(L, idx, &len);
        return Json(std::string(s, len));
    }
    if (t != LUA_TTABLE) return Json(lua_tostring(L, idx) ? lua_tostring(L, idx) : "");
    bool is_array = true;
    size_t count = 0;
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        ++count;
        if (lua_type(L, -2) != LUA_TNUMBER ||
            (int)lua_tointeger(L, -2) < 1 ||
            lua_tonumber(L, -2) != (double)lua_tointeger(L, -2)) is_array = false;
        lua_pop(L, 1);
    }
    if (is_array && count == 0) is_array = true;
    if (is_array) {
        Json arr = Json::array();
        for (size_t i = 1; i <= count; ++i) {
            lua_rawgeti(L, idx, (int)i);
            arr.push(to_json(L, lua_gettop(L), depth + 1));
            lua_pop(L, 1);
        }
        return arr;
    }
    Json obj = Json::object();
    lua_pushnil(L);
    while (lua_next(L, idx) != 0) {
        std::string key = lua_tostring(L, -2) ? lua_tostring(L, -2) : "";
        obj[key] = to_json(L, lua_gettop(L), depth + 1);
        lua_pop(L, 1);
    }
    return obj;
}

/* ---- Core bindings --------------------------------------------------------- */
static int b_version(lua_State *L) {
    lua_pushstring(L, VE_VERSION);
    return 1;
}
static int b_log(lua_State *L) {
    auto *e = engine_of(L);
    int n = lua_gettop(L);
    std::string msg;
    for (int i = 1; i <= n; ++i) {
        if (i > 1) msg += "\t";
        const char *s = lua_tostring(L, i);
        msg += s ? s : luaL_typename(L, i);
    }
    if (e) {
        e->lua_output += msg + "\n";
        if (e->lua_output.size() > 32768) e->lua_output.erase(0, e->lua_output.size() - 32768);
    }
    printf("[lua] %s\n", msg.c_str());
    fflush(stdout);
    return 0;
}
static int b_now(lua_State *L) {
    lua_pushnumber(L, (double)clock() / CLOCKS_PER_SEC);
    return 1;
}
static int b_stats(lua_State *L) {
    auto *e = engine_of(L);
    ve_stats s{};
    ve_engine_stats(e, &s);
    Json j = Json::object();
    j["render_ms"] = s.render_ms; j["decode_ms"] = s.decode_ms;
    j["audio_ms"] = s.audio_ms; j["frames_rendered"] = s.frames_rendered;
    j["cache_entries"] = s.cache_entries; j["pool_bytes"] = (double)s.pool_bytes;
    j["gpu_backend"] = s.gpu_backend; j["audio_backend"] = s.audio_backend;
    j["ffmpeg_version"] = s.ffmpeg_version; j["luajit_version"] = s.luajit_version;
    push_json(L, j);
    return 1;
}

/* ---- Media ----------------------------------------------------------------- */
static int b_media_list(lua_State *L) {
    auto *e = engine_of(L);
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    push_json(L, e->media_json());
    return 1;
}
static int b_media_info(lua_State *L) {
    auto *e = engine_of(L);
    std::string id = luaL_checkstring(L, 1);
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    auto it = e->media_info.find(id);
    if (it == e->media_info.end()) lua_pushnil(L);
    else {
        Json j = Json::object();
        const auto &m = it->second;
        j["id"] = m.id; j["name"] = m.name; j["path"] = m.path; j["kind"] = m.kind;
        j["codec"] = m.codec; j["duration"] = m.duration; j["width"] = m.width;
        j["height"] = m.height; j["fps"] = m.fps; j["sample_rate"] = m.sample_rate;
        j["channels"] = m.channels; j["has_video"] = m.has_video; j["has_audio"] = m.has_audio;
        push_json(L, j);
    }
    return 1;
}
static int b_media_generate(lua_State *L) {
    auto *e = engine_of(L);
    std::string kind = luaL_checkstring(L, 1);
    std::string name = luaL_optstring(L, 2, "Generated Clip");
    double dur = luaL_optnumber(L, 3, 6.0);
    std::string id;
    {
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        auto info = ve::generate_sample(e->root, kind, name, dur);
        if (info.id.empty()) { lua_pushboolean(L, 0); return 1; }
        id = info.id;
        auto src = ve::MediaSource::open(info.path, id);
        if (src) { e->media[id] = src; e->media_info[id] = info; }
    }
    lua_pushstring(L, id.c_str());
    return 1;
}
static int b_media_scan(lua_State *L) {
    auto *e = engine_of(L);
    lua_pushboolean(L, e->scan_media() ? 1 : 0);
    return 1;
}

/* ---- Project --------------------------------------------------------------- */
static int b_proj_profile(lua_State *L) {
    auto *p = project_of(L);
    if (!p) return 0;
    if (lua_gettop(L) >= 4) {
        p->profile.width = (int)luaL_checkinteger(L, 1);
        p->profile.height = (int)luaL_checkinteger(L, 2);
        p->profile.fps = luaL_checknumber(L, 3);
        p->profile.sample_rate = (int)luaL_checkinteger(L, 4);
    }
    lua_newtable(L);
    lua_pushinteger(L, p->profile.width); lua_setfield(L, -2, "width");
    lua_pushinteger(L, p->profile.height); lua_setfield(L, -2, "height");
    lua_pushnumber(L, p->profile.fps); lua_setfield(L, -2, "fps");
    lua_pushinteger(L, p->profile.sample_rate); lua_setfield(L, -2, "sample_rate");
    return 1;
}
static int b_proj_name(lua_State *L) {
    auto *p = project_of(L);
    if (!p) return 0;
    if (lua_gettop(L) >= 1) p->name = luaL_checkstring(L, 1);
    lua_pushstring(L, p->name.c_str());
    return 1;
}
static int b_proj_duration(lua_State *L) {
    lua_pushnumber(L, project_of(L) ? project_of(L)->duration() : 0);
    return 1;
}
static int b_proj_clips(lua_State *L) {
    auto *e = engine_of(L);
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    push_json(L, e->state_json()["clips"]);
    return 1;
}
static int b_proj_clip(lua_State *L) {
    auto *p = project_of(L);
    ve_id id = (ve_id)luaL_checkinteger(L, 1);
    if (!p) { lua_pushnil(L); return 1; }
    auto *c = p->find(id);
    if (!c) { lua_pushnil(L); return 1; }
    push_json(L, c->to_json());
    return 1;
}
static int b_proj_add_clip(lua_State *L) {
    auto *p = project_of(L);
    std::string mid = luaL_checkstring(L, 1);
    int tr = (int)luaL_checkinteger(L, 2);
    double st = luaL_checknumber(L, 3);
    double off = luaL_optnumber(L, 4, 0);
    double dur = luaL_optnumber(L, 5, 5.0);
    lua_pushnumber(L, (double)(p ? p->add_clip(mid, tr, st, off, dur) : 0));
    return 1;
}
static int b_proj_remove_clip(lua_State *L) {
    auto *p = project_of(L);
    lua_pushboolean(L, p && p->remove_clip((ve_id)luaL_checkinteger(L, 1)) ? 1 : 0);
    return 1;
}
static int b_proj_move_clip(lua_State *L) {
    auto *p = project_of(L);
    lua_pushboolean(L, p && p->move_clip((ve_id)luaL_checkinteger(L, 1),
        (int)luaL_checkinteger(L, 2), luaL_checknumber(L, 3)) ? 1 : 0);
    return 1;
}
static int b_proj_trim_clip(lua_State *L) {
    auto *p = project_of(L);
    lua_pushboolean(L, p && p->trim_clip((ve_id)luaL_checkinteger(L, 1),
        luaL_checknumber(L, 2), luaL_checknumber(L, 3), luaL_checknumber(L, 4)) ? 1 : 0);
    return 1;
}
static int b_proj_split_clip(lua_State *L) {
    auto *p = project_of(L);
    lua_pushnumber(L, (double)(p ? p->split_clip((ve_id)luaL_checkinteger(L, 1),
        luaL_checknumber(L, 2)) : 0));
    return 1;
}
static int b_proj_duplicate_clip(lua_State *L) {
    auto *p = project_of(L);
    lua_pushnumber(L, (double)(p ? p->duplicate_clip((ve_id)luaL_checkinteger(L, 1)) : 0));
    return 1;
}
static int b_proj_set(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushboolean(L, 0); return 1; }
    std::string key = luaL_checkstring(L, 2);
    double v = luaL_checknumber(L, 3);
    c->props.set(key, v);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_set_str(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushboolean(L, 0); return 1; }
    c->props.set_str(luaL_checkstring(L, 2), luaL_checkstring(L, 3));
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_keyframe(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushboolean(L, 0); return 1; }
    c->props.add_keyframe(luaL_checkstring(L, 2), luaL_checknumber(L, 3), luaL_checknumber(L, 4));
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_clear_kf(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (c) c->props.clear_keyframes(luaL_checkstring(L, 2));
    return 0;
}
static int b_proj_add_effect(lua_State *L) {
    auto *e = engine_of(L);
    auto *p = e ? e->project.get() : nullptr;
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushinteger(L, -1); return 1; }
    std::string fx = luaL_checkstring(L, 2);
    EffectInstance inst;
    inst.id = fx;
    if (const EffectDef *def = GpuProcessor::instance().find(fx)) {
        for (const auto &pd : def->params) inst.params[pd.name] = pd.def;
    }
    inst.lua_callback = e->lua ? e->lua->effect_callback_ref(fx) : 0;
    c->effects.push_back(inst);
    lua_pushinteger(L, (int)c->effects.size() - 1);
    return 1;
}
static int b_proj_remove_effect(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushboolean(L, 0); return 1; }
    int idx = (int)luaL_checkinteger(L, 2);
    if (idx < 0 || idx >= (int)c->effects.size()) { lua_pushboolean(L, 0); return 1; }
    c->effects.erase(c->effects.begin() + idx);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_effect_param(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    if (!c) { lua_pushboolean(L, 0); return 1; }
    int idx = (int)luaL_checkinteger(L, 2);
    if (idx < 0 || idx >= (int)c->effects.size()) { lua_pushboolean(L, 0); return 1; }
    c->effects[idx].params[luaL_checkstring(L, 3)] = luaL_checknumber(L, 4);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_undo(lua_State *L) {
    auto *p = project_of(L);
    lua_pushboolean(L, p && p->undo() ? 1 : 0);
    return 1;
}
static int b_proj_redo(lua_State *L) {
    auto *p = project_of(L);
    lua_pushboolean(L, p && p->redo() ? 1 : 0);
    return 1;
}
static int b_proj_save(lua_State *L) {
    auto *e = engine_of(L);
    std::string path = luaL_checkstring(L, 1);
    if (path.find('/') == std::string::npos) path = (fs::path(e->root) / "projects" / path).string();
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(path);
    if (!f) { lua_pushboolean(L, 0); return 1; }
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    f << e->state_json().dump(2);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_load(lua_State *L) {
    auto *e = engine_of(L);
    std::string path = luaL_checkstring(L, 1);
    if (path.find('/') == std::string::npos) path = (fs::path(e->root) / "projects" / path).string();
    std::ifstream f(path);
    if (!f) { lua_pushboolean(L, 0); return 1; }
    std::stringstream ss; ss << f.rdbuf();
    Json j;
    if (!Json::parse(ss.str(), j)) { lua_pushboolean(L, 0); return 1; }
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    lua_pushboolean(L, e->project->load_json(j) ? 1 : 0);
    return 1;
}

/* ---- Effects / plugins ----------------------------------------------------- */
static int b_effects_catalog(lua_State *L) {
    Json arr = Json::array();
    for (const auto &d : GpuProcessor::instance().catalog()) {
        Json j = Json::object();
        j["id"] = d.id; j["name"] = d.name; j["category"] = d.category;
        j["description"] = d.description; j["glsl"] = d.glsl;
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
    push_json(L, arr);
    return 1;
}
static int b_effects_register(lua_State *L) {
    auto *e = engine_of(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    Json spec = to_json(L, 1);
    std::string id = spec["id"].as_str();
    if (id.empty()) return luaL_error(L, "ve.effects.register requires id");
    EffectDef def;
    def.id = id;
    def.name = spec["name"].as_str(id);
    def.category = spec["category"].as_str("Lua");
    def.description = spec["description"].as_str("LuaJIT custom effect");
    def.gpu_shader = !spec["glsl"].as_str().empty();
    def.glsl = spec["glsl"].as_str();
    for (const auto &p : spec["params"].arr) {
        def.params.push_back({p["name"].as_str("amount"), p["label"].as_str(p["name"].as_str("Amount")),
                              p["min"].as_num(0), p["max"].as_num(1), p["def"].as_num(0.5),
                              p["step"].as_num(0.01)});
    }
    if (def.params.empty()) def.params.push_back({"amount", "Amount", 0, 1, 0.5, 0.01});
    GpuProcessor::instance().add_custom(def);
    // Store CPU callback in registry
    lua_getfield(L, 1, "cpu");
    if (lua_isfunction(L, -1)) {
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        if (e && e->lua) e->lua->set_effect_ref(id, ref);
    } else lua_pop(L, 1);
    lua_pushboolean(L, 1);
    return 1;
}

/* ---- Render / export ------------------------------------------------------- */
static int b_render_frame(lua_State *L) {
    auto *e = engine_of(L);
    double t = luaL_optnumber(L, 1, 0);
    int w = (int)luaL_optinteger(L, 2, 640), h = (int)luaL_optinteger(L, 3, 360);
    uint8_t *data = nullptr; int len = 0;
    int rc = ve_render_jpeg(e, nullptr, t, w, h, &data, &len, 85);
    if (rc != VE_OK || !data) { lua_pushnil(L); return 1; }
    lua_pushlstring(L, (const char *)data, len);
    ve_free(data);
    return 1;
}
static int b_export_start(lua_State *L) {
    auto *e = engine_of(L);
    std::string path = luaL_checkstring(L, 1);
    int w = (int)luaL_optinteger(L, 2, 0), h = (int)luaL_optinteger(L, 3, 0);
    lua_pushboolean(L, ve_export_start(e, nullptr, path.c_str(), w, h) == VE_OK ? 1 : 0);
    return 1;
}
static int b_export_progress(lua_State *L) {
    auto *e = engine_of(L);
    double p = 0; char st[256];
    ve_export_progress(e, &p, st, sizeof(st));
    lua_newtable(L);
    lua_pushnumber(L, p); lua_setfield(L, -2, "progress");
    lua_pushstring(L, st); lua_setfield(L, -2, "status");
    lua_pushboolean(L, e->export_job.active.load() ? 1 : 0); lua_setfield(L, -2, "active");
    return 1;
}

/* ---- UI behavior ----------------------------------------------------------- */
static int b_ui_register_panel(lua_State *L) {
    auto *e = engine_of(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    Json spec = to_json(L, 1);
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    // Stored in global Lua table __ve_ui_panels
    lua_getglobal(L, "__ve_ui_panels");
    if (!lua_istable(L, -1)) { lua_pop(L, 1); lua_newtable(L); lua_pushvalue(L, -1); lua_setglobal(L, "__ve_ui_panels"); }
    push_json(L, spec);
    lua_rawseti(L, -2, (int)lua_objlen(L, -2) + 1);
    lua_pop(L, 1);
    return 0;
}
static int b_ui_toast(lua_State *L) {
    auto *e = engine_of(L);
    std::string msg = luaL_checkstring(L, 1);
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    e->lua_output += "[toast] " + msg + "\n";
    return 0;
}
static int b_ui_playhead(lua_State *L) {
    auto *e = engine_of(L);
    if (lua_gettop(L) > 0) e->playhead = std::max(0.0, luaL_checknumber(L, 1));
    lua_pushnumber(L, e->playhead);
    return 1;
}

/* ---- JSON / FS / system ---------------------------------------------------- */
static int b_json_decode(lua_State *L) {
    Json j;
    std::string err;
    if (!Json::parse(luaL_checkstring(L, 1), j, &err)) return luaL_error(L, "invalid JSON: %s", err.c_str());
    push_json(L, j);
    return 1;
}
static int b_json_encode(lua_State *L) {
    push_json(L, to_json(L, 1));
    return 1;
}
static int b_fs_read(lua_State *L) {
    std::ifstream f(luaL_checkstring(L, 1), std::ios::binary);
    if (!f) { lua_pushnil(L); return 1; }
    std::stringstream ss; ss << f.rdbuf();
    lua_pushlstring(L, ss.str().data(), ss.str().size());
    return 1;
}
static int b_fs_write(lua_State *L) {
    std::ofstream f(luaL_checkstring(L, 1), std::ios::binary);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 2, &len);
    if (!f) { lua_pushboolean(L, 0); return 1; }
    f.write(s, len);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_fs_list(lua_State *L) {
    std::string dir = luaL_checkstring(L, 1);
    Json arr = Json::array();
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(dir, ec)) {
        arr.push(entry.path().filename().string());
    }
    push_json(L, arr);
    return 1;
}
static int b_gui_refresh(lua_State *L) {
    // Placeholder for future native windowing hook; UI is web-driven.
    return 0;
}


static int b_state(lua_State *L) {
    auto *e = engine_of(L);
    if (!e) { lua_pushnil(L); return 1; }
    std::lock_guard<std::recursive_mutex> lk(e->mu);
    push_json(L, e->state_json());
    return 1;
}
static int b_reload(lua_State *L) {
    auto *e = engine_of(L);
    std::string err;
    bool ok = e && e->lua && e->lua->reload(&err);
    if (!ok && !err.empty()) e->lua_output += err + "\n";
    lua_pushboolean(L, ok);
    return 1;
}
static int b_proj_add_track(lua_State *L) {
    auto *p = project_of(L);
    if (!p) { lua_pushboolean(L, 0); return 1; }
    std::string name = luaL_optstring(L, 1, "Track");
    ve_track_kind kind = (ve_track_kind)(int)luaL_optinteger(L, 2, 0);
    p->add_track(kind, name);
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_toggle_track(lua_State *L) {
    auto *p = project_of(L);
    int idx = (int)luaL_checkinteger(L, 1) - 1; // Lua 1-based
    if (!p || idx < 0 || idx >= (int)p->tracks.size()) { lua_pushboolean(L, 0); return 1; }
    auto &t = p->tracks[idx];
    if (t.kind == VE_TRACK_AUDIO) t.muted = !t.muted; else t.hidden = !t.hidden;
    lua_pushboolean(L, 1);
    return 1;
}
static int b_proj_remove_track(lua_State *L) {
    auto *p = project_of(L);
    int idx = (int)luaL_checkinteger(L, 1) - 1;
    if (!p || idx < 0 || idx >= (int)p->tracks.size() || p->tracks.size() <= 1) { lua_pushboolean(L, 0); return 1; }
    p->push_undo();
    p->tracks.erase(p->tracks.begin() + idx);
    std::vector<Clip> keep;
    for (auto &c : p->clips) {
        if (c.track == idx) continue;
        if (c.track > idx) c.track -= 1;
        keep.push_back(c);
    }
    p->clips = keep;
    lua_pushboolean(L, 1);
    return 1;
}
static int b_export_cancel(lua_State *L) {
    auto *e = engine_of(L);
    ve_export_cancel(e);
    lua_pushboolean(L, 1);
    return 1;
}


static int b_call(lua_State *L) {
    auto *e = engine_of(L);
    if (!e) { lua_pushnil(L); return 1; }
    std::string fn = luaL_checkstring(L, 1);
    Json args = Json::object();
    if (lua_gettop(L) >= 2 && lua_istable(L, 2)) args = to_json(L, 2);
    Json out;
    std::string err;
    if (e->lua->call(fn, args, &out, &err)) push_json(L, out);
    else { lua_pushnil(L); lua_pushstring(L, err.c_str()); return 2; }
    return 1;
}
static int b_proj_enable_effect(lua_State *L) {
    auto *p = project_of(L);
    auto *c = p ? p->find((ve_id)luaL_checkinteger(L, 1)) : nullptr;
    int idx = (int)luaL_checkinteger(L, 2);
    bool en = lua_toboolean(L, 3) != 0;
    if (!c || idx < 0 || idx >= (int)c->effects.size()) { lua_pushboolean(L, 0); return 1; }
    c->effects[idx].enabled = en;
    lua_pushboolean(L, 1);
    return 1;
}

static const luaL_Reg core_funcs[] = {
    {"version", b_version}, {"log", b_log}, {"now", b_now}, {"stats", b_stats},
    {"refresh", b_gui_refresh}, {"state", b_state}, {"reload", b_reload}, {"call", b_call}, {nullptr, nullptr}
};
static const luaL_Reg media_funcs[] = {
    {"list", b_media_list}, {"info", b_media_info}, {"generate", b_media_generate},
    {"scan", b_media_scan}, {nullptr, nullptr}
};
static const luaL_Reg proj_funcs[] = {
    {"profile", b_proj_profile}, {"name", b_proj_name}, {"duration", b_proj_duration},
    {"clips", b_proj_clips}, {"clip", b_proj_clip}, {"add_clip", b_proj_add_clip},
    {"remove_clip", b_proj_remove_clip}, {"move_clip", b_proj_move_clip},
    {"trim_clip", b_proj_trim_clip}, {"split_clip", b_proj_split_clip},
    {"duplicate_clip", b_proj_duplicate_clip}, {"set", b_proj_set},
    {"set_str", b_proj_set_str}, {"keyframe", b_proj_keyframe},
    {"clear_keyframes", b_proj_clear_kf}, {"add_effect", b_proj_add_effect},
    {"remove_effect", b_proj_remove_effect}, {"effect_param", b_proj_effect_param},
    {"undo", b_proj_undo}, {"redo", b_proj_redo}, {"save", b_proj_save}, {"load", b_proj_load},
    {"add_track", b_proj_add_track}, {"toggle_track", b_proj_toggle_track}, {"remove_track", b_proj_remove_track},
    {"enable_effect", b_proj_enable_effect},
    {nullptr, nullptr}
};
static const luaL_Reg effects_funcs[] = {
    {"catalog", b_effects_catalog}, {"register", b_effects_register}, {nullptr, nullptr}
};
static const luaL_Reg render_funcs[] = {
    {"frame", b_render_frame}, {nullptr, nullptr}
};
static const luaL_Reg export_funcs[] = {
    {"start", b_export_start}, {"progress", b_export_progress}, {"cancel", b_export_cancel}, {nullptr, nullptr}
};
static const luaL_Reg ui_funcs[] = {
    {"register_panel", b_ui_register_panel}, {"toast", b_ui_toast},
    {"playhead", b_ui_playhead}, {nullptr, nullptr}
};
static const luaL_Reg json_funcs[] = {
    {"decode", b_json_decode}, {"encode", b_json_encode}, {nullptr, nullptr}
};
static const luaL_Reg fs_funcs[] = {
    {"read", b_fs_read}, {"write", b_fs_write}, {"list", b_fs_list}, {nullptr, nullptr}
};


/* ---- Native GUI bindings (ve.gui.*) --------------------------------------- */
static Canvas *canvas_of(lua_State *L) {
    lua_getglobal(L, "__ve_canvas");
    void *p = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return (Canvas *)p;
}
static uint32_t check_rgba(lua_State *L, int idx) {
    size_t len = 0;
    const char *s = luaL_checklstring(L, idx, &len);
    if (len == 0) return 0;
    if (s[0] == '#') {
        unsigned int r = 0, g = 0, b = 0, a = 255;
        size_t n = len - 1;
        if (n == 6) sscanf(s + 1, "%02x%02x%02x", &r, &g, &b);
        else if (n == 8) sscanf(s + 1, "%02x%02x%02x%02x", &r, &g, &b, &a);
        else if (n == 3) { unsigned int rr, gg, bb; sscanf(s + 1, "%1x%1x%1x", &rr, &gg, &bb); r = rr * 17; g = gg * 17; b = bb * 17; }
        return (r << 24) | (g << 16) | (b << 8) | a;
    }
    return (uint32_t)strtoul(s, nullptr, 10);
}
static int b_gui_clear(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->clear((uint32_t)strtoul(luaL_optstring(L, 1, "0d0f12ff"), nullptr, 16));
    return 0;
}
static int b_gui_rect(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->rect((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                   (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4), check_rgba(L, 5));
    return 0;
}
static int b_gui_round_rect(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->round_rect((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                         (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                         (float)luaL_optnumber(L, 5, 6), check_rgba(L, 6));
    return 0;
}
static int b_gui_round_rect_line(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->round_rect_line((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                              (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                              (float)luaL_optnumber(L, 5, 6), check_rgba(L, 6),
                              (float)luaL_optnumber(L, 7, 1));
    return 0;
}
static int b_gui_rect_line(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->rect_line((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                        (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                        check_rgba(L, 5), (float)luaL_optnumber(L, 6, 1));
    return 0;
}
static int b_gui_gradient(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->gradient_rect((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                            (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                            check_rgba(L, 5), check_rgba(L, 6), lua_toboolean(L, 7) != 0);
    return 0;
}
static int b_gui_circle(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->circle((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                     (float)luaL_checknumber(L, 3), check_rgba(L, 4));
    return 0;
}
static int b_gui_line(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->line((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                   (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                   check_rgba(L, 5), (float)luaL_optnumber(L, 6, 1));
    return 0;
}
static int b_gui_tri(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->tri((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                  (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                  (float)luaL_checknumber(L, 5), (float)luaL_checknumber(L, 6), check_rgba(L, 7));
    return 0;
}
static int b_gui_shadow(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->shadow((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                     (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4),
                     (float)luaL_optnumber(L, 5, 6), check_rgba(L, 6), (float)luaL_optnumber(L, 7, 6));
    return 0;
}
static int b_gui_text(lua_State *L) {
    auto *c = canvas_of(L);
    if (!c) return 0;
    float x = (float)luaL_checknumber(L, 1), y = (float)luaL_checknumber(L, 2);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 3, &len);
    int font = (int)luaL_optinteger(L, 4, 1);
    uint32_t col = check_rgba(L, 5);
    int align = (int)luaL_optinteger(L, 6, 0);
    float adv = c->text(x, y, std::string(s, len), font, col, align);
    lua_pushnumber(L, adv);
    return 1;
}
static int b_gui_text_width(lua_State *L) {
    auto *c = canvas_of(L);
    int font = (int)luaL_optinteger(L, 2, 1);
    size_t len = 0; const char *s = luaL_checklstring(L, 1, &len);
    lua_pushnumber(L, c ? c->text_width(std::string(s, len), font) : 0);
    return 1;
}
static int b_gui_clip(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->push_clip((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2),
                        (float)luaL_checknumber(L, 3), (float)luaL_checknumber(L, 4));
    return 0;
}
static int b_gui_pop_clip(lua_State *L) {
    auto *c = canvas_of(L);
    if (c) c->pop_clip();
    return 0;
}
static int b_gui_image(lua_State *L) {
    auto *c = canvas_of(L);
    auto *e = engine_of(L);
    if (!c || !e || !e->ui) return 0;
    int handle = (int)luaL_checkinteger(L, 1);
    float x = (float)luaL_checknumber(L, 2), y = (float)luaL_checknumber(L, 3);
    float w = (float)luaL_checknumber(L, 4), h = (float)luaL_checknumber(L, 5);
    int alpha = (int)luaL_optinteger(L, 6, 255);
    float round = (float)luaL_optnumber(L, 7, 0);
    int iw = 0, ih = 0;
    const std::vector<uint8_t> *img = e->ui->image_get(handle, &iw, &ih);
    if (!img) return 0;
    if (round > 0) c->image_round(img->data(), iw, ih, x, y, w, h, round, (uint8_t)alpha);
    else c->image(img->data(), iw, ih, x, y, w, h, (uint8_t)alpha, true);
    return 0;
}
static int b_gui_preview(lua_State *L) {
    auto *e = engine_of(L);
    if (!e || !e->ui) { lua_pushinteger(L, 0); return 1; }
    double t = luaL_checknumber(L, 1);
    int w = (int)luaL_optinteger(L, 2, 640), h = (int)luaL_optinteger(L, 3, 360);
    lua_pushinteger(L, e->ui->render_preview(t, w, h));
    return 1;
}
static int b_gui_thumb(lua_State *L) {
    auto *e = engine_of(L);
    if (!e || !e->ui) { lua_pushinteger(L, 0); return 1; }
    std::string id = luaL_checkstring(L, 1);
    int w = (int)luaL_optinteger(L, 2, 160), h = (int)luaL_optinteger(L, 3, 90);
    lua_pushinteger(L, e->ui->decode_thumb(e, id, w, h));
    return 1;
}
static int b_gui_size(lua_State *L) {
    auto *e = engine_of(L);
    lua_newtable(L);
    lua_pushinteger(L, e && e->ui ? e->ui->width() : 0); lua_setfield(L, -2, "w");
    lua_pushinteger(L, e && e->ui ? e->ui->height() : 0); lua_setfield(L, -2, "h");
    return 1;
}
static int b_gui_headless(lua_State *L) {
    auto *e = engine_of(L);
    lua_pushboolean(L, e && e->ui && e->ui->headless());
    return 1;
}
static int b_gui_anim(lua_State *L) {
    lua_pushboolean(L, lua_toboolean(L, 1));
    lua_setglobal(L, "__ve_anim");
    return 0;
}
static int b_gui_toast(lua_State *L) {
    auto *e = engine_of(L);
    const char *msg = luaL_optstring(L, 1, "");
    if (e) { e->lua_output += std::string("[toast] ") + msg + "\n"; }
    lua_pushstring(L, msg);
    return 1;
}
static const luaL_Reg gui_funcs[] = {
    {"clear", b_gui_clear}, {"rect", b_gui_rect}, {"round_rect", b_gui_round_rect},
    {"round_rect_line", b_gui_round_rect_line}, {"rect_line", b_gui_rect_line},
    {"gradient", b_gui_gradient}, {"circle", b_gui_circle}, {"line", b_gui_line},
    {"tri", b_gui_tri}, {"shadow", b_gui_shadow}, {"text", b_gui_text},
    {"text_width", b_gui_text_width}, {"clip", b_gui_clip}, {"pop_clip", b_gui_pop_clip},
    {"image", b_gui_image}, {"preview", b_gui_preview}, {"thumb", b_gui_thumb},
    {"size", b_gui_size}, {"headless", b_gui_headless}, {"anim", b_gui_anim},
    {"toast", b_gui_toast}, {nullptr, nullptr}
};

LuaVM::LuaVM(ve_engine *engine) : L_(luaL_newstate()), eng_(engine) {}

LuaVM::~LuaVM() {
    if (L_) lua_close(L_);
}

static int b_print(lua_State *L) {
    auto *e = engine_of(L);
    int n = lua_gettop(L);
    std::string msg;
    for (int i = 1; i <= n; ++i) {
        if (i > 1) msg += "\t";
        lua_getglobal(L, "tostring");
        lua_pushvalue(L, i);
        lua_call(L, 1, 1);
        const char *s = lua_tostring(L, -1);
        msg += s ? s : "nil";
        lua_pop(L, 1);
    }
    if (e) {
        e->lua_output += msg + "\n";
        if (e->lua_output.size() > 32768) e->lua_output.erase(0, e->lua_output.size() - 32768);
    }
    printf("[lua] %s\n", msg.c_str());
    fflush(stdout);
    return 0;
}

void LuaVM::register_bindings() {
    luaL_openlibs(L_);
    lua_pushcfunction(L_, b_print);
    lua_setglobal(L_, "print");
    lua_pushlightuserdata(L_, eng_);
    lua_setglobal(L_, "__ve_engine");
    luaL_register(L_, "ve", core_funcs);
    luaL_register(L_, "ve.media", media_funcs);
    luaL_register(L_, "ve.project", proj_funcs);
    luaL_register(L_, "ve.effects", effects_funcs);
    luaL_register(L_, "ve.render", render_funcs);
    luaL_register(L_, "ve.export", export_funcs);
    luaL_register(L_, "ve.ui", ui_funcs);
    luaL_register(L_, "ve.json", json_funcs);
    luaL_register(L_, "ve.fs", fs_funcs);
    luaL_register(L_, "ve.gui", gui_funcs);
    lua_newtable(L_);
    lua_setglobal(L_, "__ve_ui_panels");
}

static int traceback(lua_State *L) {
    lua_getglobal(L, "debug");
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "traceback");
        if (lua_isfunction(L, -1)) {
            lua_pushvalue(L, 1);
            lua_call(L, 1, 1);
            return 1;
        }
    }
    return 1;
}

bool LuaVM::init(std::string *err) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    register_bindings();
    return reload(err);
}

bool LuaVM::load_scripts(std::string *err) {
    auto root = fs::path(eng_->root);
    std::vector<std::string> files;
    files.push_back((root / "scripts" / "init.lua").string());
    // Native UI widget tree (immediate-mode, drawn on the C++ canvas)
    if (fs::exists(root / "scripts" / "ui.lua"))
        files.push_back((root / "scripts" / "ui.lua").string());
    for (const auto &d : {root / "scripts" / "plugins", root / "plugins"}) {
        std::error_code ec;
        if (!fs::exists(d, ec)) continue;
        std::vector<std::string> entries;
        for (const auto &e : fs::directory_iterator(d, ec))
            if (e.path().extension() == ".lua") entries.push_back(e.path().string());
        std::sort(entries.begin(), entries.end());
        for (const auto &p : entries) files.push_back(p);
    }
    for (const auto &f : files) {
        if (!fs::exists(f)) continue;
        if (!dofile(f, err)) return false;
    }
    return true;
}

bool LuaVM::reload(std::string *err) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    lua_effects_.clear();
    // Clear UI panels
    lua_newtable(L_); lua_setglobal(L_, "__ve_ui_panels");
    eng_->lua_output.clear();
    return load_scripts(err);
}

bool LuaVM::exec(const std::string &code, std::string *err) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    eng_->lua_output.clear();
    int base = lua_gettop(L_);
    lua_pushcfunction(L_, traceback);
    int tb = lua_gettop(L_);
    if (luaL_loadbuffer(L_, code.c_str(), code.size(), "=console") != 0) {
        if (err) *err = lua_tostring(L_, -1);
        lua_pop(L_, 1);
        return false;
    }
    if (lua_pcall(L_, 0, LUA_MULTRET, tb) != 0) {
        if (err) *err = lua_tostring(L_, -1);
        lua_settop(L_, base);
        return false;
    }
    int nres = lua_gettop(L_) - tb;
    for (int i = 1; i <= nres; ++i) {
        Json v = to_json(tb + i);
        std::string s = v.is_str() ? v.str : v.dump();
        if (!s.empty()) eng_->lua_output += "=> " + s + "\n";
    }
    lua_settop(L_, base);
    return true;
}

bool LuaVM::dofile(const std::string &path, std::string *err) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    int base = lua_gettop(L_);
    lua_pushcfunction(L_, traceback);
    int tb = lua_gettop(L_);
    if (luaL_loadfile(L_, path.c_str()) != 0) {
        if (err) *err = lua_tostring(L_, -1);
        lua_settop(L_, base);
        return false;
    }
    if (lua_pcall(L_, 0, 0, tb) != 0) {
        if (err) *err = lua_tostring(L_, -1);
        lua_settop(L_, base);
        return false;
    }
    lua_settop(L_, base);
    return true;
}

static void get_path(lua_State *L, const std::string &fn) {
    lua_getglobal(L, "_G");
    size_t start = 0;
    while (start < fn.size()) {
        size_t dot = fn.find('.', start);
        std::string part = fn.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!lua_istable(L, -1)) { lua_pop(L, 1); lua_pushnil(L); return; }
        lua_getfield(L, -1, part.c_str());
        lua_remove(L, -2);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
}

bool LuaVM::call(const std::string &fn_name, const Json &arg, Json *out, std::string *err) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    int base = lua_gettop(L_);
    lua_pushcfunction(L_, traceback);
    int tb = lua_gettop(L_);
    get_path(L_, fn_name);
    if (!lua_isfunction(L_, -1)) {
        if (err) *err = "Lua function not found: " + fn_name;
        lua_settop(L_, base);
        return false;
    }
    push_json(arg);
    if (lua_pcall(L_, 1, 1, tb) != 0) {
        if (err) *err = lua_tostring(L_, -1);
        lua_settop(L_, base);
        return false;
    }
    if (out) *out = to_json(lua_gettop(L_));
    lua_settop(L_, base);
    return true;
}

Json LuaVM::export_ui_config() {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    Json j = Json::object();
    Json panels = Json::array(), tools = Json::array(), handlers = Json::array();
    lua_getglobal(L_, "__ve_ui_panels");
    if (lua_istable(L_, -1)) {
        size_t n = lua_objlen(L_, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L_, -1, (int)i);
            panels.push(to_json(lua_gettop(L_)));
            lua_pop(L_, 1);
        }
    }
    lua_pop(L_, 1);
    get_path(L_, "ui.config");
    if (lua_istable(L_, -1)) {
        lua_getfield(L_, -1, "tools");
        if (lua_istable(L_, -1)) {
            size_t n = lua_objlen(L_, -1);
            for (size_t i = 1; i <= n; ++i) {
                lua_rawgeti(L_, -1, (int)i);
                tools.push(to_json(lua_gettop(L_)));
                lua_pop(L_, 1);
            }
        }
        lua_pop(L_, 1);
        lua_getfield(L_, -1, "handlers");
        if (lua_istable(L_, -1)) {
            lua_pushnil(L_);
            while (lua_next(L_, -2) != 0) {
                handlers.push(lua_tostring(L_, -2) ? lua_tostring(L_, -2) : "");
                lua_pop(L_, 1);
            }
        }
        lua_pop(L_, 1);
    }
    lua_pop(L_, 1);
    j["panels"] = panels;
    j["tools"] = tools;
    j["handlers"] = handlers;
    return j;
}

void LuaVM::set_effect_ref(const std::string &id, int ref) {
    lua_effects_[id] = ref;
}

int LuaVM::effect_callback_ref(const std::string &id) const {
    auto it = lua_effects_.find(id);
    return it == lua_effects_.end() ? 0 : it->second;
}

void LuaVM::apply_lua_effect(uint8_t *rgba, int w, int h, double time,
                             const std::map<std::string, double> &params, int ref) {
    if (!L_ || ref == 0) return;
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    int base = lua_gettop(L_);
    lua_rawgeti(L_, LUA_REGISTRYINDEX, ref);
    if (!lua_isfunction(L_, -1)) { lua_settop(L_, base); return; }
    // fn(ptr, w, h, time, params) — ptr is a lightuserdata the plugin can
    // cast via ffi.cast("uint8_t*", ptr) for zero-copy pixel access.
    lua_pushlightuserdata(L_, rgba);
    lua_pushinteger(L_, w);
    lua_pushinteger(L_, h);
    lua_pushnumber(L_, time);
    lua_newtable(L_);
    for (const auto &kv : params) {
        lua_pushstring(L_, kv.first.c_str());
        lua_pushnumber(L_, kv.second);
        lua_rawset(L_, -3);
    }
    if (lua_pcall(L_, 5, 0, 0) != 0) {
        // Plugin errors must never break rendering; log and continue.
        const char *msg = lua_tostring(L_, -1);
        printf("[lua-effect] %s\n", msg ? msg : "unknown error");
        fflush(stdout);
    }
    lua_settop(L_, base);
}

Json LuaVM::plugins() {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    Json arr = Json::array();
    get_path(L_, "ui.plugins");
    if (lua_istable(L_, -1)) {
        size_t n = lua_objlen(L_, -1);
        for (size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L_, -1, (int)i);
            arr.push(to_json(lua_gettop(L_)));
            lua_pop(L_, 1);
        }
    }
    lua_pop(L_, 1);
    return arr;
}

/* ---- LuaVM helper methods --------------------------------------------------- */
Json LuaVM::to_json(int idx, int depth) const {
    return ve::to_json(L_, idx, depth);
}
void LuaVM::push_json(const Json &j) const {
    ve::push_json(L_, j);
}

} // namespace ve

/* ---- Native UI callbacks ------------------------------------------------------ */
namespace ve {
void LuaVM::ui_frame(Canvas &canvas, double time_sec, int vw, int vh) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    if (!L_) return;
    int base = lua_gettop(L_);
    lua_pushlightuserdata(L_, &canvas);
    lua_setglobal(L_, "__ve_canvas");
    lua_getglobal(L_, "ui_frame");
    if (!lua_isfunction(L_, -1)) { lua_settop(L_, base); return; }
    lua_pushnumber(L_, time_sec);
    lua_pushinteger(L_, vw);
    lua_pushinteger(L_, vh);
    if (lua_pcall(L_, 3, 0, 0) != 0) {
        const char *msg = lua_tostring(L_, -1);
        eng_->lua_output += std::string("[ui error] ") + (msg ? msg : "?") + "\n";
        static int64_t last_print_ms = 0;
        auto now_ms = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (now_ms - last_print_ms > 1000) {
            fprintf(stderr, "[ui error] %s\n", msg ? msg : "?");
            last_print_ms = now_ms;
        }
        lua_pop(L_, 1);
    }
    lua_settop(L_, base);
}

void LuaVM::ui_event(const GuiEvent &ev) {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    if (!L_) return;
    int base = lua_gettop(L_);
    lua_getglobal(L_, "ui_event");
    if (!lua_isfunction(L_, -1)) { lua_settop(L_, base); return; }
    lua_newtable(L_);
    lua_pushstring(L_, ev.type.c_str()); lua_setfield(L_, -2, "type");
    lua_pushnumber(L_, ev.x); lua_setfield(L_, -2, "x");
    lua_pushnumber(L_, ev.y); lua_setfield(L_, -2, "y");
    lua_pushinteger(L_, ev.button); lua_setfield(L_, -2, "button");
    lua_pushinteger(L_, ev.key); lua_setfield(L_, -2, "key");
    lua_pushnumber(L_, ev.delta); lua_setfield(L_, -2, "delta");
    lua_pushstring(L_, ev.text.c_str()); lua_setfield(L_, -2, "text");
    lua_pushboolean(L_, ev.shift); lua_setfield(L_, -2, "shift");
    lua_pushboolean(L_, ev.ctrl); lua_setfield(L_, -2, "ctrl");
    if (lua_pcall(L_, 1, 0, 0) != 0) {
        const char *msg = lua_tostring(L_, -1);
        eng_->lua_output += std::string("[ui error] ") + (msg ? msg : "?") + "\n";
        fprintf(stderr, "[ui event error] %s\n", msg ? msg : "?");
        lua_pop(L_, 1);
    }
    lua_settop(L_, base);
}

bool LuaVM::ui_wants_animation() {
    std::lock_guard<std::recursive_mutex> lk(eng_->mu);
    if (!L_) return false;
    lua_getglobal(L_, "__ve_anim");
    bool anim = lua_toboolean(L_, -1) != 0;
    lua_pop(L_, 1);
    return anim;
}
} // namespace ve
