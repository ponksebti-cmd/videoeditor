/* GPU processing pipeline: OpenGL ES 3.0 / EGL headless shader backend with
 * automatic SIMD-friendly CPU fallback executing identical effect kernels.
 * LuaJIT plugins may inject custom per-frame pixel callbacks (zero-copy FFI). */
#ifndef VE_GPU_HPP
#define VE_GPU_HPP

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ve {

struct ParamDef {
    std::string name, label;
    double min = 0, max = 1, def = 0, step = 0.01;
};

struct EffectDef {
    std::string id, name, category, description;
    bool gpu_shader = true;
    std::vector<ParamDef> params;
    std::string glsl; // GLSL ES 3.00 fragment snippet: vec4 process(vec4 c, vec2 uv)
};

struct EffectInstance {
    std::string id;
    bool enabled = true;
    std::map<std::string, double> params;
    int lua_callback = 0; // Lua registry ref when provided by a plugin
};

using LuaEffectFn = std::function<void(uint8_t *rgba, int w, int h, double time,
                                       const std::map<std::string, double> &params, void *lua_ref)>;

class GpuProcessor {
public:
    static GpuProcessor &instance();
    ~GpuProcessor();

    const std::vector<EffectDef> &catalog() const { return catalog_; }
    const EffectDef *find(const std::string &id) const;
    void add_custom(const EffectDef &def);
    std::string backend_name() const;
    bool has_gpu() const { return gpu_ok_; }

    void apply_chain(const uint8_t *src, uint8_t *dst, int w, int h,
                     const std::vector<EffectInstance> &chain, double time,
                     const LuaEffectFn &lua_hook = nullptr, void *lua_state = nullptr);

    void apply_one(const uint8_t *src, uint8_t *dst, int w, int h,
                   const EffectInstance &fx, double time,
                   const LuaEffectFn &lua_hook = nullptr, void *lua_state = nullptr);

private:
    GpuProcessor();
    void init_catalog();
    bool init_gl();
    bool run_gl_shader(const uint8_t *src, uint8_t *dst, int w, int h,
                       const EffectDef &def, const std::map<std::string, double> &params,
                       double time);

    struct GlImpl;
    std::unique_ptr<GlImpl> gl_;
    bool gpu_ok_ = false;
    std::vector<EffectDef> catalog_;
};

} // namespace ve
#endif
