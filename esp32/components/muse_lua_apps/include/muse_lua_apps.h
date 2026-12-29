/* Lua apps (CONFIG_MUSE_LUA_APPS): a Lua 5.4 alternative to the WebAssembly
 * apps (components/muse_apps), mirroring the apps API 1.5 groups as a Lua
 * `gadget` table. One app at a time on the shared app view
 * (muse_app_view.h); it ends on lua.stop, another lua.run, the power key,
 * the 2 s talk hold, a call or the video view.
 *
 * A script is plain Lua defining on_start() and optionally on_event(type,a,b),
 * on_frame() and on_stop(reason). Its first line may declare
 *   -- gadget: name=snake permissions=chat.read,chat.send,files.home,files.gadget
 * Without it the app has no chat or file permissions.
 *
 * Installed apps (lua.install/list/remove) live in the "apps" LittleFS
 * partition under /apps/lua and show in the shared launcher
 * (muse_app_launcher.h) beside any WebAssembly apps; only this engine's
 * apps show, because only it registers a provider. Opening one there and
 * ending it returns to the launcher. Like app.*, the commands are offered
 * only while Run apps is on in Settings.
 *
 * Console bench lines: "lua.begin", then "lua+=B64" pieces and "lua=B64"
 * (last piece, then run) or "lua.install" (install the staged script),
 * "lua.list", "lua.remove=ID", "lua.open=ID", "lua.launcher", "lua.stop",
 * "lua.status", "lua.event=TYPE,A,B" (inject an input event). Answered
 * with "@lua" lines.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*muse_lua_result_fn)(uint64_t session_generation, const char *request_id, cJSON *result);

void muse_lua_apps_start(muse_lua_result_fn send_result);
void muse_lua_apps_advertise(cJSON *commands);
bool muse_lua_apps_handles(const char *command);
cJSON *muse_lua_apps_command(const char *command, cJSON *params, const char *request_id,
                             uint64_t session_generation);
bool muse_lua_apps_console(const char *line);
void muse_lua_apps_vm_changed(void);

#ifdef __cplusplus
}
#endif
