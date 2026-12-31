/* Native GUI: software rasterizer (rounded rects, gradients, text, images),
 * X11 window backend loaded via dlopen (no dev headers required), and a
 * headless framebuffer backend used for remote preview in sandboxed hosts. */
#include "ve_gui.hpp"
#include "ve_font.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <mutex>

namespace ve {

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

/* ---- UTF-8 ------------------------------------------------------------------ */
std::vector<uint32_t> Canvas::decode_utf8(const std::string &s) {
    std::vector<uint32_t> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = c;
        int extra = 0;
        if (c >= 0xF0) { cp = c & 0x07; extra = 3; }
        else if (c >= 0xE0) { cp = c & 0x0F; extra = 2; }
        else if (c >= 0xC0) { cp = c & 0x1F; extra = 1; }
        ++i;
        for (int k = 0; k < extra && i < s.size(); ++k, ++i)
            cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
        out.push_back(cp);
    }
    return out;
}

/* ---- Font lookup ------------------------------------------------------------ */
struct GlyphInfo { const VEGlyph *g; const VEFont *f; };
static GlyphInfo find_glyph(int font, uint32_t cp) {
    if (font < 0 || font >= kFontCount) font = 1;
    const VEFont &f = kFonts[font];
    for (int i = 0; i < f.glyph_count; ++i)
        if (f.glyphs[i].cp == cp) return {&f.glyphs[i], &f};
    return {nullptr, &f};
}

/* ---- Canvas ------------------------------------------------------------------ */
Canvas::Canvas(uint8_t *rgba, int w, int h) : px_(rgba), w_(w), h_(h) {}

void Canvas::clear(uint32_t rgba) {
    uint8_t r = (rgba >> 24) & 255, g = (rgba >> 16) & 255, b = (rgba >> 8) & 255, a = rgba & 255;
    for (size_t i = 0, n = (size_t)w_ * h_; i < n; ++i) {
        px_[i * 4] = r; px_[i * 4 + 1] = g; px_[i * 4 + 2] = b; px_[i * 4 + 3] = a;
    }
}

inline void Canvas::blend_f(int x, int y, float r, float g, float b, float a) {
    if (x < (int)clip_.x || y < (int)clip_.y ||
        x >= (int)(clip_.x + clip_.w) || y >= (int)(clip_.y + clip_.h) ||
        x < 0 || y < 0 || x >= w_ || y >= h_) return;
    if (a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    uint8_t *p = px_ + ((size_t)y * w_ + x) * 4;
    p[0] = (uint8_t)(r * a + p[0] * (1 - a));
    p[1] = (uint8_t)(g * a + p[1] * (1 - a));
    p[2] = (uint8_t)(b * a + p[2] * (1 - a));
    p[3] = (uint8_t)(255 * a + p[3] * (1 - a));
}

void Canvas::span(int y, float x0, float x1, uint32_t rgba) {
    if (y < (int)clip_.y || y >= (int)(clip_.y + clip_.h) || y < 0 || y >= h_) return;
    x0 = std::max(x0, clip_.x); x1 = std::min(x1, clip_.x + clip_.w);
    x0 = std::max(x0, 0.0f); x1 = std::min(x1, (float)w_);
    float a = (rgba & 255) / 255.0f;
    float r = (rgba >> 24) & 255, g = (rgba >> 16) & 255, b = (rgba >> 8) & 255;
    int ix0 = (int)std::floor(x0), ix1 = (int)std::ceil(x1);
    for (int x = ix0; x < ix1; ++x) {
        float cov = std::min(x1, (float)x + 1) - std::max(x0, (float)x);
        if (cov <= 0) continue;
        blend_f(x, y, r, g, b, a * cov);
    }
}

void Canvas::rect(float x, float y, float w, float h, uint32_t rgba) {
    if (w <= 0 || h <= 0) return;
    float y0 = y, y1 = y + h;
    int iy0 = (int)std::floor(y0), iy1 = (int)std::ceil(y1);
    float a = (rgba & 255) / 255.0f;
    float r = (rgba >> 24) & 255, g = (rgba >> 16) & 255, b = (rgba >> 8) & 255;
    float x0 = x, x1 = x + w;
    int ix0 = (int)std::floor(x0), ix1 = (int)std::ceil(x1);
    for (int iy = iy0; iy < iy1; ++iy) {
        float cy = std::min(y1, (float)iy + 1) - std::max(y0, (float)iy);
        if (cy <= 0) continue;
        for (int ix = ix0; ix < ix1; ++ix) {
            float cx = std::min(x1, (float)ix + 1) - std::max(x0, (float)ix);
            if (cx <= 0) continue;
            blend_f(ix, iy, r, g, b, a * cx * cy);
        }
    }
}

void Canvas::rect_line(float x, float y, float w, float h, uint32_t rgba, float th) {
    rect(x, y, w, th, rgba);
    rect(x, y + h - th, w, th, rgba);
    rect(x, y + th, th, h - 2 * th, rgba);
    rect(x + w - th, y + th, th, h - 2 * th, rgba);
}

static inline float sd_round_box(float px, float py, float hw, float hh, float r) {
    r = std::min(r, std::min(hw, hh));
    float qx = std::fabs(px) - (hw - r), qy = std::fabs(py) - (hh - r);
    float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

void Canvas::round_rect_impl(float x, float y, float w, float h, float r, uint32_t rgba, bool outline, float th) {
    if (w <= 0 || h <= 0) return;
    float hw = w * 0.5f, hh = h * 0.5f, cx = x + hw, cy = y + hh;
    float a = (rgba & 255) / 255.0f;
    float cr = (rgba >> 24) & 255, cg = (rgba >> 16) & 255, cb = (rgba >> 8) & 255;
    int ix0 = (int)std::floor(x) - 1, ix1 = (int)std::ceil(x + w) + 1;
    int iy0 = (int)std::floor(y) - 1, iy1 = (int)std::ceil(y + h) + 1;
    for (int iy = iy0; iy < iy1; ++iy) {
        for (int ix = ix0; ix < ix1; ++ix) {
            float d = sd_round_box(ix + 0.5f - cx, iy + 0.5f - cy, hw, hh, r);
            float cov;
            if (!outline) cov = clampf(0.5f - d, 0.0f, 1.0f);
            else cov = clampf(0.5f - (std::fabs(d + th * 0.5f) - th * 0.5f), 0.0f, 1.0f);
            if (cov > 0) blend_f(ix, iy, cr, cg, cb, a * cov);
        }
    }
}

void Canvas::round_rect(float x, float y, float w, float h, float r, uint32_t rgba) {
    round_rect_impl(x, y, w, h, r, rgba, false, 0);
}
void Canvas::round_rect_line(float x, float y, float w, float h, float r, uint32_t rgba, float th) {
    round_rect_impl(x, y, w, h, r, rgba, true, th);
}

void Canvas::gradient_rect(float x, float y, float w, float h, uint32_t top, uint32_t bottom, bool horizontal) {
    if (w <= 0 || h <= 0) return;
    float a0 = (top & 255) / 255.0f, a1 = (bottom & 255) / 255.0f;
    float r0 = (top >> 24) & 255, g0 = (top >> 16) & 255, b0 = (top >> 8) & 255;
    float r1 = (bottom >> 24) & 255, g1 = (bottom >> 16) & 255, b1 = (bottom >> 8) & 255;
    int ix0 = (int)std::floor(x), ix1 = (int)std::ceil(x + w);
    int iy0 = (int)std::floor(y), iy1 = (int)std::ceil(y + h);
    for (int iy = iy0; iy < iy1; ++iy) {
        float cy = std::min(y + h, (float)iy + 1) - std::max(y, (float)iy);
        if (cy <= 0) continue;
        float ty = clampf((iy + 0.5f - y) / h, 0, 1);
        for (int ix = ix0; ix < ix1; ++ix) {
            float cx = std::min(x + w, (float)ix + 1) - std::max(x, (float)ix);
            if (cx <= 0) continue;
            float t = horizontal ? clampf((ix + 0.5f - x) / w, 0, 1) : ty;
            blend_f(ix, iy, r0 + (r1 - r0) * t, g0 + (g1 - g0) * t, b0 + (b1 - b0) * t,
                    (a0 + (a1 - a0) * t) * cx * cy);
        }
    }
}

void Canvas::circle(float cx, float cy, float r, uint32_t rgba) {
    float a = (rgba & 255) / 255.0f;
    float cr = (rgba >> 24) & 255, cg = (rgba >> 16) & 255, cb = (rgba >> 8) & 255;
    int ix0 = (int)std::floor(cx - r) - 1, ix1 = (int)std::ceil(cx + r) + 1;
    int iy0 = (int)std::floor(cy - r) - 1, iy1 = (int)std::ceil(cy + r) + 1;
    for (int iy = iy0; iy < iy1; ++iy)
        for (int ix = ix0; ix < ix1; ++ix) {
            float dx = ix + 0.5f - cx, dy = iy + 0.5f - cy;
            float d = std::sqrt(dx * dx + dy * dy) - r;
            float cov = clampf(0.5f - d, 0, 1);
            if (cov > 0) blend_f(ix, iy, cr, cg, cb, a * cov);
        }
}

void Canvas::line(float x0, float y0, float x1, float y1, uint32_t rgba, float th) {
    float a = (rgba & 255) / 255.0f;
    float cr = (rgba >> 24) & 255, cg = (rgba >> 16) & 255, cb = (rgba >> 8) & 255;
    float hw = th * 0.5f;
    int ix0 = (int)std::floor(std::min(x0, x1) - hw) - 1, ix1 = (int)std::ceil(std::max(x0, x1) + hw) + 1;
    int iy0 = (int)std::floor(std::min(y0, y1) - hw) - 1, iy1 = (int)std::ceil(std::max(y0, y1) + hw) + 1;
    float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
    if (len2 < 1e-6f) { circle(x0, y0, hw, rgba); return; }
    for (int iy = iy0; iy < iy1; ++iy)
        for (int ix = ix0; ix < ix1; ++ix) {
            float px = ix + 0.5f - x0, py = iy + 0.5f - y0;
            float t = clampf((px * vx + py * vy) / len2, 0, 1);
            float dx = px - vx * t, dy = py - vy * t;
            float d = std::sqrt(dx * dx + dy * dy) - hw;
            float cov = clampf(0.5f - d, 0, 1);
            if (cov > 0) blend_f(ix, iy, cr, cg, cb, a * cov);
        }
}

void Canvas::tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgba) {
    float a = (rgba & 255) / 255.0f;
    float cr = (rgba >> 24) & 255, cg = (rgba >> 16) & 255, cb = (rgba >> 8) & 255;
    float minx = std::min({x0, x1, x2}), maxx = std::max({x0, x1, x2});
    float miny = std::min({y0, y1, y2}), maxy = std::max({y0, y1, y2});
    float area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (std::fabs(area) < 1e-6f) return;
    int ix0 = (int)std::floor(minx), ix1 = (int)std::ceil(maxx);
    int iy0 = (int)std::floor(miny), iy1 = (int)std::ceil(maxy);
    for (int iy = iy0; iy < iy1; ++iy)
        for (int ix = ix0; ix < ix1; ++ix) {
            float px = ix + 0.5f, py = iy + 0.5f;
            float w0 = ((x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)) / area;
            float w1 = ((x2 - x1) * (py - y1) - (px - x1) * (y2 - y1)) / area;
            float w2 = ((x0 - x2) * (py - y2) - (px - x2) * (y0 - y2)) / area;
            if (w0 >= 0 && w1 >= 0 && w2 >= 0) blend_f(ix, iy, cr, cg, cb, a);
        }
}

void Canvas::shadow(float x, float y, float w, float h, float r, uint32_t rgba, float spread) {
    float a = (rgba & 255) / 255.0f;
    if (a <= 0) return;
    float hw = w * 0.5f, hh = h * 0.5f, cx = x + hw, cy = y + hh;
    int ix0 = (int)std::floor(x - spread), ix1 = (int)std::ceil(x + w + spread);
    int iy0 = (int)std::floor(y - spread), iy1 = (int)std::ceil(y + h + spread);
    for (int iy = iy0; iy < iy1; ++iy)
        for (int ix = ix0; ix < ix1; ++ix) {
            float d = sd_round_box(ix + 0.5f - cx, iy + 0.5f - cy, hw, hh, r);
            if (d > spread) continue;
            float t = clampf(1.0f - d / spread, 0, 1);
            blend_f(ix, iy, 0, 0, 0, a * t * t);
        }
}

float Canvas::text(float x, float y, const std::string &utf8, int font, uint32_t rgba, int align) {
    auto cps = decode_utf8(utf8);
    float total = text_width(utf8, font);
    float cx = x;
    if (align == 1) cx = x - total * 0.5f;
    else if (align == 2) cx = x - total;
    float a = (rgba & 255) / 255.0f;
    float cr = (rgba >> 24) & 255, cg = (rgba >> 16) & 255, cb = (rgba >> 8) & 255;
    for (uint32_t cp : cps) {
        GlyphInfo gi = find_glyph(font, cp);
        if (!gi.g) continue;
        const VEGlyph &g = *gi.g;
        const VEFont &f = *gi.f;
        if (g.w > 0 && g.h > 0) {
            int gx = (int)std::round(cx) + g.bx;
            int gy = (int)std::round(y) + g.by;
            for (int row = 0; row < g.h; ++row) {
                const uint8_t *m = f.bitmap + (g.y + row) * f.atlas_w + g.x;
                int dy = gy + row;
                if (dy < (int)clip_.y || dy >= (int)(clip_.y + clip_.h) || dy < 0 || dy >= h_) continue;
                for (int col = 0; col < g.w; ++col) {
                    uint8_t cov = m[col];
                    if (!cov) continue;
                    int dx = gx + col;
                    if (dx < (int)clip_.x || dx >= (int)(clip_.x + clip_.w) || dx < 0 || dx >= w_) continue;
                    blend_f(dx, dy, cr, cg, cb, a * cov / 255.0f);
                }
            }
        }
        cx += g.adv;
    }
    return total;
}

float Canvas::text_width(const std::string &utf8, int font) const {
    auto cps = decode_utf8(utf8);
    float total = 0;
    for (uint32_t cp : cps) {
        GlyphInfo gi = find_glyph(font, cp);
        if (gi.g) total += gi.g->adv;
    }
    return total;
}

int Canvas::text_height(int font) const {
    if (font < 0 || font >= kFontCount) font = 1;
    return kFonts[font].line_height;
}

void Canvas::image(const uint8_t *rgba, int iw, int ih, float x, float y, float w, float h,
                   uint8_t alpha, bool bilinear) {
    if (!rgba || iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    int ix0 = (int)std::floor(x), ix1 = (int)std::ceil(x + w);
    int iy0 = (int)std::floor(y), iy1 = (int)std::ceil(y + h);
    float a0 = alpha / 255.0f;
    for (int iy = iy0; iy < iy1; ++iy) {
        float fy = (iy + 0.5f - y) / h;
        if (fy < 0 || fy >= 1) continue;
        float sy = fy * ih - 0.5f;
        for (int ix = ix0; ix < ix1; ++ix) {
            float fx = (ix + 0.5f - x) / w;
            if (fx < 0 || fx >= 1) continue;
            float sx = fx * iw - 0.5f;
            float r, g, b, a;
            if (bilinear) {
                int x0 = (int)std::floor(sx), y0 = (int)std::floor(sy);
                float tx = sx - x0, ty = sy - y0;
                int x1 = std::min(x0 + 1, iw - 1), y1 = std::min(y0 + 1, ih - 1);
                x0 = std::max(0, std::min(x0, iw - 1)); y0 = std::max(0, std::min(y0, ih - 1));
                const uint8_t *p00 = rgba + ((size_t)y0 * iw + x0) * 4;
                const uint8_t *p10 = rgba + ((size_t)y0 * iw + x1) * 4;
                const uint8_t *p01 = rgba + ((size_t)y1 * iw + x0) * 4;
                const uint8_t *p11 = rgba + ((size_t)y1 * iw + x1) * 4;
                auto lerp = [&](int c) {
                    return (p00[c] * (1 - tx) + p10[c] * tx) * (1 - ty) + (p01[c] * (1 - tx) + p11[c] * tx) * ty;
                };
                r = lerp(0); g = lerp(1); b = lerp(2); a = lerp(3);
            } else {
                int px = std::max(0, std::min((int)sx, iw - 1));
                int py = std::max(0, std::min((int)sy, ih - 1));
                const uint8_t *p = rgba + ((size_t)py * iw + px) * 4;
                r = p[0]; g = p[1]; b = p[2]; a = p[3];
            }
            blend_f(ix, iy, r, g, b, (a / 255.0f) * a0);
        }
    }
}

void Canvas::image_round(const uint8_t *rgba, int iw, int ih, float x, float y, float w, float h,
                         float r, uint8_t alpha) {
    if (!rgba || iw <= 0 || ih <= 0 || w <= 0 || h <= 0) return;
    float hw = w * 0.5f, hh = h * 0.5f, cx = x + hw, cy = y + hh;
    int ix0 = (int)std::floor(x), ix1 = (int)std::ceil(x + w);
    int iy0 = (int)std::floor(y), iy1 = (int)std::ceil(y + h);
    float a0 = alpha / 255.0f;
    for (int iy = iy0; iy < iy1; ++iy) {
        float fy = (iy + 0.5f - y) / h;
        if (fy < 0 || fy >= 1) continue;
        float sy = fy * ih - 0.5f;
        for (int ix = ix0; ix < ix1; ++ix) {
            float fx = (ix + 0.5f - x) / w;
            if (fx < 0 || fx >= 1) continue;
            float d = sd_round_box(ix + 0.5f - cx, iy + 0.5f - cy, hw, hh, r);
            float cov = clampf(0.5f - d, 0, 1);
            if (cov <= 0) continue;
            float sx = fx * iw - 0.5f;
            int x0 = (int)std::floor(sx), y0 = (int)std::floor(sy);
            float tx = sx - x0, ty = sy - y0;
            int x1 = std::min(x0 + 1, iw - 1), y1 = std::min(y0 + 1, ih - 1);
            x0 = std::max(0, std::min(x0, iw - 1)); y0 = std::max(0, std::min(y0, ih - 1));
            const uint8_t *p00 = rgba + ((size_t)y0 * iw + x0) * 4;
            const uint8_t *p10 = rgba + ((size_t)y0 * iw + x1) * 4;
            const uint8_t *p01 = rgba + ((size_t)y1 * iw + x0) * 4;
            const uint8_t *p11 = rgba + ((size_t)y1 * iw + x1) * 4;
            auto lerp = [&](int c) {
                return (p00[c] * (1 - tx) + p10[c] * tx) * (1 - ty) + (p01[c] * (1 - tx) + p11[c] * tx) * ty;
            };
            blend_f(ix, iy, lerp(0), lerp(1), lerp(2), (lerp(3) / 255.0f) * a0 * cov);
        }
    }
}

void Canvas::push_clip(float x, float y, float w, float h) {
    clip_stack_.push_back(clip_);
    float nx = std::max(clip_.x, x), ny = std::max(clip_.y, y);
    float nx2 = std::min(clip_.x + clip_.w, x + w), ny2 = std::min(clip_.y + clip_.h, y + h);
    clip_ = Rect{nx, ny, std::max(0.0f, nx2 - nx), std::max(0.0f, ny2 - ny)};
}
void Canvas::pop_clip() {
    if (!clip_stack_.empty()) { clip_ = clip_stack_.back(); clip_stack_.pop_back(); }
    else clip_ = Rect{0, 0, (float)1e9, (float)1e9};
}

void Canvas::blend(int x, int y, uint32_t rgba, float cov) {
    blend_f(x, y, (rgba >> 24) & 255, (rgba >> 16) & 255, (rgba >> 8) & 255, ((rgba & 255) / 255.0f) * cov);
}

/* ============================================================================
 * Headless window backend (framebuffer + injected events; used with the
 * remote MJPEG preview transport in sandboxed environments).
 * ========================================================================== */
class HeadlessWindow : public GuiWindow {
public:
    bool open(int w, int h, const std::string &) override {
        w_ = w; h_ = h;
        return true;
    }
    void close() override { open_ = false; }
    bool pump(std::vector<GuiEvent> &out) override {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait_for(lk, std::chrono::milliseconds(25), [&] { return !q_.empty() || !open_; });
        while (!q_.empty()) { out.push_back(std::move(q_.front())); q_.pop_front(); }
        return open_;
    }
    void present(const uint8_t *) override {}
    int width() const override { return w_; }
    int height() const override { return h_; }
    bool headless() const override { return true; }
    std::string backend_name() const override { return "headless"; }

    void inject(const GuiEvent &ev) {
        std::lock_guard<std::mutex> lk(mu_);
        q_.push_back(ev);
        cv_.notify_all();
    }
    bool alive() const { return open_; }
    void stop() { open_ = false; cv_.notify_all(); }
    int w_ = 1440, h_ = 860;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<GuiEvent> q_;
    bool open_ = true;
};

/* ============================================================================
 * X11 window backend — libX11 loaded via dlopen, minimal ABI structs.
 * ========================================================================== */
typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef void *GC;
typedef void *Visual;

struct XKeyEvent {
    int type; unsigned long serial; int send_event; Display *display;
    Window window, root, subwindow; unsigned long time;
    int x, y, x_root, y_root; unsigned state; unsigned keycode; int same_screen;
};
struct XButtonEvent {
    int type; unsigned long serial; int send_event; Display *display;
    Window window, root, subwindow; unsigned long time;
    int x, y, x_root, y_root; unsigned state; unsigned button; int same_screen;
};
struct XMotionEvent {
    int type; unsigned long serial; int send_event; Display *display;
    Window window, root, subwindow; unsigned long time;
    int x, y, x_root, y_root; unsigned state; unsigned char is_hint; int same_screen;
};
struct XClientMessageEvent {
    int type; unsigned long serial; int send_event; Display *display;
    Window window; unsigned long message_type; int format; long data[5];
};
struct XConfigureEvent {
    int type; unsigned long serial; int send_event; Display *display;
    Window event, window; int x, y; int width, height; int border_width; Window above; int override_redirect;
};

class X11Window : public GuiWindow {
public:
    bool open(int w, int h, const std::string &title) override {
        lib_ = dlopen("libX11.so.6", RTLD_LAZY);
        if (!lib_) lib_ = dlopen("libX11.so", RTLD_LAZY);
        if (!lib_) return false;
        load(lib_);
        if (!x_OpenDisplay) return false;
        dpy_ = x_OpenDisplay(nullptr);
        if (!dpy_) return false;
        screen_ = x_DefaultScreen(dpy_);
        Window root = x_RootWindow(dpy_, screen_);
        win_ = x_CreateSimpleWindow(dpy_, root, 0, 0, w, h, 0, 0, 0);
        if (!win_) return false;
        std::string t = "LUMEN — Video Editor";
        if (!title.empty()) t = title;
        if (x_StoreName) x_StoreName(dpy_, win_, t.c_str());
        // WM_DELETE_WINDOW
        wm_delete_ = x_InternAtom(dpy_, "WM_DELETE_WINDOW", 0);
        if (x_SetWMProtocols) x_SetWMProtocols(dpy_, win_, &wm_delete_, 1);
        // input mask
        long mask = (1L << 0) | (1L << 1) | (1L << 2) | (1L << 3) | (1L << 4) | (1L << 6) | (1L << 17) | (1L << 15);
        // KeyPressMask(1) KeyReleaseMask(2) ButtonPressMask(4) ButtonReleaseMask(8) PointerMotionMask(64)
        // ExposureMask(32768) StructureNotifyMask(131072)
        x_SelectInput(dpy_, win_, mask);
        x_MapWindow(dpy_, win_);
        gc_ = x_DefaultGC(dpy_, screen_);
        x_Flush(dpy_);
        w_ = w; h_ = h;
        open_ = true;
        return true;
    }

    void close() override {
        if (dpy_ && win_) {
            if (x_DestroyWindow) x_DestroyWindow(dpy_, win_);
            if (x_CloseDisplay) x_CloseDisplay(dpy_);
        }
        dpy_ = nullptr; win_ = 0; open_ = false;
    }

    bool pump(std::vector<GuiEvent> &out) override {
        if (!open_ || !dpy_) return false;
        if (x_Pending) {
            while (x_Pending(dpy_) > 0) {
                char evbuf[256];
                std::memset(evbuf, 0, sizeof(evbuf));
                if (x_NextEvent) x_NextEvent(dpy_, evbuf);
                int type = *(int *)evbuf;
                handle(&evbuf[0], type, out);
                if (!open_) return false;
                if (out.size() > 128) break;
            }
        }
        // wait up to ~20ms for new input on the X socket
        if (x_ConnectionNumber) {
            int fd = x_ConnectionNumber(dpy_);
            fd_set rfds; FD_ZERO(&rfds); FD_SET(fd, &rfds);
            timeval tv{0, 20000};
            if (select(fd + 1, &rfds, nullptr, nullptr, &tv) > 0 && x_Pending) {
                while (x_Pending(dpy_) > 0) {
                    char evbuf[256];
                    std::memset(evbuf, 0, sizeof(evbuf));
                    x_NextEvent(dpy_, evbuf);
                    int type = *(int *)evbuf;
                    handle(evbuf, type, out);
                    if (!open_) return false;
                    if (out.size() > 128) break;
                }
            }
        } else {
            struct timespec ts{0, 20 * 1000 * 1000};
            nanosleep(&ts, nullptr);
        }
        return open_;
    }

    void present(const uint8_t *rgba) override {
        if (!open_ || !dpy_ || !win_ || !x_PutImage) return;
        // X11 TrueColor 24/32-bit ZPixmap expects BGRX byte order (little endian),
        // while the compositor framebuffer is RGBA: convert before PUT.
        size_t n = (size_t)w_ * h_;
        if (bgrx_.size() != n * 4) bgrx_.resize(n * 4);
        uint8_t *dst = bgrx_.data();
        for (size_t i = 0; i < n; ++i) {
            dst[i * 4 + 0] = rgba[i * 4 + 2];
            dst[i * 4 + 1] = rgba[i * 4 + 1];
            dst[i * 4 + 2] = rgba[i * 4 + 0];
            dst[i * 4 + 3] = 0;
        }
        if (!img_) {
            img_ = x_CreateImage(dpy_, x_DefaultVisual(dpy_, screen_), x_DefaultDepth(dpy_, screen_),
                                 2 /* ZPixmap */, 0, (char *)dst, (unsigned)w_, (unsigned)h_, 32, w_ * 4);
            if (!img_) return;
        }
        x_PutImage(dpy_, win_, gc_, img_, 0, 0, 0, 0, (unsigned)w_, (unsigned)h_);
        x_Flush(dpy_);
    }

    int width() const override { return w_; }
    int height() const override { return h_; }
    std::string backend_name() const override { return "x11"; }

private:
    void load(void *lib) {
#define SYM(name, sym) x_##name = (decltype(x_##name))dlsym(lib, sym)
        x_OpenDisplay = (Display *(*)(const char *))dlsym(lib, "XOpenDisplay");
        x_CloseDisplay = (int (*)(Display *))dlsym(lib, "XCloseDisplay");
        x_DefaultScreen = (int (*)(Display *))dlsym(lib, "XDefaultScreen");
        x_RootWindow = (Window(*)(Display *, int))dlsym(lib, "XRootWindow");
        x_CreateSimpleWindow = (Window(*)(Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long))dlsym(lib, "XCreateSimpleWindow");
        x_StoreName = (int (*)(Display *, Window, const char *))dlsym(lib, "XStoreName");
        x_MapWindow = (int (*)(Display *, Window))dlsym(lib, "XMapWindow");
        x_SelectInput = (int (*)(Display *, Window, long))dlsym(lib, "XSelectInput");
        x_DestroyWindow = (int (*)(Display *, Window))dlsym(lib, "XDestroyWindow");
        x_NextEvent = (int (*)(Display *, void *))dlsym(lib, "XNextEvent");
        x_Pending = (int (*)(Display *))dlsym(lib, "XPending");
        x_Flush = (int (*)(Display *))dlsym(lib, "XFlush");
        x_DefaultGC = (GC(*)(Display *, int))dlsym(lib, "XDefaultGC");
        x_DefaultVisual = (Visual *(*)(Display *, int))dlsym(lib, "XDefaultVisual");
        x_DefaultDepth = (int (*)(Display *, int))dlsym(lib, "XDefaultDepth");
        x_InternAtom = (unsigned long (*)(Display *, const char *, int))dlsym(lib, "XInternAtom");
        x_SetWMProtocols = (int (*)(Display *, Window, unsigned long *, int))dlsym(lib, "XSetWMProtocols");
        x_CreateImage = (void *(*)(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int))dlsym(lib, "XCreateImage");
        x_PutImage = (int (*)(Display *, Window, GC, void *, int, int, int, int, unsigned, unsigned))dlsym(lib, "XPutImage");
        x_ConnectionNumber = (int (*)(Display *))dlsym(lib, "XConnectionNumber");
        x_LookupString = (int (*)(void *, char *, int, unsigned long *, void *))dlsym(lib, "XLookupString");
#undef SYM
    }

    void handle(void *evbuf, int type, std::vector<GuiEvent> &out) {
        switch (type) {
            case 2: { // KeyPress
                auto *k = (XKeyEvent *)evbuf;
                char buf[16] = {0};
                unsigned long ks = 0;
                int n = x_LookupString ? x_LookupString(evbuf, buf, sizeof(buf), &ks, nullptr) : 0;
                GuiEvent e;
                e.type = "keydown";
                e.key = (int)ks;
                e.shift = (k->state & 1) != 0;
                e.ctrl = (k->state & 4) != 0;
                out.push_back(e);
                if (n > 0 && buf[0] >= 0x20 && buf[0] < 0x7F) {
                    GuiEvent t; t.type = "textinput"; t.text.assign(buf, n); out.push_back(t);
                }
                break;
            }
            case 3: break; // KeyRelease
            case 4: { // ButtonPress
                auto *b = (XButtonEvent *)evbuf;
                if (b->button == 4 || b->button == 5) {
                    GuiEvent e; e.type = "wheel"; e.x = (float)b->x; e.y = (float)b->y;
                    e.delta = b->button == 4 ? -1 : 1;
                    out.push_back(e);
                } else {
                    GuiEvent e; e.type = "mousedown"; e.x = (float)b->x; e.y = (float)b->y; e.button = (int)b->button;
                    out.push_back(e);
                }
                break;
            }
            case 5: { // ButtonRelease
                auto *b = (XButtonEvent *)evbuf;
                if (b->button != 4 && b->button != 5) {
                    GuiEvent e; e.type = "mouseup"; e.x = (float)b->x; e.y = (float)b->y; e.button = (int)b->button;
                    out.push_back(e);
                }
                break;
            }
            case 6: { // MotionNotify
                auto *m = (XMotionEvent *)evbuf;
                GuiEvent e; e.type = "mousemove"; e.x = (float)m->x; e.y = (float)m->y;
                out.push_back(e);
                break;
            }
            case 33: { // ClientMessage
                auto *c = (XClientMessageEvent *)evbuf;
                if ((unsigned long)c->data[0] == wm_delete_) { open_ = false; close(); }
                break;
            }
            default: break;
        }
    }

    void *lib_ = nullptr;
    Display *dpy_ = nullptr;
    Window win_ = 0;
    GC gc_ = nullptr;
    int screen_ = 0, w_ = 0, h_ = 0;
    bool open_ = false;
    unsigned long wm_delete_ = 0;
    void *img_ = nullptr;
    std::vector<uint8_t> bgrx_;

    Display *(*x_OpenDisplay)(const char *) = nullptr;
    int (*x_CloseDisplay)(Display *) = nullptr;
    int (*x_DefaultScreen)(Display *) = nullptr;
    Window (*x_RootWindow)(Display *, int) = nullptr;
    Window (*x_CreateSimpleWindow)(Display *, Window, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long) = nullptr;
    int (*x_StoreName)(Display *, Window, const char *) = nullptr;
    int (*x_MapWindow)(Display *, Window) = nullptr;
    int (*x_SelectInput)(Display *, Window, long) = nullptr;
    int (*x_DestroyWindow)(Display *, Window) = nullptr;
    int (*x_NextEvent)(Display *, void *) = nullptr;
    int (*x_Pending)(Display *) = nullptr;
    int (*x_Flush)(Display *) = nullptr;
    GC (*x_DefaultGC)(Display *, int) = nullptr;
    Visual *(*x_DefaultVisual)(Display *, int) = nullptr;
    int (*x_DefaultDepth)(Display *, int) = nullptr;
    unsigned long (*x_InternAtom)(Display *, const char *, int) = nullptr;
    int (*x_SetWMProtocols)(Display *, Window, unsigned long *, int) = nullptr;
    void *(*x_CreateImage)(Display *, Visual *, unsigned, int, int, char *, unsigned, unsigned, int, int) = nullptr;
    int (*x_PutImage)(Display *, Window, GC, void *, int, int, int, int, unsigned, unsigned) = nullptr;
    int (*x_ConnectionNumber)(Display *) = nullptr;
    int (*x_LookupString)(void *, char *, int, unsigned long *, void *) = nullptr;
};

std::unique_ptr<GuiWindow> create_x11_window() { return std::make_unique<X11Window>(); }
std::unique_ptr<GuiWindow> create_headless_window() { return std::make_unique<HeadlessWindow>(); }

} // namespace ve
