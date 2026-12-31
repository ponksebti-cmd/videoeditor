/* Native GUI subsystem: software-rasterized canvas, immediate-mode drawing
 * API, input events, and window backends (X11 via dlopen, headless preview).
 * The Application UI is drawn by the C++ rasterizer; widget logic lives in Lua. */
#ifndef VE_GUI_HPP
#define VE_GUI_HPP

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ve {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    bool contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
};

struct GuiEvent {
    std::string type;   // mousemove | mousedown | mouseup | wheel | keydown | textinput | resize | close
    float x = 0, y = 0;
    int button = 0;
    int key = 0;
    float delta = 0;
    std::string text;
    bool shift = false, ctrl = false;
};

/* Immediate-mode canvas over an RGBA framebuffer. All coordinates are pixels. */
class Canvas {
public:
    Canvas(uint8_t *rgba, int w, int h);

    int width() const { return w_; }
    int height() const { return h_; }
    uint8_t *pixels() const { return px_; }

    void clear(uint32_t rgba);
    void rect(float x, float y, float w, float h, uint32_t rgba);
    void rect_line(float x, float y, float w, float h, uint32_t rgba, float thickness = 1.0f);
    void round_rect(float x, float y, float w, float h, float r, uint32_t rgba);
    void round_rect_line(float x, float y, float w, float h, float r, uint32_t rgba, float thickness = 1.0f);
    void gradient_rect(float x, float y, float w, float h, uint32_t top, uint32_t bottom, bool horizontal = false);
    void circle(float cx, float cy, float r, uint32_t rgba);
    void line(float x0, float y0, float x1, float y1, uint32_t rgba, float thickness = 1.0f);
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgba);
    void shadow(float x, float y, float w, float h, float r, uint32_t rgba, float spread = 6.0f);

    /* Bitmap text. font: 0=sans11 1=sans13 2=bold13 3=bold17 4=mono12.
     * Returns advance width. align: 0=left, 1=center, 2=right (x is the anchor). */
    float text(float x, float y, const std::string &utf8, int font, uint32_t rgba, int align = 0);
    float text_width(const std::string &utf8, int font) const;
    int text_height(int font) const;
    static std::vector<uint32_t> decode_utf8(const std::string &s);

    /* RGBA image blit with optional bilinear scaling, alpha, and rounded clip. */
    void image(const uint8_t *rgba, int iw, int ih, float x, float y, float w, float h,
               uint8_t alpha = 255, bool bilinear = true);
    void image_round(const uint8_t *rgba, int iw, int ih, float x, float y, float w, float h,
                     float r, uint8_t alpha = 255);

    void push_clip(float x, float y, float w, float h);
    void pop_clip();

private:
    void blend(int x, int y, uint32_t rgba, float cov);
    void blend_f(int x, int y, float r, float g, float b, float a);
    void span(int y, float x0, float x1, uint32_t rgba);
    void round_rect_impl(float x, float y, float w, float h, float r, uint32_t rgba, bool outline, float th);

    uint8_t *px_;
    int w_, h_;
    Rect clip_{0, 0, 1e9f, 1e9f};
    std::vector<Rect> clip_stack_;
};

/* OS window: owns a framebuffer, pumps events, presents frames. */
class GuiWindow {
public:
    virtual ~GuiWindow() = default;
    virtual bool open(int w, int h, const std::string &title) = 0;
    virtual void close() = 0;
    virtual bool pump(std::vector<GuiEvent> &out) = 0; // false on close
    virtual void present(const uint8_t *rgba) = 0;
    virtual void set_title(const std::string &t) { (void)t; }
    virtual int width() const = 0;
    virtual int height() const = 0;
    virtual bool headless() const { return false; }
    virtual std::string backend_name() const = 0;
};

std::unique_ptr<GuiWindow> create_x11_window();
std::unique_ptr<GuiWindow> create_headless_window();

} // namespace ve
#endif
