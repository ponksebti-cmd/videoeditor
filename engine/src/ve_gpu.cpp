#include "ve_gpu.hpp"
#include "ve_memory.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <unordered_map>

namespace ve {

static const char *VERT_SHADER =
    "#version 300 es\n"
    "in vec2 a_pos;\n"
    "out vec2 v_uv;\n"
    "void main(){ v_uv = a_pos * 0.5 + 0.5; v_uv.y = 1.0 - v_uv.y; "
    "gl_Position = vec4(a_pos, 0.0, 1.0); }\n";

static std::string make_frag(const std::string &body, int nparams) {
    std::string s = "#version 300 es\nprecision highp float;\n"
                    "uniform sampler2D u_tex;\nuniform float u_time;\n";
    for (int i = 0; i < nparams; ++i) s += "uniform float u_p" + std::to_string(i) + ";\n";
    s += "in vec2 v_uv;\nout vec4 fragColor;\nvoid main(){\n"
         "  vec4 c = texture(u_tex, v_uv);\n  vec2 uv = v_uv;\n  vec4 outColor = c;\n";
    s += body + "\n  fragColor = clamp(outColor, 0.0, 1.0);\n}\n";
    return s;
}

struct GpuProcessor::GlImpl {
    void *egl_lib = nullptr, *gles_lib = nullptr;
    void *display = nullptr, *surface = nullptr, *context = nullptr;
    unsigned program = 0, vao = 0, vbo = 0, tex = 0, fbo = 0;
    int tex_w = 0, tex_h = 0;
    std::unordered_map<std::string, unsigned> programs;
    // Function pointers
    void *(*eglGetDisplay)(void *) = nullptr;
    int (*eglInitialize)(void *, int *, int *) = nullptr;
    int (*eglBindAPI)(unsigned) = nullptr;
    int (*eglChooseConfig)(void *, const int *, void **, int, int *) = nullptr;
    void *(*eglCreatePbufferSurface)(void *, void *, const int *) = nullptr;
    void *(*eglCreateContext)(void *, void *, void *, const int *) = nullptr;
    int (*eglMakeCurrent)(void *, void *, void *, void *) = nullptr;
    unsigned (*glCreateShader)(unsigned) = nullptr;
    void (*glShaderSource)(unsigned, int, const char *const *, const int *) = nullptr;
    void (*glCompileShader)(unsigned) = nullptr;
    void (*glGetShaderiv)(unsigned, unsigned, int *) = nullptr;
    unsigned (*glCreateProgram)() = nullptr;
    void (*glAttachShader)(unsigned, unsigned) = nullptr;
    void (*glLinkProgram)(unsigned) = nullptr;
    void (*glGetProgramiv)(unsigned, unsigned, int *) = nullptr;
    void (*glUseProgram)(unsigned) = nullptr;
    int (*glGetUniformLocation)(unsigned, const char *) = nullptr;
    void (*glUniform1f)(int, float) = nullptr;
    void (*glUniform1i)(int, int) = nullptr;
    void (*glGenTextures)(int, unsigned *) = nullptr;
    void (*glBindTexture)(unsigned, unsigned) = nullptr;
    void (*glTexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *) = nullptr;
    void (*glTexParameteri)(unsigned, unsigned, int) = nullptr;
    void (*glGenFramebuffers)(int, unsigned *) = nullptr;
    void (*glBindFramebuffer)(unsigned, unsigned) = nullptr;
    void (*glFramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int) = nullptr;
    unsigned (*glCheckFramebufferStatus)(unsigned) = nullptr;
    void (*glGenVertexArrays)(int, unsigned *) = nullptr;
    void (*glBindVertexArray)(unsigned) = nullptr;
    void (*glGenBuffers)(int, unsigned *) = nullptr;
    void (*glBindBuffer)(unsigned, unsigned) = nullptr;
    void (*glBufferData)(unsigned, long, const void *, unsigned) = nullptr;
    void (*glEnableVertexAttribArray)(unsigned) = nullptr;
    void (*glVertexAttribPointer)(unsigned, int, unsigned, unsigned char, int, const void *) = nullptr;
    void (*glDrawArrays)(unsigned, int, int) = nullptr;
    void (*glReadPixels)(int, int, int, int, unsigned, unsigned, void *) = nullptr;
    void (*glViewport)(int, int, int, int) = nullptr;
    const unsigned char *(*glGetString)(unsigned) = nullptr;
    std::string renderer;

    template <typename T> bool sym(const char *name, T &out) {
        out = (T)dlsym(gles_lib, name);
        return out != nullptr;
    }
    ~GlImpl() {
        if (context && eglMakeCurrent) eglMakeCurrent(display, nullptr, nullptr, nullptr);
        if (display && egl_lib) {
            using Terminate = int (*)(void *);
            auto fn = (Terminate)dlsym(egl_lib, "eglTerminate");
            if (fn) fn(display);
        }
        if (egl_lib) dlclose(egl_lib);
        if (gles_lib) dlclose(gles_lib);
    }
};

GpuProcessor &GpuProcessor::instance() {
    static GpuProcessor p;
    return p;
}

GpuProcessor::GpuProcessor() : gl_(std::make_unique<GlImpl>()) {
    init_catalog();
    gpu_ok_ = init_gl();
}

GpuProcessor::~GpuProcessor() = default;

bool GpuProcessor::init_gl() {
    auto &g = *gl_;
    g.egl_lib = dlopen("libEGL.so.1", RTLD_LAZY);
    if (!g.egl_lib) return false;
    g.gles_lib = dlopen("libGLESv2.so.1", RTLD_LAZY);
    if (!g.gles_lib) return false;
    g.eglGetDisplay = (decltype(g.eglGetDisplay))dlsym(g.egl_lib, "eglGetDisplay");
    g.eglInitialize = (decltype(g.eglInitialize))dlsym(g.egl_lib, "eglInitialize");
    g.eglBindAPI = (decltype(g.eglBindAPI))dlsym(g.egl_lib, "eglBindAPI");
    g.eglChooseConfig = (decltype(g.eglChooseConfig))dlsym(g.egl_lib, "eglChooseConfig");
    g.eglCreatePbufferSurface = (decltype(g.eglCreatePbufferSurface))dlsym(g.egl_lib, "eglCreatePbufferSurface");
    g.eglCreateContext = (decltype(g.eglCreateContext))dlsym(g.egl_lib, "eglCreateContext");
    g.eglMakeCurrent = (decltype(g.eglMakeCurrent))dlsym(g.egl_lib, "eglMakeCurrent");
    if (!g.eglGetDisplay || !g.eglInitialize || !g.eglChooseConfig ||
        !g.eglCreatePbufferSurface || !g.eglCreateContext || !g.eglMakeCurrent) return false;
    if (!g.sym("glCreateShader", g.glCreateShader) || !g.sym("glShaderSource", g.glShaderSource) ||
        !g.sym("glCompileShader", g.glCompileShader) || !g.sym("glCreateProgram", g.glCreateProgram) ||
        !g.sym("glLinkProgram", g.glLinkProgram) || !g.sym("glGetUniformLocation", g.glGetUniformLocation) ||
        !g.sym("glUniform1f", g.glUniform1f) || !g.sym("glTexImage2D", g.glTexImage2D) ||
        !g.sym("glReadPixels", g.glReadPixels) || !g.sym("glDrawArrays", g.glDrawArrays)) return false;
    g.sym("glGetShaderiv", g.glGetShaderiv);
    g.sym("glAttachShader", g.glAttachShader);
    g.sym("glGetProgramiv", g.glGetProgramiv);
    g.sym("glUseProgram", g.glUseProgram);
    g.sym("glUniform1i", g.glUniform1i);
    g.sym("glGenTextures", g.glGenTextures);
    g.sym("glBindTexture", g.glBindTexture);
    g.sym("glTexParameteri", g.glTexParameteri);
    g.sym("glGenFramebuffers", g.glGenFramebuffers);
    g.sym("glBindFramebuffer", g.glBindFramebuffer);
    g.sym("glFramebufferTexture2D", g.glFramebufferTexture2D);
    g.sym("glCheckFramebufferStatus", g.glCheckFramebufferStatus);
    g.sym("glGenVertexArrays", g.glGenVertexArrays);
    g.sym("glBindVertexArray", g.glBindVertexArray);
    g.sym("glGenBuffers", g.glGenBuffers);
    g.sym("glBindBuffer", g.glBindBuffer);
    g.sym("glBufferData", g.glBufferData);
    g.sym("glEnableVertexAttribArray", g.glEnableVertexAttribArray);
    g.sym("glVertexAttribPointer", g.glVertexAttribPointer);
    g.sym("glViewport", g.glViewport);
    g.sym("glGetString", g.glGetString);

    g.display = g.eglGetDisplay(nullptr);
    int major = 0, minor = 0;
    if (!g.display || !g.eglInitialize(g.display, &major, &minor)) return false;
    g.eglBindAPI(0x30A0); // EGL_OPENGL_ES_API
    const int cfg[] = {
        0x3033, 0x0004,        // EGL_SURFACE_TYPE = PBUFFER_BIT
        0x3040, 0x00000040,    // EGL_RENDERABLE_TYPE = OPENGL_ES3_BIT
        0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8,
        0x3038
    };
    void *configs[4]; int ncfg = 0;
    if (!g.eglChooseConfig(g.display, cfg, configs, 4, &ncfg) || ncfg < 1) return false;
    const int pattr[] = {0x3057, 16, 0x3056, 16, 0x3038}; // WIDTH, HEIGHT, NONE
    g.surface = g.eglCreatePbufferSurface(g.display, configs[0], pattr);
    if (!g.surface) return false;
    const int cattr[] = {0x3098, 3, 0x3038}; // CONTEXT_CLIENT_VERSION = 3
    g.context = g.eglCreateContext(g.display, configs[0], nullptr, cattr);
    if (!g.context || !g.eglMakeCurrent(g.display, g.surface, g.surface, g.context)) return false;
    if (g.glGetString) g.renderer = (const char *)g.glGetString(0x1F01); // GL_RENDERER
    // Full-screen triangle strip quad
    const float verts[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    if (g.glGenVertexArrays) g.glGenVertexArrays(1, &g.vao);
    if (g.glBindVertexArray) g.glBindVertexArray(g.vao);
    g.glGenBuffers(1, &g.vbo);
    g.glBindBuffer(0x8892, g.vbo);
    g.glBufferData(0x8892, sizeof(verts), verts, 0x88E4);
    if (g.glEnableVertexAttribArray && g.glVertexAttribPointer) {
        g.glEnableVertexAttribArray(0);
        g.glVertexAttribPointer(0, 2, 0x1406, 0, 0, nullptr);
    }
    return true;
}

std::string GpuProcessor::backend_name() const {
    if (gpu_ok_ && !gl_->renderer.empty())
        return "OpenGL ES 3.0 · " + gl_->renderer;
    return gpu_ok_ ? "OpenGL ES 3.0 (EGL)" : "CPU SIMD (fallback)";
}

void GpuProcessor::init_catalog() {
    auto P = [](const char *n, const char *l, double mn, double mx, double d, double st = 0.01) {
        return ParamDef{n, l, mn, mx, d, st};
    };
    catalog_.clear();
    catalog_.push_back({"brightness", "Brightness", "Color", "Lift or darken all pixels", true,
        {P("amount", "Amount", -1, 1, 0)},
        "outColor = vec4(c.rgb + u_p0, c.a);"});
    catalog_.push_back({"contrast", "Contrast", "Color", "Adjust tonal separation", true,
        {P("amount", "Amount", -1, 1, 0)},
        "outColor = vec4((c.rgb - 0.5) * (1.0 + u_p0) + 0.5, c.a);"});
    catalog_.push_back({"saturation", "Saturation", "Color", "Vibrance and color intensity", true,
        {P("amount", "Amount", -1, 2, 0)},
        "float l = dot(c.rgb, vec3(0.2126,0.7152,0.0722));\noutColor = vec4(mix(vec3(l), c.rgb, 1.0+u_p0), c.a);"});
    catalog_.push_back({"exposure", "Exposure", "Color", "Stops of light (EV)", true,
        {P("stops", "Stops", -3, 3, 0)},
        "outColor = vec4(c.rgb * pow(2.0, u_p0), c.a);"});
    catalog_.push_back({"hue", "Hue Shift", "Color", "Rotate color wheel", true,
        {P("degrees", "Degrees", -180, 180, 0, 1)},
        "float a = u_p0*0.0174533; mat3 m = mat3(0.213+0.787*cos(a)-0.213*sin(a), 0.213-0.213*cos(a)+0.143*sin(a), 0.213-0.213*cos(a)-0.787*sin(a), 0.715-0.715*cos(a)-0.715*sin(a), 0.715+0.285*cos(a)+0.140*sin(a), 0.715-0.715*cos(a)+0.715*sin(a), 0.072-0.072*cos(a)+0.928*sin(a), 0.072-0.072*cos(a)-0.283*sin(a), 0.072+0.928*cos(a)+0.072*sin(a));\noutColor = vec4(clamp(m*c.rgb,0.0,1.0), c.a);"});
    catalog_.push_back({"vignette", "Vignette", "Light", "Darken frame edges", true,
        {P("strength", "Strength", 0, 1.5, 0.45), P("softness", "Softness", 0.1, 1.5, 0.6)},
        "float d = length(uv - 0.5) * 1.4142;\nfloat v = 1.0 - u_p0 * smoothstep(1.0-u_p1, 1.0, d);\noutColor = vec4(c.rgb * v, c.a);"});
    catalog_.push_back({"blur", "Gaussian Blur", "Blur", "Separable soft focus", true,
        {P("radius", "Radius", 0, 12, 3, 0.5)},
        "vec3 s=vec3(0.0); float wsum=0.0; for(int i=-4;i<=4;i++){float w=exp(-float(i*i)/(2.0*max(0.5,u_p0*u_p0/4.0+0.5))); vec2 o=vec2(float(i)*u_p0/640.0,0.0); s+=texture(u_tex,uv+o).rgb*w; wsum+=w;} for(int i=-4;i<=4;i++){float w=exp(-float(i*i)/(2.0*max(0.5,u_p0*u_p0/4.0+0.5))); vec2 o=vec2(0.0,float(i)*u_p0/360.0); s+=texture(u_tex,uv+o).rgb*w; wsum+=w;} outColor=vec4(s/(wsum*2.0),c.a);"});
    catalog_.push_back({"sharpen", "Sharpen", "Blur", "Unsharp edge enhancement", true,
        {P("amount", "Amount", 0, 2, 0.35)},
        "vec2 o=vec2(1.0/640.0,1.0/360.0); vec3 blur=(texture(u_tex,uv+vec2(o.x,0)).rgb+texture(u_tex,uv-vec2(o.x,0)).rgb+texture(u_tex,uv+vec2(0,o.y)).rgb+texture(u_tex,uv-vec2(0,o.y)).rgb)*0.25; outColor=vec4(c.rgb+(c.rgb-blur)*u_p0,c.a);"});
    catalog_.push_back({"chromatic", "Chromatic Aberration", "Distort", "RGB prism split", true,
        {P("offset", "Offset", 0, 20, 4, 0.5), P("angle", "Angle", 0, 360, 0, 1)},
        "vec2 d = vec2(cos(u_p1*0.0174533), sin(u_p1*0.0174533)) * u_p0 / vec2(640.0,360.0);\noutColor = vec4(texture(u_tex, uv+d).r, c.g, texture(u_tex, uv-d).b, c.a);"});
    catalog_.push_back({"glitch", "Digital Glitch", "Distort", "Time-synced block displacement", true,
        {P("amount", "Amount", 0, 1, 0.5)},
        "float band=floor(uv.y*24.0); float n=fract(sin(band*91.7+floor(u_time*12.0)*13.3)*43758.5); float off=(n-0.5)*0.12*u_p0*step(0.62,n); vec3 g=vec3(texture(u_tex,uv+vec2(off,0)).r,c.g,texture(u_tex,uv-vec2(off,0)).b); float scan=0.92+0.08*sin(uv.y*360.0+u_time*30.0); outColor=vec4(mix(c.rgb,g,step(0.001,u_p0))*scan,c.a);"});
    catalog_.push_back({"grain", "Film Grain", "Texture", "Animated photographic noise", true,
        {P("amount", "Amount", 0, 1, 0.18)},
        "float n=fract(sin(dot(uv*vec2(640.0,360.0)+u_time*37.0,vec2(12.9898,78.233)))*43758.5453)-0.5;\noutColor=vec4(c.rgb+n*u_p0*0.5,c.a);"});
    catalog_.push_back({"posterize", "Posterize", "Color", "Reduce color levels", true,
        {P("levels", "Levels", 2, 16, 5, 1)},
        "outColor=vec4(floor(c.rgb*u_p0)/(u_p0-1.0),c.a);"});
    catalog_.push_back({"sepia", "Sepia", "Color", "Warm vintage monochrome", true,
        {P("amount", "Amount", 0, 1, 1)},
        "vec3 s=vec3(dot(c.rgb,vec3(0.393,0.769,0.189)),dot(c.rgb,vec3(0.349,0.686,0.168)),dot(c.rgb,vec3(0.272,0.534,0.131)));\noutColor=vec4(mix(c.rgb,s,u_p0),c.a);"});
    catalog_.push_back({"colorgrade", "Color Grade", "Color", "Temperature, tint, lift, gamma, gain", true,
        {P("temperature", "Temperature", -1, 1, 0), P("tint", "Tint", -1, 1, 0),
         P("lift", "Lift", -0.5, 0.5, 0), P("gamma", "Gamma", 0.4, 2, 1), P("gain", "Gain", 0.2, 2, 1)},
        "vec3 col=pow(max(pow(max(c.rgb,0.0),vec3(u_p3))*u_p4+u_p2,0.0),vec3(1.0/u_p3)); col.r+=u_p0*0.18; col.b-=u_p0*0.18; col.g+=u_p1*0.12; outColor=vec4(col,c.a);"});
    catalog_.push_back({"duotone", "Duotone", "Color", "Map shadows & highlights to two hues", true,
        {P("shadow_r", "Shadow R", 0, 1, 0.05), P("shadow_g", "Shadow G", 0, 1, 0.05),
         P("shadow_b", "Shadow B", 0, 1, 0.15), P("high_r", "High R", 0, 1, 0.98),
         P("high_g", "High G", 0, 1, 0.35), P("high_b", "High B", 0, 1, 0.55)},
        "float l=dot(c.rgb,vec3(0.299,0.587,0.114)); outColor=vec4(mix(vec3(u_p0,u_p1,u_p2),vec3(u_p3,u_p4,u_p5),l),c.a);"});
    catalog_.push_back({"mirror", "Mirror", "Transform", "Flip horizontally or vertically", true,
        {P("axis", "Axis (0=X, 1=Y)", 0, 1, 0, 1)},
        "vec2 q=uv; if(u_p0<0.5) q.x=1.0-q.x; else q.y=1.0-q.y; outColor=texture(u_tex,q);"});
    catalog_.push_back({"glow", "Bloom Glow", "Light", "Soft luminous highlights", true,
        {P("threshold", "Threshold", 0, 1, 0.6), P("strength", "Strength", 0, 2, 0.6)},
        "vec3 acc=vec3(0.0); for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++){vec3 t=texture(u_tex,uv+vec2(float(x)/160.0,float(y)/90.0)).rgb; acc+=max(t-u_p0,0.0);} outColor=vec4(c.rgb+acc/25.0*u_p1,c.a);"});
    catalog_.push_back({"wave", "Ripple Warp", "Distort", "Sine wave displacement", true,
        {P("amplitude", "Amplitude", 0, 0.05, 0.01, 0.001), P("frequency", "Frequency", 1, 40, 12, 1),
         P("speed", "Speed", -5, 5, 2, 0.1)},
        "vec2 q=uv+vec2(sin(uv.y*u_p1+u_time*u_p2)*u_p0,cos(uv.x*u_p1-u_time*u_p2)*u_p0*0.5);\noutColor=texture(u_tex,q);"});
}

const EffectDef *GpuProcessor::find(const std::string &id) const {
    for (const auto &d : catalog_) if (d.id == id) return &d;
    return nullptr;
}

void GpuProcessor::add_custom(const EffectDef &def) {
    for (auto &d : catalog_) {
        if (d.id == def.id) { d = def; return; }
    }
    catalog_.push_back(def);
}

bool GpuProcessor::run_gl_shader(const uint8_t *src, uint8_t *dst, int w, int h,
                                 const EffectDef &def, const std::map<std::string, double> &params,
                                 double time) {
    auto &g = *gl_;
    if (!gpu_ok_) return false;
    auto pit = g.programs.find(def.id);
    unsigned prog = 0;
    if (pit == g.programs.end()) {
        auto compile = [&](unsigned type, const std::string &code) -> unsigned {
            unsigned sh = g.glCreateShader(type);
            const char *p = code.c_str();
            g.glShaderSource(sh, 1, &p, nullptr);
            g.glCompileShader(sh);
            int ok = 1;
            if (g.glGetShaderiv) g.glGetShaderiv(sh, 0x8B81, &ok); // COMPILE_STATUS
            if (!ok) { return 0; }
            return sh;
        };
        unsigned vs = compile(0x8B31, VERT_SHADER);
        unsigned fs = compile(0x8B30, make_frag(def.glsl, (int)def.params.size()));
        if (!vs || !fs) return false;
        prog = g.glCreateProgram();
        g.glAttachShader(prog, vs);
        g.glAttachShader(prog, fs);
        g.glLinkProgram(prog);
        int ok = 1;
        if (g.glGetProgramiv) g.glGetProgramiv(prog, 0x8B82, &ok); // LINK_STATUS
        if (!ok) return false;
        g.programs[def.id] = prog;
    } else prog = pit->second;

    if (w != g.tex_w || h != g.tex_h) {
        if (!g.tex) g.glGenTextures(1, &g.tex);
        g.glBindTexture(0x0DE1, g.tex);
        g.glTexParameteri(0x0DE1, 0x2801, 0x2601); // MIN_FILTER LINEAR
        g.glTexParameteri(0x0DE1, 0x2800, 0x2601); // MAG_FILTER LINEAR
        g.glTexParameteri(0x0DE1, 0x2802, 0x812F); // WRAP_S CLAMP_TO_EDGE
        g.glTexParameteri(0x0DE1, 0x2803, 0x812F); // WRAP_T CLAMP_TO_EDGE
        g.glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, nullptr); // RGBA8, RGBA, UNSIGNED_BYTE
        if (!g.fbo && g.glGenFramebuffers) g.glGenFramebuffers(1, &g.fbo);
        if (g.fbo && g.glBindFramebuffer) {
            g.glBindFramebuffer(0x8D40, g.fbo);
            g.glFramebufferTexture2D(0x8D40, 0x8CE0, 0x0DE1, g.tex, 0);
        }
        g.tex_w = w; g.tex_h = h;
    }
    g.glBindTexture(0x0DE1, g.tex);
    g.glTexImage2D(0x0DE1, 0, 0x8058, w, h, 0, 0x1908, 0x1401, src);
    if (g.glBindFramebuffer) g.glBindFramebuffer(0x8D40, g.fbo);
    if (g.glViewport) g.glViewport(0, 0, w, h);
    g.glUseProgram(prog);
    int texloc = g.glGetUniformLocation(prog, "u_tex");
    if (texloc >= 0 && g.glUniform1i) g.glUniform1i(texloc, 0);
    int tloc = g.glGetUniformLocation(prog, "u_time");
    if (tloc >= 0) g.glUniform1f(tloc, (float)time);
    for (size_t i = 0; i < def.params.size(); ++i) {
        std::string name = "u_p" + std::to_string(i);
        int loc = g.glGetUniformLocation(prog, name.c_str());
        if (loc >= 0) {
            auto it = params.find(def.params[i].name);
            g.glUniform1f(loc, (float)(it == params.end() ? def.params[i].def : it->second));
        }
    }
    if (g.glBindVertexArray) g.glBindVertexArray(g.vao);
    g.glDrawArrays(0x0004, 0, 4); // TRIANGLE_STRIP
    g.glReadPixels(0, 0, w, h, 0x1908, 0x1401, dst);
    return true;
}

void GpuProcessor::apply_chain(const uint8_t *src, uint8_t *dst, int w, int h,
                               const std::vector<EffectInstance> &chain, double time,
                               const LuaEffectFn &lua_hook, void *lua_state) {
    if (src != dst) std::memcpy(dst, src, (size_t)w * h * 4);
    Frame tmp = make_frame(w, h);
    const uint8_t *cur = dst;
    uint8_t *next = tmp.pixels();
    for (const auto &fx : chain) {
        if (!fx.enabled) continue;
        apply_one(cur, next, w, h, fx, time, lua_hook, lua_state);
        const uint8_t *prev = cur;
        cur = next;
        next = const_cast<uint8_t *>(prev);
    }
    if (cur != dst) std::memcpy(dst, cur, (size_t)w * h * 4);
}

static double P(const std::map<std::string, double> &m, const std::string &k, double def) {
    auto it = m.find(k);
    return it == m.end() ? def : it->second;
}

void GpuProcessor::apply_one(const uint8_t *src, uint8_t *dst, int w, int h,
                             const EffectInstance &fx, double time,
                             const LuaEffectFn &lua_hook, void *lua_state) {
    if (!lua_hook && gpu_ok_ && fx.lua_callback == 0) {
        const EffectDef *def = find(fx.id);
        if (def && run_gl_shader(src, dst, w, h, *def, fx.params, time)) return;
    }
    if (lua_hook && fx.lua_callback) {
        std::memcpy(dst, src, (size_t)w * h * 4);
        lua_hook(dst, w, h, time, fx.params,
                 reinterpret_cast<void *>(static_cast<intptr_t>(fx.lua_callback)));
        return;
    }
    const size_t n = (size_t)w * h;
    const std::string &id = fx.id;
    if (id == "brightness" || id == "contrast" || id == "saturation" ||
        id == "exposure" || id == "posterize" || id == "sepia" || id == "colorgrade") {
        double a = 0, luma_w[3] = {0.2126, 0.7152, 0.0722};
        if (id == "brightness") a = P(fx.params, "amount", 0) * 255.0;
        else if (id == "contrast") a = 1.0 + P(fx.params, "amount", 0);
        else if (id == "saturation") a = 1.0 + P(fx.params, "amount", 0);
        else if (id == "exposure") a = std::pow(2.0, P(fx.params, "stops", 0));
        else if (id == "posterize") a = std::max(2.0, P(fx.params, "levels", 5));
        else if (id == "sepia") a = P(fx.params, "amount", 1);
        double temp = P(fx.params, "temperature", 0), tint = P(fx.params, "tint", 0);
        double lift = P(fx.params, "lift", 0), gamma = P(fx.params, "gamma", 1), gain = P(fx.params, "gain", 1);
        for (size_t i = 0; i < n; ++i) {
            double r = src[i*4] / 255.0, g = src[i*4+1] / 255.0, b = src[i*4+2] / 255.0;
            if (id == "brightness") { r += a/255.0; g += a/255.0; b += a/255.0; }
            else if (id == "contrast") { r = (r-0.5)*a+0.5; g = (g-0.5)*a+0.5; b = (b-0.5)*a+0.5; }
            else if (id == "exposure") { r *= a; g *= a; b *= a; }
            else if (id == "saturation") {
                double l = r*luma_w[0] + g*luma_w[1] + b*luma_w[2];
                r = l + (r-l)*a; g = l + (g-l)*a; b = l + (b-l)*a;
            } else if (id == "posterize") {
                r = std::floor(r*a)/(a-1.0); g = std::floor(g*a)/(a-1.0); b = std::floor(b*a)/(a-1.0);
            } else if (id == "sepia") {
                double sr = r*0.393+g*0.769+b*0.189, sg = r*0.349+g*0.686+b*0.168,
                       sb = r*0.272+g*0.534+b*0.131;
                r += (sr-r)*a; g += (sg-g)*a; b += (sb-b)*a;
            } else if (id == "colorgrade") {
                r = std::pow(std::max(0.0, std::pow(std::max(r,0.0), gamma)*gain+lift), 1.0/gamma)+temp*0.18;
                g = std::pow(std::max(0.0, std::pow(std::max(g,0.0), gamma)*gain+lift), 1.0/gamma)+tint*0.12;
                b = std::pow(std::max(0.0, std::pow(std::max(b,0.0), gamma)*gain+lift), 1.0/gamma)-temp*0.18;
            }
            dst[i*4]   = (uint8_t)(std::clamp(r,0.0,1.0)*255.0);
            dst[i*4+1] = (uint8_t)(std::clamp(g,0.0,1.0)*255.0);
            dst[i*4+2] = (uint8_t)(std::clamp(b,0.0,1.0)*255.0);
            dst[i*4+3] = src[i*4+3];
        }
    } else if (id == "vignette") {
        double strength = P(fx.params, "strength", 0.45), soft = P(fx.params, "softness", 0.6);
        double inner = std::max(0.01, 1.0 - soft);
        for (int y = 0; y < h; ++y) {
            double dy = ((double)y / h - 0.5) * 1.4142;
            for (int x = 0; x < w; ++x) {
                double dx = ((double)x / w - 0.5) * 1.4142;
                double d = std::sqrt(dx*dx + dy*dy);
                double t = std::clamp((d - inner) / std::max(0.01, 1.0 - inner), 0.0, 1.0);
                double v = 1.0 - strength * t * t * (3 - 2*t);
                size_t i = ((size_t)y*w + x)*4;
                dst[i] = (uint8_t)(src[i]*v); dst[i+1] = (uint8_t)(src[i+1]*v);
                dst[i+2] = (uint8_t)(src[i+2]*v); dst[i+3] = src[i+3];
            }
        }
    } else if (id == "blur" || id == "sharpen") {
        int radius = id == "blur" ? (int)std::round(P(fx.params, "radius", 3))
                                  : 1;
        double amount = P(fx.params, "amount", 0.35);
        radius = std::clamp(radius, 0, 16);
        std::vector<float> hor((size_t)w*h*3, 0);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            double r=0,g=0,b=0,ws=0;
            size_t hi = ((size_t)y*w+x)*3;
            for (int k = -radius; k <= radius; ++k) {
                int xx = std::clamp(x+k, 0, w-1);
                float wgt = id == "sharpen" ? (k==0?1.0f:0.0f) : 1.0f;
                size_t si = ((size_t)y*w+xx)*4;
                r += src[si]*wgt; g += src[si+1]*wgt; b += src[si+2]*wgt; ws += wgt;
            }
            hor[hi] = r/ws; hor[hi+1] = g/ws; hor[hi+2] = b/ws;
        }
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            double r=0,g=0,b=0,ws=0;
            for (int k = -radius; k <= radius; ++k) {
                int yy = std::clamp(y+k, 0, h-1);
                float wgt = id == "sharpen" ? (k==0?1.0f:0.0f) : 1.0f;
                size_t hi = ((size_t)yy*w+x)*3;
                r += hor[hi]*wgt; g += hor[hi+1]*wgt; b += hor[hi+2]*wgt; ws += wgt;
            }
            size_t di = ((size_t)y*w+x)*4;
            if (id == "sharpen") {
                r = src[di] + (src[di]-r)*amount;
                g = src[di+1] + (src[di+1]-g)*amount;
                b = src[di+2] + (src[di+2]-b)*amount;
            }
            dst[di] = (uint8_t)std::clamp(r,0.0,255.0);
            dst[di+1] = (uint8_t)std::clamp(g,0.0,255.0);
            dst[di+2] = (uint8_t)std::clamp(b,0.0,255.0);
            dst[di+3] = src[di+3];
        }
    } else if (id == "chromatic" || id == "glitch" || id == "mirror" || id == "wave") {
        double off = P(fx.params, "offset", 4);
        double ang = P(fx.params, "angle", 0) * M_PI / 180.0;
        double amt = P(fx.params, "amount", 0.5);
        double axis = P(fx.params, "axis", 0);
        double amp = P(fx.params, "amplitude", 0.01), freq = P(fx.params, "frequency", 12), spd = P(fx.params, "speed", 2);
        int dx = (int)std::round(std::cos(ang) * off), dy = (int)std::round(std::sin(ang) * off);
        auto at = [&](const uint8_t *p, int x, int y, int ch) -> uint8_t {
            if (id == "mirror") {
                if (axis < 0.5) x = w - 1 - x; else y = h - 1 - y;
            }
            return p[((size_t)std::clamp(y,0,h-1)*w + std::clamp(x,0,w-1))*4 + ch];
        };
        int band = -1; double band_off = 0;
        for (int y = 0; y < h; ++y) {
            int curband = (int)(y / std::max(1.0, h/24.0));
            if (curband != band) {
                band = curband;
                double n = std::fmod(std::sin(band*91.7 + std::floor(time*12.0)*13.3)*43758.5, 1.0);
                if (n < 0) n += 1;
                band_off = n > 0.62 ? (n - 0.5) * 0.12 * amt * w : 0;
                if (amt < 0.001) band_off = 0;
            }
            for (int x = 0; x < w; ++x) {
                size_t di = ((size_t)y*w+x)*4;
                if (id == "mirror") {
                    int sx = axis < 0.5 ? w-1-x : x, sy = axis < 0.5 ? y : h-1-y;
                    size_t si = ((size_t)sy*w+sx)*4;
                    for (int c = 0; c < 4; ++c) dst[di+c] = src[si+c];
                } else if (id == "wave") {
                    double ux = (double)x/w, uy = (double)y/h;
                    int sx = (int)(x + std::sin(uy*freq + time*spd)*amp*w);
                    int sy = (int)(y + std::cos(ux*freq - time*spd)*amp*0.5*h);
                    for (int c = 0; c < 4; ++c) dst[di+c] = at(src, sx, sy, c);
                } else {
                    int bx = (int)(x + band_off);
                    if (id == "glitch" && amt > 0.001) {
                        dst[di]   = at(src, bx+dx, y, 0);
                        dst[di+1] = at(src, bx, y, 1);
                        dst[di+2] = at(src, bx-dx, y, 2);
                        dst[di+3] = src[di+3];
                        double scan = 0.92 + 0.08*std::sin(y*1.0 + time*30.0);
                        dst[di] = (uint8_t)(dst[di]*scan);
                        dst[di+1] = (uint8_t)(dst[di+1]*scan);
                        dst[di+2] = (uint8_t)(dst[di+2]*scan);
                    } else {
                        dst[di]   = at(src, bx+dx, y+dy, 0);
                        dst[di+1] = at(src, bx, y, 1);
                        dst[di+2] = at(src, bx-dx, y-dy, 2);
                        dst[di+3] = src[di+3];
                    }
                }
            }
        }
    } else if (id == "grain" || id == "hue" || id == "duotone" || id == "glow") {
        double a = P(fx.params, "amount", 0.18);
        double deg = P(fx.params, "degrees", 0) * M_PI / 180.0;
        double sr = P(fx.params, "shadow_r", 0.05), sg = P(fx.params, "shadow_g", 0.05), sb = P(fx.params, "shadow_b", 0.15);
        double hr = P(fx.params, "high_r", 0.98), hg = P(fx.params, "high_g", 0.35), hb = P(fx.params, "high_b", 0.55);
        double thr = P(fx.params, "threshold", 0.6), str = P(fx.params, "strength", 0.6);
        float cs = std::cos(deg), sn = std::sin(deg);
        for (size_t i = 0; i < n; ++i) {
            double r = src[i*4]/255.0, g = src[i*4+1]/255.0, b = src[i*4+2]/255.0;
            if (id == "grain") {
                double xx = (double)(i % w), yy = (double)(i / w);
                double nv = std::fmod(std::sin(xx*12.9898 + yy*78.233 + time*37.0)*43758.5453, 1.0);
                if (nv < 0) nv += 1;
                nv -= 0.5;
                r += nv*a*0.5; g += nv*a*0.5; b += nv*a*0.5;
            } else if (id == "hue") {
                double nr = (0.213+0.787*cs-0.213*sn)*r + (0.715-0.715*cs-0.715*sn)*g + (0.072-0.072*cs+0.928*sn)*b;
                double ng = (0.213-0.213*cs+0.143*sn)*r + (0.715+0.285*cs+0.140*sn)*g + (0.072-0.072*cs-0.283*sn)*b;
                double nb = (0.213-0.213*cs-0.787*sn)*r + (0.715-0.715*cs+0.715*sn)*g + (0.072+0.928*cs+0.072*sn)*b;
                r = nr; g = ng; b = nb;
            } else if (id == "duotone") {
                double l = 0.299*r + 0.587*g + 0.114*b;
                r = sr + (hr-sr)*l; g = sg + (hg-sg)*l; b = sb + (hb-sb)*l;
            } else if (id == "glow") {
                double x = (double)(i % w), y = (double)(i / w);
                double ar=0, ag=0, ab=0;
                for (int k = -2; k <= 2; ++k) for (int j = -2; j <= 2; ++j) {
                    size_t si = ((size_t)std::clamp((int)y+k*3,0,h-1)*w + std::clamp((int)x+j*3,0,w-1))*4;
                    ar += std::max(src[si]/255.0 - thr, 0.0);
                    ag += std::max(src[si+1]/255.0 - thr, 0.0);
                    ab += std::max(src[si+2]/255.0 - thr, 0.0);
                }
                r += ar/25.0*str; g += ag/25.0*str; b += ab/25.0*str;
            }
            dst[i*4]   = (uint8_t)(std::clamp(r,0.0,1.0)*255.0);
            dst[i*4+1] = (uint8_t)(std::clamp(g,0.0,1.0)*255.0);
            dst[i*4+2] = (uint8_t)(std::clamp(b,0.0,1.0)*255.0);
            dst[i*4+3] = src[i*4+3];
        }
    } else {
        if (src != dst) std::memcpy(dst, src, (size_t)w*h*4);
    }
}

} // namespace ve
