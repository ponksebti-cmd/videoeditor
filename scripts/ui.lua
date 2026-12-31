-- ============================================================================
-- LUMEN native UI — LuaJIT immediate-mode widget layer.
-- Every pixel is drawn by the C++ rasterizer via ve.gui.*; this script owns
-- the layout, widget behavior and interaction logic (the "UI behavior" layer).
-- Panels: Timeline · Preview · Media browser · Properties · Effects · Console
-- ============================================================================

local G = ve.gui
local M = { }

-- ---- theme ----------------------------------------------------------------
local C = {
  bg = 0x0d0f12ff, panel = 0x15181dff, panel2 = 0x1b1f26ff, panel3 = 0x222831ff,
  border = 0x262b33ff, border2 = 0x333b46ff,
  text = 0xd7dce3ff, dim = 0x8a93a1ff, faint = 0x5c6673ff,
  accent = 0x4cc2ffff, accent2 = 0x7c5cffff, good = 0x3ddc84ff,
  warn = 0xffb454ff, bad = 0xff5c6cff,
  clip_v1 = 0x2b6cb0ff, clip_v2 = 0x3978c0ff, clip_a = 0x2f855aff,
  playhead = 0xff5c6cff, white = 0xffffffff,
}

-- ---- app state (UI-owned, mirrors engine via ve.* each frame) -------------
local ui = {
  selected = 0,          -- selected clip id
  media_sel = "",
  drag = nil,            -- active drag op
  play = false,
  zoom = 28,             -- px per second
  scroll_x = 0, scroll_y = 0,
  fx_open = false,
  show_console = false,
  console_input = "",
  console_focus = false,
  console_log = { },
  toast = "",
  toast_until = 0,
  last_click = 0,
  prop_scroll = 0,
  fx_scroll = 0,
  media_scroll = 0,
  hover = nil,
  hover_row = nil,
  mx = 0, my = 0,
  mouse_down = false,
  canvas_w = 1440, canvas_h = 860,
  t = 0,
}
M.ui = ui

local LAYOUT = { }
local function compute_layout(w, h)
  local top_h = 46
  local media_w = 250
  local right_w = 310
  local console_h = ui.show_console and 170 or 0
  local tl_h = math.max(200, math.floor(h * 0.30))
  local mid_h = h - top_h - tl_h - console_h - 22
  LAYOUT = {
    w = w, h = h, top = { 0, 0, w, top_h },
    media = { 0, top_h, media_w, mid_h },
    preview = { media_w, top_h, w - media_w - right_w, mid_h },
    right = { w - right_w, top_h, right_w, mid_h },
    timeline = { 0, top_h + mid_h, w, tl_h },
    console = { 0, top_h + mid_h + tl_h, w, console_h },
    status = { 0, h - 22, w, 22 },
  }
end

-- ---- helpers --------------------------------------------------------------
local function now() return ui.t end
local function clamp(v, a, b) return v < a and a or (v > b and b or v) end
local function fmt_time(t)
  t = math.max(0, t or 0)
  local m = math.floor(t / 60); local s = math.floor(t % 60)
  local f = math.floor((t % 1) * 24)
  return string.format("%02d:%02d:%02d", m, s, f)
end
local function inside(r, x, y) return x >= r[1] and y >= r[2] and x < r[1] + r[3] and y < r[2] + r[4] end
local function toast(msg)
  ui.toast = msg; ui.toast_until = now() + 2.6
  if G.toast then G.toast(msg) end
end
M.toast = toast

-- ---- engine state cache ---------------------------------------------------
local state = { clips = {}, tracks = {}, media = {}, effects_catalog = {}, profile = { fps = 24 }, duration = 0 }
local catalog = { }
local inset_hit = nil
local pending_fx_param = nil

local function run_handler(name)
  local ok, res = pcall(ve.call, name, { })
  if ok then
    toast("Lua " .. name .. ": " .. tostring(res and (type(res) == "table" and (res.clips or res.placed or res.bpm or res.duration or "ok") or res) or "ok"))
  else
    toast("Lua error: " .. tostring(res))
  end
  ui.sync()
end
local function clip_by_id(id)
  for _, c in ipairs(state.clips) do if c.id == id then return c end end
  return nil
end
local function track_of(i) return state.tracks[i + 1] end
local function media_by_id(id)
  for _, m in ipairs(state.media) do if m.id == id then return m end end
  return nil
end
local function effect_def(id)
  for _, d in ipairs(catalog) do if d.id == id then return d end end
  return nil
end
local function selected_clip() return ui.selected ~= 0 and clip_by_id(ui.selected) or nil end

-- ---- widgets --------------------------------------------------------------
local function button(x, y, w, h, label, opts)
  local fn = nil
  if type(opts) == "function" then fn = opts; opts = { } end
  if type(opts) ~= "table" then opts = { } end
  local hover = inside({ x, y, w, h }, ui.mx, ui.my)
  local pressed = ui._clicked and hover
  local bg = opts.primary and C.accent or (pressed and C.accent2 or (hover and C.panel3 or C.panel2))
  if opts.danger then bg = pressed and 0x7a2f38ff or (hover and 0x5a2630ff or 0x3a1a20ff) end
  if opts.active then bg = C.accent end
  G.round_rect(x, y, w, h, opts.r or 6, bg)
  if not opts.primary and not opts.active and not opts.danger then
    G.round_rect_line(x, y, w, h, opts.r or 6, hover and C.accent or C.border)
  end
  local col = (opts.active or opts.primary) and 0x0d0f12ff or C.text
  if opts.danger then col = C.white end
  G.text(x + w / 2, y + (h - 15) / 2, label, opts.font or 1, col, 1)
  if pressed and fn then fn() end
  return pressed
end

-- ---- top bar ----------------------------------------------------------------
local function draw_topbar()
  local r = LAYOUT.top
  G.rect(r[1], r[2], r[3], r[4], C.panel)
  G.rect(r[1], r[2] + r[4] - 1, r[3], 1, C.border)
  -- brand
  G.circle(24, r[2] + r[4] / 2, 7, C.accent)
  G.circle(24, r[2] + r[4] / 2, 3, C.panel)
  G.text(40, r[2] + 14, "LUMEN", 3, C.white)
  G.text(118, r[2] + 20, ve.version(), 0, C.dim)

  -- project name (display only)
  G.text(190, r[2] + 15, state.name or "Untitled Project", 1, C.text)

  -- right-side actions
  local bx = r[3] - 12
  local function rb(w, label, fn, opts)
    bx = bx - w
    if button(bx, r[2] + 9, w, 28, label, opts) then fn() end
    bx = bx - 6
  end
  rb(40, "↩", function() ve.project.undo(); ui.sync() end)
  rb(40, "↪", function() ve.project.redo(); ui.sync() end)
  rb(52, "Save", function()
    local ok = ve.project.save("project.lumen.json")
    toast(ok and "Saved project.lumen.json" or "Save failed")
  end)
  rb(52, "Load", function()
    local ok = ve.project.load("project.lumen.json")
    toast(ok and "Loaded project.lumen.json" or "Load failed")
    ui.selected = 0
    ui.sync()
  end)
  rb(86, "⬆ Export", function()
    local ok = ve.export.start("exports/export.mp4")
    toast(ok and "Export started — exports/export.mp4" or "Export failed")
  end, { primary = true })
  rb(84, "Lua ⚡", function()
    ui.show_console = not ui.show_console
    compute_layout(LAYOUT.w, LAYOUT.h)
  end, { active = ui.show_console })
  -- profile selector chips
  local prof = state.profile or { }
  G.text(bx - 4, r[2] + 17, string.format("%dx%d · %dfps", prof.width or 0, prof.height or 0, math.floor(prof.fps or 24)), 0, C.dim, 2)

  -- stats far right of brand area
  local st = state.stats or { }
end

-- ---- media browser ----------------------------------------------------------
local function call_h(w) return math.floor(w * 90 / 160) + 24 end
local thumb_cache = { }
local function media_thumb(m)
  local key = m.id
  if thumb_cache[key] then return thumb_cache[key] end
  local h = G.thumb(m.id, 160, 90)
  thumb_cache[key] = h
  return h
end
local function draw_media()
  local r = LAYOUT.media
  G.rect(r[1], r[2], r[3], r[4], C.panel)
  G.rect(r[1] + r[3] - 1, r[2], 1, r[4], C.border)
  G.text(r[1] + 12, r[2] + 10, "MEDIA BROWSER", 2, C.dim)
  if button(r[1] + r[3] - 98, r[2] + 6, 42, 22, "⟳", function() ve.media.scan(); ui.sync(); toast("Media rescanned") end) then end
  if button(r[1] + r[3] - 52, r[2] + 6, 42, 22, "+", function()
    -- generate a demo clip (cycles kinds)
    local kinds = { "neon", "sunset", "plasma", "bars", "aurora" }
    local k = kinds[(#state.media % #kinds) + 1]
    toast("Generating " .. k .. "…")
    ui.pending_gen = k
  end) then end

  local y0 = r[2] + 36
  G.clip(r[1], y0, r[3], r[4] - (y0 - r[2]))
  local cols = 2
  local pad = 8
  local cell_w = math.floor((r[3] - pad * (cols + 1)) / cols)
  local cell_h = call_h(cell_w)
  local y = y0 - ui.media_scroll
  for i, m in ipairs(state.media) do
    local col = (i - 1) % cols
    local row = math.floor((i - 1) / cols)
    local x = r[1] + pad + col * (cell_w + pad)
    local cy = y + row * (cell_h + pad)
    if cy + cell_h > y0 and cy < r[2] + r[4] then
      local hover = inside({ x, cy, cell_w, cell_h }, ui.mx, ui.my)
      G.round_rect(x, cy, cell_w, cell_h, 7, hover and C.panel3 or C.panel2)
      G.round_rect_line(x, cy, cell_w, cell_h, 7, hover and C.accent or C.border)
      local h = media_thumb(m)
      if h and h > 0 then
        G.image(h, x + 4, cy + 4, cell_w - 8, cell_h - 24, 255, 5)
      end
      local dur = string.format("%.1fs", m.duration or 0)
      local namew = cell_w - 12 - G.text_width(dur, 0) - 6
      G.clip(x + 4, cy + cell_h - 22, namew, 18)
      G.text(x + 6, cy + cell_h - 20, m.name or m.id, 0, C.text)
      G.pop_clip()
      G.text(x + cell_w - 6, cy + cell_h - 20, dur, 0, C.dim, 2)
      if hover and ui._clicked then
        ui.media_sel = m.id
        local track = (m.has_video ~= false and m.kind ~= "audio") and 1 or 2
        local dur2 = math.min(m.duration or 5, 8)
        local ok = ve.project.add_clip(m.id, track, ve.ui.playhead() or 0, 0, dur2)
        if ok and ok > 0 then toast("Added " .. (m.name or m.id)) end
        ui.sync()
      end
    end
    y = y
  end
  -- scrollbar
  local content_h = math.ceil(#state.media / cols) * (cell_h + pad) + pad
  local view_h = r[4] - 36
  if content_h > view_h then
    local sb_x = r[1] + r[3] - 5
    local th = math.max(24, view_h * view_h / content_h)
    local ty = y0 + (view_h - th) * (ui.media_scroll / math.max(1, content_h - view_h))
    G.round_rect(sb_x, y0, 3, view_h, 2, 0x20252dff)
    G.round_rect(sb_x, ty, 3, th, 2, C.border2)
  end
  ui._media_content_h = content_h
  G.pop_clip()
  G.text(r[1] + 10, y0 + (r[4] - 36) - 16, "Click a clip to add at playhead", 0, C.faint)
  -- pending generation (called from event handler next frame)
end


-- ---- preview ----------------------------------------------------------------
local function draw_preview()
  local r = LAYOUT.preview
  G.rect(r[1], r[2], r[3], r[4], C.panel)
  local head_h = 30
  G.text(r[1] + 12, r[2] + 9, "PREVIEW", 2, C.dim)
  local ph = ve.ui.playhead() or 0
  G.text(r[1] + r[3] - 12, r[2] + 9, fmt_time(ph), 4, C.accent, 2)
  -- stage
  local sx, sy = r[1] + 8, r[2] + head_h
  local sw, sh = r[3] - 16, r[4] - head_h - 44
  G.rect(sx, sy, sw, sh, 0x000000ff)
  local vw, vh = math.floor(sw), math.floor(sh)
  local h = G.preview(ph, math.min(vw, 960), math.min(vh, 540))
  if h > 0 then
    -- preserve aspect
    local iw, ih = vw, vh
    local aspect = (state.profile.width or 1280) / math.max(1, (state.profile.height or 720))
    local dw, dh = sw, sw / aspect
    if dh > sh then dh = sh; dw = sh * aspect end
    G.image(h, sx + (sw - dw) / 2, sy + (sh - dh) / 2, dw, dh)
  else
    G.text(sx + sw / 2, sy + sh / 2 - 8, "No frame", 1, C.faint, 1)
  end
  -- transport
  local ty = r[2] + r[4] - 38
  if button(r[1] + 8, ty, 32, 28, "◀◀", function() ve.ui.playhead(0) end) then end
  if button(r[1] + 44, ty, 40, 28, ui.play and "■" or "▶", function()
    ui.play = not ui.play
    ui.play_start_wall = now(); ui.play_start_t = ve.ui.playhead() or 0
  end, { primary = true }) then end
  if button(r[1] + 88, ty, 32, 28, "▶▶", function() ve.ui.playhead(state.duration or 0) end) then end
  -- scrub bar
  local bx, bw = r[1] + 130, r[3] - 130 - 84
  local bmid = ty + 14
  local frac = math.min(1, ph / math.max(0.001, state.duration or 1))
  G.round_rect(bx, bmid - 2, bw, 4, 2, C.panel3)
  G.round_rect(bx, bmid - 2, bw * frac, 4, 2, C.accent)
  G.circle(bx + bw * frac, bmid, 6, C.white)
  if ui.mouse_down and inside({ bx - 8, bmid - 10, bw + 16, 20 }, ui.mx, ui.my) then
    local nt = clamp((ui.mx - bx) / math.max(1, bw), 0, 1) * (state.duration or 0)
    ve.ui.playhead(nt)
    ui.play = false
  end
  G.text(r[1] + r[3] - 10, ty + 7, fmt_time(state.duration or 0), 4, C.dim, 2)
  -- export progress
  local ex = ve.export.progress and ve.export.progress() or { }
  if ex and ex.active then
    local py = r[2] + r[4] - 8
    G.rect(r[1] + 8, py - 4, r[3] - 16, 5, C.panel3)
    G.rect(r[1] + 8, py - 4, (r[3] - 16) * (ex.progress or 0), 5, C.accent2)
  end
end

-- ---- properties ---------------------------------------------------------------
local PROP_DEFS = {
  { key = "opacity", label = "Opacity", min = 0, max = 1, step = 0.01 },
  { key = "scale", label = "Scale", min = 0.1, max = 3, step = 0.01 },
  { key = "x", label = "Position X", min = -1, max = 1, step = 0.01 },
  { key = "y", label = "Position Y", min = -1, max = 1, step = 0.01 },
  { key = "rotation", label = "Rotation°", min = -180, max = 180, step = 1 },
  { key = "fade_in", label = "Fade In (s)", min = 0, max = 3, step = 0.05 },
  { key = "fade_out", label = "Fade Out (s)", min = 0, max = 3, step = 0.05 },
  { key = "gain", label = "Gain", min = 0, max = 2, step = 0.01 },
  { key = "pan", label = "Pan", min = -1, max = 1, step = 0.01 },
}
local function draw_slider_row(x, y, w, label, val, minv, maxv, key)
  local lw = 92
  G.text(x, y + 2, label, 0, C.dim)
  local sx, sw = x + lw, w - lw - 46
  G.round_rect(sx, y + 6, sw, 4, 2, C.panel3)
  local frac = clamp((val - minv) / math.max(1e-6, maxv - minv), 0, 1)
  G.round_rect(sx, y + 6, sw * frac, 4, 2, C.accent)
  G.circle(sx + sw * frac, y + 8, 6, C.white)
  G.text(x + w, y + 2, string.format("%.2f", val), 0, C.text, 2)
  local hit = { sx - 8, y - 2, sw + 16, 20 }
  if ui.mouse_down and (inset_hit == nil or inset_hit == key) and inside(hit, ui.mx, ui.my) then
    inset_hit = key
    local nv = minv + clamp((ui.mx - sx) / math.max(1, sw), 0, 1) * (maxv - minv)
    return nv, true
  end
  return val, false
end

local function draw_props()
  local r = LAYOUT.right
  local ph = math.max(160, math.floor(r[4] * 0.56))
  G.rect(r[1], r[2], r[3], ph, C.panel)
  G.rect(r[1], r[2], 1, ph, C.border)
  G.text(r[1] + 12, r[2] + 10, "PROPERTIES", 2, C.dim)
  local clip = selected_clip()
  local y = r[2] + 34 - ui.prop_scroll
  local x = r[1] + 12
  local w = r[3] - 24
  G.clip(r[1], r[2] + 30, r[3], ph - 30)
  if not clip then
    G.text(x, y, "Select a clip on the timeline", 1, C.faint)
    G.text(x, y + 22, "to edit properties, keyframes", 0, C.dim)
    G.text(x, y + 38, "and the effect stack.", 0, C.dim)
  else
    local m = media_by_id(clip.media_id)
    G.text(x, y, (m and m.name or clip.media_id) .. "  #" .. clip.id, 2, C.accent)
    y = y + 24
    local props = clip.props or { }
    local is_audio = (track_of(clip.track) or { }).kind == 1
    for _, d in ipairs(PROP_DEFS) do
      local show = true
      if (d.key == "gain" or d.key == "pan") and not is_audio then show = false end
      if (d.key == "opacity" or d.key == "scale" or d.key == "rotation" or d.key == "x" or d.key == "y") and is_audio then show = false end
      if show then
        local v = props[d.key]
        if v == nil then v = (d.key == "opacity" or d.key == "scale" or d.key == "gain") and 1 or 0 end
        local nv, changed = draw_slider_row(x, y, w, d.label, v, d.min, d.max, "p_" .. d.key)
        if changed then
          ve.project.set(clip.id, d.key, nv)
        end
        y = y + 22
      end
    end
    y = y + 6
    G.rect(x, y, w, 1, C.border)
    y = y + 8
    G.text(x, y, "EFFECT STACK", 2, C.dim)
    y = y + 20
      local fx = clip.effects or { }
    if #fx == 0 then
      G.text(x, y, "No effects — add from Effects panel", 0, C.faint)
      y = y + 18
    end
    for i, inst in ipairs(fx) do
      local def = effect_def(inst.id) or { name = inst.id, params = { } }
      local box_h = 26 + #(def.params or { }) * 22
      G.round_rect(x, y, w, box_h, 6, C.panel2)
      local hdr_y = y + 5
      local hover_en = inside({ x + w - 210, hdr_y - 2, 18, 18 }, ui.mx, ui.my)
      -- enable checkbox
      local en = inst.enabled ~= false
      G.round_rect(x + 6, hdr_y, 14, 14, 3, en and C.accent or C.panel3)
      if en then G.text(x + 8, hdr_y - 1, "✓", 0, 0x0d0f12ff) end
      if ui._clicked and inside({ x + 4, hdr_y - 3, 20, 20 }, ui.mx, ui.my) then
        ui.pending_toggle_fx = { clip = clip.id, idx = i, enabled = not en }
      end
      G.text(x + 26, hdr_y, def.name or inst.id, 1, C.text)
      -- remove button
      if ui._clicked and inside({ x + w - 26, hdr_y - 2, 20, 18 }, ui.mx, ui.my) then
        ui.pending_remove_fx = { clip = clip.id, idx = i }
      end
      G.text(x + w - 18, hdr_y, "✕", 1, hover_en and C.bad or C.dim, 2)
      local py = hdr_y + 22
      for _, pd in ipairs(def.params or { }) do
        local val = (inst.params and inst.params[pd.name] ~= nil) and inst.params[pd.name] or pd.def
        local nv, changed = draw_slider_row(x + 8, py, w - 16, pd.label or pd.name, val, pd.min, pd.max, "fx_" .. i .. "_" .. pd.name)
        if changed then
          pending_fx_param = { clip = clip.id, idx = i, param = pd.name, value = nv }
        end
        py = py + 22
      end
      y = y + box_h + 6
    end
  end
  ui._prop_content_h = (y + ui.prop_scroll) - (r[2] + 34) + 20
  G.pop_clip()
end

-- ---- effects catalog (bottom of right column) ---------------------------------
local function draw_effects()
  local r = LAYOUT.right
  local ph = math.max(160, math.floor(r[4] * 0.56))
  local y0 = r[2] + ph + 8
  local hh = r[2] + r[4] - y0
  G.round_rect(r[1], y0, r[3], hh, 8, C.panel)
  G.round_rect_line(r[1], y0, r[3], hh, 8, C.border)
  G.text(r[1] + 12, y0 + 10, "EFFECTS", 2, C.dim)
  local st = state.stats or { }
  G.text(r[1] + r[3] - 10, y0 + 12, (st.gpu_backend or ""):gsub(" %(fallback%)", ""):gsub("CPU SIMD", "CPU"), 0, C.good, 2)
  G.clip(r[1], y0 + 28, r[3], hh - 28)
  local x, y = r[1] + 10, y0 + 34 - ui.fx_scroll
  local groups = { }
  local order = { }
  for _, d in ipairs(catalog) do
    local g = d.category or "Other"
    if not groups[g] then groups[g] = { }; table.insert(order, g) end
    table.insert(groups[g], d)
  end
  local cw = r[3] - 20
  for _, g in ipairs(order) do
    G.text(x, y, g:upper(), 0, C.faint)
    y = y + 16
    -- chips: flow layout
    local cx = x
    local line_h = 24
    for _, d in ipairs(groups[g]) do
      local tw = G.text_width(d.name, 0)
      local w = tw + 18
      if cx + w > x + cw then cx = x; y = y + line_h end
      local hover = inside({ cx, y - 2, w, 20 }, ui.mx, ui.my)
      local is_lua = g == "Lua"
      G.round_rect(cx, y - 2, w, 20, 10, hover and C.panel3 or C.panel2)
      G.round_rect_line(cx, y - 2, w, 20, 10, is_lua and C.accent2 or (hover and C.accent or C.border))
      G.text(cx + 9, y + 2, d.name, 0, is_lua and 0xc9b8ffff or C.text)
      if ui._clicked and hover then
        local clip = selected_clip()
        if clip then
          local idx = ve.project.add_effect(clip.id, d.id)
          if idx and idx >= 0 then toast("Added effect: " .. d.name) end
          ui.sync()
        else
          toast("Select a clip first")
        end
      end
      cx = cx + w + 5
    end
    y = y + 30
  end
  ui._fx_content_h = (y + ui.fx_scroll) - (y0 + 34) + 10
  G.pop_clip()
end

-- ---- timeline -----------------------------------------------------------------
local TRACK_HEAD_W = 122
local TRACK_H = 46
local RULER_H = 22
local function tl_rect() return LAYOUT.timeline end

local function draw_timeline()
  local r = LAYOUT.timeline
  G.rect(r[1], r[2], r[3], r[4], C.bg)
  G.rect(r[1], r[2], r[3], 1, C.border)
  -- header strip
  G.rect(r[1], r[2], r[3], 30, C.panel)
  G.text(r[1] + 12, r[2] + 9, "TIMELINE", 2, C.dim)
  local bx = r[1] + 110
  local function tb(w, label, fn, opts)
    if button(bx, r[2] + 4, w, 22, label, opts or { font = 0 }) then fn() end
    bx = bx + w + 5
  end
  tb(60, "✂ Split", function()
    local clip = selected_clip()
    if not clip then toast("Select a clip to split"); return end
    local at = (ve.ui.playhead() or 0) - clip.start
    local id = ve.project.split_clip(clip.id, at)
    toast(id and id > 0 and "Clip split" or "Cannot split here")
    ui.sync()
  end)
  tb(76, "▸ Duplicate", function()
    local clip = selected_clip(); if not clip then return end
    ve.project.duplicate_clip(clip.id); ui.sync()
  end)
  tb(64, "✕ Delete", function()
    local clip = selected_clip(); if not clip then return end
    ve.project.remove_clip(clip.id); ui.selected = 0; ui.sync()
  end, { danger = true })
  tb(72, "+ Track", function()
    ui.pending_add_track = 0
  end)
  -- zoom slider right side
  local zx, zw = r[1] + r[3] - 160, 110
  G.text(zx - 42, r[2] + 9, "zoom", 0, C.dim)
  G.round_rect(zx, r[2] + 13, zw, 4, 2, C.panel3)
  local zf = clamp((ui.zoom - 6) / (90 - 6), 0, 1)
  G.round_rect(zx, r[2] + 13, zw * zf, 4, 2, C.accent)
  G.circle(zx + zw * zf, r[2] + 15, 5, C.white)
  if ui.mouse_down and inside({ zx - 8, r[2] + 2, zw + 16, 24 }, ui.mx, ui.my) then
    ui.zoom = 6 + clamp((ui.mx - zx) / zw, 0, 1) * (90 - 6)
  end

  -- tracks area
  local ty0 = r[2] + 30
  local avail_h = r[4] - 30
  local lanes_x = r[1] + TRACK_HEAD_W
  local lanes_w = r[3] - TRACK_HEAD_W
  G.clip(lanes_x, ty0, lanes_w, avail_h)
  -- ruler
  local dur = math.max(10, (state.duration or 0) + 4)
  local px_per_s = ui.zoom
  local sx0 = lanes_x - ui.scroll_x
  G.rect(lanes_x - 0, ty0, lanes_w, RULER_H, C.panel2)
  local step = ui.zoom >= 60 and 1 or (ui.zoom >= 30 and 2 or 5)
  local t = 0
  while t <= dur do
    local x = sx0 + t * px_per_s
    if x >= lanes_x - 40 and x <= lanes_x + lanes_w + 40 then
      G.rect(x, ty0, 1, RULER_H, C.border2)
      G.text(x + 3, ty0 + 4, fmt_time(t):sub(1, 8), 0, C.dim)
    end
    t = t + step
  end
  -- click/drag on ruler = scrub
  if ui.mouse_down and inside({ lanes_x, ty0, lanes_w, RULER_H }, ui.mx, ui.my) then
    local nt = clamp((ui.mx - sx0) / px_per_s, 0, dur)
    ve.ui.playhead(nt)
    ui.play = false
    ui.drag = { type = "scrub" }
  end

  -- lanes (clipped to lanes area)
  for ti, tr in ipairs(state.tracks) do
    local ry = ty0 + RULER_H + (ti - 1) * TRACK_H - ui.scroll_y
    if ry + TRACK_H > ty0 + RULER_H and ry < r[2] + r[4] then
      -- lane bg
      G.rect(lanes_x, ry, lanes_w, TRACK_H, ti % 2 == 0 and 0x12151aff or 0x101318ff)
      G.rect(lanes_x, ry + TRACK_H - 1, lanes_w, 1, 0x1b2029ff)
      -- clips
      for _, c in ipairs(state.clips) do
        if c.track == ti - 1 then
          local cx = sx0 + c.start * px_per_s
          local cw = math.max(12, c.duration * px_per_s)
          if cx + cw > lanes_x and cx < lanes_x + lanes_w then
            local sel = (c.id == ui.selected)
            local base = tr.kind == 1 and C.clip_a or (ti == 1 and C.clip_v1 or C.clip_v2)
            local box = { cx, ry + 5, cw, TRACK_H - 10 }
            G.round_rect(box[1], box[2], box[3], box[4], 5, base)
            if sel then G.round_rect_line(box[1] - 1, box[2] - 1, box[3] + 2, box[4] + 2, 6, C.accent, 2) end
            G.clip(box[1] + 3, box[2], box[3] - 6, box[4])
            local m = media_by_id(c.media_id)
            G.text(box[1] + 6, box[2] + 4, m and m.name or c.media_id, 0, 0xeaf2ffff)
            if c.effects and #c.effects > 0 then
              local names = { }
              for i, e in ipairs(c.effects) do if i <= 3 then table.insert(names, e.id) end end
              G.text(box[1] + 6, box[2] + 18, "✦ " .. table.concat(names, " · "), 0, 0xbcd8ffff)
            end
            G.pop_clip()
            -- fade indicators
            local fin = (c.props and c.props.fade_in) or 0
            if fin > 0.01 and tr.kind ~= 1 then
              G.tri(box[1], box[2], box[1] + math.min(cw, fin * px_per_s), box[2], box[1], box[2] + box[4], 0x00000066)
            end
            -- trim handles + drag
            local hover_clip = inside(box, ui.mx, ui.my)
            if ui.mouse_down and ui.drag == nil and hover_clip then
              local edge_l = ui.mx - box[1] < 8
              local edge_r = (box[1] + box[3]) - ui.mx < 8
              ui.selected = c.id
              if edge_l then
                ui.drag = { type = "trim_l", clip = c, x0 = ui.mx, start = c.start, dur = c.duration, off = c.offset }
              elseif edge_r then
                ui.drag = { type = "trim_r", clip = c, x0 = ui.mx, start = c.start, dur = c.duration, off = c.offset }
              else
                ui.drag = { type = "move", clip = c, x0 = ui.mx, y0 = ui.my, start = c.start, track = c.track }
              end
            end
          end
        end
      end
    end
  end
  -- drop target: media dropped nowhere (click-add only)
  -- track heads + ruler gutter (drawn outside the lanes clip)
  G.rect(r[1], ty0, TRACK_HEAD_W, avail_h, C.panel2)
  G.rect(r[1] + TRACK_HEAD_W - 1, ty0, 1, avail_h, C.border)
  G.pop_clip()
  for ti, tr in ipairs(state.tracks) do
    local ry = ty0 + RULER_H + (ti - 1) * TRACK_H - ui.scroll_y
    if ry + TRACK_H > ty0 + RULER_H and ry < r[2] + r[4] then
      G.rect(r[1], ry, TRACK_HEAD_W, TRACK_H, C.panel2)
      G.rect(r[1], ry + TRACK_H - 1, TRACK_HEAD_W, 1, C.border)
      G.rect(r[1] + TRACK_HEAD_W - 1, ry, 1, TRACK_H, C.border)
      G.text(r[1] + 10, ry + 7, tr.name or ("T" .. ti), 1, C.text)
      G.text(r[1] + 10, ry + 23, tr.kind == 1 and "AUDIO" or "VIDEO", 0, C.faint)
      local tx = r[1] + TRACK_HEAD_W - 26
      if ui._clicked and inside({ tx - 6, ry + 4, 26, 22 }, ui.mx, ui.my) then
        ui.pending_toggle_track = ti
      end
      G.circle(tx + 6, ry + 14, 5, (tr.muted or tr.hidden) and C.bad or C.good)
    end
  end
  G.rect(r[1], ty0, TRACK_HEAD_W, RULER_H, C.panel);
  G.text(r[1] + 10, ty0 + 4, "TRACKS", 0, C.faint)
  G.rect(r[1], ty0 + RULER_H - 1, r[3], 1, C.border)
  -- playhead
  local ph = ve.ui.playhead() or 0
  local ph_x = sx0 + ph * px_per_s
  if ph_x >= lanes_x and ph_x <= lanes_x + lanes_w then
    G.rect(ph_x - 1, ty0 + RULER_H, 2, avail_h - RULER_H, C.playhead)
    G.tri(ph_x - 6, ty0, ph_x + 6, ty0, ph_x, ty0 + 9, C.playhead)
  end
  -- scrollbar bottom
  local content_s = dur * px_per_s + 200
  if content_s > lanes_w then
    local th = math.max(30, lanes_w * lanes_w / content_s)
    local tx = lanes_x + (lanes_w - th) * (ui.scroll_x / math.max(1, content_s - lanes_w))
    G.round_rect(tx, r[2] + r[4] - 8, th, 4, 2, C.border2)
  end
end

-- ---- console -----------------------------------------------------------------
local function draw_console()
  if not ui.show_console then return end
  local r = LAYOUT.console
  G.rect(r[1], r[2], r[3], r[4], C.panel)
  G.rect(r[1], r[2], r[3], 1, C.border)
  G.text(r[1] + 12, r[2] + 10, "LUAJIT CONSOLE", 2, C.dim)
  -- automation buttons
  local bx = r[1] + 150
  local handlers = { { "auto_intro", "⚡ Auto Intro" }, { "apply_film_grade", "◆ Film Grade" }, { "beat_grid", "● Beat Grid" }, { "vhs_all", "■ VHS" } }
  for _, h in ipairs(handlers) do
    local w = G.text_width(h[2], 0) + 18
    if button(bx, r[2] + 5, w, 22, h[2], { font = 0 }) then
      ui.pending_lua = h[1]
    end
    bx = bx + w + 5
  end
  -- reload
  if button(r[1] + r[3] - 110, r[2] + 5, 100, 22, "⟳ Reload", { font = 0 }) then
    ui.pending_reload = true
  end
  -- input line
  local iy = r[2] + 34
  G.round_rect(r[1] + 10, iy, r[3] - 20, 26, 6, 0x0a0c0fff)
  G.round_rect_line(r[1] + 10, iy, r[3] - 20, 26, 6, ui.console_focus and C.accent or C.border)
  local txt = ui.console_input
  local shown = txt == "" and 'print("hello from LuaJIT")' or txt
  G.text(r[1] + 20, iy + 6, shown, 4, txt == "" and C.faint or 0xa5e8b0ff)
  -- caret
  if ui.console_focus and (math.floor(ui.t * 2) % 2 == 0) then
    local cw = G.text_width(txt, 4)
    G.rect(r[1] + 20 + cw, iy + 5, 2, 16, C.accent)
  end
  if ui._clicked then
    ui.console_focus = inside({ r[1] + 10, iy, r[3] - 20, 26 }, ui.mx, ui.my)
  end
  -- log
  local ly = iy + 32
  G.clip(r[1] + 10, ly, r[3] - 20, r[2] + r[4] - ly - 6)
  local log = ui.console_log
  local y = ly
  for i = math.max(1, #log - 8), #log do
    local line = log[i]
    if line then
      G.text(r[1] + 16, y, line, 4, line:sub(1, 1) == ">" and C.good or (line:sub(1, 7) == "error:" and C.bad or C.text))
    end
    y = y + 16
  end
  G.pop_clip()
end

-- ---- status bar + toast -------------------------------------------------------
local function draw_status()
  local r = LAYOUT.status
  G.rect(r[1], r[2], r[3], r[4], C.panel)
  G.rect(r[1], r[2], r[3], 1, C.border)
  local msg = (now() < ui.toast_until) and ui.toast or "Ready"
  G.text(r[1] + 12, r[2] + 4, msg, 0, now() < ui.toast_until and C.warn or C.text)
  local st = state.stats or { }
  local right = string.format("FFmpeg %s · LuaJIT %s · %s", st.ffmpeg_version or "", st.luajit_version or "", st.gpu_backend or "")
  G.text(r[1] + r[3] - 12, r[2] + 4, right, 0, C.dim, 2)
end

-- ---- playback clock -----------------------------------------------------------
local function tick_playback(dt)
  if ui.play then
    local t = ve.ui.playhead() or 0
    local p0 = ui.play_start_t or t
    local w0 = ui.play_start_wall or now()
    local nt = p0 + (now() - w0)
    if nt >= (state.duration or 0) then
      ui.play = false
      ve.ui.playhead(state.duration or 0)
    else
      ve.ui.playhead(nt)
    end
    G.anim(true)
  end
end

-- ---- frame --------------------------------------------------------------------
function ui_frame(t, w, h)
  ui.t = t
  ui.canvas_w, ui.canvas_h = w, h
  compute_layout(w, h)
  ui.sync()
  tick_playback()
  -- apply pending async actions (never inside a click handler)
  if ui.pending_lua then
    local fn = ui.pending_lua; ui.pending_lua = nil
    run_handler(fn)
  end
  if ui.pending_toggle_fx then
    local p = ui.pending_toggle_fx; ui.pending_toggle_fx = nil
    ui.pending_toggle_fx_apply = p
  end
  if ui.pending_reload then
    ui.pending_reload = nil
    ve.reload()
    ui.sync()
    toast("Lua scripts reloaded")
  end
  if ui.pending_gen then
    local k = ui.pending_gen; ui.pending_gen = nil
    ve.media.generate(k, k .. " " .. os.date("%H:%M:%S"), 5)
    ui.sync()
  end
  if ui.pending_remove_fx then
    local p = ui.pending_remove_fx; ui.pending_remove_fx = nil
    ve.project.remove_effect(p.clip, p.idx)
    ui.sync()
  end
  if ui.pending_toggle_track then
    local ti = ui.pending_toggle_track; ui.pending_toggle_track = nil
    ve.project.toggle_track(ti)
    ui.sync()
  end
  if ui.pending_add_track then
    local kind = ui.pending_add_track
    ui.pending_add_track = nil
    ve.project.add_track((kind == 1 and "A" or "V") .. (#state.tracks + 1), kind)
    ui.sync()
  end
  if pending_fx_param then
    local p = pending_fx_param; pending_fx_param = nil
    ve.project.effect_param(p.clip, p.idx, p.param, p.value)
  end
  if ui.pending_toggle_fx_apply then
    local p = ui.pending_toggle_fx_apply; ui.pending_toggle_fx_apply = nil
    if ve.project.enable_effect then ve.project.enable_effect(p.clip, p.idx, p.enabled) end
  end

  -- draw
  G.rect(0, 0, w, h, C.bg)
  draw_topbar()
  draw_media()
  draw_preview()
  draw_props()
  draw_effects()
  draw_timeline()
  draw_console()
  draw_status()
  -- reset per-frame click flag at end
  ui._clicked = false
end

-- ---- event --------------------------------------------------------------------
function ui_event(ev)
  ui.mx, ui.my = ev.x or ui.mx, ev.y or ui.my
  local tp = ev.type
  if tp == "mousemove" then
    -- handled via ui.mx/my
  elseif tp == "mousedown" then
    ui.mouse_down = true
    ui._clicked = true
    ui.drag = nil
    inset_hit = nil
    if ui.console_focus and not inside({ LAYOUT.console[1] + 10, LAYOUT.console[2] + 34, LAYOUT.console[3] - 20, 26 }, ui.mx, ui.my) then
      ui.console_focus = false
    end
  elseif tp == "mouseup" then
    ui.mouse_down = false
    local d = ui.drag
    ui.drag = nil
    inset_hit = nil
    if d then
      if d.type == "move" then
        local dx = (ui.mx - d.x0) / ui.zoom
        local ns = math.max(0, d.start + dx)
        -- find drop track
        local ty0 = LAYOUT.timeline[2] + 30 + RULER_H
        local ti = math.floor((ui.my - ty0 + ui.scroll_y) / TRACK_H) + 1
        ti = clamp(ti, 1, #state.tracks)
        if math.abs(dx) > 0.02 or (ti - 1) ~= d.clip.track then
          ve.project.move_clip(d.clip.id, ti - 1, ns)
          ui.sync()
        end
      elseif d.type == "trim_r" then
        local dx = (ui.mx - d.x0) / ui.zoom
        if math.abs(dx) > 0.02 then
          ve.project.trim_clip(d.clip.id, d.start, math.max(0.1, d.dur + dx), d.off)
          ui.sync()
        end
      elseif d.type == "trim_l" then
        local dx = (ui.mx - d.x0) / ui.zoom
        if math.abs(dx) > 0.02 then
          local ns = clamp(d.start + dx, 0, d.start + d.dur - 0.1)
          local shift = ns - d.start
          ve.project.trim_clip(d.clip.id, ns, math.max(0.1, d.dur - shift), math.max(0, d.off + shift))
          ui.sync()
        end
      end
    end
  elseif tp == "wheel" then
    if inside({ LAYOUT.timeline[1], LAYOUT.timeline[2], LAYOUT.timeline[3], LAYOUT.timeline[4] }, ui.mx, ui.my) then
      if ev.shift then ui.scroll_x = math.max(0, ui.scroll_x + ev.delta * 60)
      else ui.scroll_x = math.max(0, ui.scroll_x + ev.delta * 60) end
    elseif inside({ LAYOUT.media[1], LAYOUT.media[2], LAYOUT.media[3], LAYOUT.media[4] }, ui.mx, ui.my) then
      ui.media_scroll = clamp(ui.media_scroll + ev.delta * 40, 0, math.max(0, (ui._media_content_h or 0) - LAYOUT.media[4] + 36))
    elseif inside({ LAYOUT.right[1], LAYOUT.right[2], LAYOUT.right[3], LAYOUT.right[4] }, ui.mx, ui.my) then
      if ui.my < LAYOUT.right[2] + math.floor(LAYOUT.right[4] * 0.56) then
        ui.prop_scroll = clamp(ui.prop_scroll + ev.delta * 30, 0, math.max(0, (ui._prop_content_h or 0) - LAYOUT.right[4] * 0.56 + 40))
      else
        ui.fx_scroll = clamp(ui.fx_scroll + ev.delta * 30, 0, math.max(0, (ui._fx_content_h or 0) - LAYOUT.right[4] * 0.44 + 10))
      end
    end
  elseif tp == "textinput" then
    if ui.console_focus then
      ui.console_input = ui.console_input .. (ev.text or "")
    end
  elseif tp == "keydown" then
    local key = ev.key or 0
    local K = { back = (key == 8 or key == 0xFF08), del = (key == 46 or key == 0xFFFF or key == 127),
                enter = (key == 13 or key == 0xFF0D), left = (key == 37 or key == 0xFF51),
                right = (key == 39 or key == 0xFF53), space = (key == 32),
                b = (key == 66 or key == 98), z = (key == 90 or key == 122), y = (key == 89 or key == 121) }
    if ui.console_focus then
      if K.back then
        if #ui.console_input > 0 then ui.console_input = ui.console_input:sub(1, -2) end
      elseif K.enter then
        local code = ui.console_input
        ui.console_input = ""
        if code ~= "" then
          ui.console_log[#ui.console_log + 1] = "> " .. code
          local err = { }
          local fn, e = loadstring(code)
          if not fn then
            ui.console_log[#ui.console_log + 1] = "error: " .. tostring(e)
          else
            local ok, r = pcall(fn)
            if not ok then ui.console_log[#ui.console_log + 1] = "error: " .. tostring(r)
            elseif r ~= nil then ui.console_log[#ui.console_log + 1] = tostring(r) end
          end
          if #ui.console_log > 60 then table.remove(ui.console_log, 1) end
        end
      end
    else
      if K.space then -- space = play/pause
        ui.play = not ui.play
        ui.play_start_wall = now(); ui.play_start_t = ve.ui.playhead() or 0
      elseif K.del then
        local clip = selected_clip()
        if clip then ve.project.remove_clip(clip.id); ui.selected = 0; ui.sync() end
      elseif K.b then
        local clip = selected_clip()
        if clip then
          ve.project.split_clip(clip.id, (ve.ui.playhead() or 0) - clip.start); ui.sync()
        end
      elseif K.left then
        ve.ui.playhead(math.max(0, (ve.ui.playhead() or 0) - 1 / 24))
      elseif K.right then
        ve.ui.playhead((ve.ui.playhead() or 0) + 1 / 24)
      elseif K.z and ev.ctrl and ev.shift then ve.project.redo(); ui.sync()
      elseif K.z and ev.ctrl then ve.project.undo(); ui.sync()
      elseif K.y and ev.ctrl then ve.project.redo(); ui.sync()
      end
    end
  end
  ui.dirty = true
end

-- ---- engine sync --------------------------------------------------------------
function ui.sync()
  local ok, st = pcall(ve.state)
  if ok and st then
    state = st
    catalog = st.effects_catalog or { }
    if state.clips then
      local found = false
      for _, c in ipairs(state.clips) do if c.id == ui.selected then found = true end end
      if not found then ui.selected = 0 end
    end
  end
end

return M
