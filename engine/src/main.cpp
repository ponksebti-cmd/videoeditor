/* LUMEN Video Editor — application entry point.
 * Starts the C++ engine (FFmpeg decode/encode, GPU effects, audio DSP),
 * the LuaJIT VM (scripting, plugins, automation) and the HTTP UI server. */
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
    printf("LUMEN Video Editor %s\n", VE_VERSION);
    printf("Usage: %s [--port N] [--root DIR] [--no-server]\n", argv0);
    printf("  --port N     HTTP UI port (default 8080)\n");
    printf("  --root DIR   project root containing media/, scripts/, ui/ (default .)\n");
    printf("  --no-server  initialize engine + LuaJIT, print status, exit\n");
}

int main(int argc, char **argv) {
    int port = 8080;
    std::string root = ".";
    bool no_server = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--no-server")) no_server = true;
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) { usage(argv[0]); return 0; }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    printf("LUMEN Video Editor %s — C++ engine + LuaJIT\n", VE_VERSION);
    ve_engine *e = ve_engine_create(root.c_str());
    if (!e) { fprintf(stderr, "failed to create engine\n"); return 1; }

    ve_stats st{};
    ve_engine_stats(e, &st);
    printf("  FFmpeg     : %s\n", st.ffmpeg_version);
    printf("  LuaJIT     : %s\n", st.luajit_version);
    printf("  GPU effects: %s\n", st.gpu_backend);
    printf("  Audio      : %s\n", st.audio_backend);
    printf("  Media files: %d\n", ve_media_count(e));

    if (no_server) {
        char err[4096] = {0};
        int rc = ve_lua_exec(e, "return ve.version()", err, sizeof(err));
        printf("  LuaJIT smoke test: %s\n", rc == VE_OK ? "OK" : err);
        ve_engine_destroy(e);
        return rc == VE_OK ? 0 : 1;
    }

    if (ve_engine_start(e, port) != VE_OK) {
        fprintf(stderr, "failed to start HTTP server on port %d\n", port);
        ve_engine_destroy(e);
        return 1;
    }
    int actual = ve_engine_port(e);
    printf("  UI         : http://localhost:%d\n", actual);
    printf("  Press Ctrl+C to stop.\n");
    fflush(stdout);

    while (!g_stop) std::this_thread::sleep_for(std::chrono::milliseconds(200));

    printf("Shutting down...\n");
    ve_engine_stop(e);
    ve_engine_destroy(e);
    return 0;
}
