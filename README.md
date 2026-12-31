# LUMEN Video Editor

A non-linear video editor built from scratch in **C++17 + LuaJIT**, with FFmpeg for
media decoding/encoding. It is a **native desktop application**: the product UI is a
real window rendered in C++ (X11 presentation with a built-in software rasterizer
fallback) and laid out by LuaJIT widgets — not an HTML page. C++ does all the heavy
lifting (decode, compositing, GPU/CPU effects, audio, text rendering, framebuffer
presentation); LuaJIT drives UI layout, interaction logic, scripting, custom effects,
automation and plugins.

```
┌─────────────────────────────────────────────────────────────────────────┐
│  Native window (engine/src/ve_ui.cpp · ve_gui.cpp)                      │
│  LuaJIT widget UI (scripts/ui.lua): Timeline · Preview · Media browser  │
│  Properties · Effects · LuaJIT console      X11 window / headless FB    │
├─────────────────────────────────────────────────────────────────────────┤
│  C API (engine/include/ve_api.h)  /  Lua bindings (ve.* namespaces)     │
├──────────────────────────────────┬──────────────────────────────────────┤
│  C++ engine  (engine/src/)       │  LuaJIT  (scripts/ + plugins/)       │
│  • Video decoding / encoding     │  • Scripting (init.lua)              │
│  • Rendering / compositor        │  • Extensions & user plugins         │
│  • GPU processing (GLES3 + CPU)  │  • Custom effects (FFI pixel access) │
│  • Audio mixing / DSP            │  • Automation handlers               │
│  • Timeline evaluation           │  • UI behavior / panels / tools      │
│  • Memory management (frame pool)│  • Project workflows                 │
├──────────────────────────────────┴──────────────────────────────────────┤
│  System libraries: FFmpeg 7.1 · GPU APIs (EGL/GLES, dlopen) ·           │
│  Audio backends (Pulse/ALSA, portable DSP fallback) · OS (sockets, fs)  │
└─────────────────────────────────────────────────────────────────────────┘
```

## Build & run

Requires `g++` (C++17), `make`, `curl`, `tar` and network access for the first build.
`make` fetches and builds the vendored **LuaJIT 2.1** and a minimal **FFmpeg 7.1**
(shared libraries) into `third_party/` — no system packages needed.

```bash
make            # builds deps (once) + bin/lumen-editor
./bin/lumen-editor --root .          # opens a native X11 window
./bin/lumen-editor --headless --port 8080 --root .   # no display: software framebuffer
```

Options: `--root DIR`, `--size WxH` (default 1440x860), `--port N`, `--headless`
(render the UI into an offscreen framebuffer — same C++ UI loop, no X11),
`--no-window` (engine + HTTP only, no UI loop), `--no-server`, `--help`.
On first run the engine synthesizes 5 demo clips (Neon Grid, Sunset Coast, Plasma
Flow, Color Bars, Aurora Sky) as real MP4 files and builds a starter timeline.

There is one binary and one UI: it always runs natively in C++. When the HTTP API
is enabled (default) the UI can additionally be viewed remotely over a thin
framebuffer transport — open `http://localhost:8080/ui/` and the browser streams
the native framebuffer and forwards input back; the browser is a **display**, not
the application. The REST API (`/api/*`) and Lua console (`/api/console`) remain
available for automation.

```bash
make test       # end-to-end smoke tests (tests/run.sh)
```

## Features

- **Timeline** — multi-track (video + audio) editor with drag/move, edge trimming,
  split, duplicate, delete, snapping grid, zoom, undo/redo, per-clip
  property curves (keyframes with smoothstep interpolation).
- **Native UI** — C++ window (X11, software rasterizer fallback), embedded DejaVu
  font atlas, immediate-mode LuaJIT widget layer (`scripts/ui.lua`) with panels,
  sliders, chips, drag & drop, keyboard shortcuts (Ctrl+Z / Ctrl+Shift+Z / Ctrl+Y,
  Space play/pause, Del delete), toasts, and a remote framebuffer display at `/ui/`.
- **Preview** — live engine-rendered frames (`/api/frame`, and in-UI via
  `ve.gui.preview`), scrubbing, playback transport, JPEG quality control.
- **Media browser** — thumbnails decoded by FFmpeg, generated demo clips,
  import by path, rescan; metadata (codec, size, duration, fps, audio).
- **Properties** — transform (scale/x/y/rotation), opacity, fades, crop, flip,
  blend modes, gain/pan, keyframes, effect stack with live parameter sliders.
- **Effects** — 18 built-in GPU effects written as GLSL ES 3.00 shaders with
  portable CPU kernels (brightness, contrast, saturation, exposure, hue,
  vignette, blur, sharpen, chromatic, glitch, grain, posterize, sepia,
  colorgrade, duotone, mirror, glow, wave), plus **LuaJIT custom effects**
  registered by scripts at runtime.
- **Export** — background FFmpeg worker renders every frame through the
  compositor (incl. Lua effects) and encodes MP4 (mpeg4 video + AAC audio) with
  progress + cancel.
- **LuaJIT console** — run arbitrary Lua against the live project; automation
  buttons call exported handlers (`auto_intro`, `apply_film_grade`, `beat_grid`,
  `vhs_all`, `export_1080p`, `render_still`).
- **Plugins** — drop `.lua` files in `scripts/plugins/` or `plugins/`; each can
  register effects, panels, handlers, and UI tools. `⟳ Reload scripts` hot-reloads.

## Architecture

### C API (`engine/include/ve_api.h`)
Stable C ABI: engine lifecycle, media scan/import/generate/thumbnail, project
track/clip/keyframe/effect/undo operations, frame render (RGBA/JPEG), audio mix
and waveform, MP4 export with progress/cancel, Lua exec/dofile/call/reload, and
`ve_free`. Every UI action goes through this layer.

### C++ engine (heavy operations)
| Module | Responsibility |
| --- | --- |
| `ve_media.cpp` | FFmpeg probing, seeking, video decode with frame cache, audio resampling, JPEG encode, thumbnails, waveform, procedural sample generator (writes real MP4s) |
| `ve_gpu.cpp` | Effect catalog, GLSL ES 3.00 shaders over EGL/GLES (loaded via `dlopen`), CPU SIMD fallback kernels, Lua-effect hook |
| `ve_audio.cpp` | Sample-accurate mixer: gain, fades, pan, tanh soft limiter, waveform peaks, audio backend detection |
| `ve_timeline.cpp` | Project model, tracks, clips, keyframe curves, undo snapshots, compositor (layer stack, transform, blend, crop, flip, fades), JSON save/load |
| `ve_lua.cpp` | LuaJIT bindings (`ve`, `ve.media`, `ve.project`, `ve.effects`, `ve.render`, `ve.export`, `ve.ui`, `ve.json`, `ve.fs`), plugin loader, zero-copy FFI effect bridge |
| `ve_http.cpp` | Threaded HTTP server + REST API: state, media, effects, thumbnail, frame, waveform, actions, console, lua call/reload, export + progress, static UI |
| `ve_engine.cpp` | `ve_engine` orchestration, demo media bootstrap, background export worker (interleaved audio/video encoding) |
| `ve_memory.hpp` | Arena allocator, ref-counted RGBA `Frame`, recycling `FramePool` (header-only) |

### LuaJIT (logic & flexibility)
`scripts/init.lua` defines UI config (tools, panels, handlers) and automation
workflows. Plugins register custom effects:

```lua
local ffi = require("ffi")
ffi.cdef[[ typedef struct { uint8_t r, g, b, a; } ve_rgba; ]]

ve.effects.register({
  id = "scanlines", name = "Scanlines", category = "Lua",
  params = { { name = "strength", label = "Strength", min = 0, max = 1, def = 0.35 } },
  cpu = function(ptr, w, h, time, params)
    local px = ffi.cast("ve_rgba*", ptr)   -- zero-copy access to the frame buffer
    for y = 0, h - 1 do
      if y % 3 == 0 then
        for x = 0, w - 1 do
          local p = px[y * w + x]
          p.r = p.r * (1 - params.strength)
          p.g = p.g * (1 - params.strength)
          p.b = p.b * (1 - params.strength)
        end
      end
    end
  end,
})
```

Registered effects appear in the Effects panel and render through both the
preview and export pipelines.

### REST API (used by the UI)
| Method | Route | Purpose |
| --- | --- | --- |
| GET | `/api/state` | Full project + media + catalog + stats |
| GET | `/api/media`, `/api/effects`, `/api/ui` | Library / effect catalog / Lua UI config |
| GET | `/api/thumbnail?id=&w=&h=&t=` | JPEG thumbnail / frame at time |
| GET | `/api/frame?time=&w=&h=&q=` | Rendered preview frame |
| GET | `/api/waveform?id=&buckets=` | Audio peaks |
| POST | `/api/action` | Timeline edit actions (add/move/trim/split/dup/remove clip, set_num/set_str, keyframe, effect add/remove/param, track add/toggle/remove, undo/redo, profile, save/load project, generate, scan) |
| POST | `/api/console` | Execute LuaJIT code |
| POST | `/api/lua/call` | Call a named Lua handler with JSON args |
| POST | `/api/lua/reload` | Hot-reload scripts and plugins |
| POST | `/api/import` | Import a media file by path |
| POST | `/api/export`, `/api/export/cancel`, GET `/api/export/progress` | MP4 export job |
| GET | `/ui/` (or `/`) | Remote display of the native UI framebuffer |
| GET | `/api/ui/info` | Native UI size, mode (headless/window) |
| GET | `/api/ui/snapshot?q=` | Current native framebuffer as JPEG |
| POST | `/api/ui/event` | Inject an input event into the native UI (JSON) |

## Layout

```
engine/include/   ve_api.h (C ABI), ve_json.hpp, ve_memory.hpp, ve_media.hpp,
                  ve_gpu.hpp, ve_audio.hpp, ve_timeline.hpp, ve_lua.hpp,
                  ve_http.hpp, ve_gui.hpp, ve_ui.hpp, ve_engine.hpp
engine/src/       ve_media.cpp ve_gpu.cpp ve_audio.cpp ve_timeline.cpp
                  ve_lua.cpp ve_http.cpp ve_gui.cpp ve_ui.cpp ve_font.hpp
                  ve_engine.cpp main.cpp
scripts/          init.lua (core UI config + automation), ui.lua (native UI
                  layout + interaction, LuaJIT widgets over ve.gui.*)
scripts/plugins/  vhs.lua, pulse.lua (example LuaJIT effects + handlers)
ui/               remote.html (thin framebuffer display for /ui/ — the UI itself
                  is rendered natively in C++)
tools/            gen_font.py (regenerates the embedded glyph atlas)
tests/            run.sh (end-to-end smoke tests)
third_party/      LuaJIT + FFmpeg sources and build output (git-ignored)
```
