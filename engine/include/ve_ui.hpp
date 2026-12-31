/* Native UI host: owns the OS window + framebuffer, runs the LuaJIT UI loop
 * (ui.frame / ui.event), caches C++-decoded thumbnails and rendered preview
 * frames, and exposes a remote-display snapshot for headless hosts. */
#ifndef VE_UI_HPP
#define VE_UI_HPP

#include "ve_gui.hpp"
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct ve_engine;

namespace ve {

class NativeUI {
public:
    explicit NativeUI(ve_engine *e);
    ~NativeUI();

    /* Opens the native window (X11) or falls back to headless if no display. */
    bool start(int w, int h, bool force_headless = false);
    void stop();
    int run(); // blocks until window closed
    void request_stop() { running_ = false; }

    /* Remote display (headless hosts): JPEG snapshot + injected input. */
    std::vector<uint8_t> snapshot_jpeg(int quality = 80);
    bool snapshot_dirty_and_clear();
    void push_event(const GuiEvent &ev);

    bool headless() const { return headless_; }
    std::string backend() const { return backend_; }
    int width() const { return w_; }
    int height() const { return h_; }
    bool running() const { return running_.load(); }

    /* Image handles (C++-owned RGBA buffers addressed from Lua). */
    int image_put(const std::string &key, const uint8_t *rgba, int w, int h);
    const std::vector<uint8_t> *image_get(int handle, int *w, int *h) const;
    Canvas &canvas() { return *canvas_; }
    double time_sec() const;

    /* Bindings helpers (called from ve_lua.cpp, UI thread). */
    int render_preview(double t, int w, int h);              // -> image handle
    int decode_thumb(ve_engine *e, const std::string &id, int w, int h); // -> handle

private:
    void pump_and_dispatch(std::vector<GuiEvent> &evs);
    void paint_and_present(bool animating);

    ve_engine *eng_;
    std::unique_ptr<GuiWindow> window_;
    std::unique_ptr<uint8_t[]> fb_;
    std::unique_ptr<Canvas> canvas_;
    int w_ = 1440, h_ = 860;
    bool headless_ = true;
    std::string backend_ = "none";
    std::atomic<bool> running_{false};
    std::atomic<bool> dirty_{true};
    std::mutex fb_mu_;
    std::mutex in_mu_;
    std::vector<GuiEvent> inbound_;

    struct Img {
        std::string key;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };
    std::map<int, Img> images_;
    int next_handle_ = 1;
    double preview_time_ = -1e9;
    int preview_w_ = 0, preview_h_ = 0, preview_handle_ = 0;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
};

} // namespace ve
#endif
