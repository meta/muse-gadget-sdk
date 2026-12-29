-- gadget: name=snake
-- Swipe to steer (or tap a side of the board). Eat, grow, don't bite
-- yourself, and don't hit the walls. Aux (right) button pauses and shows
-- the speed bar (levels 1-7); aux again or Resume hides it and resumes.
local g = gadget
local N, CELL = 24, 16
local SPEED_MS = {320, 260, 210, 160, 125, 95, 70}  -- level 1..7 step ms
local canvas, score_label
local pause_label, speed_slider, slower_btn, faster_btn, resume_btn
local snake, dir, pending, food, score, best, alive, touch_x, touch_y
local paused, speed = false, 4
-- Border cells (x or y == 0 or N-1) are walls; the playfield is the
-- interior 1..N-2. Walls are drawn once in draw_all(); steps never touch
-- them, so incremental redraw stays two cells.
local function place_food()
  while true do
    local x, y = 1 + g.sys_random() % (N - 2), 1 + g.sys_random() % (N - 2)
    local ok = true
    for _, s in ipairs(snake) do if s[1] == x and s[2] == y then ok = false end end
    if ok then food = {x, y}; return end
  end
end
-- Incremental redraw only: a step touches two cells (erase tail, draw new
-- head; or draw head over food + draw new food). Full redraw happens once
-- in reset(). Snake is one colour so the old head needs no repaint.
local BG, BODY, FOOD, WALL = 0x121214, 0x5FA87D, 0xC05A50, 0x8A8578
local function draw_cell(x, y, color)
  g.cv_rect(canvas, x * CELL + 1, y * CELL + 1, CELL - 2, CELL - 2, 4, color)
end
local function erase_cell(x, y)
  g.cv_rect(canvas, x * CELL, y * CELL, CELL, CELL, 0, BG)
end
local function draw_food()
  g.cv_rect(canvas, food[1] * CELL + 2, food[2] * CELL + 2, CELL - 4, CELL - 4, 6, FOOD)
end
local function draw_score()
  g.ui_set_text(score_label, g.P_TEXT,
    alive and string.format("score %d   best %d", score, best)
      or string.format("game over  score %d  tap to retry", score))
end
local function draw_walls()
  for i = 0, N - 1 do
    draw_cell(i, 0, WALL); draw_cell(i, N - 1, WALL)
    draw_cell(0, i, WALL); draw_cell(N - 1, i, WALL)
  end
end
local function draw_all()
  g.cv_fill(canvas, BG)
  draw_walls()
  draw_food()
  for _, s in ipairs(snake) do draw_cell(s[1], s[2], BODY) end
  g.cv_present(canvas)
  draw_score()
end
local function reset()
  snake = {{12, 12}, {11, 12}, {10, 12}}
  dir, pending, score, alive = {1, 0}, {1, 0}, 0, true
  place_food()
  draw_all()
end
local function show_pause()
  local hidden = paused and 0 or 1
  for _, w in ipairs({pause_label, speed_slider, slower_btn, faster_btn, resume_btn}) do
    g.ui_set(w, g.P_HIDDEN, hidden)
  end
  if paused then
    g.ui_set_text(pause_label, g.P_TEXT, string.format("paused   speed %d/7", speed))
    g.ui_set(speed_slider, g.P_VALUE, speed)
  end
end
local function set_speed(level)
  speed = math.max(1, math.min(7, level))
  g.state_save("speed", tostring(speed))
  g.sys_timer(1, SPEED_MS[speed], 1)
  if paused then show_pause() end
  g.sys_log("snake: speed " .. speed)
end
local function set_paused(p)
  if not alive then return end
  paused = p
  touch_x = nil
  show_pause()
  g.sys_log(paused and "snake: paused" or "snake: resumed speed=" .. speed)
end
local function beep(freq, ms)
  local parts, n = {}, ms * 16
  for i = 1, n do
    local v = math.floor(8000 * math.sin(i * 2 * math.pi * freq / 16000))
    parts[#parts + 1] = string.char(v & 0xFF, (v >> 8) & 0xFF)
  end
  g.snd_play(table.concat(parts))
end
function on_start()
  local w, h = g.sys_info(g.INFO_SCREEN_WIDTH), g.sys_info(g.INFO_SCREEN_HEIGHT)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  canvas = g.ui_create(g.W_CANVAS, g.UI_ROOT)
  g.ui_set(canvas, g.P_WIDTH, N * CELL); g.ui_set(canvas, g.P_HEIGHT, N * CELL)
  g.ui_align(canvas, g.ALIGN_CENTER, 0, 8)
  g.cv_double_buffer(canvas, 1)  -- draw to back, cv_present flips
  score_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(score_label, g.P_TEXT_FONT, g.FONT_20)
  g.ui_set(score_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(score_label, g.ALIGN_TOP_MID, 0, 26)
  pause_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(pause_label, g.P_TEXT_FONT, g.FONT_20)
  g.ui_set(pause_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(pause_label, g.ALIGN_CENTER, 0, -92)
  slower_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(slower_btn, g.P_WIDTH, 64); g.ui_set(slower_btn, g.P_HEIGHT, 64)
  g.ui_set_text(slower_btn, g.P_TEXT, "-")
  g.ui_align(slower_btn, g.ALIGN_CENTER, -148, -24); g.ui_on(slower_btn, g.UI_CLICKED)
  faster_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(faster_btn, g.P_WIDTH, 64); g.ui_set(faster_btn, g.P_HEIGHT, 64)
  g.ui_set_text(faster_btn, g.P_TEXT, "+")
  g.ui_align(faster_btn, g.ALIGN_CENTER, 148, -24); g.ui_on(faster_btn, g.UI_CLICKED)
  speed_slider = g.ui_create(g.W_SLIDER, g.UI_ROOT)
  g.ui_set(speed_slider, g.P_WIDTH, 200); g.ui_set(speed_slider, g.P_HEIGHT, 28)
  g.ui_set(speed_slider, g.P_MIN_VALUE, 1); g.ui_set(speed_slider, g.P_MAX_VALUE, 7)
  g.ui_align(speed_slider, g.ALIGN_CENTER, 0, -24)
  g.ui_on(speed_slider, g.UI_VALUE_CHANGED)
  resume_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(resume_btn, g.P_WIDTH, 168); g.ui_set(resume_btn, g.P_HEIGHT, 56)
  g.ui_set_text(resume_btn, g.P_TEXT, "RESUME")
  g.ui_align(resume_btn, g.ALIGN_CENTER, 0, 56); g.ui_on(resume_btn, g.UI_CLICKED)
  best = tonumber(g.state_load("best") or "") or 0
  speed = math.max(1, math.min(7, tonumber(g.state_load("speed") or "") or 4))
  paused = false
  show_pause()
  reset()
  g.sys_timer(1, SPEED_MS[speed], 1)
  g.sys_log("snake: started speed=" .. speed)
end
local function die(why)
  alive = false
  if score > best then best = score; g.state_save("best", tostring(best)) end
  beep(160, 300)
  g.sys_log("snake: game over " .. why .. " score=" .. score)
  draw_score()
end
local function step()
  if not alive or paused then return end
  dir = pending
  local head = {snake[1][1] + dir[1], snake[1][2] + dir[2]}
  if head[1] < 1 or head[1] > N - 2 or head[2] < 1 or head[2] > N - 2 then
    die("wall")  -- head stays unpainted; wall cell untouched
    return
  end
  for _, s in ipairs(snake) do
    if s[1] == head[1] and s[2] == head[2] then
      die("self")
      return
    end
  end
  table.insert(snake, 1, head)
  if head[1] == food[1] and head[2] == food[2] then
    score = score + 1
    beep(880, 70)
    place_food()
    draw_cell(head[1], head[2], BODY)  -- over the eaten food
    draw_food()
    g.cv_present(canvas)
    draw_score()
    g.sys_log(string.format("snake: eat score=%d head=%d,%d", score, head[1], head[2]))
  else
    local tail = table.remove(snake)
    erase_cell(tail[1], tail[2])
    draw_cell(head[1], head[2], BODY)
    g.cv_present(canvas)  -- sync copy keeps back == presented frame
  end
end
local function steer(dx, dy)
  if dx == -dir[1] and dy == -dir[2] then return end
  pending = {dx, dy}
end
function on_event(ev, a, b)
  if ev == g.EV_TIMER then
    step()
  elseif ev == g.EV_UI and paused then
    if a == resume_btn then set_paused(false)
    elseif a == slower_btn then set_speed(speed - 1)
    elseif a == faster_btn then set_speed(speed + 1)
    elseif a == speed_slider then set_speed(g.ui_get(speed_slider, g.P_VALUE)) end
  elseif ev == g.EV_BUTTON and a == g.BUTTON_SECONDARY and b == g.BTN_DOWN then
    set_paused(not paused)
  elseif paused then
    -- swallow steering touches/gestures while the speed bar is up
  elseif ev == g.EV_TOUCH_DOWN then
    touch_x, touch_y = a, b
    if not alive then reset() end
  elseif ev == g.EV_TOUCH_UP and touch_x then
    local dx, dy = a - touch_x, b - touch_y
    if math.abs(dx) < 24 and math.abs(dy) < 24 then
      local w, h = g.sys_info(g.INFO_SCREEN_WIDTH), g.sys_info(g.INFO_SCREEN_HEIGHT)
      if math.abs(a - w / 2) > math.abs(b - h / 2) then
        steer(a > w / 2 and 1 or -1, 0)
      else
        steer(0, b > h / 2 and 1 or -1)
      end
    elseif math.abs(dx) > math.abs(dy) then
      steer(dx > 0 and 1 or -1, 0)
    else
      steer(0, dy > 0 and 1 or -1)
    end
    touch_x = nil
  elseif ev == g.EV_GESTURE then
    local dirs = {[1] = {-1, 0}, [2] = {1, 0}, [3] = {0, -1}, [4] = {0, 1}}
    local d = dirs[a]
    if d then steer(d[1], d[2]) end
  elseif ev == g.EV_BUTTON and b == g.BTN_DOWN then
    if not alive then reset() end
  end
end
