-- gadget: name=whoopie
-- Tap: the cushion squashes and plays pfft.raw from the VM app folder
-- (workspace/gadgets/apps/whoopie/pfft.raw, 16 kHz mono s16, <=64 KB);
-- without the file it synthesizes a short buzz instead.
local g = gadget
local body, word, caption, pcm = nil, nil, nil, nil
local function obj(parent, color)
  local o = g.ui_create(g.W_OBJ, parent)
  g.ui_set(o, g.P_RADIUS, g.RADIUS_CIRCLE)
  g.ui_set(o, g.P_BG_COLOR, color)
  g.ui_set(o, g.P_BORDER_WIDTH, 0); g.ui_set(o, g.P_PAD_ALL, 0)
  g.ui_set(o, g.P_CLICKABLE, 0)
  return o
end
local function buzz()
  local parts = {}
  for i = 1, 8000 do
    local f = 160 - i * 90 // 8000
    local v = math.floor(10000 * math.sin(i * 2 * math.pi * f / 16000) * (1 - i / 8000))
    parts[#parts + 1] = string.char(v & 0xFF, (v >> 8) & 0xFF)
  end
  return table.concat(parts)
end
function on_start()
  local s = g.sys_info(g.INFO_SCREEN_WIDTH)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  body = obj(g.UI_ROOT, 0xC05A50)
  g.ui_set(body, g.P_WIDTH, s * 44 // 100); g.ui_set(body, g.P_HEIGHT, s * 32 // 100)
  g.ui_align(body, g.ALIGN_CENTER, 0, 0)
  local neck = obj(body, 0x9C463E)
  g.ui_set(neck, g.P_WIDTH, s // 10); g.ui_set(neck, g.P_HEIGHT, s // 14)
  g.ui_align(neck, g.ALIGN_LEFT_MID, -s // 16, 0)
  word = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(word, g.P_TEXT_FONT, g.FONT_28); g.ui_set(word, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_set_text(word, g.P_TEXT, "Whoopie")
  g.ui_align(word, g.ALIGN_CENTER, 0, -s // 3)
  caption = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(caption, g.P_TEXT_FONT, g.FONT_14); g.ui_set(caption, g.P_TEXT_COLOR, 0x8E8CA8)
  g.ui_set_text(caption, g.P_TEXT, "tap it")
  g.ui_align(caption, g.ALIGN_CENTER, 0, s // 3)
  -- file_read is await-only: a task waits for the string (or nil,err).
  g.spawn(function()
    local data = g.file_read("pfft.raw", 0) -- relative to the app folder
    if data then
      pcm = data
      g.ui_set_text(caption, g.P_TEXT, "tap it")
    end
  end)
end
function on_event(ev, a, b)
  if ev == g.EV_TOUCH_DOWN or (ev == g.EV_BUTTON and b == g.BTN_DOWN) then
    local s = g.sys_info(g.INFO_SCREEN_WIDTH)
    g.ui_animate(body, g.P_WIDTH, s * 54 // 100, 180, g.EASE_OUT)
    g.ui_animate(body, g.P_HEIGHT, s * 19 // 100, 180, g.EASE_OUT)
    g.ui_set_text(caption, g.P_TEXT, "pfft!")
    g.snd_play(pcm or buzz())
    g.sys_timer(1, 700, 0)
  elseif ev == g.EV_TIMER then
    local s = g.sys_info(g.INFO_SCREEN_WIDTH)
    g.ui_animate(body, g.P_WIDTH, s * 44 // 100, 400, g.EASE_OUT)
    g.ui_animate(body, g.P_HEIGHT, s * 32 // 100, 400, g.EASE_OUT)
    g.ui_set_text(caption, g.P_TEXT, "tap it")
  end
end
