-- gadget: name=timer
-- Countdown: tap +/- to set minutes, tap START/PAUSE to run, long talk exits.
local g = gadget
local ring, time_label, state_label, minus_btn, plus_btn, start_btn
local total_ms, left_ms, running, ends_at = 5 * 60000, 5 * 60000, false, 0
local function show()
  local s = math.max(0, (left_ms + 999) // 1000)
  g.ui_set_text(time_label, g.P_TEXT, string.format("%02d:%02d", s // 60, s % 60))
  g.ui_set(ring, g.P_VALUE, total_ms > 0 and left_ms * 600 // total_ms or 0)
  g.ui_set_text(state_label, g.P_TEXT, running and "RUNNING" or (left_ms <= 0 and "DONE" or "READY"))
  g.ui_style(ring, g.PART_INDICATOR, g.P_ARC_COLOR, left_ms <= 0 and 0xC05A50 or 0x5FA87D)
  if start_btn then g.ui_set_text(start_btn, g.P_TEXT, running and "PAUSE" or "START") end
end
local function beep()
  local pcm = {}
  for i = 1, 3200 do
    local v = math.floor(9000 * math.sin(i * 2 * math.pi * 880 / 16000))
    pcm[#pcm + 1] = string.char(v & 0xFF, (v >> 8) & 0xFF)
  end
  g.snd_play(table.concat(pcm))
end
function on_start()
  local w = g.sys_info(g.INFO_SCREEN_WIDTH)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  ring = g.ui_create(g.W_ARC, g.UI_ROOT)
  g.ui_set(ring, g.P_WIDTH, w * 3 // 4); g.ui_set(ring, g.P_HEIGHT, w * 3 // 4)
  g.ui_set(ring, g.P_MIN_VALUE, 0); g.ui_set(ring, g.P_MAX_VALUE, 600)
  g.ui_set(ring, g.P_ARC_COLOR, 0x23232B); g.ui_set(ring, g.P_CLICKABLE, 0)
  g.ui_style(ring, g.PART_KNOB, g.P_BG_OPA, 0)
  g.ui_align(ring, g.ALIGN_CENTER, 0, -24)
  time_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(time_label, g.P_TEXT_FONT, g.FONT_28); g.ui_set(time_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(time_label, g.ALIGN_CENTER, 0, -34)
  state_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(state_label, g.P_TEXT_FONT, g.FONT_14); g.ui_set(state_label, g.P_TEXT_COLOR, 0x8E8CA8)
  g.ui_align(state_label, g.ALIGN_CENTER, 0, 10)
  start_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(start_btn, g.P_WIDTH, 168); g.ui_set(start_btn, g.P_HEIGHT, 56)
  g.ui_align(start_btn, g.ALIGN_CENTER, 0, 66); g.ui_on(start_btn, g.UI_CLICKED)
  minus_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(minus_btn, g.P_WIDTH, 128); g.ui_set(minus_btn, g.P_HEIGHT, 64)
  g.ui_set_text(minus_btn, g.P_TEXT, "-1m")
  g.ui_align(minus_btn, g.ALIGN_BOTTOM_MID, -78, -24); g.ui_on(minus_btn, g.UI_CLICKED)
  plus_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(plus_btn, g.P_WIDTH, 128); g.ui_set(plus_btn, g.P_HEIGHT, 64)
  g.ui_set_text(plus_btn, g.P_TEXT, "+1m")
  g.ui_align(plus_btn, g.ALIGN_BOTTOM_MID, 78, -24); g.ui_on(plus_btn, g.UI_CLICKED)
  show()
end
function on_frame()
  if not running then return end
  left_ms = ends_at - g.sys_millis()
  if left_ms <= 0 then
    left_ms, running = 0, false
    g.sys_frame_rate(0)
    beep()
  end
  show()
end
function on_event(ev, a, b)
  if ev == g.EV_UI and (a == minus_btn or a == plus_btn) and not running then
    total_ms = math.max(60000, math.min(99 * 60000, total_ms + (a == plus_btn and 60000 or -60000)))
    left_ms = total_ms
    show()
  elseif (ev == g.EV_UI and a == start_btn) or (ev == g.EV_BUTTON and b == g.BTN_DOWN) then
    if left_ms <= 0 then left_ms = total_ms end
    running = not running
    if running then ends_at = g.sys_millis() + left_ms end
    g.sys_frame_rate(running and 10 or 0)
    show()
  end
end
