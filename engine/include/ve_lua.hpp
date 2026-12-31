/* LuaJIT 2.1 VM: C API bindings, plugin loader, UI behavior & custom effects. */
#ifndef VE_LUA_HPP
#define VE_LUA_HPP

#include "ve_json.hpp"
#include "ve_gui.hpp"
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct lua_State;
struct ve_engine;

namespace ve {

class LuaVM {
public:
    explicit LuaVM(ve_engine *engine);
    ~LuaVM();

    bool init(std::string *err = nullptr);
    bool exec(const std::string &code, std::string *err = nullptr);
    bool dofile(const std::string &path, std::string *err = nullptr);
    bool call(const std::string &fn_name, const Json &arg, Json *out, std::string *err = nullptr);
    bool reload(std::string *err = nullptr);

    lua_State *state() const { return L_; }
    ve_engine *engine() const { return eng_; }

    Json export_ui_config();
    Json plugins();

    /* Native UI loop callbacks (imm-mode Lua widgets drawn on C++ canvas). */
    void ui_frame(Canvas &canvas, double time_sec, int vw, int vh);
    void ui_event(const GuiEvent &ev);
    bool ui_wants_animation();
    void set_effect_ref(const std::string &id, int ref);
    void apply_lua_effect(uint8_t *rgba, int w, int h, double time,
                          const std::map<std::string, double> &params, int ref);

    // Registry ref for a Lua effect callback (int, stored as lightuserdata via intptr_t)
    int effect_callback_ref(const std::string &effect_id) const;

private:
    void register_bindings();
    bool load_scripts(std::string *err);
    Json to_json(int idx, int depth = 0) const;
    void push_json(const Json &j) const;

    lua_State *L_ = nullptr;
    ve_engine *eng_ = nullptr;
    std::map<std::string, int> lua_effects_; // effect id -> lua registry ref
};

} // namespace ve
#endif
