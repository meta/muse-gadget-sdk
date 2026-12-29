-- gadget: name=hello
local g = gadget
local colors = {0x5FA87D, 0x5E7FA6, 0xC7A252, 0xC05A50}
local spinner, count, color, seconds = nil, nil, 1, 0
local function show_color()
  g.ui_style(spinner, g.PART_INDICATOR, g.P_ARC_COLOR, colors[color])
  g.ui_set(count, g.P_TEXT_COLOR, colors[color])
end
function on_start()
  local w, h = g.sys_info(g.INFO_SCREEN_WIDTH), g.sys_info(g.INFO_SCREEN_HEIGHT)
  local size = math.min(w, h) * 3 // 4
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  spinner = g.ui_create(g.W_SPINNER, g.UI_ROOT)
  g.ui_set(spinner, g.P_WIDTH, size); g.ui_set(spinner, g.P_HEIGHT, size)
  g.ui_set(spinner, g.P_ARC_COLOR, 0x23232B)
  g.ui_align(spinner, g.ALIGN_CENTER, 0, 0)
  local title = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set_text(title, g.P_TEXT, "Hello from Muse")
  g.ui_set(title, g.P_TEXT_FONT, g.FONT_20)
  g.ui_set(title, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_align(title, g.ALIGN_CENTER, 0, -36)
  count = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(count, g.P_TEXT_FONT, g.FONT_28)
  g.ui_set_text(count, g.P_TEXT, "0")
  g.ui_align(count, g.ALIGN_CENTER, 0, 20)
  show_color()
  g.sys_timer(1, 1000, 1)
  g.sys_log("hello: started")
end
function on_event(ev, a, b)
  if ev == g.EV_TIMER then
    seconds = seconds + 1
    g.ui_set_text(count, g.P_TEXT, tostring(seconds))
  elseif ev == g.EV_TOUCH_DOWN or (ev == g.EV_BUTTON and b == g.BTN_DOWN) then
    color = color % #colors + 1
    show_color()
  end
end
