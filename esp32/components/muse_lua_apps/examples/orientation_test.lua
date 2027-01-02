-- gadget: name=orientation_test
local g = gadget
local label, dev = nil, -1
function on_start()
  g.ui_set(g.UI_ROOT, g.P_BG_COLOR, 0x121214)
  label = g.ui_create(g.W_LABEL, g.UI_ROOT)
  g.ui_set(label, g.P_TEXT_FONT, g.FONT_20); g.ui_set(label, g.P_TEXT_COLOR, 0xD8D5CC)
  g.ui_set(label, g.P_TEXT_ALIGN, g.TEXT_ALIGN_CENTER)
  g.ui_set_text(label, g.P_TEXT, "orientation")
  g.ui_align(label, g.ALIGN_CENTER, 0, 0)
  dev = g.dev_find("orientation")
  if dev < 0 then dev = g.dev_find("accel") end
  if dev >= 0 then g.dev_open(dev, 10) else g.ui_set_text(label, g.P_TEXT, "no IMU") end
end
function on_event(ev, a, b)
  if ev == g.EV_DEV_DATA and g.last_dev then
    local r = g.last_dev
    if #r >= 7 then
      g.ui_set_text(label, g.P_TEXT,
        string.format("roll %.0f\npitch %.0f\nyaw %.0f", r[1] or 0, r[2] or 0, r[3] or 0))
    else
      g.ui_set_text(label, g.P_TEXT,
        string.format("%.2f  %.2f  %.2f", r[1] or 0, r[2] or 0, r[3] or 0))
    end
  end
end
function on_stop() if dev >= 0 then g.dev_close(dev) end end
