-- Split/Second: Revised overlay HUD (Lua mod).
--
-- Draws the overlay's HUD over Revised's frame from a 'draw' handler:
--   top left     lap, race time, lap bar and live standings with gaps
--   bottom left  chase-view track map, rotating with the car, with markers
--   bottom right rev gauge with gear and speed
--
-- It reads only live game state through Revised's own Lua API and the known
-- Revised memory layout (engine states and the AI track graph); it changes
-- nothing in the game. Assets/font.dds, hud.dds and mapring.dds are generated
-- by make_assets.py.

local ffi = require('ffi')

local floor, sqrt, abs = math.floor, math.sqrt, math.abs
local cos, sin, tan, atan2 = math.cos, math.sin, math.tan, math.atan2
local min, max, huge = math.min, math.max, math.huge

local function clamp(v, lo, hi)
  if v < lo then return lo elseif v > hi then return hi else return v end
end

local function C(r, g, b, a)
  return { r = r, g = g, b = b, a = a or 255 }
end

local COL_PANEL = C(6, 14, 26, 150)
local COL_ACCENT = C(47, 211, 245, 255)
local COL_WHITE = C(255, 255, 255, 255)
local COL_LABEL = C(140, 200, 228, 255)
local COL_DIM = C(120, 150, 170, 255)
local COL_RED = C(240, 48, 60, 255)
local COL_TRACK = C(30, 50, 70, 220)
local COL_AI = C(156, 163, 175, 255)
local COL_PLAYER = C(244, 114, 182, 255)
local COL_DRONE = C(250, 204, 21, 255)
local COL_HIGHLIGHT = C(47, 211, 245, 45)
local COL_SHORTCUT = C(38, 42, 50, 190) -- closed route that was open this race

-- Road line colours, faded by depth (like overlay.c's fade()).
local ROAD_COLORS = {}
for i = 0, 20 do
  ROAD_COLORS[i] = C(226, 232, 240, floor(205 * i / 20 + 0.5))
end

-- ---------------------------------------------------------------------------
-- Assets and text.
--
-- font.dds: 94 white italic glyphs (ASCII 33..126) in 48x80 cells, 16 columns,
-- baseline at y=60, advance 39 (at font size 64), each cell with a baked dark
-- halo so a tint only colours the white glyph. hud.dds: gauge background and
-- lit-stripe cells, car/player markers and a few pre-rendered words.
-- mapring.dds: the map disc's cyan rim, cut flat at its bottom chord.

local FONT_PATH = 'Assets/font.dds'
local HUD_PATH = 'Assets/hud.dds'
local RING_PATH = 'Assets/mapring.dds'

local FONT_EM = 64.0
local FONT_ADV = 39.0
local CELL_W, CELL_H = 48, 80
local FONT_COLS = 16
local FONT_W, FONT_H = 1024, 512

local GLYPH_UV = {}
for code = 33, 126 do
  local idx = code - 33
  local col = idx % FONT_COLS
  local row = floor(idx / FONT_COLS)
  GLYPH_UV[code] = {
    col * CELL_W / FONT_W, row * CELL_H / FONT_H,
    (col + 1) * CELL_W / FONT_W, (row + 1) * CELL_H / FONT_H,
  }
end

local ATLAS_W, ATLAS_H = 1024, 512
local HUD_UV = {}
local function uv(cx, cy, w, h)
  return { cx / ATLAS_W, cy / ATLAS_H, (cx + w) / ATLAS_W, (cy + h) / ATLAS_H }
end
HUD_UV.gauge = uv(0, 0, 512, 512)
HUD_UV.hex = uv(512, 320, 64, 64)
HUD_UV.chev = uv(576, 320, 64, 64)
HUD_UV.shift = { uv(640, 320, 64, 64), uv(704, 320, 64, 64), uv(768, 320, 64, 64) }
HUD_UV.words = {
  LAP = uv(512, 400, 128, 80),
  KMH = uv(640, 400, 168, 80),
  ST = uv(808, 400, 88, 80),
  ND = uv(896, 400, 88, 80),
  RD = uv(832, 320, 88, 80),
  TH = uv(920, 320, 88, 80),
}
local WORD_CELL_W = { LAP = 128, KMH = 168, ST = 88, ND = 88, RD = 88, TH = 88 }
local FULL_UV = { 0, 0, 1, 1 }

local cmd_count = 0
local CMD_MAX = 256
local img_opts = {}
local rect_opts = {}
local line_opts = {}
local draw_ok = true

local function add_image(path, x, y, w, h, uv_, color)
  if not draw_ok or cmd_count >= CMD_MAX then return end
  img_opts.width = w
  img_opts.height = h
  img_opts.uv = uv_
  img_opts.color = color
  ss.draw.image(path, x, y, img_opts)
  cmd_count = cmd_count + 1
end

local function add_rect(x, y, w, h, color)
  if not draw_ok or cmd_count >= CMD_MAX then return end
  rect_opts.filled = true
  rect_opts.color = color
  ss.draw.rect(x, y, w, h, rect_opts)
  cmd_count = cmd_count + 1
end

local function add_line(x0, y0, x1, y1, width, color)
  if not draw_ok or cmd_count >= CMD_MAX then return end
  line_opts.width = width
  line_opts.color = color
  ss.draw.line(x0, y0, x1, y1, line_opts)
  cmd_count = cmd_count + 1
end

local function text_width(s, size)
  return #s * FONT_ADV * size / FONT_EM
end

-- Draws white-glyph atlas text; color tints it and its baked dark halo stays
-- dark. align: nil/'left', 'center' or 'right'. Returns the x after the text
-- for left-aligned text (the right edge for right-aligned, centre otherwise).
local function draw_text(s, x, y, size, color, align)
  s = tostring(s)
  local w = text_width(s, size)
  local x0 = x
  if align == 'center' then x = x - w * 0.5
  elseif align == 'right' then x = x - w end
  local k = size / FONT_EM
  local iw, ih = CELL_W * k, CELL_H * k
  for i = 1, #s do
    local code = string.byte(s, i)
    local u = code and GLYPH_UV[code]
    if u then
      add_image(FONT_PATH, x + (i - 1) * FONT_ADV * k, y, iw, ih, u, color)
    end
  end
  if align == 'right' then return x0 end
  if align == 'center' then return x0 + w * 0.5 end
  return x0 + w
end

-- Draws a word packed in hud.dds at the same layout as draw_text, so it lines
-- up exactly with glyphs before and after it.
local function draw_word(key, x, y, size, color, align)
  local u = HUD_UV.words[key]
  local chars = #key
  if key == 'KMH' then chars = 4 end
  local w = chars * FONT_ADV * size / FONT_EM
  local x0 = x
  if align == 'center' then x = x - w * 0.5
  elseif align == 'right' then x = x - w end
  local k = size / FONT_EM
  add_image(HUD_PATH, x, y, WORD_CELL_W[key] * k, CELL_H * k, u, color)
  if align == 'right' then return x0 end
  if align == 'center' then return x0 + w * 0.5 end
  return x0 + w
end

local function draw_hexagon(cx, cy, outer_r, color)
  local s = outer_r * (64 / 30)
  add_image(HUD_PATH, cx - s * 0.5, cy - s * 0.5, s, s, HUD_UV.hex, color)
end

-- ---------------------------------------------------------------------------
-- Engine states (Revised static layout): 8 audio-engine states at 0xD7FF28,
-- stride 0x7C8. The local car's is the one whose +0x758 speed matches its mph.

local ENGINE_BASE = 0xD7FF28
local ENGINE_STRIDE = 0x7C8

local function mem_u32(addr)
  return ffi.cast('uint32_t*', addr)[0]
end

local function mem_f32(addr)
  return ffi.cast('float*', addr)[0]
end

local function read_engine(mph)
  -- The local car's engine sound is normally slot 0; first take the lowest
  -- valid slot whose speed matches within 1 mph, then fall back to the
  -- closest within 15 mph, then slot 0.
  local best, best_d = -1, 1.0
  for i = 0, 7 do
    local b = ENGINE_BASE + ENGINE_STRIDE * i
    local gears = mem_u32(b + 0x33C)
    if gears >= 1 and gears <= 7 then
      local spd = mem_f32(b + 0x758)
      if spd == spd then
        local d = abs(spd - mph)
        if d <= best_d then best_d, best = d, i; break end
      end
    end
  end
  if best < 0 then
    best_d = 15.0
    for i = 0, 7 do
      local b = ENGINE_BASE + ENGINE_STRIDE * i
      local gears = mem_u32(b + 0x33C)
      if gears >= 1 and gears <= 7 then
        local spd = mem_f32(b + 0x758)
        if spd == spd then
          local d = abs(spd - mph)
          if d < best_d then best_d, best = d, i end
        end
      end
    end
  end
  if best < 0 then best = 0 end
  local b = ENGINE_BASE + ENGINE_STRIDE * best
  local gears = mem_u32(b + 0x33C)
  local gear = mem_u32(b + 0x698)
  if gears < 1 or gears > 7 or gear < 1 or gear > gears then return nil end
  local rpm = mem_f32(b + 0x684)
  local shift_rpm = mem_f32(b + 0x6B4)
  if not (rpm == rpm and rpm >= 0 and rpm <= 20000) then return nil end
  if not (shift_rpm == shift_rpm) then shift_rpm = 0 end
  local top = 0
  for g = 1, gears do
    local hi = mem_f32(b + 0x328 + 0x2C * g + 0x1C)
    if hi == hi and hi < 20000 and hi > top then top = hi end
  end
  if top < 3000 then top = 6000 end
  if rpm > top then top = rpm end
  return { gear = gear, gears = gears, rpm = rpm, shift_rpm = shift_rpm, max_rpm = top }
end

-- ---------------------------------------------------------------------------
-- Track graph (Revised static layout): 0xD63AD0 -> node array, 0xD63ACC ->
-- link array; each array is 12-byte entries { vtable, data, index }. Node data
-- +0x10 has x,y,z and +0x40 the width; link data +0 has from/to node entry
-- pointers and +0xCC a section entry whose data+0x30 points to a 16-byte state
-- whose first float is 1 while the section is open.

local TRACK_NODES = 0xD63AD0
local TRACK_LINKS = 0xD63ACC
local NODE_VTABLE = 0xC64DF4
local LINK_VTABLE = 0xC64DCC
local MAX_NODES, MAX_LINKS = 1024, 1024

local Track = {
  ready = false, nodes_ptr = 0, links_ptr = 0,
  node_x = {}, node_y = {}, node_z = {}, n = 0,
  -- Across-road half-width vectors: node local x axis times width/2, and
  -- local forward axis (quaternion z) for Hermite road curves.
  node_sx = {}, node_sy = {}, node_sz = {},
  node_fx = {}, node_fy = {}, node_fz = {},
  link_a = {}, link_b = {}, link_sec = {}, link_drivable = {},
  link_was_open = {}, race_clock = nil,
  links = 0,
  sec_ptr = {}, sec_open = {}, sec_count = 0,
  dirty = true,
  has_in = {}, has_out = {},
}

local function safe_u32(addr)
  local v = ss.mem(addr, 'u32')
  if type(v) == 'number' then return v end
  return nil
end

local function track_recompute()
  local n = Track.links
  local drivable = Track.link_drivable
  local sec = Track.link_sec
  local sec_open = Track.sec_open
  local la, lb = Track.link_a, Track.link_b
  for i = 1, n do
    drivable[i] = (sec[i] == 0) and true or sec_open[sec[i]] or false
  end
  local changed = true
  local has_in, has_out = Track.has_in, Track.has_out
  while changed do
    changed = false
    for i = 1, Track.n do has_in[i] = false; has_out[i] = false end
    for i = 1, n do
      if drivable[i] then
        has_out[la[i]] = true
        has_in[lb[i]] = true
      end
    end
    for i = 1, n do
      if drivable[i] and (not has_in[la[i]] or not has_out[lb[i]]) then
        drivable[i] = false
        changed = true
      end
    end
  end
  -- Remember links that were part of the open route this race, so a route
  -- change's closed shortcut stays on the map in grey (like overlay.c).
  local was = Track.link_was_open
  for i = 1, n do
    if drivable[i] then was[i] = true end
  end
  Track.dirty = false
end

local function track_rebuild()
  Track.ready = false
  local np = safe_u32(TRACK_NODES)
  local lp = safe_u32(TRACK_LINKS)
  if not np or not lp or np == 0 or lp == 0 then return end
  local n = 0
  for i = 0, MAX_NODES - 1 do
    local e = np + 12 * i
    if safe_u32(e) ~= NODE_VTABLE or safe_u32(e + 8) ~= i then break end
    n = n + 1
  end
  if n < 2 then return end
  local m = 0
  for i = 0, MAX_LINKS - 1 do
    local e = lp + 12 * i
    if safe_u32(e) ~= LINK_VTABLE or safe_u32(e + 8) ~= i then break end
    m = m + 1
  end
  if m < 1 then return end

  for i = 0, n - 1 do
    local e = np + 12 * i
    local data = mem_u32(e + 4)
    Track.node_x[i + 1] = mem_f32(data + 0x10)
    Track.node_y[i + 1] = mem_f32(data + 0x14)
    Track.node_z[i + 1] = mem_f32(data + 0x18)
    -- Orientation quaternion +0x00 (x across the road), corridor width +0x40.
    -- Like overlay.c's width_scale 0.5 each side: width times 0.5 per side.
    local qx, qy, qz, qw = mem_f32(data), mem_f32(data + 4),
      mem_f32(data + 8), mem_f32(data + 12)
    if qx ~= qx or qy ~= qy or qz ~= qz or qw ~= qw then
      qx, qy, qz, qw = 0, 0, 0, 1
    end
    local w = mem_f32(data + 0x40)
    if w ~= w or w < 0 then w = 0 end
    local half = w * 0.5
    local ax = 1 - 2 * (qy * qy + qz * qz)
    local ay = 2 * (qx * qy + qw * qz)
    local az = 2 * (qx * qz - qw * qy)
    Track.node_sx[i + 1] = ax * half
    Track.node_sy[i + 1] = ay * half
    Track.node_sz[i + 1] = az * half
    Track.node_fx[i + 1] = 2 * (qx * qz + qw * qy)
    Track.node_fy[i + 1] = 2 * (qy * qz - qw * qx)
    Track.node_fz[i + 1] = 1 - 2 * (qx * qx + qy * qy)
  end
  Track.n = n

  local sec_map = {}
  local sec_ptr = {}
  local sec_open = {}
  local sec_count = 0
  local la, lb, lsec = Track.link_a, Track.link_b, Track.link_sec
  for i = 0, m - 1 do
    local e = lp + 12 * i
    local data = mem_u32(e + 4)
    local frm = mem_u32(data)
    local to = mem_u32(data + 4)
    local fa, ta = -1, -1
    if frm >= np and to >= np then
      local dfa, dta = frm - np, to - np
      if dfa % 12 == 0 and dta % 12 == 0 then
        fa = floor(dfa / 12) + 1
        ta = floor(dta / 12) + 1
      end
    end
    if fa >= 1 and fa <= n and ta >= 1 and ta <= n then
      local sec_entry = mem_u32(data + 0xCC)
      local sec_data = sec_entry ~= 0 and mem_u32(sec_entry + 4) or 0
      local state = sec_data ~= 0 and mem_u32(sec_data + 0x30) or 0
      local si = 0
      if state ~= 0 then
        si = sec_map[state]
        if not si then
          sec_count = sec_count + 1
          si = sec_count
          sec_map[state] = si
          sec_ptr[si] = state
          sec_open[si] = mem_f32(state) ~= 0
        end
      end
      la[i + 1], lb[i + 1], lsec[i + 1] = fa, ta, si
    else
      la[i + 1], lb[i + 1], lsec[i + 1] = 1, 1, 0
    end
  end
  Track.links = m
  Track.sec_ptr = sec_ptr
  Track.sec_open = sec_open
  Track.sec_count = sec_count
  Track.nodes_ptr = np
  Track.links_ptr = lp
  Track.link_was_open = {}
  Track.race_clock = nil
  Track.ready = true
  track_recompute()
end

local function track_refresh()
  local np = mem_u32(TRACK_NODES)
  local lp = mem_u32(TRACK_LINKS)
  -- A backwards jump in the race clock means a new race: forget the last
  -- race's shortcut memory before marking the new route's open links.
  local rclock = tonumber(ss.race and ss.race.time) or 0
  if Track.race_clock and rclock + 0.5 < Track.race_clock then
    Track.link_was_open = {}
    Track.dirty = true
  end
  Track.race_clock = rclock
  if not Track.ready or np ~= Track.nodes_ptr or lp ~= Track.links_ptr or np == 0 or lp == 0 then
    if np == 0 or lp == 0 then
      Track.ready = false
      return false
    end
    track_rebuild()
    Track.race_clock = rclock
    return Track.ready
  end
  local dirty = false
  local sec_ptr, sec_open = Track.sec_ptr, Track.sec_open
  for s = 1, Track.sec_count do
    local o = mem_f32(sec_ptr[s]) ~= 0
    if o ~= sec_open[s] then
      sec_open[s] = o
      dirty = true
    end
  end
  if dirty then Track.dirty = true end
  if Track.dirty then track_recompute() end
  return true
end

-- ---------------------------------------------------------------------------
-- Gauge geometry in master (512x512) pixels, matching make_assets.py.

local G_SIZE = 512.0
local G_K = G_SIZE / 400.0
local G_A0 = 2.3562
local G_SWEEP = 4.7124
local G_IDLE = 1000.0
local G_TOP = 6000.0
local G_RED = G_TOP * 0.9
local G_ARED = G_A0 + G_SWEEP * ((G_RED - G_IDLE) / (G_TOP - G_IDLE))
local G_GAP = 0.035
local G_R = 0.44 * G_SIZE
local G_BAND = 24.0 * G_K
local G_R0 = G_R - G_BAND
local G_R1 = G_R
local G_RM = (G_R0 + G_R1) * 0.5
local G_SW = 13.0 * G_K / G_RM
local G_PITCH = 22.0 * G_K / G_RM
local G_ZONES = {
  { G_A0, G_ARED - G_GAP * 0.5 },
  { G_ARED + G_GAP * 0.5, G_A0 + G_SWEEP },
}

local STRIPES = {}
for z = 1, 2 do
  local a0, a1 = G_ZONES[z][1], G_ZONES[z][2]
  local count = floor((a1 - a0 - G_SW) / G_PITCH) + 1
  for k = 0, count - 1 do
    local s0 = a0 + G_PITCH * k
    local s1 = s0 + G_SW
    local idx = #STRIPES -- 0-based cell index
    STRIPES[#STRIPES + 1] = {
      frac = (s1 - G_A0) / G_SWEEP,
      ax = (cos(s0) + cos(s1)) * G_RM * 0.5,
      ay = (sin(s0) + sin(s1)) * G_RM * 0.5,
      uv = uv(512 + (idx % 8) * 64, floor(idx / 8) * 64, 64, 64),
    }
  end
end

-- Shift-stripe cells' anchors from the gauge centre, from make_assets.py.
local SHIFT_ANCHORS = {
  { 124.95, 169.00 },
  { 110.15, 178.99 },
  { 94.55, 187.70 },
}

-- ---------------------------------------------------------------------------
-- Map view state (kept between frames for smoothing/reset).

local map_span = 0
local map_hx, map_hz = 0, 1
local map_h_ok = false
local NEAR_Z = 0.3

-- The race clock stops while the game is paused, while ss.game.time keeps
-- running (the game still draws the pause menu); hide the HUD after a short
-- freeze so it does not sit over the pause screen.
local pause_wall, pause_clock, pause_hold = nil, nil, 0
local function reset_pause()
  pause_wall, pause_clock, pause_hold = nil, nil, 0
end

local function project_view(v, x, y, z)
  local rx, ry, rz = x - v.eye_x, y - v.eye_y, z - v.eye_z
  local ox = rx * v.right_x + rz * v.right_z
  local oy = rx * v.up_x + ry * v.up_y + rz * v.up_z
  local oz = rx * v.dir_x + ry * v.dir_y + rz * v.dir_z
  return ox, oy, oz
end

local function screen_x(v, ox, oz)
  return v.cx + ox / oz * v.f
end

local function screen_y(v, oy, oz)
  return v.cy - oy / oz * v.f
end

-- Clip a 2D segment to the map disc (centre cx,cy radius R) and the flat
-- bottom chord at y <= cut_y. Returns clipped endpoints or nil.
local function clip_map_segment(x0, y0, x1, y1, cx, cy, R, cut_y)
  local dx, dy = x1 - x0, y1 - y0
  local fx, fy = x0 - cx, y0 - cy
  local t0, t1 = 0.0, 1.0
  local a = dx * dx + dy * dy
  if a < 1e-9 then
    if fx * fx + fy * fy > R * R then return nil end
  else
    local b = 2 * (fx * dx + fy * dy)
    local c = fx * fx + fy * fy - R * R
    local disc = b * b - 4 * a * c
    if disc < 0 then return nil end
    local sq = sqrt(disc)
    local ta = (-b - sq) / (2 * a)
    local tb = (-b + sq) / (2 * a)
    if ta > t0 then t0 = ta end
    if tb < t1 then t1 = tb end
    if t0 >= t1 then return nil end
  end
  if dy > 1e-9 then
    local t = (cut_y - y0) / dy
    if t < t1 then t1 = t end
  elseif dy < -1e-9 then
    local t = (cut_y - y0) / dy
    if t > t0 then t0 = t end
  elseif y0 > cut_y then
    return nil
  end
  if t0 >= t1 then return nil end
  return x0 + dx * t0, y0 + dy * t0, x0 + dx * t1, y0 + dy * t1, t0, t1
end

-- ---------------------------------------------------------------------------
-- Per-frame HUD state and drawing.

local stats = {
  cmd = 0, showing = false, players = 0, links = 0, span = 0, gauge_top = 0,
  gauge_rpm = 0, gear = '-', speed = 0,
}

local function color_of(e)
  if not e.name or e.name == '' or e.name == '?' then return COL_DRONE end
  if e.is_ai then return COL_AI end
  return COL_PLAYER
end

local function suffix_for(rank)
  local n = rank % 100
  if n >= 11 and n <= 13 then return 'TH' end
  local d = rank % 10
  if d == 1 then return 'ST' end
  if d == 2 then return 'ND' end
  if d == 3 then return 'RD' end
  return 'TH'
end

local function fmt_time(t)
  if type(t) ~= 'number' or t ~= t or t <= 0 then t = 0 end
  if t > 100000 then t = 0 end
  local cs = floor(t * 100.0)
  local min = floor(cs / 6000)
  local sec = floor(cs / 100) % 60
  local frac = cs % 100
  return string.format('%d:%02d.%02d', min, sec, frac)
end

-- ---------------------------------------------------------------------------
-- Settings (overlay.cfg) and session key toggles.
--
-- Config file: overlay.cfg next to the game executable (or in Mods/). It is
-- re-read twice a second; a missing file is created with the defaults.
-- Key toggles use X11 (XQueryKeymap), because Revised's Lua API has no
-- keyboard event/state function; they only toggle the in-memory settings and
-- do not rewrite the config file.

local CONFIG_KEYS = { 'hud', 'standings', 'map', 'gauge', 'units', 'autodrive',
  'key_hud', 'key_units', 'key_standings', 'key_map', 'key_gauge', 'key_autodrive' }

local CONFIG_TEMPLATE = [[
# Split/Second: Revised overlay settings.
# Changes are picked up while the game runs (checked twice a second).
# Booleans accept on/off, true/false, yes/no, 1/0.

# Draw the HUD at all (default on).
hud = on

# Show each HUD piece (default on).
standings = on
map = on
gauge = on

# Speed and gap units: kmh (default, metric) or mph (imperial: mph, yards/mi).
units = kmh

# Auto-drive along the open route (off by default; F11 toggles in a race).
autodrive = off

# Per-session toggle keys. One key name: F1..F12, a letter or digit, space,
# tab, arrows, enter, escape, backspace, insert, delete, home, end, pageup,
# pagedown. Leave empty (or none) to disable a binding.
key_hud = F8
key_units = F7
key_standings =
key_map =
key_gauge =
key_autodrive = F11
]]

local cfg = {
  hud = true, standings = true, map = true, gauge = true,
  units = 'kmh', autodrive = false,
  key_hud = 'f8', key_units = 'f7',
  key_standings = false, key_map = false, key_gauge = false,
  key_autodrive = 'f11',
}
-- One upvalue for the draw handler (LuaJIT allows at most 60 per function).
local Settings = { cfg = cfg }

local function parse_switch(v, default)
  if v == 'on' or v == 'true' or v == 'yes' or v == '1' or v == 'enabled' then return true end
  if v == 'off' or v == 'false' or v == 'no' or v == '0' or v == 'disabled' then return false end
  return default
end

local x11_lib, x11_display, x11_failed = nil, nil, false
local keymap_buf, key_codes = nil, nil
local key_prev = {}

local KEY_NAMES = {
  space = 0x20, tab = 0xff09, escape = 0xff1b, esc = 0xff1b,
  enter = 0xff0d, ['return'] = 0xff0d,
  backspace = 0xff08, delete = 0xffff, insert = 0xff63,
  home = 0xff50, ['end'] = 0xff57,
  pageup = 0xff55, page_up = 0xff55, pagedown = 0xff56, page_down = 0xff56,
  left = 0xff51, up = 0xff52, right = 0xff53, down = 0xff54,
  leftarrow = 0xff51, uparrow = 0xff52, rightarrow = 0xff53, downarrow = 0xff54,
}
for i = 1, 12 do KEY_NAMES['f' .. i] = 0xffbe + i - 1 end

local function key_sym(name)
  if type(name) ~= 'string' then return nil end
  local n = name:lower():gsub('^%s+', ''):gsub('%s+$', '')
  if n == '' or n == 'none' or n == 'off' then return nil end
  if #n == 1 then
    local b = string.byte(n)
    if (b >= 48 and b <= 57) or (b >= 97 and b <= 122) then return b end
    return nil
  end
  return KEY_NAMES[n]
end

local function init_x11()
  if x11_lib or x11_failed then return end
  local lib
  local ok = pcall(function() lib = ffi.load('libX11.so.6') end)
  if not ok then ok = pcall(function() lib = ffi.load('X11') end) end
  if not ok or not lib then x11_failed = true; return end
  local cd_ok = pcall(ffi.cdef, [[
    typedef struct _XDisplay Display;
    Display *XOpenDisplay(const char *display_name);
    int XQueryKeymap(Display *display, char *keys_return);
    unsigned char XKeysymToKeycode(Display *display, unsigned long keysym);
  ]])
  if not cd_ok then x11_failed = true; return end
  local d = lib.XOpenDisplay(nil)
  if d == nil then x11_failed = true; return end
  x11_lib, x11_display = lib, d
  keymap_buf = ffi.new('char[32]')
end

local function update_keycodes()
  key_prev = {}
  if not x11_display then key_codes = nil; return end
  local codes = {}
  for _, action in ipairs({ 'hud', 'units', 'standings', 'map', 'gauge', 'autodrive' }) do
    local sym = key_sym(cfg['key_' .. action])
    if sym then
      local kc = tonumber(x11_lib.XKeysymToKeycode(x11_display, sym)) or 0
      if kc ~= 0 then codes[action] = kc end
    end
  end
  key_codes = codes
end

local function apply_config(text)
  local n = {
    hud = true, standings = true, map = true, gauge = true,
    units = 'kmh', autodrive = false,
    key_hud = 'f8', key_units = 'f7',
    key_standings = false, key_map = false, key_gauge = false,
    key_autodrive = 'f11',
  }
  for line in tostring(text):gmatch('[^\r\n]+') do
    line = line:gsub('#.*$', ''):gsub(';.*$', '')
    local k, v = line:match('^%s*([%a_][%w_]*)%s*=%s*(.-)%s*$')
    if k then
      k = k:lower()
      v = v:lower():gsub('^["\']', ''):gsub('["\']$', '')
      if k == 'hud' or k == 'standings' or k == 'map' or k == 'gauge' or k == 'autodrive' then
        n[k] = parse_switch(v, n[k])
      elseif k == 'units' then
        if v == 'mph' or v == 'imperial' then n.units = 'mph'
        elseif v == 'kmh' or v == 'km/h' or v == 'metric' then n.units = 'kmh' end
      elseif k == 'key_hud' or k == 'key_units' or k == 'key_standings' or
             k == 'key_map' or k == 'key_gauge' or k == 'key_autodrive' then
        if v == '' or v == 'none' or v == 'off' then n[k] = false else n[k] = v end
      end
    end
  end
  for _, k in ipairs(CONFIG_KEYS) do cfg[k] = n[k] end
end

local function host_path(p)
  p = tostring(p or '')
  p = p:gsub('^[Zz]:', '')
  p = p:gsub('\\', '/')
  return p
end

-- Directory of the running executable on Linux, so overlay.cfg lands next to
-- the game even if ss.mod.dir is the save-data folder.
local exe_dir_cache
local function exe_dir()
  if exe_dir_cache ~= nil then
    if exe_dir_cache then return exe_dir_cache end
    return nil
  end
  local ok, dir = pcall(function()
    pcall(ffi.cdef, [[
      long readlink(const char *path, char *buf, unsigned long bufsiz);
    ]])
    local buf = ffi.new('char[4096]')
    local n = tonumber(ffi.C.readlink('/proc/self/exe', buf, 4096)) or -1
    if n <= 0 or n >= 4096 then return nil end
    local p = ffi.string(buf, n)
    return p:match('^(.*)/[^/]+$')
  end)
  if ok and type(dir) == 'string' and dir ~= '' then
    exe_dir_cache = dir
    return dir
  end
  exe_dir_cache = false
  return nil
end

local function config_paths()
  local out = {}
  local function add(p)
    if p and p ~= '' then out[#out + 1] = p end
  end
  local game = exe_dir()
  if game then
    add(game .. '/overlay.cfg')
    add(game .. '/Mods/overlay.cfg')
  end
  local moddir = host_path(ss.mod and ss.mod.dir):gsub('/+$', '')
  local mod_game = moddir:match('^(.*)/[Mm]ods/')
  if mod_game and mod_game ~= '' and mod_game ~= game then
    add(mod_game .. '/overlay.cfg')
    add(mod_game .. '/Mods/overlay.cfg')
  end
  -- Fallbacks for a launch whose working directory is the game folder.
  add('overlay.cfg')
  add('Mods/overlay.cfg')
  return out
end

local config_path, config_text, config_next, config_create_tried = nil, nil, 0, false

function Settings.load()
  local now = ss.game.time or 0
  if now < config_next then return end
  config_next = now + 0.5
  local paths = config_paths()
  local found, text
  for _, p in ipairs(paths) do
    local f = io.open(p, 'rb')
    if f then
      text = f:read('*a')
      f:close()
      found = p
      break
    end
  end
  if not found and not config_create_tried then
    config_create_tried = true
    local f = io.open(paths[1], 'wb')
    if f then
      f:write(CONFIG_TEMPLATE)
      f:close()
      found, text = paths[1], CONFIG_TEMPLATE
      ss.log('overlay: wrote default config %s', found)
    end
  end
  if not found or not text then return end
  config_path = found
  if text ~= config_text then
    config_text = text
    apply_config(text)
    update_keycodes()
    ss.log('overlay: loaded config %s', found)
  end
end

function Settings.poll()
  if not x11_lib then init_x11() end
  if not x11_display then return end
  if not key_codes then update_keycodes() end
  if not key_codes then return end
  if x11_lib.XQueryKeymap(x11_display, keymap_buf) == 0 then return end
  local map = ffi.string(keymap_buf, 32)
  local function edge(action)
    local kc = key_codes[action]
    if not kc then return false end
    local b = string.byte(map, floor(kc / 8) + 1) or 0
    local down = (floor(b / (2 ^ (kc % 8))) % 2) == 1
    local was = key_prev[action] or false
    key_prev[action] = down
    return down and not was
  end
  if edge('hud') then
    cfg.hud = not cfg.hud
    ss.log('overlay: hud %s (key)', cfg.hud and 'on' or 'off')
  end
  if edge('units') then
    cfg.units = (cfg.units == 'mph') and 'kmh' or 'mph'
    ss.log('overlay: units %s (key)', cfg.units)
  end
  if edge('standings') then
    cfg.standings = not cfg.standings
    ss.log('overlay: standings %s (key)', cfg.standings and 'on' or 'off')
  end
  if edge('map') then
    cfg.map = not cfg.map
    ss.log('overlay: map %s (key)', cfg.map and 'on' or 'off')
  end
  if edge('gauge') then
    cfg.gauge = not cfg.gauge
    ss.log('overlay: gauge %s (key)', cfg.gauge and 'on' or 'off')
  end
  if edge('autodrive') then
    cfg.autodrive = not cfg.autodrive
    ss.log('overlay: autodrive %s (key)', cfg.autodrive and 'on' or 'off')
  end
end

-- Road links, clipped to the disc and flat bottom. Each link follows the
-- Hermite curve along its node headings (like overlay.c's track_curves)
-- and is drawn as a tapered ribbon: node width +0x40 projected through
-- the chase view, split into short thick lines so near roads are wide and
-- far ones narrow.
local function draw_map_roads(view, mcx, mcy, mrad, cut_y, span, link_stop, used)
  local node_x, node_y, node_z = Track.node_x, Track.node_y, Track.node_z
  local nsx, nsy, nsz = Track.node_sx, Track.node_sy, Track.node_sz
  local nfx, nfy, nfz = Track.node_fx, Track.node_fy, Track.node_fz
  local links_drawn = 0
  local vrx, vrz = view.right_x, view.right_z
  local vux, vuy, vuz = view.up_x, view.up_y, view.up_z
  local vdx, vdy, vdz = view.dir_x, view.dir_y, view.dir_z
  local ex, ey, ez = view.eye_x, view.eye_y, view.eye_z
  local f = view.f
  local max_w = 2 * mrad
  -- Count links that reach the disc so the command budget is split fairly
  -- among them (near links get more pieces, far ones fewer).
  local visible_links = 0
  local was_open = Track.link_was_open
  for i = 1, Track.links do
    if Track.link_drivable[i] or was_open[i] then
      local ia, ib = Track.link_a[i], Track.link_b[i]
      local arx, ary, arz = node_x[ia] - ex, node_y[ia] - ey, node_z[ia] - ez
      local brx, bry, brz = node_x[ib] - ex, node_y[ib] - ey, node_z[ib] - ez
      local avz = arx * vdx + ary * vdy + arz * vdz
      local bvz = brx * vdx + bry * vdy + brz * vdz
      if not ((avz < NEAR_Z and bvz < NEAR_Z) or (avz > view.far_z and bvz > view.far_z)) then
        local seen = true
        if avz >= NEAR_Z and bvz >= NEAR_Z then
          local avx = arx * vrx + arz * vrz
          local avy = arx * vux + ary * vuy + arz * vuz
          local bvx = brx * vrx + brz * vrz
          local bvy = brx * vux + bry * vuy + brz * vuz
          local s0x = view.cx + avx / avz * f
          local s0y = view.cy - avy / avz * f
          local s1x = view.cx + bvx / bvz * f
          local s1y = view.cy - bvy / bvz * f
          seen = clip_map_segment(s0x, s0y, s1x, s1y, mcx, mcy, mrad, cut_y) ~= nil
        end
        if seen then visible_links = visible_links + 1 end
      end
    end
  end
  if used < link_stop then
    for pass = 1, 2 do
    for i = 1, Track.links do
      if used >= link_stop then break end
      local is_open = Track.link_drivable[i]
      local closed_mem = (not is_open) and was_open[i] and true or false
      if (pass == 1 and closed_mem) or (pass == 2 and is_open) then
        local ia, ib = Track.link_a[i], Track.link_b[i]
        local dx = node_x[ib] - node_x[ia]
        local dy = node_y[ib] - node_y[ia]
        local dz = node_z[ib] - node_z[ia]
        local len = sqrt(dx * dx + dy * dy + dz * dz)
        local arx, ary, arz = node_x[ia] - ex, node_y[ia] - ey, node_z[ia] - ez
        local brx, bry, brz = node_x[ib] - ex, node_y[ib] - ey, node_z[ib] - ez
        local avx = arx * vrx + arz * vrz
        local avy = arx * vux + ary * vuy + arz * vuz
        local avz = arx * vdx + ary * vdy + arz * vdz
        local bvx = brx * vrx + brz * vrz
        local bvy = brx * vux + bry * vuy + brz * vuz
        local bvz = brx * vdx + bry * vdy + brz * vdz
        if not ((avz < NEAR_Z and bvz < NEAR_Z) or (avz > view.far_z and bvz > view.far_z)) then
          -- Across-road half-width vectors at each end, same side.
          local asx0, asy0, asz0 = nsx[ia], nsy[ia], nsz[ia]
          local bsx0, bsy0, bsz0 = nsx[ib], nsy[ib], nsz[ib]
          if asx0 * bsx0 + asy0 * bsy0 + asz0 * bsz0 < 0 then
            bsx0, bsy0, bsz0 = -bsx0, -bsy0, -bsz0
          end
          local asx = asx0 * vrx + asz0 * vrz
          local asy = asx0 * vux + asy0 * vuy + asz0 * vuz
          local bsx = bsx0 * vrx + bsz0 * vrz
          local bsy = bsx0 * vux + bsy0 * vuy + bsz0 * vuz

          -- Hermite heading tangents in view space (scaled by chord).
          local curve = len >= 0.5 and len <= 500.0
          local t0vx, t0vy, t0vz, t1vx, t1vy, t1vz = 0, 0, 0, 0, 0, 0
          if curve then
            local fx0, fy0, fz0 = nfx[ia], nfy[ia], nfz[ia]
            local fx1, fy1, fz1 = nfx[ib], nfy[ib], nfz[ib]
            local sgn0 = (fx0 * dx + fy0 * dy + fz0 * dz) < 0 and -1 or 1
            local sgn1 = (fx1 * dx + fy1 * dy + fz1 * dz) < 0 and -1 or 1
            local w0x, w0y, w0z = fx0 * sgn0 * len, fy0 * sgn0 * len, fz0 * sgn0 * len
            local w1x, w1y, w1z = fx1 * sgn1 * len, fy1 * sgn1 * len, fz1 * sgn1 * len
            t0vx = w0x * vrx + w0z * vrz
            t0vy = w0x * vux + w0y * vuy + w0z * vuz
            t0vz = w0x * vdx + w0y * vdy + w0z * vdz
            t1vx = w1x * vrx + w1z * vrz
            t1vy = w1x * vux + w1y * vuy + w1z * vuz
            t1vz = w1x * vdx + w1y * vdy + w1z * vdz
          end

          local near_z = avz < bvz and avz or bvz
          local zhi = avz < bvz and bvz or avz
          if near_z < NEAR_Z then near_z = NEAR_Z end
          local h0 = sqrt(asx0 * asx0 + asy0 * asy0 + asz0 * asz0)
          local h1 = sqrt(bsx0 * bsx0 + bsy0 * bsy0 + bsz0 * bsz0)
          local hlo = h0 < h1 and h0 or h1
          if hlo < 1e-3 then hlo = 1e-3 end
          local hhi = h0 > h1 and h0 or h1
          -- Subdivide until the projected width changes only gently and
          -- the road curve stays smooth; far links stay one short line.
          local change = (zhi / near_z) * (hhi / hlo)
          local steps = 1
          if change > 1.015 then
            steps = math.ceil(math.log(change) / 0.015)
          end
          if curve then
            local cs = math.ceil(len / math.max(span * 0.06, 4.0))
            if cs > steps then steps = cs end
            if steps < 2 then steps = 2 end
          end
          if steps > 32 then steps = 32 end
          local share = floor((link_stop - used) /
            (visible_links > 0 and visible_links or 1))
          if share < 1 then share = 1 end
          if steps > share then steps = share end
          visible_links = visible_links - 1

          local drew = false
          local inv = 1.0 / steps
          for k = 0, steps - 1 do
            if used >= link_stop then break end
            local t0, t1 = k * inv, (k + 1) * inv
            local x0, y0, z0, x1, y1, z1
            if curve then
              local a0 = (2 * t0 - 3) * t0 * t0 + 1
              local b0 = ((t0 - 2) * t0 + 1) * t0
              local c0 = (-2 * t0 + 3) * t0 * t0
              local e0 = (t0 - 1) * t0 * t0
              x0 = a0 * avx + b0 * t0vx + c0 * bvx + e0 * t1vx
              y0 = a0 * avy + b0 * t0vy + c0 * bvy + e0 * t1vy
              z0 = a0 * avz + b0 * t0vz + c0 * bvz + e0 * t1vz
              local a1 = (2 * t1 - 3) * t1 * t1 + 1
              local b1 = ((t1 - 2) * t1 + 1) * t1
              local c1 = (-2 * t1 + 3) * t1 * t1
              local e1 = (t1 - 1) * t1 * t1
              x1 = a1 * avx + b1 * t0vx + c1 * bvx + e1 * t1vx
              y1 = a1 * avy + b1 * t0vy + c1 * bvy + e1 * t1vy
              z1 = a1 * avz + b1 * t0vz + c1 * bvz + e1 * t1vz
            else
              x0, y0, z0 = avx + (bvx - avx) * t0, avy + (bvy - avy) * t0, avz + (bvz - avz) * t0
              x1, y1, z1 = avx + (bvx - avx) * t1, avy + (bvy - avy) * t1, avz + (bvz - avz) * t1
            end
            local sx0 = asx + (bsx - asx) * t0
            local sy0 = asy + (bsy - asy) * t0
            local sx1 = asx + (bsx - asx) * t1
            local sy1 = asy + (bsy - asy) * t1
            if not (z0 < NEAR_Z and z1 < NEAR_Z) then
              if z0 < NEAR_Z then
                local u = (NEAR_Z - z0) / (z1 - z0)
                x0, y0, z0 = x0 + (x1 - x0) * u, y0 + (y1 - y0) * u, NEAR_Z
                sx0, sy0 = sx0 + (sx1 - sx0) * u, sy0 + (sy1 - sy0) * u
              elseif z1 < NEAR_Z then
                local u = (NEAR_Z - z1) / (z0 - z1)
                x1, y1, z1 = x1 + (x0 - x1) * u, y1 + (y0 - y1) * u, NEAR_Z
                sx1, sy1 = sx1 + (sx0 - sx1) * u, sy1 + (sy0 - sy1) * u
              end
              local s0x = view.cx + x0 / z0 * f
              local s0y = view.cy - y0 / z0 * f
              local s1x = view.cx + x1 / z1 * f
              local s1y = view.cy - y1 / z1 * f
              local pz = z0 < z1 and z0 or z1
              local kk = clamp((view.far_z - pz) / (view.far_z * 0.35), 0, 1)
              local bucket = floor(kk * 20 + 0.5)
              if bucket >= 1 then
                local cx0, cy0, cx1, cy1, ct0, ct1 =
                  clip_map_segment(s0x, s0y, s1x, s1y, mcx, mcy, mrad, cut_y)
                if cx0 then
                  local ddx, ddy = s1x - s0x, s1y - s0y
                  local dl = sqrt(ddx * ddx + ddy * ddy)
                  local ux, uy = 0, -1
                  if dl > 1e-6 then ux, uy = ddx / dl, ddy / dl end
                  -- Projected full road width at each end, perpendicular
                  -- to the drawn segment (side vector (sx, -sy)).
                  local w0 = 2 * (f / z0) * abs(sx0 * uy + sy0 * ux)
                  local w1 = 2 * (f / z1) * abs(sx1 * uy + sy1 * ux)
                  local wd = w0 + (w1 - w0) * (ct0 + ct1) * 0.5
                  if wd > max_w then wd = max_w end
                  if wd < 1.0 then wd = 1.0 end
                  add_line(cx0, cy0, cx1, cy1, wd,
                    closed_mem and COL_SHORTCUT or ROAD_COLORS[bucket])
                  used = used + 1
                  drew = true
                end
              end
            end
          end
          if drew then links_drawn = links_drawn + 1 end
        end
      end
    end
    end
  end
  return links_drawn
end

-- ---------------------------------------------------------------------------
-- Auto-drive: drives along the current open route with the game's own control
-- overrides (ss.vehicle.input), so it also follows live route switches. It
-- uses the same track graph as the map; F11 / overlay.cfg 'autodrive' toggles
-- it, and it releases the controls as soon as the setting is off or the car
-- is not in an active racing state.

local AutoDrive = {
  car = nil, held = false, active = false, link = nil,
}
local AD_STEER_SIGN = -1 -- sign of ss.vehicle.input.steer

local function ad_release()
  if AutoDrive.car then
    pcall(function() AutoDrive.car.input = nil end)
  end
  AutoDrive.car = nil
  AutoDrive.held = false
  AutoDrive.link = nil
end

function AutoDrive.update(cfg)
  local car = ss.vehicle
  local race = ss.race
  local player = ss.player
  local driving = cfg.autodrive and ss.game.state == 'race' and race ~= nil and
    race.state == 'racing' and player ~= nil and player.valid ~= false and
    player.state == 'racing' and not player.wrecked and car ~= nil and
    car.valid ~= false
  if not driving then
    if AutoDrive.held then
      ad_release()
      ss.log('overlay: autodrive released')
    end
    AutoDrive.active = false
    return
  end
  if AutoDrive.car ~= car then
    if AutoDrive.held then ad_release() end
    AutoDrive.car = car
  end
  if not track_refresh() then
    if AutoDrive.held then ad_release() end
    AutoDrive.active = false
    return
  end

  local pos = car.position
  local fwd = car.forward
  local rgt = car.right
  local px, py, pz = pos.x, pos.y, pos.z
  local fx, fy, fz = fwd.x, fwd.y, fwd.z
  local rx, ry, rz = rgt.x, rgt.y, rgt.z
  local fl = sqrt(fx * fx + fz * fz)
  local rl = sqrt(rx * rx + rz * rz)
  if fl < 1e-3 then
    -- Upside down or in mid-wreck: release and wait for the game.
    if AutoDrive.held then ad_release() end
    AutoDrive.active = false
    return
  end
  fx, fz = fx / fl, fz / fl
  if rl < 1e-3 then
    rx, rz = fz, -fx
  else
    rx, rz = rx / rl, rz / rl
  end
  local speed = tonumber(car.speed) or 0
  if speed ~= speed or speed < 0 then speed = 0 end

  local nx, ny, nz = Track.node_x, Track.node_y, Track.node_z
  local la, lb, dr = Track.link_a, Track.link_b, Track.link_drivable
  local best_i, best_t, best_d2 = nil, 0, math.huge
  for i = 1, Track.links do
    if dr[i] then
      local ia, ib = la[i], lb[i]
      local ax, ay, az = nx[ia], ny[ia], nz[ia]
      local dx, dy, dz = nx[ib] - ax, ny[ib] - ay, nz[ib] - az
      local len2 = dx * dx + dy * dy + dz * dz
      local t = 0
      if len2 > 1e-6 then
        t = ((px - ax) * dx + (py - ay) * dy + (pz - az) * dz) / len2
        if t < 0 then t = 0 elseif t > 1 then t = 1 end
      end
      local cx, cy, cz = ax + dx * t, ay + dy * t, az + dz * t
      local ex, ey, ez = px - cx, py - cy, pz - cz
      local d2 = ex * ex + ey * ey + ez * ez
      local lenh = sqrt(dx * dx + dz * dz)
      if lenh > 1e-3 then
        local dot = (dx * fx + dz * fz) / lenh
        if dot < -0.3 then d2 = d2 + 225 end
      end
      local ahead = (cx - px) * fx + (cz - pz) * fz
      if ahead < -2 then d2 = d2 + 64 end
      if i == AutoDrive.link then d2 = d2 * 0.55 end
      if d2 < best_d2 then best_i, best_t, best_d2 = i, t, d2 end
    end
  end
  if not best_i then
    if AutoDrive.held then ad_release() end
    AutoDrive.active = false
    return
  end
  AutoDrive.link = best_i

  -- Follow the open route ahead, picking the straightest open link at a
  -- junction, for the pure-pursuit target.
  local look = clamp(8.0 + speed * 0.55, 8.0, 35.0)
  local li, t = best_i, best_t
  local rem = look
  local tx, tz = px, pz
  local guard = 0
  while true do
    local ia, ib = la[li], lb[li]
    local dx, dy, dz = nx[ib] - nx[ia], ny[ib] - ny[ia], nz[ib] - nz[ia]
    local seglen = sqrt(dx * dx + dy * dy + dz * dz)
    local left = (1.0 - t) * seglen
    if rem <= left or guard >= 24 then
      local u = t
      if seglen > 1e-3 then u = t + rem / seglen end
      if u > 1 then u = 1 end
      tx = nx[ia] + dx * u
      tz = nz[ia] + dz * u
      break
    end
    rem = rem - left
    local node = ib
    local cdx, cdz = dx, dz
    local cl = sqrt(cdx * cdx + cdz * cdz)
    if cl > 1e-3 then cdx, cdz = cdx / cl, cdz / cl end
    local nxt, best_score = nil, -2
    for j = 1, Track.links do
      if dr[j] and la[j] == node then
        local jb = lb[j]
        local jdx, jdz = nx[jb] - nx[node], nz[jb] - nz[node]
        local jl = sqrt(jdx * jdx + jdz * jdz)
        if jl > 1e-3 then
          jdx, jdz = jdx / jl, jdz / jl
          local sc = 0.7 * (cdx * jdx + cdz * jdz) + 0.3 * (fx * jdx + fz * jdz)
          if sc > best_score then best_score, nxt = sc, j end
        end
      end
    end
    if not nxt then
      tx, tz = nx[node], nz[node]
      break
    end
    li, t = nxt, 0
    guard = guard + 1
  end

  local tox, toz = tx - px, tz - pz
  local ahead = tox * fx + toz * fz
  local side = tox * rx + toz * rz
  local ang = 0
  if ahead ~= 0 or side ~= 0 then ang = atan2(side, ahead) end
  if ang ~= ang then ang = 0 end
  local steer = clamp(ang * 2.0 * AD_STEER_SIGN, -1, 1)

  local aa = abs(ang)
  local target_speed = 14.0 + 28.0 * clamp(1.0 - aa / 0.65, 0.0, 1.0)
  local throttle, brake = 0.0, 0.0
  if speed < target_speed then
    throttle = clamp(0.35 + (target_speed - speed) / 8.0, 0.35, 1.0)
  elseif speed > target_speed + 2.0 then
    brake = clamp((speed - target_speed - 2.0) / 8.0, 0.2, 1.0)
  else
    throttle = 0.2
  end
  local ok = pcall(function()
    car.input = { steer = steer, throttle = throttle, brake = brake }
  end)
  if ok then
    AutoDrive.held = true
    if not AutoDrive.active then
      AutoDrive.active = true
      ss.log('overlay: autodrive driving')
    end
  else
    AutoDrive.held = false
    AutoDrive.active = false
  end
end

local function draw_frame(ev)
  cmd_count = 0
  draw_ok = true
  stats.showing = false
  stats.cmd = 0

  -- Settings and session toggles keep working even while the HUD is hidden.
  Settings.load()
  Settings.poll()
  local cfg = Settings.cfg
  AutoDrive.update(cfg)
  if not cfg.hud then
    reset_pause()
    map_span = 0
    map_h_ok = false
    return
  end

  local W = (ev and ev.width) or ss.draw.width or 1280
  local H = (ev and ev.height) or ss.draw.height or 720
  if W <= 0 or H <= 0 then W, H = 1280, 720 end
  local ui = max(0.75, H / 1080.0 * 0.75)

  -- Only while a race is actually being driven, not in menus, the intro or
  -- the results; hidden while wrecked/respawning, like the game HUD.
  if ss.game.state ~= 'race' then
    reset_pause()
    map_span = 0
    map_h_ok = false
    return
  end
  local race = ss.race
  if race.state ~= 'racing' then
    reset_pause()
    map_span = 0
    map_h_ok = false
    return
  end
  local wall = ss.game.time or 0
  local rclock = race.time or 0
  if pause_wall then
    local dt = wall - pause_wall
    if dt > 0 and dt < 0.5 then
      if rclock == pause_clock then
        pause_hold = pause_hold + dt
      else
        pause_hold = 0
        pause_clock = rclock
      end
    end
  else
    pause_clock = rclock
  end
  pause_wall = wall
  if pause_hold > 0.45 then
    map_span = 0
    map_h_ok = false
    return
  end
  local player = ss.player
  if not player or player.valid == false then
    map_span = 0
    map_h_ok = false
    return
  end
  local local_idx = ss.race.local_player
  if local_idx == nil then
    local_idx = ss.vehicle.player
  end
  local car = ss.vehicle
  if not car or car.valid == false then
    map_span = 0
    map_h_ok = false
    return
  end
  local pstate = player.state
  local pwrecked = player.wrecked
  if pstate ~= 'racing' or pwrecked then
    map_span = 0
    map_h_ok = false
    return
  end

  -- Read the local car's live transform once.
  local vpos = car.position
  local carx, cary, carz = vpos.x, vpos.y, vpos.z
  local vel = car.velocity
  local cvx, cvy, cvz = vel.x, vel.y, vel.z
  local fwd = car.forward
  local fx, fy, fz = fwd.x, fwd.y, fwd.z
  local rgt = car.right
  local rx, ry, rz = rgt.x, rgt.y, rgt.z
  local speed_mps = car.speed
  if type(speed_mps) ~= 'number' or speed_mps ~= speed_mps then speed_mps = 0 end
  local along = cvx * fx + cvy * fy + cvz * fz

  -- Players: snapshot each proxy once, then rank by cumulative progress.
  local entries = {}
  local players_n = ss.players.count or 0
  local you = nil
  for i = 0, players_n - 1 do
    local pl = ss.players[i]
    if pl and pl.valid ~= false then
      local sn = pl.snapshot
      if type(sn) == 'table' then
        local prog = tonumber(sn.progress)
        if prog then
          local e = {
            idx = i,
            name = tostring(pl.name or '?'),
            is_ai = pl.is_ai and true or false,
            is_local = (pl.is_local == true) or (i == local_idx),
            state = pl.state,
            wrecked = pl.wrecked and true or false,
            lap = sn.lap, laps = sn.laps,
            prog = prog,
            len = tonumber(sn.lap_length) or 0,
            frac = tonumber(sn.lap_fraction),
            race_time = tonumber(sn.race_time),
            lap_time = tonumber(sn.lap_time),
            position = sn.position,
            ended = sn.ended and true or false,
          }
          entries[#entries + 1] = e
          if e.is_local then you = e end
        end
      end
    end
  end

  if not you then
    -- The local player should be in ss.players; if not, still show the map
    -- and gauge only when the race is clearly running.
    if not (player.lap ~= nil) then
      map_span = 0
      map_h_ok = false
      return
    end
  end

  -- Hide when the race has ended / the player has finished.
  local race_ended = (race.state ~= 'racing')
  if race_ended or (you and (you.ended or you.state == 'finished' or you.state == 'results')) then
    map_span = 0
    map_h_ok = false
    return
  end

  -- Insertion sort, furthest first.
  for a = 2, #entries do
    local e = entries[a]
    local b = a - 1
    while b >= 1 and entries[b].prog < e.prog do
      entries[b + 1] = entries[b]
      b = b - 1
    end
    entries[b + 1] = e
  end

  stats.showing = true
  if not (cfg.standings or cfg.map or cfg.gauge) then
    map_span = 0
    map_h_ok = false
    return
  end

  -- -----------------------------------------------------------------------
  -- Top left: standings panel.

  local m = #entries
  local margin = 24 * ui
  local panel_w = 400 * ui
  local line_h = 28 * ui
  local pad = 12 * ui
  local px, py = margin, margin
  if cfg.standings and m > 0 then
    local panel_h = pad * 2 + 46 * ui + 30 * ui + m * line_h
    add_rect(px, py, panel_w, panel_h, COL_PANEL)
    add_rect(px, py, panel_w, 3 * ui, COL_ACCENT)
    local x = px + pad
    local y = py + pad

    local header_size = 40 * ui
    local lap_total = 0
    local prog_you = 0
    local timer = 0
    local laps_field = 0
    if you then
      lap_total = tonumber(you.laps) or 0
      prog_you = you.prog or 0
      timer = you.race_time or 0
      laps_field = lap_total
    end
    if lap_total <= 0 then
      for i = 1, m do
        local l = tonumber(entries[i].laps) or 0
        if l > 0 and l < 100 then lap_total = l end
      end
    end
    local lap_show = clamp(floor(prog_you) + 1, 1, lap_total > 0 and lap_total or 99)
    if lap_total <= 0 then lap_total = 0 end

    draw_word('LAP', x, y, header_size, COL_WHITE)
    local after = x + 4 * FONT_ADV * header_size / FONT_EM
    after = draw_text(tostring(lap_show), after, y, header_size, COL_RED)
    after = draw_text('/', after, y, header_size, COL_WHITE)
    if lap_total > 0 then
      draw_text(tostring(lap_total), after, y, header_size, COL_WHITE)
    end
    local tstr = fmt_time(timer)
    local timer_size = 30 * ui
    draw_text(tstr, px + panel_w - pad, y + 8 * ui, timer_size, COL_WHITE, 'right')

    y = y + 48 * ui
    local bx, bw = x, panel_w - 2 * pad
    local by, bh = y + 8 * ui, 5 * ui
    add_rect(bx, by, bw, bh, COL_TRACK)
    -- Markers on the lap bar: you on top.
    for pass = 1, 2 do
      for k = 1, m do
        local e = entries[k]
        local is_you = (e == you)
        if (pass == 2) == is_you then
          local f = e.frac
          if type(f) ~= 'number' or f ~= f then
            f = e.prog - floor(e.prog)
          end
          f = clamp(f, 0, 1)
          local mx = bx + f * bw
          local my = by + bh * 0.5
          local outer = (is_you and 9 * ui or 6 * ui)
          local col = is_you and COL_ACCENT or color_of(e)
          draw_hexagon(mx, my, outer, col)
        end
      end
    end
    y = y + 30 * ui

    local ref = you or entries[1]
    for k = 1, m do
      local e = entries[k]
      local is_you = (e == you)
      local col = is_you and COL_WHITE or color_of(e)
      if is_you then
        add_rect(px + 4 * ui, y - 1 * ui, panel_w - 8 * ui, line_h, COL_HIGHLIGHT)
      end
      local row_size = 26 * ui
      local after_place = draw_text(tostring(k), x, y, row_size, is_you and COL_RED or COL_WHITE)
      draw_word(suffix_for(k), after_place, y + 5 * ui, 16 * ui,
        is_you and COL_WHITE or COL_DIM)
      local name = e.name
      if not name or name == '' or name == '?' then name = '?' end
      if #name > 10 then name = name:sub(1, 10) end
      draw_text(name, x + 52 * ui, y, row_size, col)
      if e ~= ref and e.len > 0 and ref.prog then
        local gap = (ref.prog - e.prog) * ref.len
        local gap_txt
        if ref.len > 0 and abs(gap) >= ref.len then
          local laps_gap = floor(abs(gap) / ref.len + 1e-6)
          if laps_gap < 1 then laps_gap = 1 end
          gap_txt = (gap >= 0 and '+' or '-') .. laps_gap .. 'L'
        else
          local a = abs(gap)
          if cfg.units == 'mph' then
            local yd = a * 1.09361
            if yd < 1760 then
              gap_txt = (gap >= 0 and '+' or '-') .. floor(yd + 0.5) .. ' yd'
            else
              gap_txt = string.format('%s%.1f mi', gap >= 0 and '+' or '-', a / 1609.344)
            end
          else
            gap_txt = (gap >= 0 and '+' or '-') .. floor(a + 0.5) .. ' m'
          end
        end
        draw_text(gap_txt, px + panel_w - pad, y + 3 * ui, 22 * ui, col, 'right')
      end
      y = y + line_h
    end
  end

  -- -----------------------------------------------------------------------
  -- Bottom right: rev gauge, gear and speed.

  local mph = speed_mps * 2.236936
  if cfg.gauge then
    local gauge = 400 * ui
    local gpx = W - gauge - margin
    local gpy = H - gauge - margin
    local gcx, gcy = gpx + gauge * 0.5, gpy + gauge * 0.5
    local gs = gauge / G_SIZE
    add_image(HUD_PATH, gpx, gpy, gauge, gauge, HUD_UV.gauge, COL_WHITE)

    local eng = read_engine(mph)
    local rpm, top, shift_rpm = 0, 6000, 0
    if eng then
      rpm, top, shift_rpm = eng.rpm, eng.max_rpm, eng.shift_rpm
    end
    local lit = 0
    if top > G_IDLE then
      lit = clamp((rpm - G_IDLE) / (top - G_IDLE), 0, 1)
    end
    if lit > 0 then
      local cell = 64 * gs
      for i = 1, #STRIPES do
        local s = STRIPES[i]
        if s.frac <= lit then
          add_image(HUD_PATH,
            gcx + s.ax * gs - 32 * gs,
            gcy + s.ay * gs - 32 * gs,
            cell, cell, s.uv, COL_WHITE)
        else
          break
        end
      end
    end
    local blink = (eng ~= nil) and (floor((ss.game.time or 0) * 8) % 2 == 1)
    local shift_on = eng ~= nil and shift_rpm > 0 and rpm >= shift_rpm * 0.97
    if shift_on and blink then
      local cell = 64 * gs
      for i = 1, 3 do
        local ax, ay = SHIFT_ANCHORS[i][1], SHIFT_ANCHORS[i][2]
        add_image(HUD_PATH, gcx + ax * gs - 32 * gs, gcy + ay * gs - 32 * gs,
          cell, cell, HUD_UV.shift[i], COL_WHITE)
      end
    end

    local gear_str
    if speed_mps < 0.5 then
      gear_str = 'N'
    elseif along < -0.5 then
      gear_str = 'R'
    elseif eng then
      gear_str = tostring(eng.gear)
    else
      gear_str = '-'
    end
    local gear_size = 120 * ui
    local gear_w = text_width(gear_str, gear_size)
    draw_text(gear_str, gcx - gear_w * 0.5, gcy - gear_size * 0.78, gear_size,
      (shift_on and blink) and COL_RED or COL_WHITE)
    local speed = cfg.units == 'mph' and speed_mps * 2.236936 or speed_mps * 3.6
    if speed < 0 or speed ~= speed then speed = 0 end
    local speed_str = string.format('%.0f', speed)
    local speed_size = 56 * ui
    local speed_w = text_width(speed_str, speed_size)
    draw_text(speed_str, gcx - speed_w * 0.5, gcy + 14 * ui, speed_size, COL_WHITE)
    local unit_size = 18 * ui
    if cfg.units == 'mph' then
      local unit_w = text_width('MPH', unit_size)
      draw_text('MPH', gcx - unit_w * 0.5, gcy + 14 * ui + speed_size, unit_size, COL_LABEL)
    else
      local unit_w = 4 * FONT_ADV * unit_size / FONT_EM
      draw_word('KMH', gcx - unit_w * 0.5, gcy + 14 * ui + speed_size, unit_size, COL_LABEL)
    end

    stats.gauge_top = top
    stats.gauge_rpm = rpm
    stats.gear = gear_str
    stats.speed = speed
  end

  -- -----------------------------------------------------------------------
  -- Bottom left: circular chase-view map.

  if cfg.map then
  local mw, mh = 440 * ui, 360 * ui
  local cut_y = H - margin - 42 * ui
  local map_top = cut_y + 36 * ui - mh
  local mpx, mpy = margin, map_top
  local mcx, mcy = mpx + mw * 0.5, mpy + mh * 0.5
  local mrad = mh * 0.5

  local ring_size = (mrad + 2 * ui) * (512.0 / 248.0)
  add_image(RING_PATH, mcx - ring_size * 0.5, mcy - ring_size * 0.5,
    ring_size, ring_size, FULL_UV, COL_WHITE)

  local track_ok = track_refresh()

  -- Heading: flattened car nose, smoothed, with the car's side deciding
  -- which way is screen right (like overlay.c's no-camera fallback).
  local nl = sqrt(fx * fx + fz * fz)
  local hx, hz = 0, 1
  if nl > 1e-3 then
    hx, hz = fx / nl, fz / nl
    local lx, lz = hz, -hx
    if lx * rx + lz * rz < 0 then lx, lz = -lx, -lz end
    if not map_h_ok then
      map_hx, map_hz = hx, hz
      map_h_ok = true
    else
      map_hx = map_hx + (hx - map_hx) * 0.06
      map_hz = map_hz + (hz - map_hz) * 0.06
      local hl = sqrt(map_hx * map_hx + map_hz * map_hz)
      if hl < 1e-3 then map_hx, map_hz, hl = hx, hz, 1 end
      map_hx, map_hz = map_hx / hl, map_hz / hl
    end
    hx, hz = map_hx, map_hz
  end
  local lx, lz = hz, -hx
  if lx * rx + lz * rz < 0 then lx, lz = -lx, -lz end

  local span_target = 60.0 + 540.0 * clamp(mph / 200.0, 0, 1)
  if map_span <= 0 then map_span = span_target
  else map_span = map_span + (span_target - map_span) * 0.05 end
  local span = map_span
  stats.span = span
  local back = span * 0.55
  local height = span * 0.42
  local eye_x = carx - hx * back
  local eye_y = cary + height
  local eye_z = carz - hz * back
  local ddx, ddy, ddz = carx - eye_x, cary - eye_y, carz - eye_z
  local dl = sqrt(ddx * ddx + ddy * ddy + ddz * ddz)
  if dl < 1e-6 then dl = 1 end
  local dir_x, dir_y, dir_z = ddx / dl, ddy / dl, ddz / dl
  local up_x, up_y, up_z = -dir_x * dir_y, 1 - dir_y * dir_y, -dir_z * dir_y
  local ul = sqrt(up_x * up_x + up_y * up_y + up_z * up_z)
  if ul < 1e-6 then
    up_x, up_y, up_z, ul = 0, 1, 0, 1
  end
  up_x, up_y, up_z = up_x / ul, up_y / ul, up_z / ul
  local view = {
    eye_x = eye_x, eye_y = eye_y, eye_z = eye_z,
    right_x = -lx, right_z = -lz,
    up_x = up_x, up_y = up_y, up_z = up_z,
    dir_x = dir_x, dir_y = dir_y, dir_z = dir_z,
    f = mh * 0.5 / tan(0.42),
    cx = mcx, cy = mcy,
    far_z = span * 4.0,
  }

  if track_ok then
    stats.links = draw_map_roads(view, mcx, mcy, mrad, cut_y, span,
      CMD_MAX - 9, cmd_count)
  end

  -- Rival car markers on the map.
  local vehicles_n = ss.vehicles.count or 0
  for i = 0, vehicles_n - 1 do
    if cmd_count >= CMD_MAX - 1 then break end
    if i ~= local_idx then
      local vv = ss.vehicles[i]
      if vv and vv.valid ~= false then
        local pl = (i < players_n) and ss.players[i] or nil
        local wrecked = pl and pl.wrecked and true or false
        if not wrecked then
          local p = vv.position
          local ox, oy, oz = project_view(view, p.x, p.y, p.z)
          if oz >= NEAR_Z and oz <= view.far_z then
            local sx = screen_x(view, ox, oz)
            local sy = screen_y(view, oy, oz)
            local dxm, dym = sx - mcx, sy - mcy
            if dxm * dxm + dym * dym <= mrad * mrad and sy <= cut_y then
              local col
              if not pl then
                col = COL_DRONE
              else
                local nm = pl.name
                if not nm or nm == '' then col = COL_DRONE
                elseif pl.is_ai then col = COL_AI
                else col = COL_PLAYER end
              end
              draw_hexagon(sx, sy, 8.5 * ui, col)
            end
          end
        end
      end
    end
  end

  -- Your chevron at the map centre, pointing up (the map turns with you).
  local chev_size = 0.163 * mh
  add_image(HUD_PATH, mcx - chev_size * 0.5, mcy - chev_size * 0.5,
    chev_size, chev_size, HUD_UV.chev, COL_WHITE)
  else
    map_span = 0
    map_h_ok = false
  end

  stats.players = m
  stats.cmd = cmd_count
end

-- ---------------------------------------------------------------------------
-- Registration.

local error_count = 0
local handler_id = ss.on('draw', function(ev)
  local ok, err = xpcall(draw_frame, debug.traceback, ev)
  if not ok then
    if error_count < 5 then
      error_count = error_count + 1
      ss.log('overlay: draw error: %s', tostring(err))
    end
    draw_ok = false
  end
end)

return {
  off = function() ss.off(handler_id) end,
  stats = stats,
}
