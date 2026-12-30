-- gadget: name=shmup
-- IMU shmup. The gun auto-fires straight up. Movement is bang-bang:
-- tilt past a threshold gives a CONSTANT acceleration (tilt magnitude
-- does not set speed); velocity caps after ~3 frames, then coasts at
-- the cap while held past the threshold.
-- Left/right zero is LEVEL (absolute ax = 0), not the calibration
-- pose: right edge down past threshold accelerates right, left edge
-- down accelerates left, back to level decelerates to a stop.
-- Fore/aft zero is the pose at each game (re)start, averaged over
-- ~20 IMU samples (~1 s), and that pose itself counts as DOWN:
-- flip forward (top edge down) past the threshold relative to the
-- start pose to accelerate up; return to the start pose and the
-- plane accelerates down again. Aux button re-zeros the fore/aft
-- baseline the same way.
-- No IMU: drag on screen to move. Gold carriers drop timed powerups:
-- S spread shot, W wingmen, H heavy bullets (12 s each).
-- Tilt comes from the accel gravity vector, NOT orientation roll/pitch:
-- held flat, pitch sits near -90 deg and roll near +-180 deg where it
-- wraps, so averaging/differencing Euler angles flies into a corner.
-- Screen frame: x right, y up, z out of glass; face-up accel ~ (0,0,1).
-- Tilt right edge down -> ax<0; tilt top edge down (forward) -> ay
-- decreases relative to the start pose.
local g = gadget
local W, H = 480, 480
local TILT_THRESH = 0.08  -- g, ~4.6 deg past level / start pose
local MOVE_ACCEL = 3.5    -- px/frame^2, constant either direction
local MOVE_VMAX = 9       -- px/frame cap; reached in ~3 frames
local canvas, dev = nil, -1
local px, py = 240, 400                -- player pos
local vx, vy = 0, 0                    -- player velocity, px/frame
local neutral = nil                    -- {ax,ay} in g, averaged at calibration;
                                       -- only ay (fore/aft baseline) is used
local calib_n, calib_sum = 0, {0, 0}   -- calibration averaging window
local tilt = {0, 0, 0}                 -- latest accel x,y,z in g
local bullets, enemies, drops, stars = {}, {}, {}, {}
local score, lives, frame, alive, invuln = 0, 3, 0, true, 0
local power, power_until = nil, 0      -- "S"|"W"|"H", frame it expires
local drop_cycle, spawn_at, fire_at = 0, 30, 0
local touch = nil
local best = 0

local function clamp(v, a, b) return math.max(a, math.min(b, v)) end
local function rnd(n) return g.sys_random() % n end
local beep_cache = {}
local function beep(freq, ms)
  local key = freq .. "/" .. ms
  local pcm = beep_cache[key]
  if not pcm then
    local parts = {}
    for i = 1, ms * 16 do
      local v = math.floor(7000 * math.sin(i * 2 * math.pi * freq / 16000))
      parts[#parts + 1] = string.char(v & 0xFF, (v >> 8) & 0xFF)
    end
    pcm = table.concat(parts)
    beep_cache[key] = pcm
  end
  g.snd_play(pcm)
end
local function start_calibration()
  calib_n, calib_sum, neutral = 0, {0, 0}, nil
  vx, vy = 0, 0
end
local function reset()
  start_calibration()  -- every new game re-zeros the fore/aft baseline
  px, py, score, lives, frame, alive, invuln = 240, 400, 0, 3, 0, true, 0
  bullets, enemies, drops, power, spawn_at, fire_at = {}, {}, {}, nil, 30, 0
  stars = {}
  for i = 1, 40 do stars[i] = {rnd(W), rnd(H), 1 + rnd(3)} end
end

-- enemy kinds: drone straight, weaver sine, speeder fast, tank tough+shoots,
-- carrier gold, drops a powerup
local KINDS = {
  drone   = {hp = 1, r = 14, vy = 2.2, score = 10, color = 0xC05A50},
  weaver  = {hp = 2, r = 14, vy = 1.8, score = 20, color = 0xC7A252},
  speeder = {hp = 1, r = 10, vy = 4.2, score = 30, color = 0x8E8CA8},
  tank    = {hp = 9, r = 24, vy = 0.8, score = 60, color = 0x5E7FA6},
  carrier = {hp = 6, r = 20, vy = 1.1, score = 50, color = 0xE8C84A},
}
local function spawn()
  local roll = rnd(100)
  local kind = roll < 45 and "drone" or roll < 65 and "weaver"
    or roll < 80 and "speeder" or roll < 92 and "tank" or "carrier"
  if frame > 600 and frame % 900 < 20 then kind = "carrier" end
  local k = KINDS[kind]
  enemies[#enemies + 1] = {kind = kind, x = 40 + rnd(W - 80), y = -30,
    hp = k.hp, r = k.r, vy = k.vy, t = rnd(60), shoot = 40 + rnd(60)}
end
local function fire(x, y, ang, heavy)
  if #bullets > 70 then return end
  local rad = math.rad(ang)
  bullets[#bullets + 1] = {x = x, y = y, vx = math.sin(rad) * 11,
    vy = -math.cos(rad) * 11, dmg = heavy and 3 or 1, r = heavy and 6 or 3,
    foe = false}
end
local function hurt()
  if invuln > 0 or not alive then return end
  lives, invuln = lives - 1, 40
  beep(140, 250)
  if lives <= 0 then
    alive = false
    if score > best then
      best = score
      g.state_save("shmup_best", tostring(score))
    end
    g.sys_log("shmup: game over score=" .. score)
  end
end

local function step(dt)  -- dt in 20fps-frame units (4/3 at 15fps render)
  frame = frame + dt
  if invuln > 0 then invuln = invuln - dt end
  if power and frame > power_until then power = nil end
  -- movement: bang-bang constant acceleration, capped velocity.
  -- Left/right: zero is level (ax = 0 absolute). Right edge down
  -- (ax < -thresh) accelerates right, left edge down accelerates
  -- left, level decelerates to a stop at the same rate.
  -- Fore/aft: the start pose (neutral ay) counts as down. Flipping
  -- forward past the threshold (ay drops > thresh below baseline)
  -- accelerates up; anything else -- including returning to the
  -- start pose -- accelerates down. Both directions cap at VMAX.
  if neutral then
    local ax = tilt[1]
    if ax < -TILT_THRESH then
      vx = math.min(MOVE_VMAX, vx + MOVE_ACCEL * dt)
    elseif ax > TILT_THRESH then
      vx = math.max(-MOVE_VMAX, vx - MOVE_ACCEL * dt)
    elseif vx > 0 then
      vx = math.max(0, vx - MOVE_ACCEL * dt)
    elseif vx < 0 then
      vx = math.min(0, vx + MOVE_ACCEL * dt)
    end
    if neutral[2] - tilt[2] > TILT_THRESH then
      vy = math.max(-MOVE_VMAX, vy - MOVE_ACCEL * dt)
    else
      vy = math.min(MOVE_VMAX, vy + MOVE_ACCEL * dt)
    end
    px, py = px + vx * dt, py + vy * dt
  end
  px, py = clamp(px, 26, W - 26), clamp(py, 90, H - 30)
  if (px <= 26 and vx < 0) or (px >= W - 26 and vx > 0) then vx = 0 end
  if (py <= 90 and vy < 0) or (py >= H - 30 and vy > 0) then vy = 0 end
  -- auto-fire, straight up (spread keeps its fixed +-14 deg)
  if frame >= fire_at then
    fire_at = frame + 4
    fire(px, py - 18, 0, power == "H")
    if power == "S" then
      fire(px, py - 14, -14, false); fire(px, py - 14, 14, false)
    end
    if power == "W" then
      fire(px - 34, py - 6, 0, false); fire(px + 34, py - 6, 0, false)
    end
  end
  if frame >= spawn_at then
    spawn()
    spawn_at = frame + math.max(16, 42 - frame // 240)
  end
  -- bullets
  for i = #bullets, 1, -1 do
    local b = bullets[i]
    b.x, b.y = b.x + b.vx * dt, b.y + b.vy * dt
    if b.x < -10 or b.x > W + 10 or b.y < -14 or b.y > H + 14 then
      table.remove(bullets, i)
    elseif b.foe then
      if (b.x - px) ^ 2 + (b.y - py) ^ 2 < (b.r + 13) ^ 2 then
        table.remove(bullets, i); hurt()
      end
    else
      for j = #enemies, 1, -1 do
        local e = enemies[j]
        if (b.x - e.x) ^ 2 + (b.y - e.y) ^ 2 < (b.r + e.r) ^ 2 then
          e.hp = e.hp - b.dmg
          table.remove(bullets, i)
          if e.hp <= 0 then
            score = score + KINDS[e.kind].score
            if e.kind == "carrier" then
              drop_cycle = drop_cycle % 3 + 1
              drops[#drops + 1] = {x = e.x, y = e.y,
                kind = ({"S", "W", "H"})[drop_cycle]}
            end
            table.remove(enemies, j)
          end
          break
        end
      end
    end
  end
  -- enemies
  for i = #enemies, 1, -1 do
    local e = enemies[i]
    e.t = e.t + dt; e.y = e.y + e.vy * dt
    if e.kind == "weaver" then e.x = e.x + math.sin(e.t / 9) * 2.4 * dt end
    if e.kind == "speeder" then e.x = e.x + clamp(px - e.x, -1.2, 1.2) * dt end
    if (e.kind == "tank" or e.kind == "carrier") and e.y > 0 then
      e.shoot = e.shoot - dt
      if e.shoot <= 0 then
        e.shoot = 70 + rnd(50)
        local dx, dy = px - e.x, py - e.y
        local d = math.max(1, math.sqrt(dx * dx + dy * dy))
        bullets[#bullets + 1] = {x = e.x, y = e.y + e.r, vx = dx / d * 4,
          vy = dy / d * 4, dmg = 1, r = 4, foe = true}
      end
    end
    if e.y > H + 34 then table.remove(enemies, i)
    elseif (e.x - px) ^ 2 + (e.y - py) ^ 2 < (e.r + 13) ^ 2 then
      table.remove(enemies, i); hurt()
    end
  end
  -- drops
  for i = #drops, 1, -1 do
    local d = drops[i]
    d.y = d.y + 2 * dt
    if (d.x - px) ^ 2 + (d.y - py) ^ 2 < 30 ^ 2 then
      power, power_until = d.kind, frame + 240  -- 12 s at 20 fps
      beep(990, 90)
      g.sys_log("shmup: powerup " .. d.kind)
      table.remove(drops, i)
    elseif d.y > H + 20 then table.remove(drops, i) end
  end
end

-- Sprites: pre-rendered once in on_start, blitted per frame (memcpy rows,
-- no LVGL layer). '.' = transparent. Enemy shapes are the fighter map
-- flipped vertically; kinds differ by palette and scale.
local FIGHTER = {
  ".......W.......",
  "......WBW......",
  "......BBB......",
  ".....BBBBB.....",
  ".....BWWWB.....",
  "....BBBBBBB....",
  "....BBBBBBB....",
  "...BBBBBBBBB...",
  "..DBBBBBBBBBD..",
  ".DDBBBBBBBBDDD.",
  "DDDBBBBBBBBDDDD",
  "DD..BBBBBBB..DD",
  "D....BB.BB....D",
  ".....B...B.....",
}
local DART = {
  "....W....",
  "...WBW...",
  "...BBB...",
  "..BBBBB..",
  "..BWWWB..",
  ".BBBBBBB.",
  "DBBBBBBBD",
  "DD.BBB.DD",
  "D..B.B..D",
  "...B.B...",
}
local TANK = {
  ".....WWWWW.....",
  "....WBBBBBW....",
  "...BBBBBBBBB...",
  "..BBBWWWWWBBB..",
  ".BBBBBBBBBBBBB.",
  "DBBBBBBBBBBBBDD",
  "DDBBBBBBBBBBBDD",
  "DDDBBBBBBBBBDDD",
  ".DD.BBBBBBB.DD.",
  "..D.BB...BB.D..",
  "....B.....B....",
}
local function flip(rows)
  local out = {}
  for i = #rows, 1, -1 do out[#out + 1] = rows[i] end
  return out
end
local function pal(body, dark)
  return {B = body, D = dark, W = 0xD8D5CC}
end
local SPR = {}  -- filled in on_start: player/wingman/bullets/powerups
local function make_sprites()
  local function reg(name, id)
    local w, h = g.cv_sprite_size(id)
    SPR[name] = {id, w, h}
  end
  reg("player", g.cv_sprite_map(FIGHTER, pal(0x5FA87D, 0x3E7A5C), 2))
  reg("wingman", g.cv_sprite_map(FIGHTER, pal(0x5E7FA6, 0x3E5570), 2))
  KINDS.drone.spr = g.cv_sprite_map(flip(FIGHTER), pal(0xC05A50, 0x7A3A34), 2)
  KINDS.weaver.spr = g.cv_sprite_map(flip(FIGHTER), pal(0xC7A252, 0x856A34), 2)
  KINDS.speeder.spr = g.cv_sprite_map(flip(DART), pal(0x8E8CA8, 0x5A5870), 2)
  KINDS.tank.spr = g.cv_sprite_map(flip(TANK), pal(0x5E7FA6, 0x3E5570), 3)
  KINDS.carrier.spr = g.cv_sprite_map(flip(FIGHTER), pal(0xE8C84A, 0x9A7E2A), 3)
  for _, k in pairs(KINDS) do k.sw, k.sh = g.cv_sprite_size(k.spr) end
  -- Starfield as one 240x240 tile sprite, blitted 8x with a scroll
  -- offset: 8 binding calls instead of 40 cv_rect calls, each of which
  -- takes/releases the display lock and can block behind LVGL's flush.
  local rows = {}
  local seed = 12345
  local function srand(n)
    seed = (seed * 1103515245 + 12345) % 2147483648
    return seed % n
  end
  local grid = {}
  for i = 1, 90 do grid[srand(240) * 240 + srand(240)] = true end
  for y = 0, 239 do
    local chars = {}
    for x = 0, 239 do chars[x + 1] = grid[y * 240 + x] and "S" or "." end
    rows[y + 1] = table.concat(chars)
  end
  reg("stars", g.cv_sprite_map(rows, {S = 0x565E7A}, 1))
  reg("bullet", g.cv_sprite_map(
    {".Y.", "YYY", "YYY", "YYY", ".Y."}, {Y = 0xF2D98C}, 2))
  reg("heavy", g.cv_sprite_map(
    {"..YY..", ".YYYY.", "YYYYYY", "YYYYYY", "YYYYYY", ".YYYY.", "..YY.."},
    {Y = 0xF2A65A}, 2))
  reg("foe", g.cv_sprite_map(
    {".RR.", "RWRR", "RRRR", ".RR."}, {R = 0xE85A4A, W = 0xF2D98C}, 2))
  local letters = {
    S = {".SSSS", "S....", "S....", ".SSS.", "....S", "....S", "SSSS."},
    W = {"W...W", "W...W", "W...W", "W.W.W", "W.W.W", "WW.WW", ".W.W."},
    H = {"H...H", "H...H", "H...H", "HHHHH", "H...H", "H...H", "H...H"},
  }
  for kind, rows in pairs(letters) do
    local map = {"GGGGGGGGGGGGG", "G...........G"}
    for _, r in ipairs(rows) do map[#map + 1] = "G..." .. r .. "...G" end
    map[#map + 1] = "G...........G"
    map[#map + 1] = "GGGGGGGGGGGGG"
    reg("drop_" .. kind, g.cv_sprite_map(map,
      {G = 0xE8C84A, S = 0x121214, W = 0x121214, H = 0x121214}, 2))
  end
end

-- 3x5 sprite font: HUD text as blits, no per-frame cv_text (that takes
-- the display lock and waits behind LVGL's full-screen flush).
local FONT3 = {
  A={".#.","#.#","###","#.#","#.#"}, B={"##.","#.#","##.","#.#","##."},
  C={".##","#..","#..","#..",".##"}, D={"##.","#.#","#.#","#.#","##."},
  E={"###","#..","##.","#..","###"}, F={"###","#..","##.","#..","#.."},
  G={".##","#..","#.##","#.#",".##"}, H={"#.#","#.#","###","#.#","#.#"},
  I={"###",".#.",".#.",".#.","###"}, L={"#..","#..","#..","#..","###"},
  M={"#.#","###","###","#.#","#.#"}, N={"#.#","###","###","#.#","#.#"},
  O={".#.","#.#","#.#","#.#",".#."}, P={"##.","#.#","##.","#..","#.."},
  R={"##.","#.#","##.","#.#","#.#"}, S={".##","#..",".#.","..#","##."},
  T={"###",".#.",".#.",".#.",".#."}, U={"#.#","#.#","#.#","#.#","###"},
  V={"#.#","#.#","#.#","#.#",".#."}, W={"#.#","#.#","###","###","#.#"},
  Y={"#.#","#.#",".#.",".#.",".#."},
  ["0"]={"###","#.#","#.#","#.#","###"}, ["1"]={".#.","##.",".#.",".#.","###"},
  ["2"]={"##.","..#",".#.","#..","###"}, ["3"]={"##.","..#",".#.","..#","##."},
  ["4"]={"#.#","#.#","###","..#","..#"}, ["5"]={"###","#..","##.","..#","##."},
  ["6"]={".##","#..","##.","#.#",".#."}, ["7"]={"###","..#",".#.",".#.",".#."},
  ["8"]={".#.","#.#",".#.","#.#",".#."}, ["9"]={".#.","#.#",".##","..#","##."},
  [" "]={"...","...","...","...","..."}, [":"]={"...",".#.","...",".#.","..."},
}
local glyphs = {}
local function make_glyphs()
  for ch, rows in pairs(FONT3) do
    local id = g.cv_sprite_map(rows, {["#"] = 0xD8D5CC}, 3)
    local w, h = g.cv_sprite_size(id)
    glyphs[ch] = {id, w, h}
  end
end
local function draw_text(str, cx, y)
  local w = #str * 12 - 3
  local x = cx - w // 2
  for i = 1, #str do
    local gl = glyphs[str:sub(i, i)]
    if gl then g.cv_blit(canvas, gl[1], x, y) end
    x = x + 12
  end
end
local function blit_center(spr, x, y)  -- spr = {id, w, h}
  g.cv_blit(canvas, spr[1], math.floor(x - spr[2] / 2),
    math.floor(y - spr[3] / 2))
end
local t_draw_acc, t_fill_acc, t_n = 0, 0, 0
local function draw()
  local t0 = g.sys_millis()
  g.cv_fill(canvas, 0x0C0E18)
  local t1 = g.sys_millis()
  local sy = (math.floor(frame) * 2) % 240
  for ty = -1, 1 do
    for tx = 0, 1 do
      g.cv_blit(canvas, SPR.stars[1], tx * 240, ty * 240 + sy)
    end
  end
  for _, d in ipairs(drops) do blit_center(SPR["drop_" .. d.kind], d.x, d.y) end
  for _, e in ipairs(enemies) do
    local k = KINDS[e.kind]
    g.cv_blit(canvas, k.spr, math.floor(e.x - k.sw / 2),
      math.floor(e.y - k.sh / 2))
    if e.hp > 2 then
      g.cv_rect(canvas, math.floor(e.x - e.r), math.floor(e.y - e.r - 10), e.r * 2, 4, 0, 0x333A4A)
      g.cv_rect(canvas, math.floor(e.x - e.r), math.floor(e.y - e.r - 10),
        math.floor(e.r * 2 * e.hp / k.hp), 4, 0, 0x5FA87D)
    end
  end
  for _, b in ipairs(bullets) do
    blit_center(b.foe and SPR.foe or (b.dmg > 1 and SPR.heavy or SPR.bullet),
      b.x, b.y)
  end
  if alive and (invuln == 0 or frame % 6 < 3) then
    if power == "W" then
      blit_center(SPR.wingman, px - 38, py + 8)
      blit_center(SPR.wingman, px + 38, py + 8)
    end
    blit_center(SPR.player, px, py)
  end
  local hud = string.format("SCORE %d  LIVES %d", score, math.max(0, lives))
  if power then
    hud = hud .. string.format("  %s %dS", power,
      math.ceil((power_until - frame) / 20))
  end
  draw_text(hud, W // 2, 30)
  if calib_n < 20 and dev >= 0 then
    draw_text("HOLD STILL", W // 2, 56)
  elseif dev < 0 then
    draw_text("NO IMU DRAG", W // 2, 56)
  end
  if not alive then
    draw_text("GAME OVER", W // 2, 210)
    draw_text(string.format("SCORE %d BEST %d", score, best), W // 2, 240)
    draw_text("TAP TO RETRY", W // 2, 266)
  end
  t_draw_acc = t_draw_acc + (g.sys_millis() - t0); t_fill_acc = t_fill_acc + (t1 - t0); t_n = t_n + 1
  if t_n >= 200 then g.sys_log(string.format("shmup: draw avg %dms fill avg %dms", t_draw_acc // t_n, t_fill_acc // t_n)); t_draw_acc, t_fill_acc, t_n = 0, 0, 0 end
  g.cv_present(canvas, 0, 1)  -- direct to panel, bypass LVGL canvas render
end

function on_start()
  W = g.sys_info(g.INFO_SCREEN_WIDTH); H = g.sys_info(g.INFO_SCREEN_HEIGHT)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x0C0E18)
  canvas = g.ui_create(g.W_CANVAS, g.UI_ROOT)
  g.ui_set(canvas, g.P_WIDTH, W); g.ui_set(canvas, g.P_HEIGHT, H)
  g.ui_align(canvas, g.ALIGN_CENTER, 0, 0)
  g.cv_double_buffer(canvas, 1)
  make_sprites()
  make_glyphs()
  g.sys_frame_rate(20)  -- direct present: flush is the QSPI write, not LVGL's canvas copy
  dev = g.dev_find("accel")
  if dev >= 0 then g.dev_open(dev, 20) end
  best = tonumber(g.state_load("shmup_best") or "") or 0
  reset()
  g.sys_log("shmup: started imu=" .. dev)
end
local last_log_frame = 0
function on_frame()
  if alive then step(1) end
  if frame - last_log_frame >= 200 then
    last_log_frame = frame
    g.sys_log(string.format("shmup: alive frame=%d score=%d lives=%d enemies=%d bullets=%d",
      math.floor(frame), score, lives, #enemies, #bullets))
  end
  draw()
end
function on_event(ev, a, b)
  if ev == g.EV_DEV_DATA and g.last_dev and #g.last_dev >= 3 then
    tilt = {g.last_dev[1] or 0, g.last_dev[2] or 0, g.last_dev[3] or 0}
    if calib_n < 20 then  -- average ~20 samples (~1 s at 20 Hz)
      calib_n = calib_n + 1
      calib_sum[1] = calib_sum[1] + tilt[1]
      calib_sum[2] = calib_sum[2] + tilt[2]
      if calib_n == 20 then
        neutral = {calib_sum[1] / 20, calib_sum[2] / 20}
        g.sys_log(string.format("shmup: calibrated ax=%.3f ay=%.3f",
          neutral[1], neutral[2]))
      end
    end
  elseif ev == g.EV_BUTTON and a == g.BUTTON_SECONDARY and b == g.BTN_DOWN then
    start_calibration()  -- re-zero fore/aft baseline: hold still ~1 s
    g.sys_log("shmup: recalibrating")
  elseif ev == g.EV_TOUCH_DOWN then
    touch = {a, b}
    if not alive then reset() end
  elseif ev == g.EV_TOUCH_MOVE and touch and dev < 0 then
    px, py, vx, vy = clamp(a, 26, W - 26), clamp(b - 40, 90, H - 30), 0, 0
  elseif ev == g.EV_TOUCH_UP then
    touch = nil
  end
end
function on_stop()
  g.sys_log("shmup: on_stop frame=" .. math.floor(frame))
  if dev >= 0 then g.dev_close(dev) end
end
