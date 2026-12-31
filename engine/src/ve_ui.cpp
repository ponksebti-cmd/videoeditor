#include "ve_ui.hpp"
#include "ve_engine.hpp"
#include "ve_json.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace ve {

NativeUI::NativeUI(ve_engine *e) : eng_(e) {}

NativeUI::~NativeUI() { stop(); }

bool NativeUI::start(int w, int h, bool force_headless) {
    w_ = w; h_ = h;
    if (!force_headless) {
        auto x11 = create_x11_window();
        if (x11->open(w_, h_, "LUMEN — Video Editor")) {
            window_ = std::move(x11);
            headless_ = false;
            backend_ = "x11";
        }
    }
    if (!window_) {
        auto hl = create_headless_window();
        hl->open(w_, h_, "LUMEN");
        window_ = std::move(hl);
        headless_ = true;
        backend_ = "headless";
    }
    fb_ = std::make_unique<uint8_t[]>((size_t)w_ * h_ * 4);
    std::memset(fb_.get(), 0, (size_t)w_ * h_ * 4);
    canvas_ = std::make_unique<Canvas>(fb_.get(), w_, h_);
    t0_ = std::chrono::steady_clock::now();
    running_ = true;
    return true;
}

void NativeUI::stop() {
    running_ = false;
    if (window_) { window_->close(); window_.reset(); }
}

double NativeUI::time_sec() const {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count();
}

void NativeUI::pump_and_dispatch(std::vector<GuiEvent> &evs) {
    if (!window_) return;
    std::vector<GuiEvent> raw;
    bool alive = window_->pump(raw);
    if (!alive) running_ = false;
    for (auto &ev : raw) evs.push_back(ev);
    // events injected remotely (headless preview transport) are queued here
    std::lock_guard<std::mutex> lk(in_mu_);
    for (auto &ev : inbound_) evs.push_back(ev);
    inbound_.clear();
}

void NativeUI::paint_and_present(bool animating) {
    if (!window_ || !canvas_ || !eng_ || !eng_->lua) return;
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        canvas_->clear(0x0d0f12ff);
        eng_->lua->ui_frame(*canvas_, time_sec(), w_, h_);
    }
    window_->present(fb_.get());
    if (animating) dirty_ = true;
}

int NativeUI::run() {
    if (!running_.load()) return 0;
    auto last_frame = std::chrono::steady_clock::now();
    while (running_.load()) {
        std::vector<GuiEvent> evs;
        pump_and_dispatch(evs);
        if (!evs.empty()) {
            std::lock_guard<std::mutex> lk(fb_mu_);
            for (const auto &ev : evs) eng_->lua->ui_event(ev);
        }
        bool anim = eng_->lua ? eng_->lua->ui_wants_animation() : false;
        auto now = std::chrono::steady_clock::now();
        double since = std::chrono::duration<double, std::milli>(now - last_frame).count();
        double min_interval = (anim || eng_->playing) ? 16.0 : 120.0;
        if (since >= min_interval || !evs.empty()) {
            last_frame = now;
            paint_and_present(anim || eng_->playing);
            dirty_ = true;
        }
        if (window_ && window_->headless()) {
            // Sleep briefly; headless pump already waits ~25ms for input.
        }
    }
    return 0;
}

/* ---- remote display ----------------------------------------------------------- */
std::vector<uint8_t> NativeUI::snapshot_jpeg(int quality) {
    std::vector<uint8_t> out;
    {
        std::lock_guard<std::mutex> lk(fb_mu_);
        out = encode_jpeg(fb_.get(), w_, h_, quality);
    }
    return out;
}

bool NativeUI::snapshot_dirty_and_clear() { return dirty_.exchange(false); }

void NativeUI::push_event(const GuiEvent &ev) {
    std::lock_guard<std::mutex> lk(in_mu_);
    inbound_.push_back(ev);
    dirty_ = true;
}

/* ---- image cache ---------------------------------------------------------------- */
int NativeUI::image_put(const std::string &key, const uint8_t *rgba, int w, int h) {
    // Reuse the handle for the same key so per-frame updates never leak handles.
    for (auto &kv : images_) {
        if (kv.second.key == key) {
            kv.second.w = w; kv.second.h = h;
            kv.second.rgba.assign(rgba, rgba + (size_t)w * h * 4);
            return kv.first;
        }
    }
    int handle = next_handle_++;
    Img img;
    img.key = key; img.w = w; img.h = h;
    img.rgba.assign(rgba, rgba + (size_t)w * h * 4);
    images_[handle] = std::move(img);
    return handle;
}

const std::vector<uint8_t> *NativeUI::image_get(int handle, int *w, int *h) const {
    auto it = images_.find(handle);
    if (it == images_.end()) return nullptr;
    if (w) *w = it->second.w;
    if (h) *h = it->second.h;
    return &it->second.rgba;
}

int NativeUI::render_preview(double t, int w, int h) {
    if (!eng_) return 0;
    if (preview_handle_ && preview_w_ == w && preview_h_ == h && std::fabs(t - preview_time_) < 0.0005)
        return preview_handle_;
    std::vector<uint8_t> buf((size_t)w * h * 4);
    {
        std::lock_guard<std::recursive_mutex> lk(eng_->mu);
        double dms = 0;
        Frame f = eng_->project->render_video(
            [this](const std::string &id) { return eng_->resolver(id); },
            t, w, h, &dms, nullptr, nullptr);
        std::memcpy(buf.data(), f.pixels(), buf.size());
    }
    preview_handle_ = image_put("preview", buf.data(), w, h);
    preview_time_ = t; preview_w_ = w; preview_h_ = h;
    return preview_handle_;
}

int NativeUI::decode_thumb(ve_engine *e, const std::string &id, int w, int h) {
    if (!e) return 0;
    std::string key = "thumb:" + id + ":" + std::to_string(w) + "x" + std::to_string(h);
    for (auto &kv : images_)
        if (kv.second.key == key) return kv.first;
    Frame f;
    {
        std::lock_guard<std::recursive_mutex> lk(e->mu);
        auto src = e->resolver(id);
        if (!src) return 0;
        f = src->video_at(std::min(1.0, src->info().duration * 0.35), w, h);
    }
    if (!f.valid()) return 0;
    return image_put(key, f.pixels(), w, h);
}

} // namespace ve
