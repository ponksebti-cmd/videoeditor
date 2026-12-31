-- Pulse plugin — animated radial pulse rings synced to time.
-- GLSL shader path: the engine compiles this snippet on the GPU when
-- available and falls back to the CPU kernel otherwise.

ve.effects.register({
  id = "pulse",
  name = "Pulse Rings",
  category = "Lua",
  description = "Expanding neon rings from frame center (GLSL + CPU fallback)",
  params = {
    { name = "speed", label = "Speed", min = 0.1, max = 4, def = 1.2, step = 0.1 },
    { name = "rings", label = "Rings", min = 1, max = 12, def = 5, step = 1 },
    { name = "glow", label = "Glow", min = 0, max = 2, def = 0.8, step = 0.05 },
  },
  glsl = [[
    float d = length(uv - 0.5) * 1.4142;
    float rings = u_p1;
    float phase = fract(d * rings - u_time * u_p0);
    float ring = smoothstep(0.0, 0.08, phase) * smoothstep(0.35, 0.08, phase);
    vec3 neon = vec3(0.2, 0.9, 1.0) * ring * u_p2 * (1.0 - d);
    outColor = vec4(c.rgb + neon, c.a);
  ]],
  cpu = function(ptr, w, h, time, params)
    local ffi = require("ffi")
    ffi.cdef [[ typedef struct { uint8_t r, g, b, a; } ve_rgba; ]]
    local px = ffi.cast("ve_rgba *", ptr)
    local speed = params.speed or 1.2
    local rings = params.rings or 5
    local glow = params.glow or 0.8
    for y = 0, h - 1 do
      local dy = (y / h - 0.5) * 1.4142
      for x = 0, w - 1 do
        local dx = (x / w - 0.5) * 1.4142
        local d = math.sqrt(dx * dx + dy * dy)
        local phase = (d * rings - time * speed) % 1.0
        local ring = math.max(0, 1 - math.abs(phase - 0.15) / 0.15)
        local p = px[y * w + x]
        local k = ring * glow * (1 - d)
        p.r = math.min(255, p.r + k * 51)
        p.g = math.min(255, p.g + k * 230)
        p.b = math.min(255, p.b + k * 255)
      end
    end
  end,
})

ui.register_plugin({ id = "pulse", name = "Pulse Rings", version = "1.0" })
ve.log("Pulse plugin loaded")
