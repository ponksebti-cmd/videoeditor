-- ============================================================================
-- LUMEN core script — UI behavior, automation and project workflows.
-- Runs inside LuaJIT; the C++ engine exposes the ve.* API below.
-- ============================================================================

local ffi = require("ffi")
ffi.cdef [[
  typedef struct { uint8_t r, g, b, a; } ve_rgba;
]]

ui = ui or {}
ui.config = ui.config or { tools = {}, handlers = {} }
ui.plugins = ui.plugins or {}

function ui.register_plugin(spec)
  table.insert(ui.plugins, spec)
  ve.log("plugin registered:", spec.name or spec.id)
end

-- Toolbar tools surfaced in the Application UI
ui.config.tools = {
  { id = "select", name = "Select",     shortcut = "V", hint = "Move & trim clips" },
  { id = "blade",  name = "Blade",      shortcut = "B", hint = "Split clip at playhead" },
  { id = "ripple", name = "Ripple",     shortcut = "R", hint = "Ripple-delete selected clip" },
  { id = "text",   name = "Text",       shortcut = "T", hint = "Add title clip" },
  { id = "export", name = "Export",     shortcut = "E", hint = "Render timeline to MP4" },
}

-- UI panels contributed by Lua (rendered by the web UI)
ve.ui.register_panel({
  id = "automation", title = "Automation", icon = "⚡",
  body = "LuaJIT workflows: auto-intro, film grade, beat grid. Run from the console or call handlers via /api/lua/call.",
})

ve.log("LUMEN core script loaded — engine", ve.version())

-- ---------------------------------------------------------------------------
-- Automation handlers (callable from the UI via /api/lua/call)
-- ---------------------------------------------------------------------------

--- Build a cinematic intro: first 3 media clips on V1 with fades + grade.
function auto_intro(args)
  args = args or {}
  local media = ve.media.list()
  local t = 0
  local placed = 0
  for _, m in ipairs(media) do
    if m.kind == "video" and placed < 3 then
      local dur = math.min(4, m.duration or 4)
      local id = ve.project.add_clip(m.id, 1, t, 0, dur)
      if id > 0 then
        ve.project.set(id, "fade_in", 0.5)
        ve.project.set(id, "fade_out", 0.5)
        ve.project.add_effect(id, "colorgrade")
        ve.project.effect_param(id, 0, "temperature", 0.15)
        ve.project.effect_param(id, 0, "gain", 1.05)
        ve.project.add_effect(id, "vignette")
        placed = placed + 1
        t = t + dur
      end
    end
  end
  ve.ui.toast("Intro built: " .. placed .. " clips, " .. string.format("%.1fs", t))
  return { placed = placed, duration = t }
end

--- Apply a film grade (duotone + grain + vignette) to every clip.
function apply_film_grade(args)
  local n = 0
  for _, c in ipairs(ve.project.clips()) do
    ve.project.add_effect(c.id, "duotone")
    ve.project.add_effect(c.id, "grain")
    ve.project.effect_param(c.id, 1, "amount", 0.12)
    ve.project.add_effect(c.id, "vignette")
    n = n + 1
  end
  ve.ui.toast("Film grade applied to " .. n .. " clips")
  return { clips = n }
end

--- Lay a beat grid: keyframe opacity pulses on every beat of the timeline.
function beat_grid(args)
  args = args or {}
  local bpm = args.bpm or 120
  local beat = 60 / bpm
  local dur = ve.project.duration()
  local n = 0
  for _, c in ipairs(ve.project.clips()) do
    local t = c.start
    while t < c.start + c.duration do
      ve.project.keyframe(c.id, "scale", t, 1.06)
      ve.project.keyframe(c.id, "scale", t + beat * 0.5, 1.0)
      t = t + beat
      n = n + 1
    end
  end
  return { keyframes = n, bpm = bpm }
end

--- Export the timeline at 1080p (or given size).
function export_1080p(args)
  args = args or {}
  local path = args.path or "exports/lumen-1080p.mp4"
  local ok = ve.export.start(path, args.width or 1920, args.height or 1080)
  return { started = ok, path = path }
end

--- Render a single frame to JPEG and return its size (used by tests/tools).
function render_still(args)
  args = args or {}
  local jpeg = ve.render.frame(args.time or 0, args.width or 640, args.height or 360)
  return { bytes = jpeg and #jpeg or 0 }
end

ui.config.handlers = {
  auto_intro = "auto_intro",
  apply_film_grade = "apply_film_grade",
  beat_grid = "beat_grid",
  export_1080p = "export_1080p",
  render_still = "render_still",
}

-- ---------------------------------------------------------------------------
-- Built-in Lua custom effect: "scanlines" (CPU kernel via LuaJIT FFI)
-- ---------------------------------------------------------------------------
ve.effects.register({
  id = "scanlines",
  name = "Scanlines",
  category = "Lua",
  description = "CRT scanline darkening + subtle flicker (LuaJIT FFI kernel)",
  params = {
    { name = "density", label = "Density", min = 1, max = 8, def = 3, step = 1 },
    { name = "strength", label = "Strength", min = 0, max = 1, def = 0.35, step = 0.01 },
  },
  cpu = function(ptr, w, h, time, params)
    local px = ffi.cast("ve_rgba *", ptr)
    local density = math.max(1, math.floor(params.density or 3))
    local strength = params.strength or 0.35
    local flicker = 0.03 * math.sin(time * 47.0)
    for y = 0, h - 1 do
      local f = 1.0
      if y % density == 0 then f = 1.0 - strength end
      f = f * (1.0 + flicker)
      local row = y * w
      for x = 0, w - 1 do
        local p = px[row + x]
        p.r = math.floor(p.r * f)
        p.g = math.floor(p.g * f)
        p.b = math.floor(p.b * f)
      end
    end
  end,
})

ui.register_plugin({ id = "core", name = "LUMEN Core", version = ve.version() })
