/* LUMEN Video Editor — application entry point.
 *
 * The Application UI is a native window: every pixel is rasterized by the C++
 * engine (software canvas -> X11 framebuffer), while LuaJIT scripts in
 * scripts/ui.lua define the widget tree, layout and interaction logic.
 * The engine also exposes the same UI framebuffer over HTTP for remote
 * viewing (used on machines without a display, e.g. sandboxed hosts).
 */
#include "ve_api.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }

static void usage(const char *argv0) {
    printf("LUMEN Video Editor %s — native C++ GUI + LuaJIT\n", VE_VERSION);
    printf("Usage: %s [options]\n", argv0);
    printf("  --root DIR        project root with media/, scripts/, ui/ (default .)\n");
    printf("  --size WxH        window size (default 1440x860)\n");
    printf("  --headless        no X11 window; run UI loop + remote display server\n");
    printf("  --remote          alias for --headless plus HTTP server\n");
    printf("  --port N          HTTP port for remote display server (default 8080)\n");
    printf("  --no-window       initialize engine + LuaJIT, print status, exit\n");
}

int main(int argc, char **argv) {
    int port = 8080;
    int w = 1440, h = 860;
    std::string root = ".";
    bool headless = false, no_window = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--headless") || !strcmp(argv[i], "--remote")) headless = true;
        else if (!strcmp(argv[i], "--no-window") || !strcmp(argv[i], "--no-server")) no_window = true;
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &w, &h);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(argv[0]); return 0; }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    printf("LUMEN Video Editor %s — native C++ GUI + LuaJIT\n", VE_VERSION);
    ve_engine *e = ve_engine_create(root.c_str());
    if (!e) { fprintf(stderr, "failed to create engine\n"); return 1; }

    ve_stats st{};
    ve_engine_stats(e, &st);
    printf("  FFmpeg     : %s\n", st.ffmpeg_version);
    printf("  LuaJIT     : %s\n", st.luajit_version);
    printf("  GPU effects: %s\n", st.gpu_backend);
    printf("  Audio      : %s\n", st.audio_backend);
    printf("  Media files: %d\n", ve_media_count(e));

    if (no_window) {
        char err[4096] = {0};
        int rc = ve_lua_exec(e, "return ve.version()", err, sizeof(err));
        printf("  LuaJIT smoke test: %s\n", rc == VE_OK ? "OK" : err);
        ve_engine_destroy(e);
        return rc == VE_OK ? 0 : 1;
    }

    // Native window (X11). Falls back to headless automatically when there is no display.
    if (ve_ui_start(e, w, h, headless ? 1 : 0) != VE_OK) {
        fprintf(stderr, "failed to start native UI\n");
        ve_engine_destroy(e);
        return 1;
    }
    bool is_headless = ve_ui_headless(e) != 0;
    printf("  UI backend : %s %dx%d (C++ rasterizer + LuaJIT widgets)\n", ve_ui_backend(e), w, h);

    // In headless/remote mode expose the live framebuffer + input injection over HTTP.
    if (is_headless) {
        if (ve_engine_start(e, port) == VE_OK)
            printf("  Remote UI  : http://localhost:%d/ui/  (native framebuffer stream)\n", ve_engine_port(e));
    }

    // UI event loop on the main thread. A watchdog stops the loop on signals.
    std::thread([e] {
        while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(150));
        ve_ui_stop(e);
    }).detach();

    ve_ui_run(e);

    printf("Shutting down...\n");
    ve_engine_stop(e);
    ve_engine_destroy(e);
    return 0;
}
