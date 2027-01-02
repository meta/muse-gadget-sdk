-- gadget: name=canvas_effects
-- Animated canvas, double-buffered: every frame is drawn into the back
-- buffer and flipped with cv_present, so LVGL only ever reads a finished
-- frame. (Single-buffered this flickered: cv_* invalidated the whole
-- 480x480 canvas while it was being repainted. The WASM original sample
-- is a static gradient-card scene; this animated variant is ours.)
local g = gadget
local canvas, t = nil, 0
function on_start()
  local w, h = g.sys_info(g.INFO_SCREEN_WIDTH), g.sys_info(g.INFO_SCREEN_HEIGHT)
  canvas = g.ui_create(g.W_CANVAS, g.UI_ROOT)
  g.ui_set(canvas, g.P_WIDTH, w); g.ui_set(canvas, g.P_HEIGHT, h)
  g.ui_align(canvas, g.ALIGN_CENTER, 0, 0)
  g.cv_double_buffer(canvas, 1)
  g.sys_frame_rate(20)
end
function on_frame()
  local w, h = g.sys_info(g.INFO_SCREEN_WIDTH), g.sys_info(g.INFO_SCREEN_HEIGHT)
  t = t + 1
  g.cv_fill(canvas, 0x121214)
  for i = 1, 5 do
    local cx = w // 2 + math.floor(math.sin(t / 9 + i) * w / 4)
    local cy = h // 2 + math.floor(math.cos(t / 7 + i * 1.3) * h / 4)
    local colors = {0x5FA87D, 0x5E7FA6, 0xC7A252, 0xC05A50, 0x8E8CA8}
    g.cv_rect(canvas, cx - 26, cy - 26, 52, 52, 26, colors[i])
  end
  g.cv_text(canvas, 0, h - 40, w, g.FONT_14, 0xD8D5CC, g.TEXT_ALIGN_CENTER, "canvas effects")
  g.cv_present(canvas, 0)  -- full redraw next frame: skip the sync copy
end
