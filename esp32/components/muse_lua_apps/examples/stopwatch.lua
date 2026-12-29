-- gadget: name=stopwatch
local g = gadget
local ring, time_label, cents_label, state_label, lap_button
local lap_labels, laps = {}, {}
local running, started_at, banked, lap_count = false, 0, 0, 0
local function elapsed() return banked + (running and g.sys_millis() - started_at or 0) end
local function fmt(ms) return string.format("%02d:%02d.%02d", ms // 60000 % 100, ms // 1000 % 60, ms // 10 % 100) end
local function show_time()
  local e = elapsed()
  g.ui_set_text(time_label, g.P_TEXT, fmt(e):sub(1, 5))
  g.ui_set_text(cents_label, g.P_TEXT, fmt(e):sub(6))
  g.ui_set(ring, g.P_VALUE, e % 60000 // 100)
end
local function show_state()
  local e = elapsed()
  local accent = running and 0x5FA87D or (e > 0 and 0xC7A252 or 0x8E8CA8)
  g.ui_style(ring, g.PART_INDICATOR, g.P_ARC_COLOR, accent)
  g.ui_set(state_label, g.P_TEXT_COLOR, accent)
  g.ui_set_text(state_label, g.P_TEXT, running and "RUNNING" or (e > 0 and "PAUSED" or "TAP TO START"))
  g.ui_set_text(lap_button, g.P_TEXT, running and "LAP" or "RESET")
  g.sys_frame_rate(running and 30 or 0)
  show_time()
end
function on_start()
  local w = g.sys_info(g.INFO_SCREEN_WIDTH)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  ring = g.ui_create(g.W_ARC, g.UI_ROOT)
  g.ui_set(ring, g.P_WIDTH, w * 3 // 4); g.ui_set(ring, g.P_HEIGHT, w * 3 // 4)
  g.ui_set(ring, g.P_MIN_VALUE, 0); g.ui_set(ring, g.P_MAX_VALUE, 600)
  g.ui_set(ring, g.P_ARC_COLOR, 0x23232B); g.ui_set(ring, g.P_CLICKABLE, 0)
  g.ui_style(ring, g.PART_KNOB, g.P_BG_OPA, 0)
  g.ui_align(ring, g.ALIGN_CENTER, 0, -20)
  time_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(time_label, g.P_TEXT_FONT, g.FONT_28); g.ui_set(time_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(time_label, g.ALIGN_CENTER, -18, -30)
  cents_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(cents_label, g.P_TEXT_FONT, g.FONT_20)
  g.ui_align(cents_label, g.ALIGN_CENTER, 62, -22)
  state_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(state_label, g.P_TEXT_FONT, g.FONT_14)
  g.ui_align(state_label, g.ALIGN_CENTER, 0, 18)
  for i = 1, 3 do
    lap_labels[i] = g.ui_create(g.W_LABEL, g.UI_ROOT)
    g.ui_set_text(lap_labels[i], g.P_TEXT, "")
    g.ui_set(lap_labels[i], g.P_TEXT_FONT, g.FONT_14)
    g.ui_set(lap_labels[i], g.P_TEXT_COLOR, 0x8E8CA8)
    g.ui_align(lap_labels[i], g.ALIGN_CENTER, 0, 44 + i * 20)
  end
  lap_button = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(lap_button, g.P_WIDTH, 110); g.ui_set(lap_button, g.P_HEIGHT, 44)
  g.ui_align(lap_button, g.ALIGN_BOTTOM_MID, 0, -36)
  g.ui_on(lap_button, g.UI_CLICKED)
  show_state()
end
function on_frame() show_time() end
function on_event(ev, a, b)
  if ev == g.EV_UI and a == lap_button then
    if running then
      lap_count = lap_count + 1
      table.insert(laps, 1, elapsed())
      for i = 1, 3 do
        g.ui_set_text(lap_labels[i], g.P_TEXT,
          laps[i] and string.format("LAP %d   %s", lap_count - i + 1, fmt(laps[i])) or "")
      end
    else
      banked, laps, lap_count = 0, {}, 0
      for i = 1, 3 do g.ui_set_text(lap_labels[i], g.P_TEXT, "") end
      show_state()
    end
  elseif ev == g.EV_TOUCH_DOWN or (ev == g.EV_BUTTON and b == g.BTN_DOWN) then
    local now = g.sys_millis()
    if running then banked = banked + now - started_at else started_at = now end
    running = not running
    show_state()
  end
end
