/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The shared apps launcher (CONFIG_MUSE_APP_VIEW): one list of the apps
 * installed on the gadget, whichever engine runs them. Each engine built
 * into the firmware (WebAssembly in components/muse_apps, Lua in
 * components/muse_lua_apps) registers a provider; only a registered
 * engine's apps are listed, so an app whose engine isn't in this firmware
 * never shows. Settings' Apps row (and the menu's) opens it through
 * muse_app_view_home(); tap an app to open it, hold one to remove it
 * (after asking), and an app opened here comes back here when it ends.
 */

#define MUSE_APP_LAUNCHER_ID_MAX 32
#define MUSE_APP_LAUNCHER_NAME_MAX 48
#define MUSE_APP_LAUNCHER_MAX 48 /* every engine's apps together */

typedef struct {
    char id[MUSE_APP_LAUNCHER_ID_MAX];
    char name[MUSE_APP_LAUNCHER_NAME_MAX];
} muse_app_launcher_entry_t;

typedef struct {
    const char *kind; /* "lua", "wasm": shown beside the name */
    /* The installed apps, in install order; any task. Returns how many. */
    int (*list)(muse_app_launcher_entry_t *out, int max);
    /* Open installed app id (it takes the app view; the launcher has
     * already given it up). False if it couldn't be opened. */
    bool (*launch)(const char *id);
    /* Remove installed app id. May finish later: the list refreshes. */
    bool (*remove)(const char *id);
} muse_app_launcher_provider_t;

/* Once per engine, at start. The first provider also becomes what
 * Settings' Apps row opens. */
void muse_app_launcher_register(const muse_app_launcher_provider_t *provider);

/* Show the launcher (any task; it has its own). An app that came from the
 * launcher calls this when it ends, to come back. */
void muse_app_launcher_show(void);
bool muse_app_launcher_is_open(void);

#ifdef __cplusplus
}
#endif
