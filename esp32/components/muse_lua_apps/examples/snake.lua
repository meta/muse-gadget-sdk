-- gadget: name=snake
-- Swipe to steer (or tap a side of the board). Eat, grow, don't bite yourself.
local g = gadget
local N, CELL = 24, 16
local canvas, score_label
local snake, dir, pending, food, score, best, alive, touch_x, touch_y
local function place_food()
  while true do
    local x, y = g.sys_random() % N, g.sys_random() % N
    local ok = true
    for _, s in ipairs(snake) do if s[1] == x and s[2] == y then ok = false end end
    if ok then food = {x, y}; return end
  end
end
-- Incremental redraw only: a step touches two cells (erase tail, draw new
-- head; or draw head over food + draw new food). Full redraw happens once
-- in reset(). Snake is one colour so the old head needs no repaint.
local BG, BODY, FOOD = 0x121214, 0x5FA87D, 0xC05A50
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
local function draw_all()
  g.cv_fill(canvas, BG)
  draw_food()
  for _, s in ipairs(snake) do draw_cell(s[1], s[2], BODY) end
  draw_score()
end
local function reset()
  snake = {{12, 12}, {11, 12}, {10, 12}}
  dir, pending, score, alive = {1, 0}, {1, 0}, 0, true
  place_food()
  draw_all()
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
  score_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(score_label, g.P_TEXT_FONT, g.FONT_20)
  g.ui_set(score_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(score_label, g.ALIGN_TOP_MID, 0, 26)
  best = tonumber(g.state_load("best") or "") or 0
  reset()
  g.sys_timer(1, 160, 1)
  g.sys_log("snake: started")
end
local function step()
  if not alive then return end
  dir = pending
  local head = {(snake[1][1] + dir[1]) % N, (snake[1][2] + dir[2]) % N}
  for _, s in ipairs(snake) do
    if s[1] == head[1] and s[2] == head[2] then
      alive = false
      if score > best then best = score; g.state_save("best", tostring(best)) end
      beep(160, 300)
      g.sys_log("snake: game over score=" .. score)
      draw_score()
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
    draw_score()
    g.sys_log(string.format("snake: eat score=%d head=%d,%d", score, head[1], head[2]))
  else
    local tail = table.remove(snake)
    erase_cell(tail[1], tail[2])
    draw_cell(head[1], head[2], BODY)
  end
end
local function steer(dx, dy)
  if dx == -dir[1] and dy == -dir[2] then return end
  pending = {dx, dy}
end
function on_event(ev, a, b)
  if ev == g.EV_TIMER then
    step()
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
