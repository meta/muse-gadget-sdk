-- gadget: name=chat permissions=chat.read,chat.send
-- Latest reply big on screen; tap to send a hello; talk key records for Muse.
local g = gadget
local reply_label, mode_label, send_btn, close_btn
local function show_reply()
  local id = g.chat_latest(0)
  if id > 0 and g.chat_info(id, g.CHAT_INFO_ROLE) == g.ROLE_MUSE then
    g.ui_set_text(reply_label, g.P_TEXT, g.chat_text(id))
  end
end
function on_start()
  local inset = g.sys_info(g.INFO_SAFE_INSET)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  mode_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(mode_label, g.P_TEXT_FONT, g.FONT_14); g.ui_set(mode_label, g.P_TEXT_COLOR, 0x8E8CA8)
  g.ui_set_text(mode_label, g.P_TEXT, "chat")
  g.ui_align(mode_label, g.ALIGN_TOP_MID, 0, inset + 6)
  reply_label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(reply_label, g.P_WIDTH, g.sys_info(g.INFO_SCREEN_WIDTH) - inset * 2)
  g.ui_set(reply_label, g.P_TEXT_FONT, g.FONT_20); g.ui_set(reply_label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_set(reply_label, g.P_LONG_MODE, g.LONG_WRAP)
  g.ui_set_text(reply_label, g.P_TEXT, "Ask Muse something")
  g.ui_align(reply_label, g.ALIGN_CENTER, 0, -10)
  send_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(send_btn, g.P_WIDTH, 150); g.ui_set(send_btn, g.P_HEIGHT, 48)
  g.ui_set_text(send_btn, g.P_TEXT, "Say hi")
  g.ui_align(send_btn, g.ALIGN_BOTTOM_MID, 0, -inset - 12)
  g.ui_on(send_btn, g.UI_CLICKED)
  -- talk_key(1) gives the talk key back to recording, so the long-press
  -- exit hold no longer closes the app: it needs an on-screen Close.
  close_btn = g.ui_create(g.W_BUTTON, g.UI_ROOT)
  g.ui_set(close_btn, g.P_WIDTH, 104); g.ui_set(close_btn, g.P_HEIGHT, 48)
  g.ui_set_text(close_btn, g.P_TEXT, "Close")
  g.ui_align(close_btn, g.ALIGN_TOP_RIGHT, -inset - 8, inset + 8)
  g.ui_on(close_btn, g.UI_CLICKED)
  g.muse_talk_key(1)
  g.chat_open()
  g.sys_timer(1, 1000, 1)
end
function on_event(ev, a, b)
  if ev == g.EV_CHAT then
    show_reply()
  elseif ev == g.EV_TIMER then
    local modes = {[0] = "idle", "listening", "thinking", "speaking", "error"}
    g.ui_set_text(mode_label, g.P_TEXT, modes[g.muse_mode()] or "?")
    local cap = g.muse_caption()
    if type(cap) == "string" and cap ~= "" then g.ui_set_text(reply_label, g.P_TEXT, cap) end
  elseif ev == g.EV_UI and a == close_btn then
    g.sys_exit()
  elseif ev == g.EV_UI and a == send_btn then
    -- chat_send is await-only: the task waits for its result.
    g.spawn(function()
      local rc = g.chat_send("Hi from the chat app")
      if rc < 0 then g.ui_set_text(mode_label, g.P_TEXT, "send failed: " .. rc) end
    end)
  end
end
function on_stop() g.muse_talk_key(0); g.chat_close() end
