-- VHS plugin — tracking distortion, chroma bleed and tape noise.
-- Demonstrates a user plugin: custom effect + automation handler.

local ffi = require("ffi")
ffi.cdef [[ typedef struct { uint8_t r, g, b, a; } ve_rgba; ]]

ve.effects.register({
  id = "vhs",
  name = "VHS Tape",
  category = "Lua",
  description = "Tracking wobble, chroma bleed and tape noise (LuaJIT FFI)",
  params = {
    { name = "tracking", label = "Tracking", min = 0, max = 1, def = 0.5, step = 0.01 },
    { name = "noise", label = "Tape Noise", min = 0, max = 1, def = 0.25, step = 0.01 },
    { name = "bleed", label = "Chroma Bleed", min = 0, max = 12, def = 4, step = 0.5 },
  },
  cpu = function(ptr, w, h, time, params)
    local px = ffi.cast("ve_rgba *", ptr)
    local tracking = params.tracking or 0.5
    local noise = params.noise or 0.25
    local bleed = math.floor(params.bleed or 4)
    -- snapshot row for chroma bleed
    local snap = ffi.new("ve_rgba[?]", w)
    for y = 0, h - 1 do
      local row = y * w
      for x = 0, w - 1 do snap[x] = px[row + x] end
      local wobble = math.floor(math.sin(y * 0.11 + time * 3.1) * tracking * 3)
      for x = 0, w - 1 do
        local sx = math.max(0, math.min(w - 1, x + wobble))
        local p = px[row + x]
        local src = snap[sx]
        -- chroma bleed: shift red/blue outward from center
        local dir = x < w / 2 and -1 or 1
        local bx = math.max(0, math.min(w - 1, sx + dir * bleed))
        p.r = snap[bx].r
        p.g = src.g
        p.b = snap[math.max(0, math.min(w - 1, sx - dir * bleed))].b
        -- tape noise
        local n = math.sin(x * 12.9898 + y * 78.233 + time * 91.7) * 43758.5453
        n = (n - math.floor(n) - 0.5) * noise * 64
        p.r = math.max(0, math.min(255, p.r + n))
        p.g = math.max(0, math.min(255, p.g + n))
        p.b = math.max(0, math.min(255, p.b + n))
      end
    end
  end,
})

--- Automation: VHS-ify the whole timeline.
function vhs_all(args)
  local n = 0
  for _, c in ipairs(ve.project.clips()) do
    ve.project.add_effect(c.id, "vhs")
    n = n + 1
  end
  ve.ui.toast("VHS applied to " .. n .. " clips")
  return { clips = n }
end

ui.config.handlers.vhs_all = "vhs_all"
ui.register_plugin({ id = "vhs", name = "VHS Tape", version = "1.0" })
ve.log("VHS plugin loaded")
