/* ============================================================================
 * LUMEN Video Editor — Public C API
 * Stable C ABI consumed by the application UI, bindings, and host programs.
 * ========================================================================== */
#ifndef VE_API_H
#define VE_API_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VE_VERSION "1.0.0"
#define VE_API_VERSION 1

typedef uint64_t ve_id;
typedef struct ve_engine ve_engine;
typedef struct ve_project ve_project;

typedef enum {
    VE_OK = 0,
    VE_ERR_INVALID = -1,
    VE_ERR_NOT_FOUND = -2,
    VE_ERR_IO = -3,
    VE_ERR_DECODE = -4,
    VE_ERR_ENCODE = -5,
    VE_ERR_LUA = -6,
    VE_ERR_BUSY = -7
} ve_status;

typedef enum {
    VE_TRACK_VIDEO = 0,
    VE_TRACK_AUDIO = 1,
    VE_TRACK_FX    = 2
} ve_track_kind;

typedef struct {
    int width;
    int height;
    double fps;
    int sample_rate;
    int channels;
} ve_profile;

typedef struct {
    char id[64];
    char name[256];
    char path[1024];
    char kind[32];       /* "video" | "audio" | "image" | "synth" */
    char codec[64];
    double duration;
    int width;
    int height;
    double fps;
    int sample_rate;
    int channels;
    int has_video;
    int has_audio;
} ve_media_info;

typedef struct {
    double render_ms;
    double decode_ms;
    double audio_ms;
    int frames_rendered;
    int cache_entries;
    size_t pool_bytes;
    const char *gpu_backend;
    const char *audio_backend;
    const char *ffmpeg_version;
    const char *luajit_version;
} ve_stats;

/* ---- Engine lifecycle ------------------------------------------------------ */
ve_engine *ve_engine_create(const char *root_dir);
void       ve_engine_destroy(ve_engine *e);
int        ve_engine_start(ve_engine *e, int port);
void       ve_engine_stop(ve_engine *e);
int        ve_engine_port(const ve_engine *e);
const char *ve_engine_root(const ve_engine *e);
void       ve_engine_stats(const ve_engine *e, ve_stats *out);

/* ---- Media library & FFmpeg decoding/encoding ------------------------------ */
int  ve_media_scan(ve_engine *e);                        /* rescan media/ dir */
int  ve_media_import(ve_engine *e, const char *path, char *out_id, size_t out_len);
int  ve_media_info_by_id(ve_engine *e, const char *id, ve_media_info *out);
int  ve_media_count(ve_engine *e);
int  ve_media_nth(ve_engine *e, int index, ve_media_info *out);
int  ve_media_generate(ve_engine *e, const char *kind, const char *name, double duration);
int  ve_media_thumbnail(ve_engine *e, const char *id, int w, int h,
                        uint8_t **out_data, int *out_len); /* JPEG bytes, free with ve_free */

/* ---- Project & timeline ---------------------------------------------------- */
ve_project *ve_project_create(ve_engine *e);
void        ve_project_destroy(ve_project *p);
int         ve_project_set_profile(ve_project *p, int w, int h, double fps, int sample_rate);
ve_profile  ve_project_profile(const ve_project *p);
double      ve_project_duration(const ve_project *p);
int         ve_project_add_track(ve_project *p, ve_track_kind kind, const char *name);
int         ve_project_track_count(const ve_project *p);
int         ve_project_track_kind(const ve_project *p, int index);

ve_id ve_project_add_clip(ve_project *p, const char *media_id, int track,
                          double start, double offset, double duration);
int   ve_project_remove_clip(ve_project *p, ve_id id);
int   ve_project_move_clip(ve_project *p, ve_id id, int track, double start);
int   ve_project_trim_clip(ve_project *p, ve_id id, double start, double duration, double offset);
int   ve_project_split_clip(ve_project *p, ve_id id, double at);
int   ve_project_duplicate_clip(ve_project *p, ve_id id);

int    ve_project_set_num(ve_project *p, ve_id id, const char *key, double value);
double ve_project_get_num(ve_project *p, ve_id id, const char *key);
int    ve_project_set_str(ve_project *p, ve_id id, const char *key, const char *value);
const char *ve_project_get_str(ve_project *p, ve_id id, const char *key);

/* Keyframe automation: linear/cubic easing between (time, value) points */
int    ve_project_add_keyframe(ve_project *p, ve_id id, const char *key,
                               double time, double value);
int    ve_project_clear_keyframes(ve_project *p, ve_id id, const char *key);

/* Effect stack: built-in GPU/CPU kernels or Lua-registered plugins */
int    ve_project_add_effect(ve_project *p, ve_id id, const char *effect_id);
int    ve_project_remove_effect(ve_project *p, ve_id id, int index);
int    ve_project_set_effect_param(ve_project *p, ve_id id, int index,
                                   const char *param, double value);
int    ve_project_enable_effect(ve_project *p, ve_id id, int index, int enabled);

/* Undo / redo snapshots */
int    ve_project_undo(ve_project *p);
int    ve_project_redo(ve_project *p);

/* ---- Rendering & export ---------------------------------------------------- */
int ve_render_rgba(ve_engine *e, ve_project *p, double time,
                   uint8_t *rgba, int width, int height);
int ve_render_jpeg(ve_engine *e, ve_project *p, double time, int width, int height,
                   uint8_t **out_data, int *out_len, int quality);
int ve_render_audio(ve_engine *e, ve_project *p, double start, double duration,
                    int sample_rate, float **out_left, float **out_right, int *out_frames);
int ve_render_waveform(ve_engine *e, ve_project *p, const char *media_id,
                       int buckets, float *out_peaks);
int ve_export_start(ve_engine *e, ve_project *p, const char *path, int width, int height);
int ve_export_progress(ve_engine *e, double *progress, char *status, size_t status_len);
void ve_export_cancel(ve_engine *e);

/* ---- LuaJIT VM & scripting ------------------------------------------------- */
int  ve_lua_exec(ve_engine *e, const char *code, char *err, size_t err_len);
int  ve_lua_dofile(ve_engine *e, const char *path, char *err, size_t err_len);
int  ve_lua_call(ve_engine *e, const char *function, const char *json_args,
                 char *out_json, size_t out_len);
int  ve_lua_reload(ve_engine *e, char *err, size_t err_len);

/* ---- Native GUI (C++ rasterized window driven by LuaJIT UI scripts) ------- */
int  ve_ui_start(ve_engine *e, int w, int h, int force_headless);
int  ve_ui_run(ve_engine *e);                       /* blocks until window closed */
void ve_ui_stop(ve_engine *e);
int  ve_ui_headless(const ve_engine *e);
const char *ve_ui_backend(const ve_engine *e);
int  ve_ui_width(const ve_engine *e);
int  ve_ui_height(const ve_engine *e);
/* Remote display transport for headless hosts (returns JPEG bytes; free with ve_free) */
int  ve_ui_snapshot_jpeg(ve_engine *e, int quality, uint8_t **out_data, int *out_len);
/* Inject an input event: type = mousedown|mouseup|mousemove|wheel|keydown|textinput */
int  ve_ui_event(ve_engine *e, const char *type, float x, float y, int button, const char *text);
int  ve_ui_event_json(ve_engine *e, const char *json);

/* ---- Memory ---------------------------------------------------------------- */
void ve_free(void *ptr);

#ifdef __cplusplus
}
#endif
#endif /* VE_API_H */
