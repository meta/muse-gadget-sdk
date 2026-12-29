# Lua apps

A Lua 5.4 alternative to the WebAssembly apps (`components/muse_apps`),
mirroring the apps API 1.5 groups as a `gadget` Lua table. Build with
`MUSE_LUA_APPS=1 tools/muse/board.sh build|flash <board>`; it can be
built beside `MUSE_APPS=1`, and starting one engine's app stops the
other's (one app view).

A script defines `on_start()` and optionally `on_event(ev,a,b)`,
`on_frame()`, `on_stop(reason)`. First line may declare
`-- gadget: name=snake permissions=chat.read,chat.send,files.home,files.gadget`.
Run it with the `lua.run` command (`script` inline or `path` to a .lua
file on the VM), `lua.stop`, `lua.status`; or over USB console:
`lua.begin`, `lua+=B64` pieces, `lua=B64` to run, `lua.event=TYPE,A,B`.
Installed apps (`lua.install/list/remove`) live in the "apps" LittleFS
partition under /apps/lua and show in the shared launcher beside any
WebAssembly apps.

Sandbox: base/table/string/math/utf8/coroutine only (no io/os/package/
debug/load), 1 MB PSRAM allocator cap, per-callback instruction hook
(4M on start, 1M per callback). Full-screen app view; power key, 2 s
talk hold, call or video ends the app.

Bindings: sys_* (millis/time/log/info/random/timer/frame_rate/exit/
brightness), ui_* (create/delete/clean/set/get/set_text/get_text/on/
align/align_to/set_parent/text_width/span/style/style_create/style_set/
style_add/animate/animate_stop/scroll_to_view/chart_series/chart_push/
image_load/image_set), cv_* (fill/opa/rect/rect_style/border/line/arc/
triangle/text/pixels, plus cv_double_buffer/cv_present: draw into a
second PSRAM buffer (w*h*2 bytes) and flip, so LVGL only reads finished
frames; and sprites: cv_sprite_map(rows, palette [, scale]) pre-renders
an ASCII-art pixel map (characters missing from the palette are
transparent) or cv_sprite_pixels(w, h, rgb565 [, key]) into PSRAM,
cv_blit(canvas, sprite, x, y) copies it in with one memcpy per opaque
row run, no LVGL layer, cv_sprite_size/free manage handles),
muse_mode/caption/talk_key, chat_open/close/latest/info/text/send,
file_read, state_save/load, dev_count/name/find/describe/read/open/
close/call/field/take/action/event, snd_play/stop, spawn/sleep/
wait_event/chat_next/dev_next, plus the API
constants (EV_*, W_*, P_*, ALIGN_*, FONT_*, BUTTON_*, ...).

Differences from WASM apps, deliberate for now:
- Streamed device readings arrive in `gadget.last_dev` with
  EV_DEV_DATA (and as dev_next's return value), instead of caller
  buffers.
- No LVGL-native API; the widget set is obj/label/button/image/arc/bar/
  slider/switch/checkbox/spinner/chart/canvas.
- `dev_find` returns a 0-based index (>= 0) or a negative error.
- A chat subscription line over 256 KB is skipped whole (the WASM
  parser streams); the opening approvals snapshot is tens of KB.

Examples in `examples/`: hello, stopwatch, timer, chat, dashboard,
whoopie, canvas_effects, orientation_test (migrated from the WASM
examples), snake, shmup (IMU-controlled shoot-em-up; needs the QMI8658
devices), photo (ui_image_load from the gadget's own files).
