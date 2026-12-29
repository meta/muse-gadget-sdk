-- gadget: name=photo permissions=files.gadget
-- A picture from the gadget's own files (files.put it there first, e.g.
-- {"path": "workspace/gadgets/apps/photo/cat.jpg", "name": "photos/cat.jpg"}),
-- scaled to the screen. Tap to load it again.
local g = gadget
local img, label
local function load()
  g.ui_set_text(label, g.P_TEXT, "loading...")
  local rc = g.ui_image_load(img, "/photos/cat.jpg")
  if rc < 0 then g.ui_set_text(label, g.P_TEXT, "load refused: " .. rc) end
end
function on_start()
  local inset = g.sys_info(g.INFO_SAFE_INSET)
  local w = g.sys_info(g.INFO_SCREEN_WIDTH)
  local h = g.sys_info(g.INFO_SCREEN_HEIGHT)
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x000000)
  img = g.ui_create(g.W_IMAGE, g.UI_ROOT)
  g.ui_set(img, g.P_WIDTH, w); g.ui_set(img, g.P_HEIGHT, h)
  g.ui_set(img, g.P_INNER_ALIGN, g.IMAGE_CONTAIN)
  g.ui_align(img, g.ALIGN_CENTER, 0, 0)
  g.ui_on(img, g.UI_CLICKED)
  label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(label, g.P_TEXT_FONT, g.FONT_14); g.ui_set(label, g.P_TEXT_COLOR, 0xFFFFFF)
  g.ui_align(label, g.ALIGN_BOTTOM_MID, 0, -inset - 6)
  load()
end
function on_event(ev, a, b)
  if ev == g.EV_UI and a == img and b == g.UI_LOADED then
    g.ui_set_text(label, g.P_TEXT, "tap to reload")
  elseif ev == g.EV_UI and a == img and b == g.UI_LOAD_FAILED then
    g.ui_set_text(label, g.P_TEXT, "no /photos/cat.jpg on the gadget")
  elseif ev == g.EV_UI and a == img and b == g.UI_CLICKED then
    load()
  end
end
