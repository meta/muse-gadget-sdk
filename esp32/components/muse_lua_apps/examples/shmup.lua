-- gadget: name=shmup
-- IMU shmup. Hold the gadget flat-ish: tilt left/right (roll) and
-- forward/back (pitch) to move, twist flat (yaw) to angle the gun.
-- The gun auto-fires. Aux button recalibrates the neutral pose.
-- No IMU: drag on screen to move. Gold carriers drop timed powerups:
-- S spread shot, W wingmen, H heavy bullets (12 s each).
-- Sign conventions (flip here if an axis feels reversed on device):
-- roll>0 = tilt toward 9 o'clock, pitch>0 = glass toward floor.
local g = gadget
local W, H = 480, 480
local ROLL_SIGN, PITCH_SIGN, YAW_SIGN = -1, -1, 1
local canvas, dev = nil, -1
local px, py, aim = 240, 400, 0        -- player pos, gun angle deg from up
local neutral = nil                    -- {roll,pitch,yaw} at calibration
local tilt = {0, 0, 0}                 -- latest roll,pitch,yaw
local bullets, enemies, drops, stars = {}, {}, {}, {}
local score, lives, frame, alive, invuln = 0, 3, 0, true, 0
local power, power_until = nil, 0      -- "S"|"W"|"H", frame it expires
local drop_cycle, spawn_at = 0, 30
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
local function reset()
  px, py, aim, score, lives, frame, alive, invuln = 240, 400, 0, 0, 3, 0, true, 0
  bullets, enemies, drops, power, spawn_at = {}, {}, {}, nil, 30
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
      local v = best
      g.spawn(function() g.state_save("shmup_best", tostring(v)) end)
    end
    g.sys_log("shmup: game over score=" .. score)
  end
end

local function step()
  frame = frame + 1
  if invuln > 0 then invuln = invuln - 1 end
  if power and frame > power_until then power = nil end
  -- movement: tilt relative to neutral, 3 deg deadzone
  if neutral then
    local dr = (tilt[1] - neutral[1]) * ROLL_SIGN
    local dp = (tilt[2] - neutral[2]) * PITCH_SIGN
    if math.abs(dr) > 3 then px = px + clamp((dr - (dr > 0 and 3 or -3)) * 0.55, -9, 9) end
    if math.abs(dp) > 3 then py = py + clamp((dp - (dp > 0 and 3 or -3)) * 0.55, -9, 9) end
    local dy = tilt[3] - neutral[3]
    if dy > 180 then dy = dy - 360 elseif dy < -180 then dy = dy + 360 end
    aim = clamp(dy * YAW_SIGN * 0.8, -38, 38)
  end
  px, py = clamp(px, 26, W - 26), clamp(py, 90, H - 30)
  -- auto-fire
  if frame % 4 == 0 then
    fire(px, py - 18, aim, power == "H")
    if power == "S" then
      fire(px, py - 14, aim - 14, false); fire(px, py - 14, aim + 14, false)
    end
    if power == "W" then
      fire(px - 34, py - 6, aim, false); fire(px + 34, py - 6, aim, false)
    end
  end
  if frame >= spawn_at then
    spawn()
    spawn_at = frame + math.max(16, 42 - frame // 240)
  end
  for _, s in ipairs(stars) do
    s[2] = s[2] + s[3]; if s[2] > H then s[1], s[2] = rnd(W), 0 end
  end
  -- bullets
  for i = #bullets, 1, -1 do
    local b = bullets[i]
    b.x, b.y = b.x + b.vx, b.y + b.vy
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
    e.t = e.t + 1; e.y = e.y + e.vy
    if e.kind == "weaver" then e.x = e.x + math.sin(e.t / 9) * 2.4 end
    if e.kind == "speeder" then e.x = e.x + clamp(px - e.x, -1.2, 1.2) end
    if (e.kind == "tank" or e.kind == "carrier") and e.y > 0 then
      e.shoot = e.shoot - 1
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
    d.y = d.y + 2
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
local function blit_center(spr, x, y)  -- spr = {id, w, h}
  g.cv_blit(canvas, spr[1], math.floor(x - spr[2] / 2),
    math.floor(y - spr[3] / 2))
end
local function draw()
  g.cv_fill(canvas, 0x0C0E18)
  for _, s in ipairs(stars) do g.cv_rect(canvas, math.floor(s[1]), math.floor(s[2]), 2, 2, 0, 0x565E7A) end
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
    local rad = math.rad(aim)
    g.cv_line(canvas, math.floor(px), math.floor(py) - 18,
      math.floor(px + math.sin(rad) * 26), math.floor(py - 18 - math.cos(rad) * 26),
      3, 0xD8D5CC)
  end
  local hud = string.format("score %d   lives %d", score, math.max(0, lives))
  if power then
    hud = hud .. string.format("   %s %ds", power,
      math.ceil((power_until - frame) / 20))
  end
  g.cv_text(canvas, 0, 34, W, g.FONT_20, 0xD8D5CC, g.TEXT_ALIGN_CENTER, hud)
  if not neutral and dev >= 0 then
    g.cv_text(canvas, 0, 64, W, g.FONT_14, 0xE8C84A, g.TEXT_ALIGN_CENTER,
      "hold flat to calibrate")
  elseif dev < 0 then
    g.cv_text(canvas, 0, 64, W, g.FONT_14, 0xE8C84A, g.TEXT_ALIGN_CENTER,
      "no IMU: drag to move")
  end
  if not alive then
    g.cv_text(canvas, 0, 200, W, g.FONT_28, 0xE85A4A, g.TEXT_ALIGN_CENTER,
      "GAME OVER")
    g.cv_text(canvas, 0, 244, W, g.FONT_20, 0xD8D5CC, g.TEXT_ALIGN_CENTER,
      string.format("score %d  best %d\ntap to retry", score, best))
  end
  g.cv_present(canvas, 0)
end

function on_start()
  W = g.sys_info(g.INFO_SCREEN_WIDTH); H = g.sys_info(g.INFO_SCREEN_HEIGHT)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x0C0E18)
  canvas = g.ui_create(g.W_CANVAS, g.UI_ROOT)
  g.ui_set(canvas, g.P_WIDTH, W); g.ui_set(canvas, g.P_HEIGHT, H)
  g.ui_align(canvas, g.ALIGN_CENTER, 0, 0)
  g.cv_double_buffer(canvas, 1)
  make_sprites()
  g.sys_frame_rate(20)
  dev = g.dev_find("orientation")
  if dev >= 0 then g.dev_open(dev, 20) end
  g.spawn(function()
    best = tonumber(g.state_load("shmup_best") or "") or best
  end)
  reset()
  g.sys_log("shmup: started imu=" .. dev)
end
local last_ms = nil
function on_frame()
  local now = g.sys_millis()
  if not last_ms then last_ms = now end
  local steps = math.floor((now - last_ms) / 50)
  if steps > 4 then steps = 4 end
  if steps > 0 then last_ms = last_ms + steps * 50 end
  if now - last_ms > 200 then last_ms = now end  -- drop backlog
  if alive then
    if steps == 0 then steps = 1 end
    for _ = 1, steps do if alive then step() end end
  end
  draw()
end
function on_event(ev, a, b)
  if ev == g.EV_DEV_DATA and g.last_dev and #g.last_dev >= 3 then
    tilt = {g.last_dev[1] or 0, g.last_dev[2] or 0, g.last_dev[3] or 0}
    if not neutral then
      neutral = {tilt[1], tilt[2], tilt[3]}
      g.sys_log(string.format("shmup: calibrated %.0f %.0f %.0f",
        neutral[1], neutral[2], neutral[3]))
    end
  elseif ev == g.EV_BUTTON and a == g.BUTTON_SECONDARY and b == g.BTN_DOWN then
    neutral = {tilt[1], tilt[2], tilt[3]}  -- recalibrate
    g.sys_log("shmup: recalibrated")
  elseif ev == g.EV_TOUCH_DOWN then
    touch = {a, b}
    if not alive then reset(); last_ms = nil end
  elseif ev == g.EV_TOUCH_MOVE and touch and dev < 0 then
    px, py = clamp(a, 26, W - 26), clamp(b - 40, 90, H - 30)
  elseif ev == g.EV_TOUCH_UP then
    touch = nil
  end
end
function on_stop() if dev >= 0 then g.dev_close(dev) end end
