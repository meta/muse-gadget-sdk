-- gadget: name=dashboard permissions=chat.read,chat.send
local g = gadget
local ACCENT = 0x00C8FF
local battery_arc, battery_label, chart, series, reply_label, ask_btn
local battery, accel, presses = -1, -1, 0
local function show_battery()
  if battery < 0 then return end
  local r = g.dev_read(battery)
  if type(r) == "table" and r[1] then
    g.ui_set(battery_arc, g.P_VALUE, math.floor(r[1]))
    g.ui_set_text(battery_label, g.P_TEXT, string.format("%d%%", math.floor(r[1])))
  end
end
local function show_reply()
  local id = g.chat_latest(0)
  if id > 0 and g.chat_info(id, g.CHAT_INFO_ROLE) == g.ROLE_MUSE then
    g.ui_set_text(reply_label, g.P_TEXT, g.chat_text(id))
  end
end
function on_start()
  local inset = g.sys_info(g.INFO_SAFE_INSET)
  local col = g.ui_create(g.W_OBJ, g.UI_ROOT)
  g.ui_set(col, g.P_WIDTH, 0x20000064); g.ui_set(col, g.P_HEIGHT, 0x20000064)
  g.ui_set(col, g.P_PAD_ALL, inset); g.ui_set(col, g.P_BG_OPA, 0); g.ui_set(col, g.P_BORDER_WIDTH, 0)
  g.ui_set(col, g.P_LAYOUT, g.LAYOUT_FLEX); g.ui_set(col, g.P_FLEX_FLOW, g.FLEX_COLUMN)
  g.ui_set(col, g.P_PAD_ROW, 6)
  battery_arc = g.ui_create(g.W_ARC, col)
  g.ui_set(battery_arc, g.P_WIDTH, 84); g.ui_set(battery_arc, g.P_HEIGHT, 84)
  g.ui_set(battery_arc, g.P_CLICKABLE, 0)
  g.ui_style(battery_arc, g.PART_INDICATOR, g.P_ARC_COLOR, ACCENT)
  g.ui_style(battery_arc, g.PART_KNOB, g.P_BG_OPA, 0)
  battery_label = g.ui_create(g.W_LABEL, battery_arc)
  g.ui_set_text(battery_label, g.P_TEXT, "--%")
  g.ui_align(battery_label, g.ALIGN_CENTER, 0, 0)
  chart = g.ui_create(g.W_CHART, col)
  g.ui_set(chart, g.P_WIDTH, 0x20000064); g.ui_set(chart, g.P_HEIGHT, 56)
  g.ui_set(chart, g.P_POINT_COUNT, 40)
  g.ui_set(chart, g.P_MIN_VALUE, 0); g.ui_set(chart, g.P_MAX_VALUE, 2000)
  series = g.ui_chart_series(chart, ACCENT)
  reply_label = g.ui_create(g.W_LABEL, col)
  g.ui_set(reply_label, g.P_WIDTH, 0x20000064)
  g.ui_set(reply_label, g.P_LONG_MODE, g.LONG_DOTS)
  g.ui_set(reply_label, g.P_TEXT_FONT, g.FONT_14)
  g.ui_set_text(reply_label, g.P_TEXT, "Ask Muse something")
  ask_btn = g.ui_create(g.W_BUTTON, col)
  g.ui_set_text(ask_btn, g.P_TEXT, "Say hi")
  g.ui_on(ask_btn, g.UI_CLICKED)
  battery = g.dev_find("battery")
  accel = g.dev_find("accel")
  if accel >= 0 then g.dev_open(accel, 20) end
  show_battery()
  g.sys_timer(1, 30000, 1)
  g.chat_open()
  -- A task waiting on the chat stream; on_event keeps the rest.
  g.spawn(function()
    while true do
      g.chat_next()
      show_reply()
    end
  end)
  g.spawn(function()
    local saved = g.state_load("presses")
    if type(saved) == "string" then presses = tonumber(saved) or presses end
  end)
end
function on_event(ev, a, b)
  if ev == g.EV_TIMER then
    show_battery()
  elseif ev == g.EV_DEV_DATA and a == accel and g.last_dev then
    local r = g.last_dev
    local m = math.abs(r[1] or 0) + math.abs(r[2] or 0) + math.abs(r[3] or 0)
    g.ui_chart_push(chart, series, math.floor(m * 1000))
  elseif ev == g.EV_UI and a == ask_btn then
    presses = presses + 1
    local n = presses
    -- Sequential awaits: the save lands before the send goes out.
    g.spawn(function()
      g.state_save("presses", tostring(n))
      g.chat_send("Hi from the dashboard")
    end)
  end
end
function on_stop()
  if accel >= 0 then g.dev_close(accel) end
  g.chat_close()
end
