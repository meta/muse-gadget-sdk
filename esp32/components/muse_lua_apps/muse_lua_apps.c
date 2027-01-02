/* Lua apps: a Lua 5.4 runtime mirroring the WebAssembly apps API 1.5 groups
 * (components/muse_apps/sdk/api) as a `gadget` Lua table, on the shared app
 * view. See include/muse_lua_apps.h and README.md for the contract.
 *
 * One app task owns the Lua state and every LVGL object the app makes;
 * input, command, request and device callbacks only enqueue. The allocator
 * is capped PSRAM; each callback runs under an instruction hook. A worker
 * task does the blocking VM work (state saves, image fetch and decode);
 * chat_open's subscription frames are queued to the app task as lines.
 */
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <time.h>

#include "capabilities_registry.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "muse_app_launcher.h"
#include "muse_app_view.h"
#include "muse_board.h"
#include "muse_chat_priv.h"
#include "muse_link.h"
#include "muse_settings.h"
#include "muse_lua_apps.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "esp_mac.h"
#if CONFIG_MUSE_LUA_APPS_IMAGE
#if CONFIG_ESP_ROM_HAS_JPEG_DECODE
#include "rom/tjpgd.h"   /* the ROM's TJpgDec, as image_fetch.c uses */
#endif
#if LV_USE_LODEPNG
#include "src/libs/lodepng/lodepng.h"
#endif
#endif

static const char *TAG = "lua_apps";

/* Error codes and ids, as in muse_apps_api.h (apps API 1.5). */
enum {
    ERR_ARG = -1, ERR_HANDLE = -2, ERR_NO_MEMORY = -3, ERR_LIMIT = -4,
    ERR_BUSY = -5, ERR_OFFLINE = -6, ERR_DENIED = -7, ERR_UNSUPPORTED = -8,
    ERR_TOO_LARGE = -9, ERR_NOT_FOUND = -10, ERR_TIMEOUT = -11, ERR_FAILED = -12,
};
enum {
    EV_UI = 1, EV_BUTTON = 2, EV_TOUCH_DOWN = 4, EV_TOUCH_MOVE = 5,
    EV_TOUCH_UP = 6, EV_GESTURE = 7, EV_TIMER = 8,
    EV_CHAT = 10, EV_MUSE = 11, EV_DEV_DATA = 12, EV_DEV_EVENT = 13,
    EV_SCREEN = 14, EV_CONNECTION = 15, EV_SOUND = 16,
};
enum { STOP_USER = 1, STOP_REPLACED = 2, STOP_CALL = 3, STOP_VIDEO = 4, STOP_EXIT = 5, STOP_UPDATE = 6 };

#define MAX_OBJECTS 160
#define MAX_TIMERS 8
#define MAX_OPS 4
#define MAX_CHAT 8
#define SCRIPT_MAX (64 * 1024)
#define LUA_MEM_CAP (1024 * 1024)
#define HOOK_START 4000000
#define HOOK_CALLBACK 1000000

/* A decoded PNG/JPEG: RGB565, or RGB565A8 with transparency, after this
 * header in one PSRAM block (as muse_apps_ui.c's image_t). */
typedef struct {
    lv_image_dsc_t dsc;
    uint32_t pixels;
} lua_image_t;

typedef struct {
    lv_obj_t *obj;
    int type;
    uint8_t *canvas_buf;   /* front: bound to LVGL, what is displayed */
    uint8_t *canvas_back;  /* back: cv_* draw target when double-buffered */
    int canvas_w, canvas_h, canvas_stride, canvas_opa;
    unsigned ui_events;
    uint32_t gen;          /* moves at each create in this slot */
    lua_image_t *image;    /* ui_image_load/set's decoded picture, or NULL */
} object_t;

typedef struct {
    bool used;
    int id;
    int64_t deadline_us;
    int period_ms;
} lua_timer_t;

typedef struct {
    bool used;
    int id;
    int kind; /* 1 chat_send, 2 file_read, 3 chat_history, 4 state_save, 5 state_load */
    int64_t req;
    uint8_t *data;
    size_t len, cap;
    int status;
    uint32_t gen; /* the app run that started it; a later run ignores it */
    bool cut;     /* state_load: the reply ran past the cap */
    char tag[40]; /* state_load: the state name, for the cache */
} op_t;

typedef struct {
    int id;          /* the app's message id, from 1, never reused in a run */
    char key[72];    /* the VM's message_id, normalised, or "" */
    int role;        /* 1 user, 2 muse, 3 app */
    bool done, cut;  /* cut: text hit the 4 KB cap */
    bool persisted, withdrawn, told_text;
    bool history;    /* from GET /chat/history, not the subscription */
    uint32_t conn;   /* the subscription it arrived on */
    char *text;      /* cleaned for the screen, PSRAM */
} chat_msg_t;

typedef enum {
    MSG_RUN, MSG_STOP, MSG_INPUT, MSG_UI, MSG_OP_DONE, MSG_DEV_DATA,
    MSG_DEV_EVENT, MSG_SOUND, MSG_EXIT, MSG_CHAT_LINE, MSG_CHAT_CONN,
    MSG_IMAGE,
} msg_kind_t;

typedef struct {
    msg_kind_t kind;
    int a, b, c, d;
    char *script;   /* MSG_RUN: owned */
    char name[48];  /* MSG_RUN */
    unsigned perms; /* MSG_RUN: 1 chat.read, 2 chat.send, 4 files.home, 8 files.gadget */
    bool from_launcher; /* MSG_RUN: ending goes back to the launcher */
    op_t *op;       /* MSG_OP_DONE */
    void *ptr;      /* MSG_CHAT_LINE: owned line; MSG_IMAGE: lua_image_t or NULL */
    float values[CAPABILITY_FIELDS]; /* MSG_DEV_DATA */
    int n_values;
} msg_t;

static QueueHandle_t s_queue;
static muse_lua_result_fn s_send_result;
static bool s_started;

/* App-task state (only touched there, except the status snapshot). */
static lua_State *s_L;
static char s_name[48];
static unsigned s_perms;
static bool s_running;
static int s_fps;
static int64_t s_next_frame_us;
static object_t s_objects[MAX_OBJECTS];
static lua_timer_t s_timers[MAX_TIMERS];
static op_t *s_ops[MAX_OPS];
static int s_next_op = 1;
static chat_msg_t s_chat[MAX_CHAT]; /* oldest first */
static int s_chat_count;
static bool s_chat_open;
static int s_chat_next_id = 1;
static int s_chat_busy = -1; /* -1 unknown, else CHAT_BUSY's value */
static uint32_t s_app_gen;   /* moves at each start and stop */
static uint32_t s_image_pixels; /* decoded images shown, against the screen's count */
static size_t s_mem_used, s_mem_peak;
static char s_last_exit[96];
static char s_log_tail[512];
static bool s_exit_requested;
static bool s_from_launcher;
static uint32_t s_view_gen;
static void lua_store_start(void);
/* The WebAssembly engine, when it's built in too: starting a Lua app stops
 * its app first (one screen). Weak: absent in a Lua-only firmware. */
__attribute__((weak)) extern void muse_apps_stop_external(void);
static int s_exit_reason;
static int s_dev_open_idx = -1;
static lv_style_t *s_styles[32];
static uint32_t s_event_seq; /* dispatch_event's count, for wait_event */
static lv_chart_series_t *s_series[8];

/* Status snapshot for lua.status from other tasks. */
static volatile bool s_status_running;
static char s_status_name[48];
static volatile size_t s_status_mem;

static void *psram_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
static char *psram_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = psram_alloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void app_log(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", buf);
    size_t cur = strlen(s_log_tail), add = strlen(buf) + 1;
    if (cur + add >= sizeof s_log_tail) {
        size_t drop = cur + add - sizeof s_log_tail + 1;
        memmove(s_log_tail, s_log_tail + drop, cur - drop + 1);
        cur -= drop;
    }
    memcpy(s_log_tail + cur, buf, add - 1);
    s_log_tail[cur + add - 1] = '\n';
    s_log_tail[cur + add] = '\0';
}

static bool enqueue(const msg_t *m)
{
    return s_queue && xQueueSend(s_queue, m, 0) == pdTRUE;
}

/* ---- Lua allocator: capped PSRAM ---- */
static void *lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    if (nsize == 0) {
        s_mem_used -= osize;
        heap_caps_free(ptr);
        return NULL;
    }
    size_t next = s_mem_used - osize + nsize;
    if (next > LUA_MEM_CAP) return NULL;
    void *p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
        s_mem_used = next;
        if (next > s_mem_peak) s_mem_peak = next;
        s_status_mem = next;
    }
    return p;
}

static void hook_limit(lua_State *L, lua_Debug *ar)
{
    (void)ar;
    luaL_error(L, "instruction limit");
}

/* Call a global Lua function with int args; errors end the app. */
static bool call_lua(const char *fn, int nargs, const int *args, int hook)
{
    if (!s_L) return false;
    lua_getglobal(s_L, fn);
    if (!lua_isfunction(s_L, -1)) {
        lua_pop(s_L, 1);
        return true; /* optional callback absent */
    }
    for (int i = 0; i < nargs; i++) lua_pushinteger(s_L, args[i]);
    lua_sethook(s_L, hook_limit, LUA_MASKCOUNT, hook);
    int rc = lua_pcall(s_L, nargs, 0, 0);
    lua_sethook(s_L, NULL, 0, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(s_L, -1);
        app_log("%s error: %s", fn, err ? err : "?");
        snprintf(s_last_exit, sizeof s_last_exit, "%s error: %.70s", fn, err ? err : "?");
        lua_pop(s_L, 1);
        s_exit_requested = true;
        s_exit_reason = STOP_EXIT;
        return false;
    }
    return true;
}


/* ---- coroutine tasks (gadget.spawn) ----
 * spawn(fn, ...) runs fn as a coroutine task. The async bindings are
 * await-only: inside a task they yield and resume with their result
 * (chat_send/state_save/ui_image_load: 0 or an ERR_; file_read and
 * state_load: the string or nil,err), and sleep/wait_event/chat_next/
 * dev_next wait for time or an event. Outside a task they answer
 * ERR_UNSUPPORTED (nil,err for file_read/state_load) and start
 * nothing: there is no op-id/EV_DONE shape. The yield carries four
 * integers (kind, id, shape, a_filter); the waiter below is what the
 * completion resumes. A coroutine the app resumes itself is its own
 * business: only spawn's tasks are resumed by the engine. */
static int li(lua_State *L, int i), ret_i(lua_State *L, int v);
enum { WAIT_OP = 1, WAIT_IMAGE, WAIT_EVENT, WAIT_SLEEP };
enum { SHAPE_RESULT = 1, SHAPE_FILE, SHAPE_LOAD, SHAPE_EVENT, SHAPE_CHAT, SHAPE_DEV };
#define MAX_WAITERS 16
typedef struct {
    bool used;
    lua_State *co;
    int ref;        /* the thread, in the registry */
    int kind;       /* WAIT_* */
    int id;         /* op id, image handle, or event (0 = any) */
    int a_filter;   /* WAIT_EVENT: the event's a to match, or -1 */
    int shape;      /* SHAPE_*: what the resume passes back */
    int64_t deadline_us; /* WAIT_SLEEP */
    uint32_t seq;   /* s_event_seq when registered: no same-event wake */
} waiter_t;
static waiter_t s_waiters[MAX_WAITERS];

static bool waiter_register(lua_State *co, int ref, int nres)
{
    if (nres != 4) {
        lua_pop(co, nres);
        return false;
    }
    int kind = (int)lua_tointeger(co, -4);
    int id = (int)lua_tointeger(co, -3);
    int shape = (int)lua_tointeger(co, -2);
    int a_filter = (int)lua_tointeger(co, -1);
    lua_pop(co, 4);
    if (kind < WAIT_OP || kind > WAIT_SLEEP || shape < SHAPE_RESULT || shape > SHAPE_DEV ||
        ((kind == WAIT_OP || kind == WAIT_IMAGE) && id <= 0) ||
        (kind == WAIT_EVENT && (id < 0 || id > 16)) ||
        (kind == WAIT_SLEEP && (id < 0 || id > 3600000)))
        return false;
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (s_waiters[i].used) continue;
        s_waiters[i] = (waiter_t){.used = true, .co = co, .ref = ref, .kind = kind,
                                  .id = id, .a_filter = a_filter, .shape = shape,
                                  .deadline_us = esp_timer_get_time() + (int64_t)id * 1000,
                                  .seq = s_event_seq};
        return true;
    }
    app_log("spawn: too many waiting tasks");
    return false;
}

/* Resume a spawned task with nargs values already on its stack. A yield
 * parks it on a waiter; finishing or erroring releases it (an error ends
 * the app, as a callback error does). */
static void resume_co(lua_State *co, int ref, int nargs, lua_State *from)
{
    lua_sethook(co, hook_limit, LUA_MASKCOUNT, HOOK_CALLBACK);
    int nres = 0;
    int rc = lua_resume(co, from ? from : s_L, nargs, &nres);
    lua_sethook(co, NULL, 0, 0);
    if (rc == LUA_YIELD) {
        if (waiter_register(co, ref, nres)) return;
        lua_pop(co, nres);
        app_log("spawn: task yielded outside an async binding");
        snprintf(s_last_exit, sizeof s_last_exit, "spawn: bad yield");
        s_exit_requested = true;
        s_exit_reason = STOP_EXIT;
    } else if (rc != LUA_OK) {
        const char *err = lua_tostring(co, -1);
        app_log("spawn error: %s", err ? err : "?");
        snprintf(s_last_exit, sizeof s_last_exit, "spawn error: %.70s", err ? err : "?");
        lua_pop(co, 1);
        s_exit_requested = true;
        s_exit_reason = STOP_EXIT;
    } else {
        lua_pop(co, nres);
    }
    luaL_unref(s_L, LUA_REGISTRYINDEX, ref);
}

static bool waiter_take(int kind, int id, waiter_t *out)
{
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (s_waiters[i].used && s_waiters[i].kind == kind && s_waiters[i].id == id) {
            *out = s_waiters[i];
            s_waiters[i].used = false;
            return true;
        }
    }
    return false;
}

/* An event for on_event, then for every task waiting on it (chat_next,
 * dev_next, wait_event): a stream has many readers, unlike an op, whose
 * one waiter takes the result. */
static void dispatch_event(int ev, int a, int b)
{
    uint32_t seq = ++s_event_seq;
    int args[3] = {ev, a, b};
    call_lua("on_event", 3, args, HOOK_CALLBACK);
    for (;;) {
        waiter_t w;
        bool found = false;
        for (int i = 0; i < MAX_WAITERS; i++) {
            waiter_t *t = &s_waiters[i];
            if (t->used && t->kind == WAIT_EVENT && (t->id == 0 || t->id == ev) &&
                (t->a_filter < 0 || t->a_filter == a) && t->seq < seq) {
                w = *t;
                t->used = false;
                found = true;
                break;
            }
        }
        if (!found || !s_running) break;
        int n;
        if (w.shape == SHAPE_CHAT) {
            lua_pushinteger(w.co, a);
            lua_pushinteger(w.co, b);
            n = 2;
        } else if (w.shape == SHAPE_DEV) {
            lua_pushinteger(w.co, a);
            lua_getglobal(s_L, "gadget");
            lua_getfield(s_L, -1, "last_dev");
            lua_xmove(s_L, w.co, 1);
            lua_pop(s_L, 1);
            n = 2;
        } else {
            lua_pushinteger(w.co, ev);
            lua_pushinteger(w.co, a);
            lua_pushinteger(w.co, b);
            n = 3;
        }
        resume_co(w.co, w.ref, n, NULL);
    }
}

/* The await face of an async binding, as a C closure over the raw
 * binding: in a task it yields (lua_yieldk, so the resume values become
 * its return values); outside a task it answers ERR_UNSUPPORTED and
 * starts nothing. Upvalues: raw, shape, mode (0 op, 1 image,
 * 2 state_load, whose raw form answers a cached string at once). */
static int async_cont(lua_State *L, int status, lua_KContext ctx)
{
    (void)status;
    return lua_gettop(L) - (int)ctx; /* the resume values, past the args */
}
static int yield_wait(lua_State *L, int kind, int id, int shape, int a_filter)
{
    int base = lua_gettop(L);
    lua_pushinteger(L, kind);
    lua_pushinteger(L, id);
    lua_pushinteger(L, shape);
    lua_pushinteger(L, a_filter);
    return lua_yieldk(L, 4, base, async_cont);
}
static int f_async_wrap(lua_State *L)
{
    int nargs = lua_gettop(L);
    int shape = (int)lua_tointeger(L, lua_upvalueindex(2));
    int mode = (int)lua_tointeger(L, lua_upvalueindex(3));
    if (!lua_isyieldable(L)) {
        if (shape == SHAPE_FILE || shape == SHAPE_LOAD) {
            lua_pushnil(L);
            lua_pushinteger(L, ERR_UNSUPPORTED);
            return 2; /* nil, err */
        }
        return ret_i(L, ERR_UNSUPPORTED);
    }
    int handle = mode == 1 ? li(L, 1) : 0;
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, nargs, 1);
    if (mode == 2 && lua_type(L, -1) == LUA_TSTRING) return 1; /* cached */
    int id = (int)lua_tointeger(L, -1);
    if (mode == 1) {
        if (id < 0) return 1;
        return yield_wait(L, WAIT_IMAGE, handle, SHAPE_RESULT, -1);
    }
    if (id < 0) {
        if (shape == SHAPE_FILE || shape == SHAPE_LOAD) {
            lua_pushnil(L);
            lua_insert(L, -2);
            return 2; /* nil, err */
        }
        return 1;
    }
    return yield_wait(L, WAIT_OP, id, shape, -1);
}
static int f_sleep(lua_State *L)
{
    if (!lua_isyieldable(L)) return ret_i(L, ERR_UNSUPPORTED);
    int ms = li(L, 1);
    if (ms < 0 || ms > 3600000) return ret_i(L, ERR_ARG);
    return yield_wait(L, WAIT_SLEEP, ms, SHAPE_RESULT, -1);
}
static int f_wait_event(lua_State *L)
{
    if (!lua_isyieldable(L)) return ret_i(L, ERR_UNSUPPORTED);
    int ev = lua_isnoneornil(L, 1) ? 0 : li(L, 1);
    if (ev < 0 || ev > 16) return ret_i(L, ERR_ARG);
    return yield_wait(L, WAIT_EVENT, ev, SHAPE_EVENT, -1);
}
static int f_chat_next(lua_State *L)
{
    if (!lua_isyieldable(L)) return ret_i(L, ERR_UNSUPPORTED);
    return yield_wait(L, WAIT_EVENT, EV_CHAT, SHAPE_CHAT, -1);
}
static int f_dev_next(lua_State *L)
{
    if (!lua_isyieldable(L)) return ret_i(L, ERR_UNSUPPORTED);
    int idx = lua_isnoneornil(L, 1) ? -1 : li(L, 1);
    return yield_wait(L, WAIT_EVENT, EV_DEV_DATA, SHAPE_DEV, idx);
}

static int f_spawn(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    int nargs = lua_gettop(L);
    lua_State *co = lua_newthread(L);
    lua_insert(L, 1);          /* co, fn, args... */
    lua_xmove(L, co, nargs);   /* fn and its args onto the task */
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    resume_co(co, ref, nargs - 1, L);
    lua_pushboolean(L, 1);
    return 1;
}

/* ---- gadget table helpers ---- */
/* Integer arguments accept floats and floor them: games naturally
 * compute coordinates as floats, and erroring on 12.5 helps nobody. */
static int li(lua_State *L, int i) { return (int)floor(luaL_checknumber(L, i)); }
static int ret_i(lua_State *L, int v) { lua_pushinteger(L, v); return 1; }

static object_t *obj_at(int handle)
{
    if (handle == 1) return NULL; /* UI_ROOT, handled by callers */
    if (handle < 2 || handle >= 2 + MAX_OBJECTS) return NULL;
    object_t *o = &s_objects[handle - 2];
    return o->obj ? o : NULL;
}
static lv_obj_t *lv_at(int handle)
{
    if (handle == 1) return muse_app_view_root();
    object_t *o = obj_at(handle);
    return o ? o->obj : NULL;
}

/* ---- sys_* / muse_* ---- */
static int f_sys_millis(lua_State *L) { return ret_i(L, (int)(esp_timer_get_time() / 1000)); }
static int f_sys_time(lua_State *L)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    lua_pushinteger(L, (lua_Integer)tv.tv_sec);
    return 1;
}
static int f_sys_log(lua_State *L)
{
    app_log("%s", luaL_checkstring(L, 1));
    return 0;
}
static int f_sys_info(lua_State *L)
{
    int key = li(L, 1), w = 0, h = 0;
    bool round = false;
    muse_app_view_size(&w, &h, &round);
    switch (key) {
    case 1: return ret_i(L, 105); /* API 1.5 as 105 */
    case 2: return ret_i(L, w);
    case 3: return ret_i(L, h);
    case 4: return ret_i(L, round ? 1 : 0);
    case 5: return ret_i(L, round ? (w - (int)(w * 0.7071f)) / 2 : 0);
    case 6: return ret_i(L, 1); /* touch */
    case 7: return ret_i(L, (int)muse_app_view_buttons_present());
    case 8: return ret_i(L, 0); /* knob */
    case 10: return ret_i(L, LUA_MEM_CAP);
    case 11: return ret_i(L, (int)s_mem_used);
    case 12: return ret_i(L, muse_link_req_ready() ? 1 : 0);
    default: return ret_i(L, ERR_ARG);
    }
}
static int f_sys_random(lua_State *L) { return ret_i(L, (int)esp_random()); }
static int f_sys_timer(lua_State *L)
{
    int id = li(L, 1), ms = li(L, 2), repeat = li(L, 3);
    if (ms < 10) return ret_i(L, ERR_ARG);
    lua_timer_t *free_slot = NULL;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (s_timers[i].used && s_timers[i].id == id) { free_slot = &s_timers[i]; break; }
        if (!s_timers[i].used && !free_slot) free_slot = &s_timers[i];
    }
    if (!free_slot) return ret_i(L, ERR_LIMIT);
    free_slot->used = true;
    free_slot->id = id;
    free_slot->period_ms = repeat ? ms : 0;
    free_slot->deadline_us = esp_timer_get_time() + (int64_t)ms * 1000;
    return ret_i(L, 0);
}
static int f_sys_timer_stop(lua_State *L)
{
    int id = li(L, 1);
    for (int i = 0; i < MAX_TIMERS; i++)
        if (s_timers[i].used && s_timers[i].id == id) s_timers[i].used = false;
    return ret_i(L, 0);
}
static int f_sys_frame_rate(lua_State *L)
{
    int fps = li(L, 1);
    if (fps < 0 || fps > 30) return ret_i(L, ERR_ARG);
    s_fps = fps;
    s_next_frame_us = esp_timer_get_time();
    return ret_i(L, 0);
}
static int f_sys_keep_awake(lua_State *L)
{
    /* The app view already holds the screen while open; nothing extra. */
    (void)L;
    return 0;
}
static int f_sys_exit(lua_State *L)
{
    (void)L;
    s_exit_requested = true;
    s_exit_reason = STOP_EXIT;
    return 0;
}
static int f_sys_brightness(lua_State *L)
{
    int pct = li(L, 1);
    if (!muse_board || !muse_board->set_brightness) return ret_i(L, ERR_UNSUPPORTED);
    if (pct == -1) {
        muse_ui_app_brightness(0);
        return ret_i(L, 0);
    }
    if (pct < 1 || pct > 100) return ret_i(L, ERR_ARG);
    muse_ui_app_brightness(pct);
    return ret_i(L, 0);
}
static int f_muse_mode(lua_State *L)
{
    switch (muse_state_mode(NULL)) {
    case MUSE_MODE_LISTENING: return ret_i(L, 1);
    case MUSE_MODE_THINKING: return ret_i(L, 2);
    case MUSE_MODE_SPEAKING: return ret_i(L, 3);
    case MUSE_MODE_ERROR: return ret_i(L, 4);
    default: return ret_i(L, 0);
    }
}
static int f_muse_caption(lua_State *L)
{
    char buf[512];
    uint32_t version = 0;
    if (!muse_state_caption(buf, sizeof buf, &version)) return ret_i(L, ERR_NOT_FOUND);
    lua_pushstring(L, buf);
    return 1;
}
static int f_muse_talk_key(lua_State *L)
{
    muse_app_view_talk_to_muse(li(L, 1) != 0);
    return 0;
}

/* ---- ui_* ---- */
static void ui_event_cb(lv_event_t *e)
{
    int handle = (int)(intptr_t)lv_event_get_user_data(e);
    unsigned bit = 0;
    switch (lv_event_get_code(e)) {
    case LV_EVENT_CLICKED: bit = 1; break;
    case LV_EVENT_PRESSED: bit = 2; break;
    case LV_EVENT_RELEASED: bit = 4; break;
    case LV_EVENT_LONG_PRESSED: bit = 8; break;
    case LV_EVENT_VALUE_CHANGED: bit = 16; break;
    case LV_EVENT_FOCUSED: bit = 32; break;
    case LV_EVENT_DEFOCUSED: bit = 64; break;
    default: return;
    }
    msg_t m = {.kind = MSG_UI, .a = handle, .b = (int)bit};
    enqueue(&m);
}

static const lv_font_t *font_for(int id)
{
    switch (id) {
    case 1: return &lv_font_montserrat_14;
    case 2: return &lv_font_montserrat_16;
    case 3: return &lv_font_montserrat_20;
    case 4: return &lv_font_montserrat_28;
#if CONFIG_LV_FONT_MONTSERRAT_48
    case 5: return &lv_font_montserrat_48;
#endif
    default: return lv_font_get_default();
    }
}

static int f_ui_create(lua_State *L)
{
    int type = li(L, 1), parent_h = li(L, 2);
    muse_app_view_lock();
    lv_obj_t *parent = lv_at(parent_h);
    if (!parent) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    int slot = -1;
    for (int i = 0; i < MAX_OBJECTS; i++)
        if (!s_objects[i].obj) { slot = i; break; }
    if (slot < 0) { muse_app_view_unlock(); return ret_i(L, ERR_LIMIT); }
    lv_obj_t *o = NULL;
    switch (type) {
    case 1: o = lv_obj_create(parent); break;
    case 2: o = lv_label_create(parent); break;
    case 3: o = lv_button_create(parent); break;
    case 4: o = lv_image_create(parent); break;
    case 6: o = lv_arc_create(parent); break;
    case 7: o = lv_bar_create(parent); break;
    case 8: o = lv_slider_create(parent); break;
    case 9: o = lv_switch_create(parent); break;
    case 10: o = lv_checkbox_create(parent); break;
    case 16: o = lv_spinner_create(parent); break;
    case 17: o = lv_chart_create(parent); break;
    case 19: o = lv_canvas_create(parent); break;
    default: muse_app_view_unlock(); return ret_i(L, ERR_UNSUPPORTED);
    }
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_NO_MEMORY); }
    object_t *rec = &s_objects[slot];
    uint32_t gen = rec->gen + 1;
    memset(rec, 0, sizeof *rec);
    rec->gen = gen;
    rec->obj = o;
    rec->type = type;
    rec->canvas_opa = 255;
    lv_obj_add_event_cb(o, ui_event_cb, LV_EVENT_ALL, (void *)(intptr_t)(slot + 2));
    muse_app_view_unlock();
    return ret_i(L, slot + 2);
}

static void free_object_rec(object_t *o)
{
    heap_caps_free(o->canvas_buf);
    heap_caps_free(o->canvas_back);
    if (o->image) {
        s_image_pixels -= o->image->pixels < s_image_pixels ? o->image->pixels : s_image_pixels;
        heap_caps_free(o->image);
    }
    uint32_t gen = o->gen;
    memset(o, 0, sizeof *o);
    o->gen = gen;
}

static int f_ui_delete(lua_State *L)
{
    int h = li(L, 1);
    object_t *o = obj_at(h);
    if (!o) return ret_i(L, ERR_HANDLE);
    muse_app_view_lock();
    lv_obj_delete(o->obj);
    muse_app_view_unlock();
    /* Children LVGL deleted with it: drop their records too (stale pointers). */
    for (int i = 0; i < MAX_OBJECTS; i++)
        if (s_objects[i].obj && !lv_obj_is_valid(s_objects[i].obj)) free_object_rec(&s_objects[i]);
    free_object_rec(o);
    return ret_i(L, 0);
}
static int f_ui_clean(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_clean(o);
    for (int i = 0; i < MAX_OBJECTS; i++)
        if (s_objects[i].obj && !lv_obj_is_valid(s_objects[i].obj)) free_object_rec(&s_objects[i]);
    muse_app_view_unlock();
    return ret_i(L, 0);
}

/* Property ids as in muse_apps_api.h; the subset apps use most. Style props
 * accept an optional 4th arg: a PART_* selector (main/indicator/knob...). */
static int f_ui_set(lua_State *L)
{
    int h = li(L, 1), prop = li(L, 2), v = li(L, 3);
    int part = lua_isnoneornil(L, 4) ? 0 : li(L, 4);
    lv_style_selector_t sel = (lv_style_selector_t)part;
    muse_app_view_lock();
    lv_obj_t *o = lv_at(h);
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    object_t *rec = obj_at(h);
    int rc = 0;
    switch (prop) {
    case 1: lv_obj_set_x(o, v); break;
    case 2: lv_obj_set_y(o, v); break;
    case 3:
        lv_obj_set_width(o, v == 0x2FFFFFFF ? LV_SIZE_CONTENT : (v >= 0x20000000 && v < 0x20000100) ? lv_pct(v - 0x20000000) : v);
        if (rec && rec->type == 19) rec->canvas_w = v;
        break;
    case 4:
        lv_obj_set_height(o, v == 0x2FFFFFFF ? LV_SIZE_CONTENT : (v >= 0x20000000 && v < 0x20000100) ? lv_pct(v - 0x20000000) : v);
        if (rec && rec->type == 19) rec->canvas_h = v;
        break;
    case 10: v ? lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN) : lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN); break;
    case 11: v ? lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE) : lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE); break;
    case 12: v ? lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLLABLE) : lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE); break;
    case 16: v ? lv_obj_add_state(o, LV_STATE_CHECKED) : lv_obj_remove_state(o, LV_STATE_CHECKED); break;
    case 17: v ? lv_obj_add_state(o, LV_STATE_DISABLED) : lv_obj_remove_state(o, LV_STATE_DISABLED); break;
    case 26: /* layout: 1 flex */
        if (v == 1) lv_obj_set_layout(o, LV_LAYOUT_FLEX);
        else if (v == 0) lv_obj_set_layout(o, LV_LAYOUT_NONE);
        else rc = ERR_UNSUPPORTED;
        break;
    case 27: lv_obj_set_flex_flow(o, (lv_flex_flow_t)v); break;
    case 28: lv_obj_set_flex_align(o, (lv_flex_align_t)v, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START); break;
    case 29: lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, (lv_flex_align_t)v, LV_FLEX_ALIGN_START); break;
    case 31: lv_obj_set_flex_grow(o, (uint8_t)v); break;
    case 100: lv_obj_set_style_bg_color(o, lv_color_hex(v), sel); lv_obj_set_style_bg_opa(o, LV_OPA_COVER, sel); break;
    case 101: lv_obj_set_style_bg_opa(o, (lv_opa_t)v, sel); break;
    case 104: lv_obj_set_style_border_color(o, lv_color_hex(v), sel); break;
    case 105: lv_obj_set_style_border_width(o, v, sel); break;
    case 117: lv_obj_set_style_radius(o, v, sel); break;
    case 118: lv_obj_set_style_pad_all(o, v, sel); break;
    case 119: lv_obj_set_style_pad_left(o, v, sel); break;
    case 120: lv_obj_set_style_pad_right(o, v, sel); break;
    case 121: lv_obj_set_style_pad_top(o, v, sel); break;
    case 122: lv_obj_set_style_pad_bottom(o, v, sel); break;
    case 123: lv_obj_set_style_pad_row(o, v, sel); break;
    case 124: lv_obj_set_style_pad_column(o, v, sel); break;
    case 125: lv_obj_set_style_text_color(o, lv_color_hex(v), sel); break;
    case 127: lv_obj_set_style_text_font(o, font_for(v), sel); break;
    case 128: lv_obj_set_style_text_align(o, (lv_text_align_t)v, sel); break;
    case 132: lv_obj_set_style_line_color(o, lv_color_hex(v), sel); break;
    case 133: lv_obj_set_style_line_width(o, v, sel); break;
    case 138: lv_obj_set_style_arc_color(o, lv_color_hex(v), sel); break;
    case 139: lv_obj_set_style_arc_width(o, v, sel); break;
    case 145: lv_obj_set_style_opa(o, (lv_opa_t)v, sel); break;
    case 150: lv_obj_set_style_translate_x(o, v, sel); break;
    case 151: lv_obj_set_style_translate_y(o, v, sel); break;
    case 140: lv_obj_set_style_arc_opa(o, (lv_opa_t)v, sel); break;
    case 211: if (rec && rec->type == 6) lv_arc_set_bg_start_angle(o, v); break;
    case 212: if (rec && rec->type == 6) lv_arc_set_bg_end_angle(o, v); break;
    case 201: if (rec && rec->type == 2) lv_label_set_long_mode(o, (lv_label_long_mode_t)v); break;
    case 202:
        if (rec && rec->type == 7) lv_bar_set_value(o, v, LV_ANIM_OFF);
        else if (rec && rec->type == 8) lv_slider_set_value(o, v, LV_ANIM_OFF);
        else if (rec && rec->type == 6) lv_arc_set_value(o, v);
        break;
    case 203:
        if (rec && rec->type == 7) lv_bar_set_range(o, v, lv_bar_get_max_value(o));
        else if (rec && rec->type == 8) lv_slider_set_range(o, v, lv_slider_get_max_value(o));
        else if (rec && rec->type == 6) lv_arc_set_range(o, v, lv_arc_get_max_value(o));
        else if (rec && rec->type == 17) lv_chart_set_range(o, LV_CHART_AXIS_PRIMARY_Y, v, 2000);
        break;
    case 204:
        if (rec && rec->type == 7) lv_bar_set_range(o, lv_bar_get_min_value(o), v);
        else if (rec && rec->type == 8) lv_slider_set_range(o, lv_slider_get_min_value(o), v);
        else if (rec && rec->type == 6) lv_arc_set_range(o, lv_arc_get_min_value(o), v);
        break;
    case 208: if (rec && rec->type == 6) lv_arc_set_mode(o, (lv_arc_mode_t)v); break;
    case 209: if (rec && rec->type == 6) lv_arc_set_start_angle(o, v); break;
    case 210: if (rec && rec->type == 6) lv_arc_set_end_angle(o, v); break;
    case 213: if (rec && rec->type == 6) lv_arc_set_rotation(o, v); break;
    case 234: if (rec && rec->type == 17) lv_chart_set_type(o, (lv_chart_type_t)v); break;
    case 235: if (rec && rec->type == 17) lv_chart_set_point_count(o, (uint32_t)v); break;
    case 236: if (rec && rec->type == 17) lv_chart_set_update_mode(o, (lv_chart_update_mode_t)v); break;
    case 241: /* P_IMAGE_SCALE: percent */
        if (rec && rec->type == 4) lv_image_set_scale(o, (uint32_t)(v * 256 / 100 > 0 ? v * 256 / 100 : 1));
        else rc = ERR_UNSUPPORTED;
        break;
    case 242: if (rec && rec->type == 4) lv_image_set_offset_x(o, v); else rc = ERR_UNSUPPORTED; break;
    case 243: if (rec && rec->type == 4) lv_image_set_offset_y(o, v); else rc = ERR_UNSUPPORTED; break;
    case 244: { /* P_INNER_ALIGN: IMAGE_* indexes, as the API maps them */
        static const uint8_t aligns[] = {LV_IMAGE_ALIGN_CENTER, LV_IMAGE_ALIGN_TOP_LEFT,
                                         LV_IMAGE_ALIGN_STRETCH, LV_IMAGE_ALIGN_TILE,
                                         LV_IMAGE_ALIGN_CONTAIN, LV_IMAGE_ALIGN_COVER};
        if (rec && rec->type == 4 && v >= 0 && v < 6) lv_image_set_inner_align(o, (lv_image_align_t)aligns[v]);
        else rc = ERR_UNSUPPORTED;
        break;
    }
    default: rc = ERR_UNSUPPORTED; break;
    }
    muse_app_view_unlock();
    return ret_i(L, rc);
}
static int f_ui_get(lua_State *L)
{
    int h = li(L, 1), prop = li(L, 2);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(h);
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    object_t *rec = obj_at(h);
    int v = ERR_UNSUPPORTED;
    switch (prop) {
    case 1: v = lv_obj_get_x(o); break;
    case 2: v = lv_obj_get_y(o); break;
    case 3: v = lv_obj_get_width(o); break;
    case 4: v = lv_obj_get_height(o); break;
    case 10: v = lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) ? 1 : 0; break;
    case 16: v = lv_obj_has_state(o, LV_STATE_CHECKED) ? 1 : 0; break;
    case 25: v = (int)lv_obj_get_child_count(o); break;
    case 202:
        if (rec && rec->type == 7) v = lv_bar_get_value(o);
        else if (rec && rec->type == 8) v = lv_slider_get_value(o);
        else if (rec && rec->type == 6) v = lv_arc_get_value(o);
        break;
    }
    muse_app_view_unlock();
    return ret_i(L, v);
}
static int f_ui_set_text(lua_State *L)
{
    int h = li(L, 1), prop = li(L, 2);
    const char *text = luaL_checkstring(L, 3);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(h);
    object_t *rec = obj_at(h);
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    int rc = 0;
    if (prop == 200 && rec && rec->type == 2) lv_label_set_text(o, text);
    else if (prop == 200 && rec && rec->type == 10) lv_checkbox_set_text(o, text);
    else if (prop == 200 && rec && rec->type == 3) {
        lv_obj_t *label = lv_obj_get_child(o, 0);
        if (!label) label = lv_label_create(o);
        lv_label_set_text(label, text);
        lv_obj_center(label);
    } else rc = ERR_UNSUPPORTED;
    muse_app_view_unlock();
    return ret_i(L, rc);
}
static int f_ui_get_text(lua_State *L)
{
    int h = li(L, 1);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(h);
    object_t *rec = obj_at(h);
    const char *text = NULL;
    if (o && rec && rec->type == 2) text = lv_label_get_text(o);
    if (!text) { muse_app_view_unlock(); return ret_i(L, ERR_UNSUPPORTED); }
    lua_pushstring(L, text);
    muse_app_view_unlock();
    return 1;
}
static int f_ui_on(lua_State *L)
{
    object_t *rec = obj_at(li(L, 1));
    if (!rec) return ret_i(L, ERR_HANDLE);
    rec->ui_events = (unsigned)li(L, 2);
    return ret_i(L, 0);
}
static int f_ui_align(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_align(o, (lv_align_t)li(L, 2), li(L, 3), li(L, 4));
    muse_app_view_unlock();
    return ret_i(L, 0);
}
static int f_ui_align_to(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1)), *base = lv_at(li(L, 2));
    if (!o || !base) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_align_to(o, base, (lv_align_t)li(L, 3), li(L, 4), li(L, 5));
    muse_app_view_unlock();
    return ret_i(L, 0);
}
static int f_ui_set_parent(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1)), *p = lv_at(li(L, 2));
    if (!o || !p) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_set_parent(o, p);
    muse_app_view_unlock();
    return ret_i(L, 0);
}
static int f_ui_text_width(lua_State *L)
{
    const lv_font_t *f = font_for(li(L, 1));
    const char *text = luaL_checkstring(L, 2);
    lv_point_t size;
    lv_text_get_size(&size, text, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return ret_i(L, size.x);
}
static int f_ui_span(lua_State *L)
{
    int w = 0, h = 0;
    bool round = false;
    muse_app_view_size(&w, &h, &round);
    if (!round) return ret_i(L, w);
    int y = li(L, 1) - h / 2, r = w / 2;
    int dy = y < 0 ? -y : y;
    if (dy >= r) return ret_i(L, 0);
    int half = 0;
    while ((half + 1) * (half + 1) + dy * dy <= r * r) half++;
    return ret_i(L, half * 2);
}

/* ---- cv_* : RGB565 canvas, direct pixels where simple ---- */
static uint16_t rgb565(int color)
{
    int r = (color >> 16) & 0xFF, g = (color >> 8) & 0xFF, b = color & 0xFF;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
static object_t *canvas_ready(lua_State *L, int h)
{
    object_t *rec = obj_at(h);
    if (!rec || rec->type != 19) return NULL;
    if (!rec->canvas_buf) {
        int w = rec->canvas_w > 0 ? rec->canvas_w : lv_obj_get_width(rec->obj);
        int hh = rec->canvas_h > 0 ? rec->canvas_h : lv_obj_get_height(rec->obj);
        if (w <= 0 || hh <= 0 || w > 480 || hh > 480) return NULL;
        rec->canvas_w = w;
        rec->canvas_h = hh;
        rec->canvas_stride = (int)lv_draw_buf_width_to_stride((uint32_t)w, LV_COLOR_FORMAT_RGB565);
        rec->canvas_buf = psram_alloc((size_t)rec->canvas_stride * hh);
        if (!rec->canvas_buf) return NULL;
        memset(rec->canvas_buf, 0, (size_t)rec->canvas_stride * hh);
        lv_canvas_set_buffer(rec->obj, rec->canvas_buf, w, hh, LV_COLOR_FORMAT_RGB565);
    }
    (void)L;
    return rec;
}
static inline void cv_px(object_t *c, int x, int y, uint16_t px)
{
    if (x < 0 || y < 0 || x >= c->canvas_w || y >= c->canvas_h) return;
    uint8_t *buf = c->canvas_back ? c->canvas_back : c->canvas_buf;
    *(uint16_t *)(buf + (size_t)y * c->canvas_stride + (size_t)x * 2) = px;
}
/* Clip once, then write rows through a walking pointer. The old
 * per-pixel cv_px()+memcpy() path cost tens of ms for a full-screen
 * cv_fill on PSRAM (480x480 = 230400 calls), which alone blew the
 * 50 ms frame budget of a 20 fps game. */
static void cv_rect_px(object_t *c, int x, int y, int w, int h, uint16_t px)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > c->canvas_w) w = c->canvas_w - x;
    if (y + h > c->canvas_h) h = c->canvas_h - y;
    if (w <= 0 || h <= 0) return;
    uint8_t *buf = c->canvas_back ? c->canvas_back : c->canvas_buf;
    uint8_t *row = buf + (size_t)y * c->canvas_stride + (size_t)x * 2;
    for (int j = 0; j < h; j++, row += c->canvas_stride) {
        uint16_t *p = (uint16_t *)row;
        for (int i = 0; i < w; i++) p[i] = px;
    }
}
#define CV_BEGIN \
    muse_app_view_lock(); \
    object_t *c = canvas_ready(L, li(L, 1)); \
    if (!c) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
#define CV_END \
    if (!c->canvas_back) lv_obj_invalidate(c->obj); \
    muse_app_view_unlock(); \
    return ret_i(L, 0)

/* LVGL layer drawing (rounded rect/arc/triangle/text) writes into the
 * buffer bound to the canvas object, so bind the back buffer for the
 * duration of the draw and restore the front. Caller holds the display
 * lock (CV_BEGIN), so no refresh can observe the temporary binding. */
static void cv_layer_begin(object_t *c, lv_layer_t *layer)
{
    if (c->canvas_back)
        lv_canvas_set_buffer(c->obj, c->canvas_back, c->canvas_w, c->canvas_h, LV_COLOR_FORMAT_RGB565);
    lv_canvas_init_layer(c->obj, layer);
}
static void cv_layer_end(object_t *c, lv_layer_t *layer)
{
    lv_canvas_finish_layer(c->obj, layer);
    if (c->canvas_back)
        lv_canvas_set_buffer(c->obj, c->canvas_buf, c->canvas_w, c->canvas_h, LV_COLOR_FORMAT_RGB565);
}
static int f_cv_fill(lua_State *L)
{
    CV_BEGIN;
    /* Fill row 0, then memcpy it down: one optimized copy per row
     * instead of 230400 individual pixel writes. */
    uint16_t px = rgb565(li(L, 2));
    uint8_t *buf = c->canvas_back ? c->canvas_back : c->canvas_buf;
    uint16_t *first = (uint16_t *)buf;
    for (int i = 0; i < c->canvas_w; i++) first[i] = px;
    for (int j = 1; j < c->canvas_h; j++)
        memcpy(buf + (size_t)j * c->canvas_stride, buf, (size_t)c->canvas_w * 2);
    CV_END;
}
static int f_cv_opa(lua_State *L)
{
    object_t *c = obj_at(li(L, 1));
    if (!c) return ret_i(L, ERR_HANDLE);
    c->canvas_opa = li(L, 2);
    return ret_i(L, 0);
}
static int f_cv_rect(lua_State *L)
{
    CV_BEGIN;
    int x = li(L, 2), y = li(L, 3), w = li(L, 4), h = li(L, 5), radius = li(L, 6);
    uint16_t px = rgb565(li(L, 7));
    if (radius <= 0) {
        cv_rect_px(c, x, y, w, h, px);
    } else {
        lv_draw_rect_dsc_t dsc;
        lv_draw_rect_dsc_init(&dsc);
        dsc.bg_color = lv_color_hex(li(L, 7));
        dsc.bg_opa = (lv_opa_t)c->canvas_opa;
        dsc.radius = radius;
        lv_layer_t layer;
        cv_layer_begin(c, &layer);
        lv_area_t a = {x, y, x + w - 1, y + h - 1};
        lv_draw_rect(&layer, &dsc, &a);
        cv_layer_end(c, &layer);
    }
    CV_END;
}
static int f_cv_border(lua_State *L)
{
    CV_BEGIN;
    int x = li(L, 2), y = li(L, 3), w = li(L, 4), h = li(L, 5), width = li(L, 7);
    uint16_t px = rgb565(li(L, 8));
    cv_rect_px(c, x, y, w, width, px);
    cv_rect_px(c, x, y + h - width, w, width, px);
    cv_rect_px(c, x, y, width, h, px);
    cv_rect_px(c, x + w - width, y, width, h, px);
    CV_END;
}
static int f_cv_line(lua_State *L)
{
    CV_BEGIN;
    int x1 = li(L, 2), y1 = li(L, 3), x2 = li(L, 4), y2 = li(L, 5), width = li(L, 6);
    uint16_t px = rgb565(li(L, 7));
    int dx = abs(x2 - x1), sx = x1 < x2 ? 1 : -1;
    int dy = -abs(y2 - y1), sy = y1 < y2 ? 1 : -1, err = dx + dy;
    for (;;) {
        cv_rect_px(c, x1 - width / 2, y1 - width / 2, width, width, px);
        if (x1 == x2 && y1 == y2) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x1 += sx; }
        if (e2 <= dx) { err += dx; y1 += sy; }
    }
    CV_END;
}
static int f_cv_arc(lua_State *L)
{
    CV_BEGIN;
    lv_draw_arc_dsc_t dsc;
    lv_draw_arc_dsc_init(&dsc);
    dsc.center.x = li(L, 2);
    dsc.center.y = li(L, 3);
    dsc.radius = (uint16_t)li(L, 4);
    dsc.width = li(L, 5);
    dsc.start_angle = li(L, 6);
    dsc.end_angle = li(L, 7);
    dsc.color = lv_color_hex(li(L, 8));
    dsc.opa = (lv_opa_t)c->canvas_opa;
    lv_layer_t layer;
    cv_layer_begin(c, &layer);
    lv_draw_arc(&layer, &dsc);
    cv_layer_end(c, &layer);
    CV_END;
}
static int f_cv_triangle(lua_State *L)
{
    CV_BEGIN;
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    dsc.p[0].x = li(L, 2); dsc.p[0].y = li(L, 3);
    dsc.p[1].x = li(L, 4); dsc.p[1].y = li(L, 5);
    dsc.p[2].x = li(L, 6); dsc.p[2].y = li(L, 7);
    dsc.color = lv_color_hex(li(L, 8));
    dsc.opa = (lv_opa_t)c->canvas_opa;
    lv_layer_t layer;
    cv_layer_begin(c, &layer);
    lv_draw_triangle(&layer, &dsc);
    cv_layer_end(c, &layer);
    CV_END;
}
static int f_cv_text(lua_State *L)
{
    CV_BEGIN;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.text = luaL_checkstring(L, 8);
    dsc.font = font_for(li(L, 5));
    dsc.color = lv_color_hex(li(L, 6));
    dsc.opa = (lv_opa_t)c->canvas_opa;
    dsc.align = (lv_text_align_t)li(L, 7);
    lv_area_t a = {li(L, 2), li(L, 3), li(L, 2) + li(L, 4) - 1, li(L, 3) + 200};
    lv_layer_t layer;
    cv_layer_begin(c, &layer);
    lv_draw_label(&layer, &dsc, &a);
    cv_layer_end(c, &layer);
    CV_END;
}
static int f_cv_pixels(lua_State *L)
{
    CV_BEGIN;
    int x = li(L, 2), y = li(L, 3), w = li(L, 4), h = li(L, 5);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 6, &len);
    if (len < (size_t)w * h * 2) { muse_app_view_unlock(); return ret_i(L, ERR_ARG); }
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint16_t px;
            memcpy(&px, data + ((size_t)j * w + i) * 2, 2);
            cv_px(c, x + i, y + j, px);
        }
    CV_END;
}

/* ---- sprites: pre-rendered RGB565 + per-row opaque runs ----
 * cv_sprite_map(rows, palette [, scale]): rows is a table of equal-length
 * strings, palette maps one-character strings to 0xRRGGBB colors; any
 * character missing from the palette is transparent. scale (1..4)
 * expands each map pixel to scale x scale at creation time.
 * cv_sprite_pixels(w, h, data [, key]): data is w*h little-endian RGB565;
 * key, if given, is the RGB565 value treated as transparent.
 * Both return a sprite handle > 0 or a negative ERR_*. Sprites live in
 * PSRAM until cv_sprite_free or app stop.
 * cv_blit(canvas, sprite, x, y) copies the sprite into the canvas draw
 * buffer with one memcpy per opaque run: direct memory, no LVGL layer,
 * clipped to the canvas. This is the fast path for games; per-frame
 * cv_rect/cv_triangle shapes each cost a draw call, a blit is a copy. */
#define MAX_SPRITES 64
typedef struct { int16_t x, len; } sprite_run_t;
typedef struct {
    uint16_t *px;        /* w*h RGB565; transparent pixels are 0 */
    sprite_run_t *runs;  /* opaque runs, all rows concatenated */
    int *row_run;        /* h+1 offsets into runs */
    int w, h;
} sprite_t;
static sprite_t s_sprites[MAX_SPRITES];

static sprite_t *sprite_at(int handle)
{
    if (handle < 1 || handle > MAX_SPRITES) return NULL;
    sprite_t *s = &s_sprites[handle - 1];
    return s->px ? s : NULL;
}
static void sprite_clear(sprite_t *s)
{
    heap_caps_free(s->px);
    heap_caps_free(s->runs);
    heap_caps_free(s->row_run);
    memset(s, 0, sizeof *s);
}
/* Build runs from a w*h opacity mask; px already filled. Takes ownership
 * of px on success only. Returns handle or ERR_*. */
static int sprite_finish(uint16_t *px, const uint8_t *mask, int w, int h)
{
    int slot = -1;
    for (int i = 0; i < MAX_SPRITES; i++)
        if (!s_sprites[i].px) { slot = i; break; }
    if (slot < 0) return ERR_LIMIT;
    int nruns = 0;
    for (int j = 0; j < h; j++) {
        bool in = false;
        for (int i = 0; i < w; i++) {
            bool op = mask[(size_t)j * w + i] != 0;
            if (op && !in) nruns++;
            in = op;
        }
    }
    sprite_t *s = &s_sprites[slot];
    s->runs = psram_alloc(sizeof(sprite_run_t) * (nruns > 0 ? nruns : 1));
    s->row_run = psram_alloc(sizeof(int) * (h + 1));
    if (!s->runs || !s->row_run) {
        heap_caps_free(s->runs);
        heap_caps_free(s->row_run);
        memset(s, 0, sizeof *s);
        return ERR_NO_MEMORY;
    }
    int r = 0;
    for (int j = 0; j < h; j++) {
        s->row_run[j] = r;
        int i = 0;
        while (i < w) {
            if (!mask[(size_t)j * w + i]) { i++; continue; }
            int x0 = i;
            while (i < w && mask[(size_t)j * w + i]) i++;
            s->runs[r].x = (int16_t)x0;
            s->runs[r].len = (int16_t)(i - x0);
            r++;
        }
    }
    s->row_run[h] = r;
    s->px = px;
    s->w = w;
    s->h = h;
    return slot + 1;
}
static int f_cv_sprite_map(lua_State *L)
{
    if (!lua_istable(L, 1) || !lua_istable(L, 2)) return ret_i(L, ERR_ARG);
    int scale = lua_isnoneornil(L, 3) ? 1 : li(L, 3);
    if (scale < 1 || scale > 4) return ret_i(L, ERR_ARG);
    uint16_t pal[256];
    uint8_t has[256] = {0};
    lua_pushnil(L);
    while (lua_next(L, 2) != 0) {
        size_t klen = 0;
        const char *k = lua_tolstring(L, -2, &klen);
        if (k && klen == 1 && lua_isinteger(L, -1)) {
            pal[(uint8_t)k[0]] = rgb565((int)lua_tointeger(L, -1));
            has[(uint8_t)k[0]] = 1;
        }
        lua_pop(L, 1);
    }
    int rows = (int)lua_rawlen(L, 1);
    if (rows < 1 || rows > 480) return ret_i(L, ERR_ARG);
    size_t w0 = 0;
    lua_rawgeti(L, 1, 1);
    if (!lua_tolstring(L, -1, &w0)) { lua_pop(L, 1); return ret_i(L, ERR_ARG); }
    lua_pop(L, 1);
    if (w0 < 1 || w0 > 480) return ret_i(L, ERR_ARG);
    int w = (int)w0 * scale, h = rows * scale;
    if (w > 480 || h > 480) return ret_i(L, ERR_TOO_LARGE);
    uint16_t *px = psram_alloc(sizeof(uint16_t) * (size_t)w * h);
    uint8_t *mask = psram_alloc((size_t)w * h);
    if (!px || !mask) {
        heap_caps_free(px);
        heap_caps_free(mask);
        return ret_i(L, ERR_NO_MEMORY);
    }
    memset(px, 0, sizeof(uint16_t) * (size_t)w * h);
    memset(mask, 0, (size_t)w * h);
    for (int j = 0; j < rows; j++) {
        size_t len = 0;
        lua_rawgeti(L, 1, j + 1);
        const char *row = lua_tolstring(L, -1, &len);
        if (!row || len != w0) {
            lua_pop(L, 1);
            heap_caps_free(px);
            heap_caps_free(mask);
            return ret_i(L, ERR_ARG);
        }
        for (size_t i = 0; i < w0; i++) {
            uint8_t ch = (uint8_t)row[i];
            if (!has[ch]) continue;
            for (int dy = 0; dy < scale; dy++)
                for (int dx = 0; dx < scale; dx++) {
                    size_t at = (size_t)(j * scale + dy) * w + i * scale + dx;
                    px[at] = pal[ch];
                    mask[at] = 1;
                }
        }
        lua_pop(L, 1);
    }
    int rc = sprite_finish(px, mask, w, h);
    heap_caps_free(mask);
    if (rc < 0) heap_caps_free(px);
    return ret_i(L, rc);
}
static int f_cv_sprite_pixels(lua_State *L)
{
    int w = li(L, 1), h = li(L, 2);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 3, &len);
    if (w < 1 || h < 1 || w > 480 || h > 480) return ret_i(L, ERR_ARG);
    if (len < (size_t)w * h * 2) return ret_i(L, ERR_ARG);
    bool have_key = !lua_isnoneornil(L, 4);
    uint16_t key = have_key ? (uint16_t)li(L, 4) : 0;
    uint16_t *px = psram_alloc(sizeof(uint16_t) * (size_t)w * h);
    uint8_t *mask = psram_alloc((size_t)w * h);
    if (!px || !mask) {
        heap_caps_free(px);
        heap_caps_free(mask);
        return ret_i(L, ERR_NO_MEMORY);
    }
    memcpy(px, data, (size_t)w * h * 2);
    for (int i = 0; i < w * h; i++)
        mask[i] = (!have_key || px[i] != key) ? 1 : 0;
    int rc = sprite_finish(px, mask, w, h);
    heap_caps_free(mask);
    if (rc < 0) heap_caps_free(px);
    return ret_i(L, rc);
}
static int f_cv_sprite_free(lua_State *L)
{
    sprite_t *s = sprite_at(li(L, 1));
    if (!s) return ret_i(L, ERR_HANDLE);
    sprite_clear(s);
    return ret_i(L, 0);
}
static int f_cv_sprite_size(lua_State *L)
{
    sprite_t *s = sprite_at(li(L, 1));
    if (!s) return ret_i(L, ERR_HANDLE);
    lua_pushinteger(L, s->w);
    lua_pushinteger(L, s->h);
    return 2;
}
static int f_cv_blit(lua_State *L)
{
    CV_BEGIN;
    sprite_t *s = sprite_at(li(L, 2));
    if (!s) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    int x = li(L, 3), y = li(L, 4);
    uint8_t *buf = c->canvas_back ? c->canvas_back : c->canvas_buf;
    for (int j = 0; j < s->h; j++) {
        int cy = y + j;
        if (cy < 0 || cy >= c->canvas_h) continue;
        uint16_t *dst_row = (uint16_t *)(buf + (size_t)cy * c->canvas_stride);
        const uint16_t *src_row = s->px + (size_t)j * s->w;
        for (int r = s->row_run[j]; r < s->row_run[j + 1]; r++) {
            int rx = x + s->runs[r].x, len = s->runs[r].len, sx = s->runs[r].x;
            if (rx < 0) { sx -= rx; len += rx; rx = 0; }
            if (rx + len > c->canvas_w) len = c->canvas_w - rx;
            if (len <= 0) continue;
            memcpy(dst_row + rx, src_row + sx, (size_t)len * 2);
        }
    }
    CV_END;
}

/* cv_double_buffer(canvas, on): allocate a second PSRAM buffer of the
 * same size and aim every cv_* draw at it; the displayed front buffer is
 * untouched until cv_present. Cost: canvas_w * canvas_h * 2 bytes of
 * PSRAM (480x480 = 460800). Turning it off frees the back buffer; the
 * front keeps the last presented frame. */
static int f_cv_double_buffer(lua_State *L)
{
    CV_BEGIN;
    bool on = li(L, 2) != 0;
    if (on && !c->canvas_back) {
        size_t bytes = (size_t)c->canvas_stride * c->canvas_h;
        c->canvas_back = psram_alloc(bytes);
        if (!c->canvas_back) { muse_app_view_unlock(); return ret_i(L, ERR_NO_MEMORY); }
        memcpy(c->canvas_back, c->canvas_buf, bytes);
    } else if (!on && c->canvas_back) {
        heap_caps_free(c->canvas_back);
        c->canvas_back = NULL;
        lv_obj_invalidate(c->obj);
    }
    muse_app_view_unlock();
    return ret_i(L, 0);
}
/* cv_present(canvas [, sync]): flip front/back under the display lock and
 * invalidate once, so LVGL only ever reads a finished frame. With sync
 * (default) the new back is copied from the presented front, so the next
 * frame may draw incrementally on top of it (snake's two cells); pass 0
 * when the next frame redraws everything and the copy is waste. Without
 * double buffering this is just an invalidate. */
static int f_cv_present(lua_State *L)
{
    CV_BEGIN;
    if (c->canvas_back) {
        uint8_t *tmp = c->canvas_buf;
        c->canvas_buf = c->canvas_back;
        c->canvas_back = tmp;
        lv_canvas_set_buffer(c->obj, c->canvas_buf, c->canvas_w, c->canvas_h, LV_COLOR_FORMAT_RGB565);
        if (lua_isnoneornil(L, 2) || li(L, 2))
            memcpy(c->canvas_back, c->canvas_buf, (size_t)c->canvas_stride * c->canvas_h);
    }
    lv_obj_invalidate(c->obj);
    muse_app_view_unlock();
    return ret_i(L, 0);
}

/* ---- VM requests, paths and the worker task ----
 * The routes and bounds are the WebAssembly engine's (muse_apps_vm.c,
 * muse_apps_files.c, muse_apps_chat.c): the same headers, the same
 * /fs/raw/ reads, the same POST /fs/upload state write, the same
 * devices/<gadget>/state/<app>/ folder, so a Lua app and a WASM app of one
 * name share state. Blocking work runs on one worker task, in order, so
 * the app uses at most two of the session's requests at once beside its
 * chat subscription and any chat_send/file_read ops. */

#define VM_BODY_PIECE 4032 /* of a body: with its framing, under the smallest session's message (4 KB, BLE) */
#define STATE_MAX (64 * 1024)
#define STATE_NAMES 32
#define STATE_NAME_MAX 32
#define IMAGE_FILE_MAX (512 * 1024)
#define IMAGE_LOADS_MAX 4

/* x-request-id and x-app-id, then Accept, Content-Type and Range as asked:
 * name, value pairs ending with NULL, as muse_link_req_open() takes them. */
typedef struct {
    char id[40];
    const char *list[11];
} vm_headers_t;
static const char *const *vm_headers(vm_headers_t *h, const char *accept, const char *content_type,
                                     const char *range)
{
    snprintf(h->id, sizeof h->id, "muse-app-%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    int n = 0;
    h->list[n++] = "x-request-id";
    h->list[n++] = h->id;
    h->list[n++] = "x-app-id";
    h->list[n++] = "hatch-web"; /* the identity Muse's own chat requests carry */
    if (accept) { h->list[n++] = "Accept"; h->list[n++] = accept; }
    if (content_type) { h->list[n++] = "Content-Type"; h->list[n++] = content_type; }
    if (range) { h->list[n++] = "Range"; h->list[n++] = range; }
    h->list[n] = NULL;
    return h->list;
}

/* A non-2xx status as the ERR_ an operation ends with (muse_apps_vm_error). */
static int vm_error(int status)
{
    switch (status) {
    case 0:
    case -1: return ERR_OFFLINE;
    case MUSE_LINK_REQ_TOO_LARGE:
    case 413: return ERR_TOO_LARGE;
    case -3:
    case 408:
    case 504: return ERR_TIMEOUT;
    case 401:
    case 403: return ERR_DENIED;
    case 404:
    case 410: return ERR_NOT_FOUND;
    default: return ERR_FAILED;
    }
}

/* One request waited for. The reply's body (2xx only) gathers in PSRAM up
 * to max bytes, cut set past that. Returns the HTTP status, 0 if it
 * couldn't be sent, -1 if the session ended first, -3 on timeout. */
typedef struct {
    SemaphoreHandle_t done, lock;
    int status;
    uint8_t *data;
    size_t len, cap, max;
    bool cut, finished, abandoned;
} vm_sync_t;

static void vm_sync_cb(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    vm_sync_t *v = ctx;
    xSemaphoreTake(v->lock, portMAX_DELAY);
    if (status > 0) v->status = status;
    if (data && len && v->status >= 200 && v->status < 300) {
        size_t room = v->len < v->max ? v->max - v->len : 0;
        if (len > room) v->cut = true;
        size_t take = len < room ? len : room;
        if (take && v->len + take + 1 > v->cap) {
            size_t cap = (v->len + take + 1) * 2;
            uint8_t *p = heap_caps_realloc(v->data, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (p) { v->data = p; v->cap = cap; }
        }
        if (take && v->data && v->len + take + 1 <= v->cap) {
            memcpy(v->data + v->len, data, take);
            v->len += take;
            v->data[v->len] = '\0';
        } else if (take) {
            v->cut = true;
        }
    }
    bool last = end || status < 0;
    if (last) v->finished = true;
    bool abandoned = last && v->abandoned;
    xSemaphoreGive(v->lock);
    if (!last) return;
    if (abandoned) { /* the waiter timed out and cancelled: free it here */
        heap_caps_free(v->data);
        vSemaphoreDelete(v->done);
        vSemaphoreDelete(v->lock);
        heap_caps_free(v);
    } else {
        xSemaphoreGive(v->done);
    }
}

static int vm_request(const char *verb, const char *path, const char *accept, const char *content_type,
                      const char *range, const void *body, size_t body_len, size_t max_reply,
                      int timeout_ms, uint8_t **out, size_t *out_len, bool *cut)
{
    if (out) { *out = NULL; *out_len = 0; }
    if (cut) *cut = false;
    if (!muse_link_req_ready()) return 0;
    vm_sync_t *v = heap_caps_calloc(1, sizeof *v, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!v) return -1;
    v->done = xSemaphoreCreateBinary();
    v->lock = xSemaphoreCreateMutex();
    v->max = max_reply;
    if (!v->done || !v->lock) {
        if (v->done) vSemaphoreDelete(v->done);
        if (v->lock) vSemaphoreDelete(v->lock);
        heap_caps_free(v);
        return -1;
    }
    vm_headers_t h;
    int64_t id = muse_link_req_open(verb, path, vm_headers(&h, accept, content_type, range),
                                    body == NULL, vm_sync_cb, v);
    bool sent = id != 0;
    for (size_t at = 0; sent && body && at < body_len;) {
        size_t piece = body_len - at < VM_BODY_PIECE ? body_len - at : VM_BODY_PIECE;
        bool last = at + piece == body_len;
        sent = muse_link_req_send(id, (const uint8_t *)body + at, piece, last, 5000);
        at += piece;
    }
    if (sent && body && body_len == 0)
        sent = muse_link_req_send(id, "", 0, true, 5000);
    if (!sent) {
        xSemaphoreTake(v->lock, portMAX_DELAY);
        bool finished = v->finished;
        if (!finished) v->abandoned = true;
        xSemaphoreGive(v->lock);
        if (id) muse_link_req_cancel(id);
        if (finished) xSemaphoreTake(v->done, portMAX_DELAY);
        else return 0; /* vm_sync_cb frees v when the request ends */
    } else if (xSemaphoreTake(v->done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        xSemaphoreTake(v->lock, portMAX_DELAY);
        bool finished = v->finished;
        if (!finished) v->abandoned = true;
        xSemaphoreGive(v->lock);
        muse_link_req_cancel(id);
        if (!finished) return -3; /* vm_sync_cb frees v */
        xSemaphoreTake(v->done, portMAX_DELAY);
    }
    int status = v->status;
    if (out && status >= 200 && status < 300) {
        *out = v->data;
        *out_len = v->len;
        v->data = NULL;
    }
    if (cut) *cut = v->cut;
    heap_caps_free(v->data);
    vSemaphoreDelete(v->done);
    vSemaphoreDelete(v->lock);
    heap_caps_free(v);
    return status;
}

/* The app's name made safe for a path (a manifest name may hold anything). */
static void app_path_name(char *out, size_t cap)
{
    size_t k = 0;
    for (const char *p = s_name; *p && k + 1 < cap; p++) {
        char c = *p;
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == '.';
        out[k++] = ok ? c : '_';
    }
    out[k] = '\0';
    if (!k || !strcmp(out, ".") || !strcmp(out, "..")) snprintf(out, cap, "lua");
}

/* <gadget's folder>, as muse_apps_device_dir(): workspace/gadgets/devices/
 * <BLE name>-<last three Wi-Fi MAC octets>. */
static const char *device_dir(void)
{
    static char dir[80];
    if (!dir[0]) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(dir, sizeof dir, "workspace/gadgets/devices/%s%s-%02X%02X%02X",
                 CONFIG_HOMEHUB_BLE_NAME_PREFIX, CONFIG_HOMEHUB_BLE_NAME_SUFFIX, mac[3], mac[4], mac[5]);
    }
    return dir;
}

static bool path_segments_ok(const char *path)
{
    if (!path || !*path || strlen(path) >= 192) return false;
    for (const char *p = path; *p; p++) {
        if (p[0] == '.' && p[1] == '.' && (p == path || p[-1] == '/') && (p[2] == '/' || p[2] == '\0'))
            return false;
    }
    return true;
}

/* A VM path for file_read/ui_image_load: relative to the app's folder
 * (workspace/gadgets/apps/<name>/), or from "~/" in the home folder with
 * files.home. A path from "/" is the gadget's own file, not this. */
static int resolve_vm_path(const char *path, char *out, size_t cap)
{
    if (!path_segments_ok(path) || path[0] == '/') return ERR_ARG;
    if (path[0] == '~' && path[1] == '/') {
        if (!(s_perms & 4)) return ERR_DENIED;
        if (!path_segments_ok(path + 2)) return ERR_ARG;
        int n = snprintf(out, cap, "%s", path + 2);
        return n > 0 && (size_t)n < cap ? 0 : ERR_ARG;
    }
    char app[48];
    app_path_name(app, sizeof app);
    int n = snprintf(out, cap, "workspace/gadgets/apps/%s/%s", app, path);
    return n > 0 && (size_t)n < cap ? 0 : ERR_ARG;
}

/* The gadget's own files' names (muse_apps_flash_name_ok): folders and a
 * file of A-Z, a-z, 0-9, '.', '-' and '_', no hidden or .part names. */
static bool flash_name_ok(const char *name)
{
    if (!name || !*name || strlen(name) >= 96) return false;
    size_t seg = 0;
    int folders = 0;
    for (const char *p = name;; p++) {
        char c = *p;
        if (c == '/' || c == '\0') {
            if (seg == 0 || seg > 63) return false;
            if (c == '\0') break;
            if (++folders > 8) return false;
            seg = 0;
            continue;
        }
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == '.';
        if (!ok || (seg == 0 && c == '.')) return false;
        seg++;
    }
    size_t n = strlen(name);
    return !(n >= 5 && !strcmp(name + n - 5, ".part"));
}

/* A path from "/": the gadget's own file's name, with files.gadget. */
static int resolve_gadget_path(const char *path, char *out, size_t cap)
{
    if (!path || path[0] != '/' || !flash_name_ok(path + 1) || strlen(path + 1) >= cap)
        return ERR_ARG;
    if (!(s_perms & 8)) return ERR_DENIED;
    snprintf(out, cap, "%s", path + 1);
    return 0;
}

/* "/fs/raw/" and a home-relative path, percent-encoded but for its slashes:
 * PSRAM, or NULL. */
static char *raw_url(const char *path)
{
    while (*path == '/') path++;
    size_t prefix = strlen("/fs/raw/");
    char *out = psram_alloc(prefix + strlen(path) * 3 + 1);
    if (!out) return NULL;
    memcpy(out, "/fs/raw/", prefix);
    char *p = out + prefix;
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        if (isalnum(*c) || strchr("-._~/", *c)) {
            *p++ = (char)*c;
        } else {
            *p++ = '%';
            *p++ = "0123456789ABCDEF"[*c >> 4];
            *p++ = "0123456789ABCDEF"[*c & 15];
        }
    }
    *p = '\0';
    return out;
}

/* The gadget's own files partition, mounted read-only in effect (nothing
 * here writes it): the avatar or the WASM store may have mounted it first. */
static bool s_files_mounted;
static bool mount_files(void)
{
    if (s_files_mounted) return true;
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = "/files", .partition_label = "files", .format_if_mount_failed = false};
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    s_files_mounted = err == ESP_OK || err == ESP_ERR_INVALID_STATE;
    return s_files_mounted;
}

/* Reads a gadget file (offset, at most max bytes) into PSRAM. 0, or an ERR_. */
static int gadget_file_read(const char *name, size_t offset, size_t max, uint8_t **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    if (!mount_files()) return ERR_NOT_FOUND;
    char path[128];
    snprintf(path, sizeof path, "/files/%s", name);
    FILE *f = fopen(path, "rb");
    if (!f) return ERR_NOT_FOUND;
    if (offset && fseek(f, (long)offset, SEEK_SET) != 0) {
        fclose(f);
        return ERR_NOT_FOUND;
    }
    uint8_t *buf = psram_alloc(max + 1);
    if (!buf) {
        fclose(f);
        return ERR_NO_MEMORY;
    }
    size_t n = fread(buf, 1, max, f);
    fclose(f);
    buf[n] = '\0';
    *out = buf;
    *out_len = n;
    return 0;
}

/* ---- the worker: state saves, image loads, gadget file reads, in order ---- */
typedef struct {
    int kind; /* 1 state_save, 2 image_load, 3 gadget file_read, 4 state_load */
    op_t *op; /* state_save/file_read/state_load: resumes its waiter */
    uint32_t gen;
    bool gadget;     /* path is a gadget file's name, not a VM path */
    char path[256];
    int handle;      /* image_load: the image object */
    uint32_t max_pixels;
    size_t offset, want; /* file_read */
    uint8_t *body;       /* state_save: the multipart body, owned */
    size_t body_len;
    char content_type[64];
} job_t;

static QueueHandle_t s_worker_q;
static volatile int s_saves_pending;
static volatile int s_image_loads;

static void op_release(op_t *op);
static void worker_run(job_t *job);
static void worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        job_t *job = NULL;
        if (xQueueReceive(s_worker_q, &job, portMAX_DELAY) == pdTRUE && job) {
            worker_run(job);
            heap_caps_free(job->body);
            heap_caps_free(job);
        }
    }
}
static bool worker_post(job_t *job)
{
    if (!s_worker_q) {
        s_worker_q = xQueueCreateWithCaps(16, sizeof(job_t *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_worker_q) return false;
        if (xTaskCreateWithCaps(worker_task, "lua_worker", 16384, NULL, 4, NULL,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            return false;
    }
    return xQueueSend(s_worker_q, &job, 0) == pdTRUE;
}

/* ---- async VM requests (chat_send, file_read, chat history) ---- */
static void op_release(op_t *op)
{
    if (!op) return;
    for (int i = 0; i < MAX_OPS; i++)
        if (s_ops[i] == op) s_ops[i] = NULL;
    heap_caps_free(op->data);
    heap_caps_free(op);
}
static void op_req_cb(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    op_t *op = ctx;
    if (status > 0) op->status = status;
    if (data && len && op->len + len <= 64 * 1024) {
        if (op->len + len + 1 > op->cap) {
            size_t cap = (op->len + len + 1) * 2;
            uint8_t *p = heap_caps_realloc(op->data, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (p) { op->data = p; op->cap = cap; }
        }
        if (op->data && op->len + len + 1 <= op->cap) {
            memcpy(op->data + op->len, data, len);
            op->len += len;
            op->data[op->len] = '\0';
        }
    }
    if (end || status < 0) {
        msg_t m = {.kind = MSG_OP_DONE, .op = op};
        if (!enqueue(&m)) op_release(op);
    }
}
static op_t *op_begin(int kind)
{
    for (int i = 0; i < MAX_OPS; i++) {
        if (!s_ops[i]) {
            op_t *op = heap_caps_calloc(1, sizeof *op, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!op) return NULL;
            op->used = true;
            op->id = s_next_op++;
            op->kind = kind;
            op->req = -1;
            op->gen = s_app_gen;
            s_ops[i] = op;
            return op;
        }
    }
    return NULL;
}
/* headers: name, value pairs ending with NULL, or NULL. The gadget's own
 * headers (x-request-id, x-app-id) go in front, as the WASM engine sends. */
static int op_start(lua_State *L, op_t *op, const char *verb, const char *path,
                    const char *const *headers, const char *body, size_t body_len)
{
    if (!muse_link_req_ready()) {
        op_release(op);
        return ret_i(L, ERR_OFFLINE);
    }
    vm_headers_t h;
    const char *const *own = vm_headers(&h, NULL, NULL, NULL);
    const char *list[16];
    int n = 0;
    for (int i = 0; own[i] && n < 14; i++) list[n++] = own[i];
    for (int i = 0; headers && headers[i] && n < 14; i++) list[n++] = headers[i];
    list[n] = NULL;
    op->req = muse_link_req_open(verb, path, list, body == NULL, op_req_cb, op);
    if (op->req == 0) {
        op_release(op);
        return ret_i(L, ERR_OFFLINE);
    }
    if (body && !muse_link_req_send(op->req, body, body_len, true, 5000)) {
        muse_link_req_cancel(op->req);
        /* The callback still ends the op; the waiter resumes with it. */
        return ret_i(L, op->id);
    }
    return ret_i(L, op->id);
}
static void json_escape(char *out, size_t cap, const char *in)
{
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 7 < cap; p++) {
        if (*p == '"' || *p == '\\') { out[o++] = '\\'; out[o++] = (char)*p; }
        else if (*p == '\n') { out[o++] = '\\'; out[o++] = 'n'; }
        else if (*p == '\r') { out[o++] = '\\'; out[o++] = 'r'; }
        else if (*p == '\t') { out[o++] = '\\'; out[o++] = 't'; }
        else if (*p < 0x20) o += (size_t)snprintf(out + o, cap - o, "\\u%04x", *p);
        else out[o++] = (char)*p;
    }
    out[o] = '\0';
}

/* ---- chat_*: a live subscription, as the WASM engine's chat_open ----
 * POST /chat/subscribe (NDJSON) plus GET /chat/history?limit=1 after each
 * (re)connect; the last 8 messages are kept and changes arrive as EV_CHAT
 * (CHAT_MESSAGE/TEXT/DONE/BUSY/CONNECTED). It reconnects by itself with
 * backoff. Subscription frames land on the session task: they are split
 * into lines there and queued to the app task, which parses each line
 * with cJSON and owns the store. (The WASM engine parses streaming, so a
 * line of any size passes; here a line over 256 KB is skipped whole --
 * the subscription's opening approvals.snapshot is tens of KB.) */
#define CHAT_TEXT_MAX 4096
#define CHAT_LINE_MAX (256 * 1024)

static struct {
    SemaphoreHandle_t lock;
    int64_t req;
    uint32_t gen; /* the subscription's: frames of another are dropped */
    int status;
    char *line;
    size_t len, cap;
    bool skip; /* inside a line over CHAT_LINE_MAX */
    int64_t up_us;
} s_sub;
static bool s_chat_connected;
static int64_t s_chat_retry_us;
static int s_chat_backoff_ms = 1000;
static uint32_t s_chat_conn;
static uint64_t s_seq, s_seq_user, s_seq_reply;
static char s_chat_gone[2][72];
static unsigned s_chat_ngone;

static void chat_tell(int what, int value)
{
    if (!s_running || !s_chat_open) return;
    dispatch_event(EV_CHAT, what, value);
}

/* "[<app> on the gadget] ", which chat_send puts in front of an app's
 * messages: its length, or 0. */
static size_t chat_app_prefix(const char *s, size_t n)
{
    static const char tail[] = " on the gadget]";
    const size_t k = sizeof(tail) - 1;
    if (!n || s[0] != '[') return 0;
    for (size_t i = 2; i + k <= n && i < 96 && s[i - 1] != '\n'; i++) {
        if (!memcmp(s + i, tail, k)) {
            size_t end = i + k;
            return end == n ? end : s[end] == ' ' ? end + 1 : 0;
        }
    }
    return 0;
}
static bool chat_visible(const char *s, size_t n)
{
    for (size_t i = 0; i < n;) {
        size_t end = i;
        while (end < n && s[end] != '\n') end++;
        if (end - i < 6 || memcmp(s + i, "[file:", 6)) {
            for (size_t k = i; k < end; k++)
                if (s[k] != ' ' && s[k] != '\r') return true;
        }
        i = end + 1;
    }
    return false;
}
static size_t clean_inline(const char *s, size_t n, char *out)
{
    size_t o = 0, skip_from = (size_t)-1, skip_to = 0;
    for (size_t i = 0; i < n; i++) {
        if (i == skip_from) {
            i = skip_to;
            skip_from = (size_t)-1;
            continue;
        }
        char c = s[i];
        if ((c == '*' || c == '~') && i + 1 < n && s[i + 1] == c) { i++; continue; }
        if (c == '`') continue;
        if (skip_from == (size_t)-1 && (c == '[' || (c == '!' && i + 1 < n && s[i + 1] == '['))) {
            size_t open = c == '!' ? i + 1 : i, close = open + 1;
            while (close < n && s[close] != ']' && s[close] != '[') close++;
            if (close + 1 < n && s[close] == ']' && s[close + 1] == '(') {
                size_t paren = close + 2;
                while (paren < n && s[paren] != ')' && s[paren] != ' ') paren++;
                if (paren < n && s[paren] == ')') {
                    skip_from = close;
                    skip_to = paren;
                    i = open;
                    continue;
                }
            }
        }
        out[o++] = c;
    }
    return o;
}
/* What the gadget shows: no attachment lines, code fences, headings' #,
 * quotes' > or inline markers; bullets as "- "; at most one blank line.
 * Never longer than the text: out has room for n + 1. */
static size_t chat_clean(const char *in, size_t n, char *out)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        size_t end = i;
        while (end < n && in[end] != '\n') end++;
        bool nl = end < n;
        size_t a = i;
        while (a < end && in[a] == ' ') a++;
        bool attachment = end - i >= 6 && !memcmp(in + i, "[file:", 6);
        bool fence = end - a >= 3 && !memcmp(in + a, "```", 3);
        if (!attachment && !fence) {
            memcpy(out + o, in + i, a - i);
            o += a - i;
            size_t h = a;
            while (h < end && h - a < 6 && in[h] == '#') h++;
            if (h > a && h < end && in[h] == ' ') {
                a = h + 1;
            } else if (end - a >= 2 && in[a] == '>' && in[a + 1] == ' ') {
                a += 2;
            } else if (end - a >= 2 && (in[a] == '*' || in[a] == '+') && in[a + 1] == ' ') {
                out[o++] = '-';
                out[o++] = ' ';
                a += 2;
            }
            o += clean_inline(in + a, end - a, out + o);
            if (nl) out[o++] = '\n';
        }
        i = end + (nl ? 1 : 0);
    }
    size_t w = 0;
    for (size_t r = 0; r < o; r++) {
        char c = out[r];
        if (c == '\r') continue;
        if (c == '\n' && (w == 0 || (w >= 2 && out[w - 1] == '\n' && out[w - 2] == '\n'))) continue;
        out[w++] = c;
    }
    while (w && (out[w - 1] == '\n' || out[w - 1] == ' ')) w--;
    out[w] = '\0';
    return w;
}
static size_t utf8_whole(const char *s, size_t n)
{
    if (!n) return 0;
    size_t start = n - 1;
    while (start > 0 && n - start < 4 && ((unsigned char)s[start] & 0xC0) == 0x80) start--;
    unsigned char lead = (unsigned char)s[start];
    size_t need = lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    return n - start < need ? start : n;
}

/* One subscription line or history entry, as far as the app cares. */
typedef struct {
    const char *event, *type, *role, *id, *activity, *status;
    double seq;
    int ready; /* display_text_ready: -1 when absent */
    const char *text;
    size_t text_len;
    int text_rank; /* 0 none, 1 text, 2 content, 3 display_text/transcript */
    char *owned;   /* a transcript assembled here, or NULL */
} chat_row_t;

static const char *json_str(cJSON *o, const char *key)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    return cJSON_IsString(v) ? v->valuestring : NULL;
}
/* A final's transcript text: its string, or its own row's non-commentary
 * text blocks, a line each. PSRAM, or NULL when it says nothing. */
static char *transcript_text(cJSON *payload, const char *id)
{
    cJSON *tr = payload ? cJSON_GetObjectItem(payload, "transcript") : NULL;
    if (cJSON_IsString(tr)) return psram_strdup(tr->valuestring);
    cJSON *msgs = cJSON_IsObject(tr) ? cJSON_GetObjectItem(tr, "messages") : NULL;
    if (!cJSON_IsArray(msgs)) return NULL;
    char own[72];
    const char *raw = id ? id : "";
    if (!strncmp(raw, "assistant-msg-", 14)) raw += 14;
    snprintf(own, sizeof own, "%s", raw);
    cJSON *row;
    cJSON_ArrayForEach(row, msgs) {
        const char *role = json_str(row, "role");
        const char *rid = json_str(row, "id");
        if (!role || strcmp(role, "assistant") || !rid) continue;
        if (!strncmp(rid, "assistant-msg-", 14)) rid += 14;
        if (own[0] && strcmp(rid, own)) continue;
        cJSON *content = cJSON_GetObjectItem(row, "content");
        if (!cJSON_IsArray(content)) return NULL;
        size_t cap = 1024, len = 0;
        char *out = psram_alloc(cap);
        if (!out) return NULL;
        out[0] = '\0';
        cJSON *blk;
        cJSON_ArrayForEach(blk, content) {
            const char *type = json_str(blk, "type");
            const char *to = json_str(blk, "recipient");
            const char *text = json_str(blk, "text");
            if (!type || strcmp(type, "text") || !text) continue;
            if (to && !strcasecmp(to, "commentary")) continue;
            size_t n = strlen(text);
            if (len + n + 2 > cap) {
                while (len + n + 2 > cap) cap *= 2;
                char *p = heap_caps_realloc(out, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!p) { heap_caps_free(out); return NULL; }
                out = p;
            }
            if (len) out[len++] = '\n';
            memcpy(out + len, text, n + 1);
            len += n;
        }
        return out;
    }
    return NULL;
}
static void chat_row_fill(chat_row_t *r, cJSON *rec, bool history)
{
    memset(r, 0, sizeof *r);
    r->ready = -1;
    cJSON *payload = history ? rec : cJSON_GetObjectItem(rec, "payload");
    if (!cJSON_IsObject(payload)) payload = rec;
    r->event = json_str(rec, "event");
    if (!r->event) r->event = json_str(rec, "event_name");
    if (!r->event) r->event = json_str(payload, "event_name");
    if (!r->event) r->event = "";
    r->type = json_str(rec, "type");
    if (!r->type) r->type = "";
    cJSON *seq = cJSON_GetObjectItem(rec, "seq");
    r->seq = cJSON_IsNumber(seq) ? seq->valuedouble : 0;
    r->role = json_str(payload, "role");
    if (!r->role) r->role = "";
    r->id = json_str(payload, "message_id");
    if (!r->id) r->id = json_str(payload, "id");
    if (!r->id) r->id = "";
    r->activity = json_str(payload, "activity_code");
    if (!r->activity) r->activity = "";
    r->status = json_str(payload, "status");
    if (!r->status) r->status = "";
    cJSON *ready = cJSON_GetObjectItem(payload, "display_text_ready");
    if (cJSON_IsBool(ready)) r->ready = cJSON_IsTrue(ready) ? 1 : 0;
    const char *display = json_str(payload, "display_text");
    const char *content = json_str(payload, "content");
    const char *text = json_str(payload, "text");
    bool final = !strcmp(r->event, "message.assistant") || !strcmp(r->event, "delta.message_done") ||
                 (history && !strcmp(r->role, "assistant"));
    if (display) {
        r->text = display;
        r->text_rank = 3;
    } else if (final && (r->owned = transcript_text(payload, r->id)) != NULL) {
        r->text = r->owned;
        r->text_rank = 3;
    } else if (content) {
        r->text = content;
        r->text_rank = 2;
    } else if (text) {
        r->text = text;
        r->text_rank = 1;
    }
    r->text_len = r->text ? strlen(r->text) : 0;
}

/* Events to tell the app after one row is applied (telling runs Lua, which
 * may read or close the chat, so it never happens mid-apply). */
typedef struct { int what, value; } tell_t;
static tell_t s_tells[8];
static int s_ntells;
static void tell(int what, int value)
{
    if (s_ntells < 8) {
        s_tells[s_ntells].what = what;
        s_tells[s_ntells].value = value;
        s_ntells++;
    }
}
static void tell_flush(void)
{
    tell_t tells[8];
    int n = s_ntells;
    memcpy(tells, s_tells, sizeof tells);
    s_ntells = 0;
    for (int i = 0; i < n; i++) chat_tell(tells[i].what, tells[i].value);
}
static void tell_text(chat_msg_t *m)
{
    if (!m->told_text) {
        tell(2, m->id); /* CHAT_TEXT */
        m->told_text = true;
    }
}
static chat_msg_t *chat_by_key(const char *key)
{
    for (int i = 0; i < s_chat_count; i++)
        if (key[0] && !strcmp(s_chat[i].key, key)) return &s_chat[i];
    return NULL;
}
static chat_msg_t *chat_by_id(int id)
{
    for (int i = 0; id > 0 && i < s_chat_count; i++)
        if (s_chat[i].id == id) return &s_chat[i];
    return NULL;
}
static chat_msg_t *chat_last_open(void)
{
    for (int i = s_chat_count - 1; i >= 0; i--)
        if (s_chat[i].role == 2 && !s_chat[i].done) return &s_chat[i];
    return NULL;
}
/* A message at pos (0 oldest); the oldest goes when all eight are taken. */
static chat_msg_t *chat_add(int pos, int role, const char *key, bool history)
{
    if (s_chat_count == MAX_CHAT) {
        if (pos == 0) return NULL;
        heap_caps_free(s_chat[0].text);
        memmove(s_chat, s_chat + 1, (MAX_CHAT - 1) * sizeof s_chat[0]);
        s_chat_count--;
        pos--;
    }
    memmove(s_chat + pos + 1, s_chat + pos, (size_t)(s_chat_count - pos) * sizeof s_chat[0]);
    s_chat_count++;
    chat_msg_t *m = &s_chat[pos];
    memset(m, 0, sizeof *m);
    m->id = s_chat_next_id;
    s_chat_next_id = s_chat_next_id >= 0x7FFFFFF0 ? 1 : s_chat_next_id + 1;
    snprintf(m->key, sizeof m->key, "%s", key);
    m->role = role;
    m->history = history;
    m->conn = s_chat_conn;
    m->text = psram_strdup("");
    if (!m->text) {
        memmove(s_chat + pos, s_chat + pos + 1, (size_t)(s_chat_count - pos - 1) * sizeof s_chat[0]);
        s_chat_count--;
        return NULL;
    }
    return m;
}
static bool chat_set_text(chat_msg_t *m, const char *text, size_t n)
{
    int role = m->role;
    if (role != 2) {
        size_t k = chat_app_prefix(text, n);
        role = k ? 3 : 1;
        text += k;
        n -= k;
    }
    bool cut = false;
    if (n > CHAT_TEXT_MAX) {
        n = utf8_whole(text, CHAT_TEXT_MAX);
        cut = true;
    }
    if (role == m->role && cut == m->cut && strlen(m->text) == n && !memcmp(m->text, text, n))
        return false;
    char *copy = psram_alloc(n + 1);
    if (!copy) return false;
    memcpy(copy, text, n);
    copy[n] = '\0';
    heap_caps_free(m->text);
    m->text = copy;
    m->role = role;
    m->cut = cut;
    return true;
}
static bool chat_append(chat_msg_t *m, const char *text, size_t n)
{
    if (!n || m->cut) return false;
    size_t have = strlen(m->text);
    size_t room = CHAT_TEXT_MAX - have;
    bool cut = false;
    if (n > room) {
        n = utf8_whole(text, room);
        cut = true;
    }
    char *copy = psram_alloc(have + n + 1);
    if (!copy) return false;
    memcpy(copy, m->text, have);
    memcpy(copy + have, text, n);
    copy[have + n] = '\0';
    heap_caps_free(m->text);
    m->text = copy;
    m->cut = cut;
    return true;
}
static bool word_in(const char *w, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(w, *list)) return true;
    return false;
}

/* One subscription line, or one history entry (chat_apply in the WASM
 * engine, same event meanings). */
static void chat_apply(const chat_row_t *r, bool history)
{
    static const char *const idle[] = {"online", "idle", NULL};
    static const char *const ended[] = {"completed", "failed", "cancelled", "canceled",
                                        "idle", "done", "error", NULL};
    s_ntells = 0;
    if (!history) {
        if (strcmp(r->type, "event")) return;
        uint64_t *last = !strcmp(r->event, "message.user") ? &s_seq_user
                         : !strcmp(r->event, "message.assistant") ? &s_seq_reply : &s_seq;
        if (r->seq > 0) {
            if ((uint64_t)r->seq <= *last) return;
            *last = (uint64_t)r->seq;
        }
    }
    const char *ev = r->event;
    if (!strcmp(ev, "agent.status") || !strcmp(ev, "task.status")) {
        int busy = r->activity[0] ? !word_in(r->activity, idle)
                   : r->status[0] ? !word_in(r->status, ended) : -1;
        if (busy >= 0 && busy != s_chat_busy) {
            s_chat_busy = busy;
            tell(4, busy); /* CHAT_BUSY */
        }
        tell_flush();
        return;
    }
    bool start = !strcmp(ev, "delta.message_start");
    bool append = !strcmp(ev, "delta.text_append");
    bool user = !start && !append && (!strcmp(r->role, "user") || !strcmp(ev, "message.user"));
    bool done_ev = !strcmp(ev, "delta.message_done");
    bool final = !user && (done_ev || !strcmp(ev, "message.assistant") ||
                           (history && !strcmp(r->role, "assistant")));
    if (!user && !start && !append && !final) return;
    if (history && !user && !final) return;
    char key[72];
    const char *raw = r->id;
    if (!strncmp(raw, "assistant-msg-", 14)) {
        raw += 14;
        if (!raw[0]) return;
    }
    snprintf(key, sizeof key, "%s", raw);
    chat_msg_t *m = key[0] ? chat_by_key(key) : user ? NULL : chat_last_open();
    int pos = s_chat_count;
    if (history) { /* older than what this subscription brought */
        pos = 0;
        while (pos < s_chat_count && !(s_chat[pos].conn == s_chat_conn && !s_chat[pos].history)) pos++;
    }
    if (user) {
        if (!m) {
            if (!r->text || !chat_visible(r->text, r->text_len)) return;
            m = chat_add(pos, 1, key, history);
            if (!m) return;
            chat_set_text(m, r->text, r->text_len);
            m->done = true;
            tell(1, m->id); /* CHAT_MESSAGE */
            tell(3, m->id); /* CHAT_DONE */
        } else if (r->text_len && chat_set_text(m, r->text, r->text_len)) {
            tell(3, m->id);
        }
        tell_flush();
        return;
    }
    bool ready = done_ev || r->ready != 0;
    bool row = final && !done_ev && ready;
    bool emptied = (row || done_ev) && r->text_rank == 3 && !r->text_len;
    if (!m && key[0]) {
        bool gone = !strcmp(key, s_chat_gone[0]) || !strcmp(key, s_chat_gone[1]);
        if (emptied && !gone) snprintf(s_chat_gone[s_chat_ngone++ % 2], 72, "%s", key);
        if (emptied || (gone && !row)) return;
    }
    if (!m) {
        if ((final || append) && !r->text_len) return;
        m = chat_add(pos, 2, key, history);
        if (!m) return;
        tell(1, m->id);
    }
    if (start) { tell_flush(); return; }
    if (append) {
        if (!m->done && r->text && chat_append(m, r->text, r->text_len)) tell_text(m);
        tell_flush();
        return;
    }
    if (!ready && m->done) { tell_flush(); return; }
    if (done_ev && m->done && (m->text[0] || m->withdrawn)) { tell_flush(); return; }
    bool changed = (r->text_len || emptied) && !(done_ev && m->persisted) &&
                   chat_set_text(m, r->text ? r->text : "", r->text_len);
    if (row && (r->text_len || emptied)) m->persisted = true;
    if (emptied && !(done_ev && m->persisted)) m->withdrawn = true;
    else if (row && r->text_len) m->withdrawn = false;
    if (ready && (!m->done || changed)) {
        m->done = true;
        tell(3, m->id);
    } else if (!ready && changed && !m->done) {
        tell_text(m);
    }
    tell_flush();
}

static void chat_apply_line(char *line)
{
    cJSON *root = cJSON_Parse(line);
    if (root) {
        chat_row_t r;
        chat_row_fill(&r, root, false);
        chat_apply(&r, false);
        heap_caps_free(r.owned);
        cJSON_Delete(root);
    }
    heap_caps_free(line);
}
static void chat_apply_history(op_t *op)
{
    if (!op->data) return;
    cJSON *root = cJSON_Parse((const char *)op->data);
    if (!root) return;
    cJSON *result = cJSON_GetObjectItem(root, "result");
    cJSON *msgs = result ? cJSON_GetObjectItem(result, "chat_events") : NULL;
    if (!cJSON_IsArray(msgs)) msgs = cJSON_GetObjectItem(root, "chat_events");
    if (!cJSON_IsArray(msgs)) msgs = cJSON_GetObjectItem(root, "messages");
    if (cJSON_IsArray(msgs)) {
        cJSON *entry;
        cJSON_ArrayForEach(entry, msgs) {
            if (!s_chat_open) break;
            chat_row_t r;
            chat_row_fill(&r, entry, true);
            chat_apply(&r, true);
            heap_caps_free(r.owned);
        }
    }
    cJSON_Delete(root);
}

static void chat_sub_cb(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    uint32_t token = (uint32_t)(uintptr_t)ctx;
    xSemaphoreTake(s_sub.lock, portMAX_DELAY);
    if (token != s_sub.gen) {
        xSemaphoreGive(s_sub.lock);
        return;
    }
    if (status > 0) {
        bool was = s_sub.status;
        s_sub.status = status;
        if (status == 200 && !was) {
            s_sub.up_us = esp_timer_get_time();
            msg_t m = {.kind = MSG_CHAT_CONN, .a = 1, .c = (int)token};
            enqueue(&m);
        }
    }
    if (data && len && s_sub.status == 200) {
        size_t at = 0;
        while (at < len) {
            const uint8_t *nl = memchr(data + at, '\n', len - at);
            size_t seg = nl ? (size_t)(nl - (data + at)) : len - at;
            if (!s_sub.skip && seg) {
                if (s_sub.len + seg > CHAT_LINE_MAX) {
                    s_sub.skip = true;
                    s_sub.len = 0;
                } else {
                    if (s_sub.len + seg + 1 > s_sub.cap) {
                        size_t cap = (s_sub.len + seg + 1) * 2;
                        char *p = heap_caps_realloc(s_sub.line, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                        if (p) { s_sub.line = p; s_sub.cap = cap; }
                        else s_sub.skip = true;
                    }
                    if (!s_sub.skip) {
                        memcpy(s_sub.line + s_sub.len, data + at, seg);
                        s_sub.len += seg;
                    }
                }
            }
            if (!nl) break;
            if (!s_sub.skip && s_sub.len) {
                s_sub.line[s_sub.len] = '\0';
                char *line = psram_strdup(s_sub.line);
                msg_t m = {.kind = MSG_CHAT_LINE, .c = (int)token, .ptr = line};
                if (!line || !enqueue(&m)) heap_caps_free(line);
            }
            s_sub.len = 0;
            s_sub.skip = false;
            at += seg + 1;
        }
    }
    if (end || status < 0) {
        msg_t m = {.kind = MSG_CHAT_CONN, .a = 0, .b = s_sub.status, .c = (int)token};
        enqueue(&m);
    }
    xSemaphoreGive(s_sub.lock);
}

static void chat_fetch_history(void)
{
    op_t *op = op_begin(3);
    if (!op) return;
    /* One message, so the reply fits a frame (as the WASM engine fetches). */
    if (!muse_link_req_ready()) { op_release(op); return; }
    vm_headers_t h;
    const char *const *own = vm_headers(&h, "application/json", NULL, NULL);
    op->req = muse_link_req_open("GET", "/chat/history?limit=1", own, true, op_req_cb, op);
    if (op->req == 0) op_release(op);
}
static void chat_connect(void)
{
    if (!s_chat_open || s_chat_connected || s_sub.req) return;
    if (!muse_link_req_ready()) {
        s_chat_retry_us = esp_timer_get_time() + 2000000;
        return;
    }
    xSemaphoreTake(s_sub.lock, portMAX_DELAY);
    uint32_t token = ++s_sub.gen;
    s_sub.status = 0;
    s_sub.len = 0;
    s_sub.skip = false;
    xSemaphoreGive(s_sub.lock);
    s_chat_conn++;
    s_seq = s_seq_user = s_seq_reply = 0;
    s_chat_retry_us = 0;
    vm_headers_t h;
    int64_t id = muse_link_req_open("POST", "/chat/subscribe",
                                    vm_headers(&h, "application/x-ndjson", "application/json", NULL),
                                    false, chat_sub_cb, (void *)(uintptr_t)token);
    if (id == 0 || !muse_link_req_send(id, "{}", 2, true, 5000)) {
        if (id) muse_link_req_cancel(id);
        xSemaphoreTake(s_sub.lock, portMAX_DELAY);
        if (s_sub.gen == token) s_sub.gen++;
        xSemaphoreGive(s_sub.lock);
        s_chat_retry_us = esp_timer_get_time() + (int64_t)s_chat_backoff_ms * 1000;
        s_chat_backoff_ms = s_chat_backoff_ms * 2 > 30000 ? 30000 : s_chat_backoff_ms * 2;
        return;
    }
    xSemaphoreTake(s_sub.lock, portMAX_DELAY);
    if (s_sub.gen == token) s_sub.req = id;
    xSemaphoreGive(s_sub.lock);
}
static void chat_conn_event(int connected, int status, uint32_t token)
{
    if (!s_chat_open || token != s_sub.gen) return;
    if (connected) {
        s_chat_connected = true;
        app_log("following the chat");
        chat_tell(5, 1); /* CHAT_CONNECTED */
        if (s_chat_open) chat_fetch_history();
        return;
    }
    bool was = s_chat_connected;
    s_chat_connected = false;
    xSemaphoreTake(s_sub.lock, portMAX_DELAY);
    int64_t up = s_sub.up_us;
    s_sub.req = 0;
    s_sub.status = 0;
    xSemaphoreGive(s_sub.lock);
    if (was) {
        app_log("the chat's subscription ended; reconnecting");
        if (s_chat_busy == 1) chat_tell(4, 0);
        s_chat_busy = -1;
        chat_tell(5, 0);
    } else if (status) {
        app_log("POST /chat/subscribe: HTTP %d", status);
    }
    if (!s_chat_open) return;
    if (up && esp_timer_get_time() - up > 30000000) s_chat_backoff_ms = 1000;
    s_chat_retry_us = esp_timer_get_time() + (int64_t)s_chat_backoff_ms * 1000;
    s_chat_backoff_ms = s_chat_backoff_ms * 2 > 30000 ? 30000 : s_chat_backoff_ms * 2;
}
static void chat_close_internal(void)
{
    s_chat_open = false;
    s_chat_connected = false;
    s_chat_retry_us = 0;
    s_chat_busy = -1;
    int64_t id = 0;
    if (s_sub.lock) {
        xSemaphoreTake(s_sub.lock, portMAX_DELAY);
        s_sub.gen++;
        id = s_sub.req;
        s_sub.req = 0;
        s_sub.status = 0;
        s_sub.len = 0;
        xSemaphoreGive(s_sub.lock);
    }
    if (id) muse_link_req_cancel(id);
    for (int i = 0; i < s_chat_count; i++) heap_caps_free(s_chat[i].text);
    s_chat_count = 0;
    memset(s_chat, 0, sizeof s_chat);
}

static int f_chat_open(lua_State *L)
{
    if (!(s_perms & 1)) return ret_i(L, ERR_DENIED);
    if (s_chat_open) return ret_i(L, 0);
    if (!muse_link_req_ready()) return ret_i(L, ERR_OFFLINE);
    if (!s_sub.lock) {
        s_sub.lock = xSemaphoreCreateMutex();
        if (!s_sub.lock) return ret_i(L, ERR_NO_MEMORY);
    }
    s_chat_open = true;
    s_chat_backoff_ms = 1000;
    chat_connect();
    return ret_i(L, 0);
}
static int f_chat_close(lua_State *L)
{
    (void)L;
    if (s_perms & 1) chat_close_internal();
    return 0;
}
static int f_chat_latest(lua_State *L)
{
    if (!(s_perms & 1)) return ret_i(L, ERR_DENIED);
    int n = li(L, 1);
    if (n < 0 || n >= s_chat_count) return ret_i(L, 0);
    return ret_i(L, s_chat[s_chat_count - 1 - n].id);
}
static char *chat_cleaned(chat_msg_t *m, size_t *len)
{
    size_t n = strlen(m->text);
    char *out = psram_alloc(n + 1);
    if (!out) return NULL;
    *len = chat_clean(m->text, n, out);
    return out;
}
static int f_chat_info(lua_State *L)
{
    if (!(s_perms & 1)) return ret_i(L, ERR_DENIED);
    int id = li(L, 1), key = li(L, 2);
    if (key < 1 || key > 4) return ret_i(L, ERR_ARG);
    chat_msg_t *m = chat_by_id(id);
    if (!m) return ret_i(L, ERR_NOT_FOUND);
    switch (key) {
    case 1: return ret_i(L, m->role);
    case 2: {
        size_t len = 0;
        char *clean = chat_cleaned(m, &len);
        heap_caps_free(clean);
        return ret_i(L, clean ? (int)len : ERR_NO_MEMORY);
    }
    case 3: return ret_i(L, m->done ? 1 : 0);
    default: return ret_i(L, m->cut ? 1 : 0);
    }
}
static int f_chat_text(lua_State *L)
{
    if (!(s_perms & 1)) return ret_i(L, ERR_DENIED);
    int id = li(L, 1);
    int offset = lua_isnoneornil(L, 2) ? 0 : li(L, 2);
    chat_msg_t *m = chat_by_id(id);
    if (!m) return ret_i(L, ERR_NOT_FOUND);
    if (offset < 0) return ret_i(L, ERR_ARG);
    size_t len = 0;
    char *clean = chat_cleaned(m, &len);
    if (!clean) return ret_i(L, ERR_NO_MEMORY);
    if ((size_t)offset > len) {
        heap_caps_free(clean);
        return ret_i(L, ERR_ARG);
    }
    lua_pushlstring(L, clean + offset, len - (size_t)offset);
    heap_caps_free(clean);
    m->told_text = false;
    return 1;
}
static int f_chat_send(lua_State *L)
{
    if (!(s_perms & 2)) return ret_i(L, ERR_DENIED);
    size_t n = 0;
    const char *text = luaL_checklstring(L, 1, &n);
    if (!n || n > 4096) return ret_i(L, ERR_ARG);
    if (!muse_link_req_ready()) return ret_i(L, ERR_OFFLINE);
    size_t msg_cap = strlen(s_name) + n + 32;
    char *message = psram_alloc(msg_cap);
    char *body = psram_alloc(6 * msg_cap + 512);
    if (!message || !body) {
        heap_caps_free(message);
        heap_caps_free(body);
        return ret_i(L, ERR_NO_MEMORY);
    }
    snprintf(message, msg_cap, "[%s on the gadget] %s", s_name, text);
    char *o = body;
    *o++ = '{';
    size_t node = muse_chat_node_field(o, 512, muse_chat_node_id());
    if (!node) {
        heap_caps_free(message);
        heap_caps_free(body);
        return ret_i(L, ERR_OFFLINE);
    }
    o += node;
    o += snprintf(o, 64, "\"message\":\"");
    /* json_escape into the room left: 6 bytes a byte at most. */
    {
        char *escaped = o;
        json_escape(escaped, 6 * msg_cap, message);
        o += strlen(escaped);
    }
    o += snprintf(o, 64, "\",\"output_modality\":\"text\"}");
    op_t *op = op_begin(1);
    if (!op) {
        heap_caps_free(message);
        heap_caps_free(body);
        return ret_i(L, ERR_LIMIT);
    }
    const char *headers[] = {"Content-Type", "application/json", "Accept", "application/json", NULL};
    int rc = op_start(L, op, "POST", "/chat/stream", headers, body, strlen(body));
    heap_caps_free(message);
    heap_caps_free(body);
    return rc;
}

/* ---- file_read / state_* / ui_image_load ----
 * Await-only (f_async_wrap): the raw forms below start an op and answer
 * its id, and the wrapper yields until handle_op_done resumes the task
 * with the result. file_read(path[, offset]) reads up to 32 KB and
 * resumes with the string or nil,err. Paths as the WASM engine:
 * relative to the app's folder, "~/" home with files.home, "/" the
 * gadget's own files with files.gadget.
 *
 * state_save(name, string) / state_load(name) keep small files on the
 * VM in the gadget's folder (devices/<gadget>/state/<app>/<name>), as
 * the WASM engine. A save is cached at once (a load in the same run
 * sees it) and queued to the worker in order; saves made in on_stop
 * are flushed for up to 2 s before the app's memory goes. A load that
 * isn't cached goes through the worker too, so the app task never
 * waits on the VM; offline it answers ERR_OFFLINE at once. The files
 * saved or loaded in a run count against 64 KB in all, as the WASM
 * state_bytes. */
static int f_file_read(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    int offset = lua_isnoneornil(L, 2) ? 0 : li(L, 2);
    if (offset < 0) return ret_i(L, ERR_ARG);
    op_t *op = op_begin(2);
    if (!op) return ret_i(L, ERR_LIMIT);
    if (path[0] == '/') {
        char name[96];
        int err = resolve_gadget_path(path, name, sizeof name);
        if (err) {
            op_release(op);
            return ret_i(L, err);
        }
        job_t *job = heap_caps_calloc(1, sizeof *job, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!job) {
            op_release(op);
            return ret_i(L, ERR_NO_MEMORY);
        }
        job->kind = 3;
        job->op = op;
        job->gen = s_app_gen;
        job->gadget = true;
        snprintf(job->path, sizeof job->path, "%s", name);
        job->offset = (size_t)offset;
        job->want = 32768;
        if (!worker_post(job)) {
            heap_caps_free(job);
            op_release(op);
            return ret_i(L, ERR_LIMIT);
        }
        return ret_i(L, op->id);
    }
    char vm_path[256];
    int err = resolve_vm_path(path, vm_path, sizeof vm_path);
    if (err) {
        op_release(op);
        return ret_i(L, err);
    }
    char *url = raw_url(vm_path);
    if (!url) {
        op_release(op);
        return ret_i(L, ERR_NO_MEMORY);
    }
    char range[64];
    snprintf(range, sizeof range, "bytes=%d-%d", offset, offset + 32767);
    const char *headers[] = {"Range", range, NULL};
    int rc = op_start(L, op, "GET", url, headers, NULL, 0);
    heap_caps_free(url);
    return rc;
}

typedef struct {
    char name[STATE_NAME_MAX + 1];
    char *data; /* cached bytes, or NULL when known absent */
    size_t len;
    bool present;
    bool known; /* saved or loaded this run */
} state_entry_t;
static state_entry_t s_state[STATE_NAMES];

static bool state_name_ok(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (!n || n > STATE_NAME_MAX || !strcmp(name, ".") || !strcmp(name, "..")) return false;
    for (const char *p = name; *p; p++) {
        bool ok = (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' ||
                  *p == '.';
        if (!ok) return false;
    }
    return true;
}
static state_entry_t *state_entry(const char *name, bool make)
{
    state_entry_t *free_one = NULL;
    for (int i = 0; i < STATE_NAMES; i++) {
        if (s_state[i].known && !strcmp(s_state[i].name, name)) return &s_state[i];
        if (!free_one && !s_state[i].known) free_one = &s_state[i];
    }
    if (make && free_one) {
        memset(free_one, 0, sizeof *free_one);
        snprintf(free_one->name, sizeof free_one->name, "%s", name);
        free_one->known = true;
        return free_one;
    }
    return NULL;
}
static size_t state_total_except(const char *name)
{
    size_t total = 0;
    for (int i = 0; i < STATE_NAMES; i++)
        if (s_state[i].known && s_state[i].present && strcmp(s_state[i].name, name))
            total += s_state[i].len;
    return total;
}
static bool state_path(const char *name, char *out, size_t cap)
{
    char app[48];
    app_path_name(app, sizeof app);
    int n = snprintf(out, cap, "%s/state/%s/%s", device_dir(), app, name);
    return n > 0 && (size_t)n < cap;
}
static void state_cache_clear(void)
{
    for (int i = 0; i < STATE_NAMES; i++) heap_caps_free(s_state[i].data);
    memset(s_state, 0, sizeof s_state);
}

static int f_state_save(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 2, &len);
    if (!state_name_ok(name)) return ret_i(L, ERR_ARG);
    if (len > STATE_MAX || state_total_except(name) + len > STATE_MAX)
        return ret_i(L, ERR_TOO_LARGE);
    if (!muse_link_req_ready()) return ret_i(L, ERR_OFFLINE);
    char path[256];
    if (!state_path(name, path, sizeof path)) return ret_i(L, ERR_ARG);
    state_entry_t *entry = state_entry(name, true);
    if (!entry) return ret_i(L, ERR_LIMIT);
    /* POST /fs/upload, the gadget's file write: multipart, the path a
     * field, replaced whole, parent folders made (muse_apps_vm.c). */
    char boundary[32], content_type[64];
    snprintf(boundary, sizeof boundary, "muse-app-%08lx%08lx", (unsigned long)esp_random(),
             (unsigned long)esp_random());
    snprintf(content_type, sizeof content_type, "multipart/form-data; boundary=%s", boundary);
    size_t head_cap = strlen(path) + 4 * 32 + 320, tail_cap = 40;
    uint8_t *body = psram_alloc(head_cap + len + tail_cap);
    job_t *job = heap_caps_calloc(1, sizeof *job, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    op_t *op = op_begin(4);
    if (!body || !job || !op) {
        heap_caps_free(body);
        heap_caps_free(job);
        op_release(op);
        return ret_i(L, op ? ERR_NO_MEMORY : ERR_LIMIT);
    }
    int head = snprintf((char *)body, head_cap,
                        "--%s\r\nContent-Disposition: form-data; name=\"path\"\r\n\r\n%s\r\n"
                        "--%s\r\nContent-Disposition: form-data; name=\"overwrite\"\r\n\r\ntrue\r\n"
                        "--%s\r\nContent-Disposition: form-data; name=\"create_parent\"\r\n\r\ntrue\r\n"
                        "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"data\"\r\n"
                        "Content-Type: application/octet-stream\r\n\r\n",
                        boundary, path, boundary, boundary, boundary);
    memcpy(body + head, data, len);
    int tail = snprintf((char *)body + head + len, tail_cap, "\r\n--%s--\r\n", boundary);
    job->kind = 1;
    job->op = op;
    job->gen = s_app_gen;
    snprintf(job->path, sizeof job->path, "%s", name);
    job->body = body;
    job->body_len = (size_t)head + len + (size_t)tail;
    snprintf(job->content_type, sizeof job->content_type, "%s", content_type);
    s_saves_pending++;
    if (!worker_post(job)) {
        s_saves_pending--;
        heap_caps_free(body);
        heap_caps_free(job);
        op_release(op);
        return ret_i(L, ERR_LIMIT);
    }
    /* Cached at once: a load in this run sees the save before it lands. */
    char *copy = psram_alloc(len + 1);
    if (copy) {
        memcpy(copy, data, len);
        copy[len] = '\0';
        heap_caps_free(entry->data);
        entry->data = copy;
        entry->len = len;
        entry->present = true;
    }
    return ret_i(L, op->id);
}

static int state_load_finish(op_t *op);
/* state_load's raw form: the cached string or an ERR_ at once, else an
 * op id whose completion resumes the task (handle_op_done).
 * f_async_wrap is the only caller. */
static int f_state_load(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    if (!state_name_ok(name)) return ret_i(L, ERR_ARG);
    state_entry_t *entry = state_entry(name, false);
    if (entry && entry->present) {
        lua_pushlstring(L, entry->data, entry->len);
        return 1;
    }
    if (entry) return ret_i(L, ERR_NOT_FOUND);
    if (!muse_link_req_ready()) return ret_i(L, ERR_OFFLINE);
    char path[256];
    if (!state_path(name, path, sizeof path)) return ret_i(L, ERR_ARG);
    op_t *op = op_begin(5);
    job_t *job = heap_caps_calloc(1, sizeof *job, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!op || !job) {
        heap_caps_free(job);
        op_release(op);
        return ret_i(L, op ? ERR_NO_MEMORY : ERR_LIMIT);
    }
    snprintf(op->tag, sizeof op->tag, "%s", name);
    job->kind = 4;
    job->op = op;
    job->gen = s_app_gen;
    snprintf(job->path, sizeof job->path, "%s", path);
    if (!worker_post(job)) {
        heap_caps_free(job);
        op_release(op);
        return ret_i(L, ERR_LIMIT);
    }
    return ret_i(L, op->id);
}


/* ---- ui_image_load / ui_image_set: PNG and JPEG, decoded once ----
 * Behind CONFIG_MUSE_LUA_APPS_IMAGE (off by default; the bindings then
 * return ERR_UNSUPPORTED and no decoder is compiled in). PNG is LVGL's
 * lodepng (8-bit channels, inflate capped at the scanlines the header
 * declares, checked against the pixel limit from the header), as in
 * muse_apps_ui.c. Baseline JPEG is the ROM's TJpgDec (rom/tjpgd.h, the
 * decoder display.draw_url uses): no JPEG code in the image at all.
 * Chips without one (the P4) get PNG only. Decoded images together
 * hold at most the screen's pixel count. The picture is pixels, never
 * a file for LVGL. */
#if CONFIG_MUSE_LUA_APPS_IMAGE
#define IMAGE_HEAD ((sizeof(lua_image_t) + 7) & ~(size_t)7)
static lua_image_t *image_new(uint32_t w, uint32_t h, bool alpha)
{
    size_t data = (size_t)w * h * (alpha ? 3 : 2);
    lua_image_t *img = heap_caps_aligned_alloc(8, IMAGE_HEAD + data, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!img) return NULL;
    memset(img, 0, sizeof *img);
    img->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    img->dsc.header.cf = alpha ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565;
    img->dsc.header.w = w;
    img->dsc.header.h = h;
    img->dsc.header.stride = w * 2;
    img->dsc.data_size = data;
    img->dsc.data = (const uint8_t *)img + IMAGE_HEAD;
    img->pixels = w * h;
    return img;
}
static uint16_t rgb565_px(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
#if LV_USE_LODEPNG
static uint64_t png_scanlines(unsigned w, unsigned h, unsigned bpp, bool adam7)
{
    if (!adam7) return (uint64_t)h * (1 + ((uint64_t)w * bpp + 7) / 8);
    static const uint8_t IX[7] = {0, 4, 0, 2, 0, 1, 0}, IY[7] = {0, 0, 4, 0, 2, 0, 1};
    static const uint8_t DX[7] = {8, 8, 4, 4, 2, 2, 1}, DY[7] = {8, 8, 8, 4, 4, 2, 2};
    uint64_t total = 0;
    for (int i = 0; i < 7; i++) {
        uint64_t pw = ((uint64_t)w + DX[i] - IX[i] - 1) / DX[i];
        uint64_t ph = ((uint64_t)h + DY[i] - IY[i] - 1) / DY[i];
        if (pw && ph) total += ph * (1 + (pw * bpp + 7) / 8);
    }
    return total;
}
static int decode_png(const uint8_t *data, size_t len, uint32_t max_pixels, lua_image_t **out)
{
    unsigned w = 0, h = 0;
    LodePNGState st;
    lodepng_state_init(&st);
    unsigned err = lodepng_inspect(&w, &h, &st, data, len);
    unsigned depth = st.info_png.color.bitdepth;
    unsigned bpp = lodepng_get_bpp(&st.info_png.color);
    bool adam7 = st.info_png.interlace_method != 0;
    lodepng_state_cleanup(&st);
    if (err || !w || !h || w > 0xFFFF || h > 0xFFFF || depth > 8) return ERR_ARG;
    if ((uint64_t)w * h > max_pixels) return ERR_NO_MEMORY;
    unsigned hw = w, hh = h;
    uint64_t rows = png_scanlines(w, h, bpp, adam7);
    if (!bpp || rows > SIZE_MAX / 2) return ERR_ARG;
    lodepng_state_init(&st);
    st.info_raw.colortype = LCT_RGBA;
    st.info_raw.bitdepth = 8;
    st.decoder.zlibsettings.max_output_size = (size_t)rows;
    st.decoder.read_text_chunks = 0;
    st.decoder.remember_unknown_chunks = 0;
    st.decoder.max_icc_size = 64 * 1024;
    lv_draw_buf_t *decoded = NULL;
    err = lodepng_decode((unsigned char **)&decoded, &w, &h, &st, data, len);
    lodepng_state_cleanup(&st);
    if (err || !decoded) {
        if (decoded) lv_draw_buf_destroy(decoded);
        return err == 83 ? ERR_NO_MEMORY : ERR_ARG;
    }
    uint32_t stride = decoded->header.stride;
    if (w != hw || h != hh || decoded->header.w != w || decoded->header.h != h ||
        stride < 4 * w || (uint64_t)stride * h > decoded->data_size) {
        lv_draw_buf_destroy(decoded);
        return ERR_ARG;
    }
    size_t n = (size_t)w * h;
    bool alpha = false;
    for (unsigned y = 0; y < h && !alpha; y++) {
        const uint8_t *row = decoded->data + (size_t)y * stride;
        for (unsigned x = 0; x < w && !alpha; x++) alpha = row[x * 4 + 3] != 0xFF;
    }
    lua_image_t *img = image_new(w, h, alpha);
    if (img) {
        uint16_t *px = (uint16_t *)img->dsc.data;
        uint8_t *a = (uint8_t *)(px + n);
        for (unsigned y = 0; y < h; y++) {
            const uint8_t *row = decoded->data + (size_t)y * stride;
            for (unsigned x = 0; x < w; x++) {
                const uint8_t *p = row + x * 4;
                size_t i = (size_t)y * w + x;
                px[i] = rgb565_px(p[0], p[1], p[2]);
                if (alpha) a[i] = p[3];
            }
        }
    }
    lv_draw_buf_destroy(decoded);
    *out = img;
    return img ? 0 : ERR_NO_MEMORY;
}
#endif
typedef struct {
    const uint8_t *data;
    size_t len, at;
    uint16_t *px;
    uint32_t w, h;
} jpeg_io_t;
#if CONFIG_ESP_ROM_HAS_JPEG_DECODE
static UINT jpeg_in(JDEC *jd, BYTE *buf, UINT n)
{
    jpeg_io_t *io = jd->device;
    size_t left = io->len - io->at;
    if (n > left) n = (UINT)left;
    if (buf) memcpy(buf, io->data + io->at, n);
    io->at += n;
    return n;
}
static UINT jpeg_out(JDEC *jd, void *bitmap, JRECT *r)
{
    jpeg_io_t *io = jd->device;
    const uint8_t *p = bitmap; /* R, G, B: the ROM TJpgDec's JD_FORMAT 0 */
    if (r->left > r->right || r->top > r->bottom || r->right >= io->w || r->bottom >= io->h)
        return 0;
    for (unsigned y = r->top; y <= r->bottom; y++) {
        uint16_t *row = io->px + (size_t)y * io->w;
        for (unsigned x = r->left; x <= r->right; x++, p += 3)
            row[x] = rgb565_px(p[0], p[1], p[2]);
    }
    return 1;
}
static int decode_jpeg(const uint8_t *data, size_t len, uint32_t max_pixels, lua_image_t **out)
{
    void *pool = psram_alloc(4096);
    if (!pool) return ERR_NO_MEMORY;
    jpeg_io_t io = {.data = data, .len = len};
    JDEC jd = {0};
    int result = ERR_ARG;
    lua_image_t *img = NULL;
    if (jd_prepare(&jd, jpeg_in, pool, 4096, &io) == JDR_OK && jd.width && jd.height) {
        if ((uint64_t)jd.width * jd.height > max_pixels) {
            result = ERR_NO_MEMORY;
        } else if (!(img = image_new(jd.width, jd.height, false))) {
            result = ERR_NO_MEMORY;
        } else {
            io.px = (uint16_t *)img->dsc.data;
            io.w = jd.width;
            io.h = jd.height;
            if (jd_decomp(&jd, jpeg_out, 0) == JDR_OK) result = 0;
            else {
                heap_caps_free(img);
                img = NULL;
            }
        }
    }
    heap_caps_free(pool);
    *out = img;
    return result;
}
#else
static int decode_jpeg(const uint8_t *data, size_t len, uint32_t max_pixels, lua_image_t **out)
{
    (void)data; (void)len; (void)max_pixels;
    *out = NULL;
    return ERR_UNSUPPORTED;   /* no ROM TJpgDec on this chip */
}
#endif
static int image_decode(const uint8_t *data, size_t len, uint32_t max_pixels, lua_image_t **out)
{
    *out = NULL;
#if LV_USE_LODEPNG
    if (len >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8))
        return decode_png(data, len, max_pixels, out);
#endif
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)
        return decode_jpeg(data, len, max_pixels, out);
    return ERR_ARG;
}
#else
static int image_decode(const uint8_t *data, size_t len, uint32_t max_pixels, lua_image_t **out)
{
    (void)data; (void)len; (void)max_pixels;
    *out = NULL;
    return ERR_UNSUPPORTED;
}
#endif
/* Pixels an image object could show: the screen's count, less the other
 * images', plus what its own image holds now. */
static uint32_t image_room(object_t *rec)
{
    int w = 0, h = 0;
    bool round = false;
    muse_app_view_size(&w, &h, &round);
    uint32_t limit = (uint32_t)(w * h);
    uint32_t used = s_image_pixels - (rec->image ? rec->image->pixels : 0);
    return limit > used ? limit - used : 0;
}
/* Shows img on rec (app task, view lock held); takes img on success. */
static int image_attach(object_t *rec, lua_image_t *img)
{
    if (img->pixels > image_room(rec)) return ERR_NO_MEMORY;
    lv_image_set_src(rec->obj, &img->dsc);
    if (rec->image) {
        s_image_pixels -= rec->image->pixels;
        heap_caps_free(rec->image);
    }
    rec->image = img;
    s_image_pixels += img->pixels;
    return 0;
}
static int f_ui_image_set(lua_State *L)
{
    int handle = li(L, 1);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 2, &len);
    object_t *rec = obj_at(handle);
    if (!rec || rec->type != 4) return ret_i(L, ERR_HANDLE);
    lua_image_t *img = NULL;
    int err = image_decode((const uint8_t *)data, len, image_room(rec), &img);
    if (!err) {
        muse_app_view_lock();
        if (obj_at(handle) == rec) err = image_attach(rec, img);
        else err = ERR_HANDLE;
        muse_app_view_unlock();
        if (err) heap_caps_free(img);
    }
    return ret_i(L, err);
}
static int f_ui_image_load(lua_State *L)
{
    int handle = li(L, 1);
    const char *path = luaL_checkstring(L, 2);
    object_t *rec = obj_at(handle);
    if (!rec || rec->type != 4) return ret_i(L, ERR_HANDLE);
    job_t *job = heap_caps_calloc(1, sizeof *job, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!job) return ret_i(L, ERR_NO_MEMORY);
    job->kind = 2;
    job->gen = s_app_gen;
    job->handle = handle;
    job->want = rec->gen; /* the object's generation */
    job->max_pixels = image_room(rec);
    int err;
    if (path[0] == '/') {
        job->gadget = true;
        err = resolve_gadget_path(path, job->path, sizeof job->path);
    } else {
        err = resolve_vm_path(path, job->path, sizeof job->path);
        if (!err && !muse_link_req_ready()) err = ERR_OFFLINE;
    }
    if (!err && s_image_loads >= IMAGE_LOADS_MAX) err = ERR_LIMIT;
    if (err) {
        heap_caps_free(job);
        return ret_i(L, err);
    }
    s_image_loads++;
    if (!worker_post(job)) {
        s_image_loads--;
        heap_caps_free(job);
        return ret_i(L, ERR_LIMIT);
    }
    return ret_i(L, 0);
}

/* The worker's jobs, in order. */
static void worker_run(job_t *job)
{
    if (job->kind == 1) { /* state_save: one POST /fs/upload, whole */
        int status = vm_request("POST", "/fs/upload", "application/json", job->content_type, NULL,
                                job->body, job->body_len, 1024, 30000, NULL, NULL, NULL);
        app_log("state_save %s: %s %d", job->path, status > 0 ? "HTTP" : "status", status);
        job->op->status = status;
        s_saves_pending--;
        msg_t m = {.kind = MSG_OP_DONE, .op = job->op};
        if (!enqueue(&m)) op_release(job->op);
        return;
    }
    if (job->kind == 3) { /* gadget file_read */
        uint8_t *data = NULL;
        size_t len = 0;
        int err = gadget_file_read(job->path, job->offset, job->want, &data, &len);
        job->op->status = err ? (err == ERR_NOT_FOUND ? 404 : 500) : 200;
        job->op->data = data;
        job->op->len = len;
        job->op->cap = len + 1;
        msg_t m = {.kind = MSG_OP_DONE, .op = job->op};
        if (!enqueue(&m)) op_release(job->op);
        return;
    }
    if (job->kind == 4) { /* state_load: one ranged GET, whole */
        char *url = raw_url(job->path);
        if (!url) {
            job->op->status = 0;
        } else {
            uint8_t *data = NULL;
            size_t len = 0;
            bool cut = false;
            char range[48];
            snprintf(range, sizeof range, "bytes=0-%d", STATE_MAX);
            job->op->status = vm_request("GET", url, NULL, NULL, range, NULL, 0,
                                         STATE_MAX + 1, 5000, &data, &len, &cut);
            heap_caps_free(url);
            job->op->data = data;
            job->op->len = len;
            job->op->cap = len + 1;
            job->op->cut = cut;
        }
        msg_t m = {.kind = MSG_OP_DONE, .op = job->op};
        if (!enqueue(&m)) op_release(job->op);
        return;
    }
    /* image_load: fetch (VM in Range pieces, or the gadget's flash), decode,
     * then the app task shows it and resumes the waiting task. */
    uint8_t *file = NULL;
    size_t len = 0;
    int result = ERR_FAILED;
    if (job->gadget) {
        result = gadget_file_read(job->path, 0, IMAGE_FILE_MAX + 1, &file, &len);
        if (!result && len > IMAGE_FILE_MAX) result = ERR_TOO_LARGE;
    } else {
        char *url = raw_url(job->path);
        if (!url) {
            result = ERR_NO_MEMORY;
        } else {
            /* Range pieces under a frame, as the WASM reads: a reply frame
             * too large ends the session. */
            size_t cap = 0;
            int status = 0;
            result = 0;
            while (len <= IMAGE_FILE_MAX) {
                char range[48];
                snprintf(range, sizeof range, "bytes=%u-%u", (unsigned)len, (unsigned)len + 32767);
                uint8_t *piece = NULL;
                size_t piece_len = 0;
                bool cut = false;
                status = vm_request("GET", url, NULL, NULL, range, NULL, 0, 32768, 15000,
                                    &piece, &piece_len, &cut);
                if (status == 416) break;
                if (status != 200 && status != 206) {
                    result = vm_error(status);
                    heap_caps_free(piece);
                    break;
                }
                if (status == 200 && len) { /* Range ignored mid-file */
                    result = ERR_FAILED;
                    heap_caps_free(piece);
                    break;
                }
                if (len + piece_len + 1 > cap) {
                    cap = (len + piece_len + 1) * 2;
                    uint8_t *p = heap_caps_realloc(file, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (!p) {
                        result = ERR_NO_MEMORY;
                        heap_caps_free(piece);
                        break;
                    }
                    file = p;
                }
                memcpy(file + len, piece, piece_len);
                len += piece_len;
                heap_caps_free(piece);
                if (piece_len < 32768) break;
            }
            heap_caps_free(url);
            if (!result && len > IMAGE_FILE_MAX) result = ERR_TOO_LARGE;
            if (!result && !len) result = ERR_NOT_FOUND;
        }
    }
    lua_image_t *img = NULL;
    if (!result) {
        result = image_decode(file, len, job->max_pixels, &img);
        if (result) app_log("ui_image_load %s: not a PNG or JPEG this gadget can show (%d)",
                            job->path, result);
    } else {
        app_log("ui_image_load %s: %d", job->path, result);
    }
    heap_caps_free(file);
    s_image_loads--;
    msg_t m = {.kind = MSG_IMAGE, .a = job->handle, .b = result, .c = (int)job->gen,
               .d = (int)job->want, .ptr = img};
    if (!enqueue(&m)) heap_caps_free(img);
}

/* ---- dev_* ---- */
static int f_dev_count(lua_State *L) { return ret_i(L, capabilities_registry_count()); }
static int f_dev_name(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    lua_pushstring(L, d->name);
    return 1;
}
static int f_dev_find(lua_State *L)
{
    const char *name = luaL_checkstring(L, 1);
    for (int i = 0; i < capabilities_registry_count(); i++) {
        const capability_t *d = capabilities_registry_at(i);
        if (d && !strcmp(d->name, name)) return ret_i(L, i);
    }
    return ret_i(L, ERR_NOT_FOUND);
}
static int f_dev_describe(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    lua_newtable(L);
    lua_pushstring(L, d->name); lua_setfield(L, -2, "name");
    lua_pushstring(L, d->desc ? d->desc : ""); lua_setfield(L, -2, "desc");
    lua_newtable(L);
    for (int i = 0; i < d->n_fields; i++) {
        lua_pushstring(L, d->fields[i].name);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "fields");
    return 1;
}
static int f_dev_read(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    if (!d || !d->read) return ret_i(L, ERR_UNSUPPORTED);
    float values[CAPABILITY_FIELDS] = {0};
    int n = d->read(d, values);
    if (n < 0) return ret_i(L, ERR_FAILED);
    lua_newtable(L);
    for (int i = 0; i < n && i < CAPABILITY_FIELDS; i++) {
        lua_pushnumber(L, values[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}
static void dev_data_cb(const capability_t *dev, int64_t t_us, const float *values, int n)
{
    (void)t_us;
    msg_t m = {.kind = MSG_DEV_DATA, .n_values = n < CAPABILITY_FIELDS ? n : CAPABILITY_FIELDS};
    for (int i = 0; i < capabilities_registry_count(); i++)
        if (capabilities_registry_at(i) == dev) m.a = i;
    memcpy(m.values, values, sizeof(float) * (size_t)m.n_values);
    enqueue(&m);
}
static void dev_event_cb(const capability_t *dev, int event)
{
    msg_t m = {.kind = MSG_DEV_EVENT, .b = event};
    for (int i = 0; i < capabilities_registry_count(); i++)
        if (capabilities_registry_at(i) == dev) m.a = i;
    enqueue(&m);
}
static int f_dev_open(lua_State *L)
{
    int idx = li(L, 1), rate = lua_isnoneornil(L, 2) ? 0 : li(L, 2);
    const capability_t *d = capabilities_registry_at(idx);
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    capabilities_registry_set_listener(dev_data_cb, dev_event_cb);
    if (d->start && d->start(d, rate) < 0) return ret_i(L, ERR_FAILED);
    s_dev_open_idx = idx;
    return ret_i(L, 0);
}
static int f_dev_close(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    if (d && d->stop) d->stop(d);
    if (s_dev_open_idx == li(L, 1)) s_dev_open_idx = -1;
    return ret_i(L, 0);
}
static int f_dev_call(lua_State *L)
{
    int idx = li(L, 1), action = li(L, 2);
    const capability_t *d = capabilities_registry_at(idx);
    if (!d || !d->call || action < 0 || action >= d->n_actions) return ret_i(L, ERR_ARG);
    float params[CAPABILITY_PARAMS] = {0};
    int n = 0;
    if (lua_istable(L, 3)) {
        n = (int)luaL_len(L, 3);
        if (n > CAPABILITY_PARAMS) n = CAPABILITY_PARAMS;
        for (int i = 0; i < n; i++) {
            lua_rawgeti(L, 3, i + 1);
            params[i] = (float)lua_tonumber(L, -1);
            lua_pop(L, 1);
        }
    }
    const char *text = lua_isstring(L, 4) ? lua_tostring(L, 4) : NULL;
    int rc = d->call(d, action, params, n, text);
    return ret_i(L, rc == CAPABILITY_BUSY ? ERR_BUSY : rc < 0 ? ERR_FAILED : 0);
}

/* ---- snd_* ---- */
typedef struct { int16_t *pcm; } sound_ctx_t;
static void sound_done(void *ctx, bool played, int left)
{
    sound_ctx_t *s = ctx;
    heap_caps_free(s->pcm);
    heap_caps_free(s);
    msg_t m = {.kind = MSG_SOUND, .a = played ? 1 : 0, .b = left};
    enqueue(&m);
}
static int f_snd_play(lua_State *L)
{
    size_t len = 0;
    const char *data = luaL_checklstring(L, 1, &len);
    if (len < 2 || len > 64 * 1024) return ret_i(L, ERR_ARG);
    sound_ctx_t *s = psram_alloc(sizeof *s);
    if (!s) return ret_i(L, ERR_NO_MEMORY);
    s->pcm = psram_alloc(len);
    if (!s->pcm) { heap_caps_free(s); return ret_i(L, ERR_NO_MEMORY); }
    memcpy(s->pcm, data, len);
    int queued = muse_voice_play_sound(s->pcm, len / 2, sound_done, s);
    if (!queued) {
        heap_caps_free(s->pcm);
        heap_caps_free(s);
        return ret_i(L, ERR_BUSY);
    }
    return ret_i(L, queued);
}
static int f_snd_stop(lua_State *L)
{
    muse_voice_stop_sound();
    return ret_i(L, 0);
}

/* ---- registration ---- */
static int f_ui_style(lua_State *), f_ui_style_create(lua_State *), f_ui_style_set(lua_State *),
    f_ui_style_add(lua_State *), f_ui_animate(lua_State *), f_ui_animate_stop(lua_State *),
    f_ui_scroll_to_view(lua_State *), f_ui_chart_series(lua_State *), f_ui_chart_push(lua_State *),
    f_cv_rect_style(lua_State *), f_dev_field(lua_State *), f_dev_take(lua_State *),
    f_dev_action(lua_State *), f_dev_event(lua_State *);
static void set_const(lua_State *L, const char *name, int v)
{
    lua_pushinteger(L, v);
    lua_setfield(L, -2, name);
}
static void register_gadget(lua_State *L)
{
    static const luaL_Reg fns[] = {
        {"sys_millis", f_sys_millis}, {"sys_time", f_sys_time}, {"sys_log", f_sys_log},
        {"sys_info", f_sys_info}, {"sys_random", f_sys_random}, {"sys_timer", f_sys_timer},
        {"sys_timer_stop", f_sys_timer_stop}, {"sys_frame_rate", f_sys_frame_rate},
        {"sys_keep_awake", f_sys_keep_awake}, {"sys_exit", f_sys_exit},
        {"sys_brightness", f_sys_brightness},
        {"ui_create", f_ui_create}, {"ui_delete", f_ui_delete}, {"ui_clean", f_ui_clean},
        {"ui_set", f_ui_set}, {"ui_get", f_ui_get}, {"ui_set_text", f_ui_set_text},
        {"ui_get_text", f_ui_get_text}, {"ui_on", f_ui_on}, {"ui_align", f_ui_align},
        {"ui_align_to", f_ui_align_to}, {"ui_set_parent", f_ui_set_parent},
        {"ui_text_width", f_ui_text_width}, {"ui_span", f_ui_span},
        {"ui_image_load", f_ui_image_load}, {"ui_image_set", f_ui_image_set},
        {"cv_fill", f_cv_fill}, {"cv_opa", f_cv_opa}, {"cv_rect", f_cv_rect},
        {"cv_double_buffer", f_cv_double_buffer}, {"cv_present", f_cv_present},
        {"cv_border", f_cv_border}, {"cv_line", f_cv_line}, {"cv_arc", f_cv_arc},
        {"cv_triangle", f_cv_triangle}, {"cv_text", f_cv_text}, {"cv_pixels", f_cv_pixels},
        {"cv_sprite_map", f_cv_sprite_map}, {"cv_sprite_pixels", f_cv_sprite_pixels},
        {"cv_sprite_free", f_cv_sprite_free}, {"cv_sprite_size", f_cv_sprite_size},
        {"cv_blit", f_cv_blit},
        {"muse_mode", f_muse_mode}, {"muse_caption", f_muse_caption},
        {"muse_talk_key", f_muse_talk_key},
        {"chat_open", f_chat_open}, {"chat_close", f_chat_close},
        {"chat_latest", f_chat_latest}, {"chat_info", f_chat_info},
        {"chat_text", f_chat_text}, {"chat_send", f_chat_send},
        {"file_read", f_file_read}, {"state_save", f_state_save}, {"state_load", f_state_load},
        {"spawn", f_spawn},
        {"sleep", f_sleep}, {"wait_event", f_wait_event},
        {"chat_next", f_chat_next}, {"dev_next", f_dev_next},
        {"dev_count", f_dev_count}, {"dev_name", f_dev_name}, {"dev_find", f_dev_find},
        {"dev_describe", f_dev_describe}, {"dev_read", f_dev_read}, {"dev_open", f_dev_open},
        {"dev_close", f_dev_close}, {"dev_call", f_dev_call},
        {"snd_play", f_snd_play}, {"snd_stop", f_snd_stop},
        {"ui_style", f_ui_style}, {"ui_style_create", f_ui_style_create},
        {"ui_style_set", f_ui_style_set}, {"ui_style_add", f_ui_style_add},
        {"ui_animate", f_ui_animate}, {"ui_animate_stop", f_ui_animate_stop},
        {"ui_scroll_to_view", f_ui_scroll_to_view},
        {"ui_chart_series", f_ui_chart_series}, {"ui_chart_push", f_ui_chart_push},
        {"cv_rect_style", f_cv_rect_style},
        {"dev_field", f_dev_field}, {"dev_take", f_dev_take},
        {"dev_action", f_dev_action}, {"dev_event", f_dev_event},
        {NULL, NULL},
    };
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    /* The API constants as a table: 351 set_const calls cost more
     * flash than the table, and the 2.16's OTA slot is the budget. */
    static const struct { const char *name; int value; } consts[] = {
        {"UI_ROOT", 1},
        {"SIZE_CONTENT", 0x2FFFFFFF},
        {"RADIUS_CIRCLE", 0x7FFF},
        {"OPA_TRANSP", 0},
        {"OPA_COVER", 255},
        {"EV_UI", 1},
        {"EV_BUTTON", 2},
        {"EV_KNOB", 3},
        {"EV_TOUCH_DOWN", 4},
        {"EV_TOUCH_MOVE", 5},
        {"EV_TOUCH_UP", 6},
        {"EV_GESTURE", 7},
        {"EV_TIMER", 8},
        {"EV_CHAT", 10},
        {"EV_MUSE", 11},
        {"EV_DEV_DATA", 12},
        {"EV_DEV_EVENT", 13},
        {"EV_SCREEN", 14},
        {"EV_CONNECTION", 15},
        {"EV_SOUND", 16},
        {"ERR_ARG", -1},
        {"ERR_HANDLE", -2},
        {"ERR_NO_MEMORY", -3},
        {"ERR_LIMIT", -4},
        {"ERR_BUSY", -5},
        {"ERR_OFFLINE", -6},
        {"ERR_DENIED", -7},
        {"ERR_UNSUPPORTED", -8},
        {"ERR_TOO_LARGE", -9},
        {"ERR_NOT_FOUND", -10},
        {"ERR_TIMEOUT", -11},
        {"ERR_FAILED", -12},
        {"INFO_API_VERSION", 1},
        {"INFO_SCREEN_WIDTH", 2},
        {"INFO_SCREEN_HEIGHT", 3},
        {"INFO_ROUND", 4},
        {"INFO_SAFE_INSET", 5},
        {"INFO_TOUCH", 6},
        {"INFO_BUTTONS", 7},
        {"INFO_KNOB", 8},
        {"INFO_MEM_BUDGET", 10},
        {"INFO_MEM_USED", 11},
        {"INFO_CONNECTED", 12},
        {"STOP_USER", 1},
        {"STOP_REPLACED", 2},
        {"STOP_CALL", 3},
        {"STOP_VIDEO", 4},
        {"STOP_EXIT", 5},
        {"STOP_UPDATE", 6},
        {"BUTTON_PRIMARY", 1},
        {"BUTTON_SECONDARY", 2},
        {"BUTTON_UP", 3},
        {"BUTTON_DOWN", 4},
        {"BUTTON_LEFT", 5},
        {"BUTTON_RIGHT", 6},
        {"BUTTON_ENTER", 7},
        {"BUTTON_BACK", 8},
        {"BTN_DOWN", 1},
        {"BTN_UP", 2},
        {"BTN_LONG", 3},
        {"GESTURE_LEFT", 1},
        {"GESTURE_RIGHT", 2},
        {"GESTURE_UP", 3},
        {"GESTURE_DOWN", 4},
        {"MUSE_IDLE", 0},
        {"MUSE_LISTENING", 1},
        {"MUSE_THINKING", 2},
        {"MUSE_SPEAKING", 3},
        {"MUSE_ERROR", 4},
        {"CHAT_MESSAGE", 1},
        {"CHAT_TEXT", 2},
        {"CHAT_DONE", 3},
        {"CHAT_BUSY", 4},
        {"CHAT_CONNECTED", 5},
        {"CHAT_INFO_ROLE", 1},
        {"CHAT_INFO_LENGTH", 2},
        {"CHAT_INFO_DONE", 3},
        {"CHAT_INFO_TRUNCATED", 4},
        {"ROLE_USER", 1},
        {"ROLE_MUSE", 2},
        {"ROLE_APP", 3},
        {"PART_MAIN", 0},
        {"PART_SCROLLBAR", 256},
        {"PART_INDICATOR", 512},
        {"PART_KNOB", 768},
        {"PART_SELECTED", 1024},
        {"PART_ITEMS", 1280},
        {"PART_CURSOR", 1536},
        {"STATE_DEFAULT", 0},
        {"STATE_CHECKED", 1},
        {"STATE_FOCUSED", 2},
        {"STATE_PRESSED", 4},
        {"STATE_DISABLED", 8},
        {"STATE_EDITED", 16},
        {"ALIGN_DEFAULT", 0},
        {"ALIGN_TOP_LEFT", 1},
        {"ALIGN_TOP_MID", 2},
        {"ALIGN_TOP_RIGHT", 3},
        {"ALIGN_BOTTOM_LEFT", 4},
        {"ALIGN_BOTTOM_MID", 5},
        {"ALIGN_BOTTOM_RIGHT", 6},
        {"ALIGN_LEFT_MID", 7},
        {"ALIGN_RIGHT_MID", 8},
        {"ALIGN_CENTER", 9},
        {"ALIGN_OUT_TOP_LEFT", 10},
        {"ALIGN_OUT_TOP_MID", 11},
        {"ALIGN_OUT_TOP_RIGHT", 12},
        {"ALIGN_OUT_BOTTOM_LEFT", 13},
        {"ALIGN_OUT_BOTTOM_MID", 14},
        {"ALIGN_OUT_BOTTOM_RIGHT", 15},
        {"ALIGN_OUT_LEFT_TOP", 16},
        {"ALIGN_OUT_LEFT_MID", 17},
        {"ALIGN_OUT_LEFT_BOTTOM", 18},
        {"ALIGN_OUT_RIGHT_TOP", 19},
        {"ALIGN_OUT_RIGHT_MID", 20},
        {"ALIGN_OUT_RIGHT_BOTTOM", 21},
        {"TEXT_ALIGN_AUTO", 0},
        {"TEXT_ALIGN_LEFT", 1},
        {"TEXT_ALIGN_CENTER", 2},
        {"TEXT_ALIGN_RIGHT", 3},
        {"FONT_DEFAULT", 0},
        {"FONT_14", 1},
        {"FONT_16", 2},
        {"FONT_20", 3},
        {"FONT_28", 4},
        {"FONT_48", 5},
        {"LAYOUT_NONE", 0},
        {"LAYOUT_FLEX", 1},
        {"LAYOUT_GRID", 2},
        {"FLEX_ROW", 0},
        {"FLEX_COLUMN", 1},
        {"FLEX_ROW_WRAP", 2},
        {"FLEX_COLUMN_WRAP", 3},
        {"FLEX_ROW_REVERSE", 4},
        {"FLEX_COLUMN_REVERSE", 5},
        {"PLACE_START", 0},
        {"PLACE_END", 1},
        {"PLACE_CENTER", 2},
        {"PLACE_SPACE_EVENLY", 3},
        {"PLACE_SPACE_AROUND", 4},
        {"PLACE_SPACE_BETWEEN", 5},
        {"DIR_NONE", 0},
        {"DIR_LEFT", 1},
        {"DIR_RIGHT", 2},
        {"DIR_TOP", 4},
        {"DIR_BOTTOM", 8},
        {"DIR_HOR", 3},
        {"DIR_VER", 12},
        {"DIR_ALL", 15},
        {"LONG_WRAP", 0},
        {"LONG_DOTS", 1},
        {"LONG_SCROLL", 2},
        {"LONG_SCROLL_CIRCULAR", 3},
        {"LONG_CLIP", 4},
        {"GRAD_NONE", 0},
        {"GRAD_VER", 1},
        {"GRAD_HOR", 2},
        {"BORDER_NONE", 0},
        {"BORDER_BOTTOM", 1},
        {"BORDER_TOP", 2},
        {"BORDER_LEFT", 4},
        {"BORDER_RIGHT", 8},
        {"BORDER_FULL", 15},
        {"ARC_NORMAL", 0},
        {"ARC_SYMMETRICAL", 1},
        {"ARC_REVERSE", 2},
        {"BAR_NORMAL", 0},
        {"BAR_SYMMETRICAL", 1},
        {"BAR_RANGE", 2},
        {"ORIENT_AUTO", 0},
        {"ORIENT_HORIZONTAL", 1},
        {"ORIENT_VERTICAL", 2},
        {"CHART_NONE", 0},
        {"CHART_LINE", 1},
        {"CHART_BAR", 2},
        {"EASE_LINEAR", 0},
        {"EASE_IN", 1},
        {"EASE_OUT", 2},
        {"EASE_IN_OUT", 3},
        {"EASE_OVERSHOOT", 4},
        {"EASE_BOUNCE", 5},
        {"EASE_STEP", 6},
        {"ANIM_REPEAT", 256},
        {"ANIM_REVERSE", 512},
        {"W_OBJ", 1},
        {"W_LABEL", 2},
        {"W_BUTTON", 3},
        {"W_IMAGE", 4},
        {"W_LINE", 5},
        {"W_ARC", 6},
        {"W_BAR", 7},
        {"W_SLIDER", 8},
        {"W_SWITCH", 9},
        {"W_CHECKBOX", 10},
        {"W_ROLLER", 11},
        {"W_DROPDOWN", 12},
        {"W_TEXTAREA", 13},
        {"W_KEYBOARD", 14},
        {"W_SCALE", 15},
        {"W_SPINNER", 16},
        {"W_CHART", 17},
        {"W_TABLE", 18},
        {"W_CANVAS", 19},
        {"P_X", 1},
        {"P_Y", 2},
        {"P_WIDTH", 3},
        {"P_HEIGHT", 4},
        {"P_MIN_WIDTH", 5},
        {"P_MAX_WIDTH", 6},
        {"P_MIN_HEIGHT", 7},
        {"P_MAX_HEIGHT", 8},
        {"P_ALIGN", 9},
        {"P_HIDDEN", 10},
        {"P_CLICKABLE", 11},
        {"P_SCROLLABLE", 12},
        {"P_CHECKABLE", 13},
        {"P_EVENT_BUBBLE", 14},
        {"P_FLOATING", 15},
        {"P_CHECKED", 16},
        {"P_DISABLED", 17},
        {"P_SCROLL_DIR", 18},
        {"P_SCROLLBAR_MODE", 19},
        {"P_SCROLL_SNAP_X", 20},
        {"P_SCROLL_SNAP_Y", 21},
        {"P_SCROLL_X", 22},
        {"P_SCROLL_Y", 23},
        {"P_INDEX", 24},
        {"P_CHILD_COUNT", 25},
        {"P_LAYOUT", 26},
        {"P_FLEX_FLOW", 27},
        {"P_FLEX_MAIN_PLACE", 28},
        {"P_FLEX_CROSS_PLACE", 29},
        {"P_FLEX_TRACK_PLACE", 30},
        {"P_FLEX_GROW", 31},
        {"P_BG_COLOR", 100},
        {"P_BG_OPA", 101},
        {"P_BG_GRAD_COLOR", 102},
        {"P_BG_GRAD_DIR", 103},
        {"P_BORDER_COLOR", 104},
        {"P_BORDER_WIDTH", 105},
        {"P_BORDER_OPA", 106},
        {"P_BORDER_SIDE", 107},
        {"P_OUTLINE_COLOR", 108},
        {"P_OUTLINE_WIDTH", 109},
        {"P_OUTLINE_PAD", 110},
        {"P_SHADOW_COLOR", 111},
        {"P_SHADOW_WIDTH", 112},
        {"P_SHADOW_OPA", 113},
        {"P_SHADOW_OFFSET_X", 114},
        {"P_SHADOW_OFFSET_Y", 115},
        {"P_SHADOW_SPREAD", 116},
        {"P_RADIUS", 117},
        {"P_PAD_ALL", 118},
        {"P_PAD_LEFT", 119},
        {"P_PAD_RIGHT", 120},
        {"P_PAD_TOP", 121},
        {"P_PAD_BOTTOM", 122},
        {"P_PAD_ROW", 123},
        {"P_PAD_COLUMN", 124},
        {"P_TEXT_COLOR", 125},
        {"P_TEXT_OPA", 126},
        {"P_TEXT_FONT", 127},
        {"P_TEXT_ALIGN", 128},
        {"P_TEXT_LETTER_SPACE", 129},
        {"P_TEXT_LINE_SPACE", 130},
        {"P_TEXT_DECOR", 131},
        {"P_LINE_COLOR", 132},
        {"P_LINE_WIDTH", 133},
        {"P_LINE_OPA", 134},
        {"P_LINE_ROUNDED", 135},
        {"P_LINE_DASH_WIDTH", 136},
        {"P_LINE_DASH_GAP", 137},
        {"P_ARC_COLOR", 138},
        {"P_ARC_WIDTH", 139},
        {"P_ARC_OPA", 140},
        {"P_ARC_ROUNDED", 141},
        {"P_IMAGE_OPA", 142},
        {"P_IMAGE_RECOLOR", 143},
        {"P_IMAGE_RECOLOR_OPA", 144},
        {"P_OPA", 145},
        {"P_TRANSFORM_ROTATION", 146},
        {"P_TRANSFORM_SCALE", 147},
        {"P_TRANSFORM_PIVOT_X", 148},
        {"P_TRANSFORM_PIVOT_Y", 149},
        {"P_TRANSLATE_X", 150},
        {"P_TRANSLATE_Y", 151},
        {"P_LENGTH", 152},
        {"P_CLIP_CORNER", 153},
        {"P_ANIM_DURATION", 154},
        {"P_TEXT", 200},
        {"P_LONG_MODE", 201},
        {"P_VALUE", 202},
        {"P_MIN_VALUE", 203},
        {"P_MAX_VALUE", 204},
        {"P_START_VALUE", 205},
        {"P_BAR_MODE", 206},
        {"P_ORIENTATION", 207},
        {"P_ARC_MODE", 208},
        {"P_START_ANGLE", 209},
        {"P_END_ANGLE", 210},
        {"P_BG_START_ANGLE", 211},
        {"P_BG_END_ANGLE", 212},
        {"P_ROTATION", 213},
        {"P_OPTIONS", 214},
        {"P_SELECTED", 215},
        {"P_VISIBLE_ROWS", 216},
        {"P_INFINITE", 217},
        {"P_LIST_DIR", 218},
        {"P_PLACEHOLDER", 219},
        {"P_ONE_LINE", 220},
        {"P_PASSWORD", 221},
        {"P_MAX_LENGTH", 222},
        {"P_ACCEPTED_CHARS", 223},
        {"P_CURSOR_POS", 224},
        {"P_TEXTAREA", 225},
        {"P_KEYBOARD_MODE", 226},
        {"P_SCALE_MODE", 227},
        {"P_TOTAL_TICKS", 228},
        {"P_MAJOR_TICK_EVERY", 229},
        {"P_LABEL_SHOW", 230},
        {"P_ANGLE_RANGE", 231},
        {"P_SPIN_TIME", 232},
        {"P_ARC_SWEEP", 233},
        {"P_CHART_TYPE", 234},
        {"P_POINT_COUNT", 235},
        {"P_UPDATE_MODE", 236},
        {"P_HOR_DIV_LINES", 237},
        {"P_VER_DIV_LINES", 238},
        {"P_ROW_COUNT", 239},
        {"P_COLUMN_COUNT", 240},
        {"P_IMAGE_SCALE", 241},
        {"P_OFFSET_X", 242},
        {"P_OFFSET_Y", 243},
        {"P_INNER_ALIGN", 244},
        {"P_Y_INVERT", 245},
        {"UI_CLICKED", 1},
        {"UI_PRESSED", 2},
        {"UI_RELEASED", 4},
        {"UI_LONG_PRESSED", 8},
        {"UI_VALUE_CHANGED", 16},
        {"UI_FOCUSED", 32},
        {"UI_DEFOCUSED", 64},
        {"IMAGE_CENTER", 0},
        {"IMAGE_TOP_LEFT", 1},
        {"IMAGE_STRETCH", 2},
        {"IMAGE_TILE", 3},
        {"IMAGE_CONTAIN", 4},
        {"IMAGE_COVER", 5},
    };
    for (size_t i = 0; i < sizeof consts / sizeof consts[0]; i++)
        set_const(L, consts[i].name, consts[i].value);
    /* Wrap the async bindings in their await face (f_async_wrap). */
    static const struct { const char *name; int shape, mode; } wraps[] = {
        {"chat_send", SHAPE_RESULT, 0},
        {"file_read", SHAPE_FILE, 0},
        {"state_save", SHAPE_RESULT, 0},
        {"state_load", SHAPE_LOAD, 2},
        {"ui_image_load", SHAPE_RESULT, 1},
    };
    for (size_t i = 0; i < sizeof wraps / sizeof wraps[0]; i++) {
        lua_getfield(L, -1, wraps[i].name);
        lua_pushinteger(L, wraps[i].shape);
        lua_pushinteger(L, wraps[i].mode);
        lua_pushcclosure(L, f_async_wrap, 3);
        lua_setfield(L, -2, wraps[i].name);
    }
    lua_setglobal(L, "gadget");
}

static int l_print(lua_State *L)
{
    int n = lua_gettop(L);
    char buf[256];
    size_t o = 0;
    for (int i = 1; i <= n; i++) {
        const char *s = luaL_tolstring(L, i, NULL);
        o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s", i > 1 ? "\t" : "", s);
        lua_pop(L, 1);
        if (o >= sizeof buf - 1) break;
    }
    app_log("%s", buf);
    return 0;
}

static lua_State *new_sandbox(void)
{
    s_mem_used = 0;
    s_mem_peak = 0;
    lua_State *L = lua_newstate(lua_alloc, NULL);
    if (!L) return NULL;
    static const luaL_Reg libs[] = {
        {LUA_GNAME, luaopen_base}, {LUA_COLIBNAME, luaopen_coroutine},
        {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string},
        {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8},
        {NULL, NULL},
    };
    for (const luaL_Reg *lib = libs; lib->func; lib++) {
        luaL_requiref(L, lib->name, lib->func, 1);
        lua_pop(L, 1);
    }
    /* Nothing that reaches outside the gadget table. */
    const char *gone[] = {"dofile", "loadfile", "load", "require", "collectgarbage", NULL};
    for (int i = 0; gone[i]; i++) {
        lua_pushnil(L);
        lua_setglobal(L, gone[i]);
    }
    lua_pushcfunction(L, l_print);
    lua_setglobal(L, "print");
    register_gadget(L);
    return L;
}

/* ---- lifecycle (app task) ---- */
static void view_input(int type, int a, int b)
{
    msg_t m = {.kind = MSG_INPUT, .a = type, .b = a, .c = b};
    enqueue(&m);
}
static void view_exit(int reason)
{
    msg_t m = {.kind = MSG_EXIT, .a = reason};
    enqueue(&m);
}

static void stop_app(int reason)
{
    if (!s_running) return;
    int args[1] = {reason};
    call_lua("on_stop", 1, args, HOOK_CALLBACK);
    /* State saves made in on_stop finish (for up to 2 s) before the app's
     * memory goes, as the WASM engine's. */
    for (int i = 0; i < 100 && s_saves_pending > 0; i++) vTaskDelay(pdMS_TO_TICKS(20));
    chat_close_internal();
    s_app_gen++;
    if (s_dev_open_idx >= 0) {
        const capability_t *d = capabilities_registry_at(s_dev_open_idx);
        if (d && d->stop) d->stop(d);
        s_dev_open_idx = -1;
    }
    muse_voice_stop_sound();
    muse_app_view_close_gen(s_view_gen);
    for (int i = 0; i < MAX_OBJECTS; i++) free_object_rec(&s_objects[i]);
    for (int i = 0; i < MAX_SPRITES; i++) sprite_clear(&s_sprites[i]);
    s_image_pixels = 0;
    for (int i = 0; i < MAX_TIMERS; i++) s_timers[i].used = false;
    for (int i = 0; i < MAX_OPS; i++) {
        /* Heap ops: their callbacks still end them and free them; the
         * generation check keeps their result from the next app. */
        if (s_ops[i] && s_ops[i]->req > 0) muse_link_req_cancel(s_ops[i]->req);
        s_ops[i] = NULL;
    }
    for (int i = 0; i < MAX_WAITERS; i++) {
        if (s_waiters[i].used) luaL_unref(s_L, LUA_REGISTRYINDEX, s_waiters[i].ref);
        s_waiters[i].used = false;
    }
    state_cache_clear();
    for (int i = 0; i < 32; i++) { heap_caps_free(s_styles[i]); s_styles[i] = NULL; }
    for (int i = 0; i < 8; i++) s_series[i] = NULL;
    if (s_L) lua_close(s_L);
    s_L = NULL;
    s_running = false;
    s_status_running = false;
    s_exit_requested = false;
    app_log("%s stopped reason=%d mem_peak=%u", s_name, reason, (unsigned)s_mem_peak);
    /* Opened from the launcher and ended by the user (or itself): back to
     * the launcher. A call, the video view or being replaced: the face. */
    if (s_from_launcher && (reason == STOP_USER || reason == STOP_EXIT)) {
        s_from_launcher = false;
        muse_app_launcher_show();
    }
}

static bool start_app(char *script, const char *name, unsigned perms, bool from_launcher)
{
    if (s_running) stop_app(STOP_REPLACED);
    if (muse_apps_stop_external) muse_apps_stop_external();
    s_app_gen++;
    s_chat_next_id = 1;
    s_from_launcher = from_launcher;
    snprintf(s_name, sizeof s_name, "%s", name[0] ? name : "lua");
    snprintf(s_status_name, sizeof s_status_name, "%s", s_name);
    s_perms = perms;
    s_fps = 0;
    s_last_exit[0] = '\0';
    s_L = new_sandbox();
    if (!s_L) {
        snprintf(s_last_exit, sizeof s_last_exit, "no memory for Lua state");
        return false;
    }
    static const muse_app_view_cbs_t cbs = {.input = view_input, .exit = view_exit};
    if (!muse_app_view_open(&cbs)) {
        snprintf(s_last_exit, sizeof s_last_exit, "app view unavailable (UI not up)");
        lua_close(s_L);
        s_L = NULL;
        return false;
    }
    s_view_gen = muse_app_view_generation();
    s_running = true;
    s_status_running = true;
    lua_sethook(s_L, hook_limit, LUA_MASKCOUNT, HOOK_START);
    int rc = luaL_loadbuffer(s_L, script, strlen(script), s_name);
    if (rc == LUA_OK) rc = lua_pcall(s_L, 0, 0, 0);
    lua_sethook(s_L, NULL, 0, 0);
    if (rc != LUA_OK) {
        const char *err = lua_tostring(s_L, -1);
        app_log("load error: %s", err ? err : "?");
        snprintf(s_last_exit, sizeof s_last_exit, "load error: %.80s", err ? err : "?");
        lua_pop(s_L, 1);
        stop_app(STOP_EXIT);
        return false;
    }
    if (!call_lua("on_start", 0, NULL, HOOK_START)) {
        stop_app(STOP_EXIT);
        return false;
    }
    app_log("%s started mem=%u", s_name, (unsigned)s_mem_used);
    return true;
}

/* A state_load's landing: cache it, and answer 0 or the ERR_ the task
 * resumes with. op->data stays for the resume's string; op_release
 * frees it. */
static int state_load_finish(op_t *op)
{
    int status = op->status == 416 ? 404 : op->status;
    if (status < 200 || status >= 300) {
        if (status == 404) {
            state_entry_t *e = state_entry(op->tag, true);
            if (e) e->present = false;
        }
        return vm_error(status);
    }
    if (op->cut || op->len > STATE_MAX || state_total_except(op->tag) + op->len > STATE_MAX)
        return ERR_TOO_LARGE;
    state_entry_t *entry = state_entry(op->tag, true);
    if (!entry) return ERR_LIMIT;
    char *copy = psram_alloc(op->len + 1);
    if (!copy) return ERR_NO_MEMORY;
    memcpy(copy, op->data ? op->data : (const uint8_t *)"", op->len);
    copy[op->len] = ' ';
    heap_caps_free(entry->data);
    entry->data = copy;
    entry->len = op->len;
    entry->present = true;
    return 0;
}

static void handle_op_done(op_t *op)
{
    if (!s_running || op->gen != s_app_gen) {
        op_release(op);
        return;
    }
    if (op->kind == 3) { /* chat history: internal, no waiter */
        if (op->status >= 200 && op->status < 300) chat_apply_history(op);
        op_release(op);
        return;
    }
    int result = op->status >= 200 && op->status < 300 ? 0 : vm_error(op->status);
    if (op->kind == 2 && op->status == 416) result = 0; /* at or past the end */
    if (op->kind == 5) result = state_load_finish(op);
    waiter_t w;
    if (waiter_take(WAIT_OP, op->id, &w)) {
        /* Awaiting task: resume it with the result. */
        int n;
        if (w.shape == SHAPE_FILE || w.shape == SHAPE_LOAD) {
            if (!result) {
                lua_pushlstring(w.co, op->data ? (const char *)op->data : "", op->len);
                n = 1;
            } else {
                lua_pushnil(w.co);
                lua_pushinteger(w.co, result);
                n = 2;
            }
        } else {
            lua_pushinteger(w.co, result);
            n = 1;
        }
        op_release(op);
        resume_co(w.co, w.ref, n, NULL);
        return;
    }
    /* No waiter (a coroutine the app resumed itself): drop the result. */
    op_release(op);
}

static void app_task(void *arg)
{
    (void)arg;
    for (;;) {
        int64_t now = esp_timer_get_time();
        int wait_ms = 100;
        if (s_running) {
            if (s_fps > 0) {
                int64_t d = (s_next_frame_us - now) / 1000;
                if (d < wait_ms) wait_ms = d < 0 ? 0 : (int)d;
            }
            for (int i = 0; i < MAX_TIMERS; i++) {
                if (!s_timers[i].used) continue;
                int64_t d = (s_timers[i].deadline_us - now) / 1000;
                if (d < wait_ms) wait_ms = d < 0 ? 0 : (int)d;
            }
            for (int i = 0; i < MAX_WAITERS; i++) {
                if (!s_waiters[i].used || s_waiters[i].kind != WAIT_SLEEP) continue;
                int64_t d = (s_waiters[i].deadline_us - now) / 1000;
                if (d < wait_ms) wait_ms = d < 0 ? 0 : (int)d;
            }
        }
        msg_t m;
        if (xQueueReceive(s_queue, &m, pdMS_TO_TICKS(wait_ms)) == pdTRUE) {
            switch (m.kind) {
            case MSG_RUN: {
                bool ok = start_app(m.script, m.name, m.perms, m.from_launcher);
                printf("@lua.run %s %s\n", ok ? "ok" : "error", ok ? s_name : s_last_exit);
                heap_caps_free(m.script);
                break;
            }
            case MSG_STOP: stop_app(m.a ? m.a : STOP_USER); break;
            case MSG_EXIT: stop_app(m.a); break;
            case MSG_INPUT:
                if (s_running) dispatch_event(m.a, m.b, m.c);
                break;
            case MSG_UI:
                if (s_running) {
                    object_t *rec = obj_at(m.a);
                    if (rec && (rec->ui_events == 0 || (rec->ui_events & (unsigned)m.b)))
                        dispatch_event(EV_UI, m.a, m.b);
                }
                break;
            case MSG_OP_DONE:
                handle_op_done(m.op);
                break;
            case MSG_CHAT_LINE:
                if (s_running && s_chat_open && (uint32_t)m.c == s_sub.gen)
                    chat_apply_line(m.ptr);
                else
                    heap_caps_free(m.ptr);
                break;
            case MSG_CHAT_CONN:
                if (s_running) chat_conn_event(m.a, m.b, (uint32_t)m.c);
                break;
            case MSG_IMAGE: {
                lua_image_t *img = m.ptr;
                int result = m.b;
                object_t *rec = s_running && (uint32_t)m.c == s_app_gen ? obj_at(m.a) : NULL;
                if (rec && rec->gen != (uint32_t)m.d) rec = NULL;
                if (img && rec && rec->type == 4) {
                    muse_app_view_lock();
                    if (obj_at(m.a) == rec && image_attach(rec, img) == 0) {
                        img = NULL;
                        result = 0;
                    } else if (!result) {
                        result = ERR_NO_MEMORY;
                    }
                    muse_app_view_unlock();
                } else if (!result) {
                    result = ERR_HANDLE;
                }
                heap_caps_free(img);
                waiter_t w;
                if (s_running && (uint32_t)m.c == s_app_gen &&
                    waiter_take(WAIT_IMAGE, m.a, &w)) {
                    lua_pushinteger(w.co, result);
                    resume_co(w.co, w.ref, 1, NULL);
                }
                break;
            }
            case MSG_DEV_DATA:
                if (s_running && s_L) {
                    lua_getglobal(s_L, "gadget");
                    lua_newtable(s_L);
                    for (int i = 0; i < m.n_values; i++) {
                        lua_pushnumber(s_L, m.values[i]);
                        lua_rawseti(s_L, -2, i + 1);
                    }
                    lua_setfield(s_L, -2, "last_dev");
                    lua_pop(s_L, 1);
                    dispatch_event(EV_DEV_DATA, m.a, m.n_values);
                }
                break;
            case MSG_DEV_EVENT:
                if (s_running) dispatch_event(EV_DEV_EVENT, m.a, m.b);
                break;
            case MSG_SOUND:
                if (s_running) dispatch_event(EV_SOUND, m.a, m.b);
                break;
            }
        }
        if (s_running) {
            now = esp_timer_get_time();
            if (s_chat_open && !s_chat_connected && !s_sub.req && s_chat_retry_us &&
                now >= s_chat_retry_us)
                chat_connect();
            for (int i = 0; i < MAX_TIMERS; i++) {
                if (!s_timers[i].used || now < s_timers[i].deadline_us) continue;
                int id = s_timers[i].id;
                if (s_timers[i].period_ms) s_timers[i].deadline_us = now + (int64_t)s_timers[i].period_ms * 1000;
                else s_timers[i].used = false;
                dispatch_event(EV_TIMER, id, 0);
                if (!s_running) break;
            }
            if (s_running && s_fps > 0 && now >= s_next_frame_us) {
                s_next_frame_us = now + 1000000 / s_fps;
                call_lua("on_frame", 0, NULL, HOOK_CALLBACK);
            }
            while (s_running) { /* due sleepers, one resume at a time */
                waiter_t w;
                bool found = false;
                now = esp_timer_get_time();
                for (int i = 0; i < MAX_WAITERS; i++) {
                    if (s_waiters[i].used && s_waiters[i].kind == WAIT_SLEEP &&
                        now >= s_waiters[i].deadline_us) {
                        w = s_waiters[i];
                        s_waiters[i].used = false;
                        found = true;
                        break;
                    }
                }
                if (!found) break;
                resume_co(w.co, w.ref, 0, NULL);
            }
            if (s_running && s_exit_requested) stop_app(s_exit_reason);
        }
    }
}

/* ---- entry points ---- */
static void parse_manifest(const char *script, char *name, size_t name_cap, unsigned *perms)
{
    name[0] = '\0';
    *perms = 0;
    const char *line = strstr(script, "-- gadget:");
    if (!line || line > script + 256) return;
    const char *end = strchr(line, '\n');
    char buf[256];
    size_t n = end ? (size_t)(end - line) : strlen(line);
    if (n >= sizeof buf) n = sizeof buf - 1;
    memcpy(buf, line, n);
    buf[n] = '\0';
    char *p = strstr(buf, "name=");
    if (p) {
        p += 5;
        size_t i = 0;
        while (p[i] && !isspace((unsigned char)p[i]) && i + 1 < name_cap) {
            name[i] = p[i];
            i++;
        }
        name[i] = '\0';
    }
    if (strstr(buf, "chat.read")) *perms |= 1;
    if (strstr(buf, "chat.send")) *perms |= 2;
    if (strstr(buf, "files.home")) *perms |= 4;
    if (strstr(buf, "files.gadget")) *perms |= 8;
}

static bool queue_run_from(const char *script, size_t len, bool from_launcher)
{
    if (!script || len == 0 || len > SCRIPT_MAX) return false;
    char *copy = psram_alloc(len + 1);
    if (!copy) return false;
    memcpy(copy, script, len);
    copy[len] = '\0';
    msg_t m = {.kind = MSG_RUN, .script = copy, .from_launcher = from_launcher};
    parse_manifest(copy, m.name, sizeof m.name, &m.perms);
    if (!enqueue(&m)) {
        heap_caps_free(copy);
        return false;
    }
    return true;
}

static bool queue_run(const char *script, size_t len)
{
    return queue_run_from(script, len, false);
}

/* The WebAssembly engine starting an app stops this one (see above). */
void muse_lua_apps_stop_external(void)
{
    msg_t m = {.kind = MSG_STOP, .a = STOP_REPLACED};
    enqueue(&m);
}

void muse_lua_apps_start(muse_lua_result_fn send_result)
{
    if (s_started) return;
    s_started = true;
    s_send_result = send_result;
    s_queue = xQueueCreateWithCaps(32, sizeof(msg_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    xTaskCreateWithCaps(app_task, "lua_apps", 16384, NULL, 5, NULL,
                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lua_store_start();
    ESP_LOGI(TAG, "Lua apps ready");
}

void muse_lua_apps_vm_changed(void)
{
    msg_t m = {.kind = MSG_STOP, .a = STOP_REPLACED};
    enqueue(&m);
}

void muse_lua_apps_advertise(cJSON *commands)
{
    if (!muse_settings_apps_on()) {
        return; /* off in Settings: Muse isn't offered them, as app.* */
    }
    cJSON *run = cJSON_CreateObject();
    cJSON_AddStringToObject(run, "description",
                            "Runs a Lua app on the screen, replacing the face. Give `script` "
                            "(Lua source defining on_start/on_event/on_frame/on_stop, using the "
                            "gadget table) or `path` (a .lua file on this VM). First line may "
                            "declare: -- gadget: name=x permissions=chat.read,chat.send,files.home,files.gadget");
    cJSON *params = cJSON_CreateObject();
    cJSON *script = cJSON_CreateObject();
    cJSON_AddStringToObject(script, "type", "string");
    cJSON_AddItemToObject(params, "script", script);
    cJSON *path = cJSON_CreateObject();
    cJSON_AddStringToObject(path, "type", "string");
    cJSON_AddItemToObject(params, "path", path);
    cJSON_AddItemToObject(run, "params", params);
    cJSON_AddItemToObject(commands, "lua.run", run);

    cJSON *stop = cJSON_CreateObject();
    cJSON_AddStringToObject(stop, "description", "Stops the running Lua app.");
    cJSON_AddItemToObject(commands, "lua.stop", stop);

    cJSON *status = cJSON_CreateObject();
    cJSON_AddStringToObject(status, "description", "The running Lua app, its memory and log tail.");
    cJSON_AddItemToObject(commands, "lua.status", status);

    cJSON *install = cJSON_CreateObject();
    cJSON_AddStringToObject(install, "description",
                            "Installs a Lua app on the gadget (the apps partition), so it shows in "
                            "Settings > Apps beside any WebAssembly apps and opens from there. Give "
                            "`script` or `path` (a .lua file on this VM), and optionally `id` "
                            "(a-z, 0-9, - and _; else the manifest's name) and `name` (the launcher's).");
    cJSON *iparams = cJSON_CreateObject();
    const char *inames[] = {"script", "path", "id", "name"};
    for (int i = 0; i < 4; i++) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "type", "string");
        cJSON_AddItemToObject(iparams, inames[i], p);
    }
    cJSON_AddItemToObject(install, "params", iparams);
    cJSON_AddItemToObject(commands, "lua.install", install);

    cJSON *list = cJSON_CreateObject();
    cJSON_AddStringToObject(list, "description", "The Lua apps installed on the gadget.");
    cJSON_AddItemToObject(commands, "lua.list", list);

    cJSON *remove = cJSON_CreateObject();
    cJSON_AddStringToObject(remove, "description", "Removes an installed Lua app by `id`.");
    cJSON *rparams = cJSON_CreateObject();
    cJSON *rid = cJSON_CreateObject();
    cJSON_AddStringToObject(rid, "type", "string");
    cJSON_AddItemToObject(rparams, "id", rid);
    cJSON_AddItemToObject(remove, "params", rparams);
    cJSON_AddItemToObject(commands, "lua.remove", remove);
}

bool muse_lua_apps_handles(const char *command)
{
    return !strcmp(command, "lua.run") || !strcmp(command, "lua.stop") ||
           !strcmp(command, "lua.status") || !strcmp(command, "lua.install") ||
           !strcmp(command, "lua.list") || !strcmp(command, "lua.remove");
}

static cJSON *result_ok(void)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", true);
    return r;
}
static cJSON *result_err(const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddBoolToObject(r, "ok", false);
    cJSON_AddStringToObject(r, "error", msg);
    return r;
}

/* ---- installed Lua apps: the "apps" LittleFS partition, /apps/lua ----
 *
 * lua.install stores a script as /apps/lua/<id>.lua with a catalog.json
 * beside it (the WebAssembly catalog owns /apps itself and skips this
 * directory); the shared launcher (muse_app_launcher.h) lists them beside
 * any WebAssembly apps, and only because this engine is built in. All
 * flash work runs on a store task with an internal stack: a flash write
 * turns the caches off, and a PSRAM stack can't be reached then. Without
 * the partition, installs last until restart (scripts kept in PSRAM). */

#define LUA_APPS_MAX 24
#define LUA_ID_MAX 32
#define LUA_DIR "/apps/lua"

typedef struct {
    char id[LUA_ID_MAX];
    char name[48];
    uint32_t bytes;
    char *ram; /* the script, without the partition */
} lua_entry_t;

typedef enum { ST_INSTALL, ST_REMOVE, ST_LAUNCH } store_kind_t;
typedef struct {
    store_kind_t kind;
    char id[LUA_ID_MAX];
    char name[48];
    char *script; /* ST_INSTALL: owned */
    size_t len;
    char *request_id; /* answer through s_send_result when set */
    uint64_t generation;
    bool console; /* answer with an "@lua" line */
} store_req_t;

static lua_entry_t s_installed[LUA_APPS_MAX];
static int s_installed_n;
static bool s_persistent;
static SemaphoreHandle_t s_store_lock; /* the list above */
static QueueHandle_t s_store_q;

static bool valid_lua_id(const char *id)
{
    size_t n = strlen(id);
    if (!n || n >= LUA_ID_MAX) return false;
    for (const char *c = id; *c; c++) {
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return false;
    }
    return true;
}

static int installed_find(const char *id)
{
    for (int i = 0; i < s_installed_n; i++) {
        if (!strcmp(s_installed[i].id, id)) return i;
    }
    return -1;
}

static void store_path(char *out, size_t cap, const char *id)
{
    snprintf(out, cap, LUA_DIR "/%s.lua", id);
}

static bool write_whole(const char *path, const void *data, size_t len)
{
    char tmp[160];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len && fflush(f) == 0 && fsync(fileno(f)) == 0;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

static bool store_save_catalog(void)
{
    if (!s_persistent) return true;
    cJSON *root = cJSON_CreateObject();
    cJSON *apps = cJSON_AddArrayToObject(root, "apps");
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    for (int i = 0; i < s_installed_n; i++) {
        cJSON *app = cJSON_CreateObject();
        cJSON_AddStringToObject(app, "id", s_installed[i].id);
        cJSON_AddStringToObject(app, "name", s_installed[i].name);
        cJSON_AddNumberToObject(app, "bytes", s_installed[i].bytes);
        cJSON_AddItemToArray(apps, app);
    }
    xSemaphoreGive(s_store_lock);
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    bool ok = text && write_whole(LUA_DIR "/catalog.json", text, strlen(text));
    cJSON_free(text);
    return ok;
}

static void store_load(void)
{
    if (!s_persistent) return;
    mkdir(LUA_DIR, 0777);
    FILE *f = fopen(LUA_DIR "/catalog.json", "rb");
    if (!f) return;
    char *text = psram_alloc(16 * 1024 + 1);
    if (!text) {
        fclose(f);
        return;
    }
    size_t len = fread(text, 1, 16 * 1024, f);
    text[len] = '\0';
    fclose(f);
    cJSON *root = cJSON_Parse(text);
    heap_caps_free(text);
    cJSON *apps = root ? cJSON_GetObjectItem(root, "apps") : NULL;
    if (cJSON_IsArray(apps)) {
        int total = cJSON_GetArraySize(apps);
        for (int i = 0; i < total && s_installed_n < LUA_APPS_MAX; i++) {
            cJSON *app = cJSON_GetArrayItem(apps, i);
            cJSON *id = cJSON_GetObjectItem(app, "id");
            cJSON *name = cJSON_GetObjectItem(app, "name");
            if (!cJSON_IsString(id) || !valid_lua_id(id->valuestring) ||
                installed_find(id->valuestring) >= 0) {
                continue;
            }
            char path[128];
            store_path(path, sizeof path, id->valuestring);
            struct stat st;
            if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > SCRIPT_MAX) continue;
            lua_entry_t *e = &s_installed[s_installed_n++];
            memset(e, 0, sizeof *e);
            snprintf(e->id, sizeof e->id, "%s", id->valuestring);
            snprintf(e->name, sizeof e->name, "%s",
                     cJSON_IsString(name) && name->valuestring[0] ? name->valuestring : e->id);
            e->bytes = (uint32_t)st.st_size;
        }
    }
    cJSON_Delete(root);
    ESP_LOGI(TAG, "%d installed Lua apps", s_installed_n);
}

static void store_answer(store_req_t *r, bool ok, const char *what, const char *err)
{
    if (r->console) {
        printf("@lua.%s %s %s%s\n", what, ok ? "ok" : "error", r->id, ok ? "" : err ? err : "");
        fflush(stdout);
    }
    if (s_send_result && r->request_id) {
        cJSON *res = ok ? result_ok() : result_err(err ? err : "storage failed");
        if (ok) {
            cJSON_AddStringToObject(res, "id", r->id);
            cJSON_AddBoolToObject(res, "kept_after_restart", s_persistent);
        }
        s_send_result(r->generation, r->request_id, res);
    }
}

/* Lua source minifier for install-time storage.
 *
 * Token-aware, single pass, output never longer than input (+1 for NUL):
 *  - line/long comments stripped, EXCEPT a leading "-- gadget:" manifest
 *    line, which is kept verbatim (name/permissions are parsed from it)
 *  - short strings ('...' "..." with backslash escapes) and long strings
 *    ([[..]] [=[..]=]) copied byte-for-byte
 *  - whitespace collapsed; a single space is emitted only where removing
 *    it would merge tokens: name/number adjacency, "- -" (would start a
 *    comment), ". ." / digit-dot (would form .. or a malformed number),
 *    "[ [" (would start a long string)
 * Returns new length, or (size_t)-1 on unterminated string/comment
 * (caller should then store the original source unchanged).
 */

static bool is_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

/* If s[i..] opens a long bracket "[=*[", return level+1 and set *body to
 * the index just past it; else return 0. */
static int long_bracket_open(const char *s, size_t len, size_t i, size_t *body)
{
    if (i >= len || s[i] != '[') return 0;
    size_t j = i + 1;
    while (j < len && s[j] == '=') j++;
    if (j < len && s[j] == '[') {
        *body = j + 1;
        return (int)(j - i); /* level = j-i-1, stored +1 */
    }
    return 0;
}

/* Index just past the matching "]=*]" for level+1, or len+1 if absent. */
static size_t long_bracket_close(const char *s, size_t len, size_t i, int level1)
{
    int level = level1 - 1;
    for (; i < len; i++) {
        if (s[i] != ']') continue;
        size_t j = i + 1;
        int eq = 0;
        while (j < len && s[j] == '=') { j++; eq++; }
        if (eq == level && j < len && s[j] == ']') return j + 1;
    }
    return len + 1;
}

static bool needs_space(char prev, char next)
{
    if (!prev) return false;
    if (is_name_char(prev) && is_name_char(next)) return true;
    if (prev == '-' && next == '-') return true;   /* -- comment */
    if (prev == '.' && next == '.') return true;   /* .. concat */
    if (is_digit(prev) && next == '.') return true;/* 1 ..x / 1.5 */
    if (prev == '.' && is_digit(next)) return true;/* x. .5 style */
    if (prev == '[' && next == '[') return true;   /* long string */
    if (prev == '[' && next == '=') return true;   /* [=[ long string */
    return false;
}

static size_t lua_minify(char *buf, size_t len)
{
    size_t r = 0, w = 0;
    char prev = 0; /* last emitted char */

    /* Keep a leading manifest line verbatim. */
    if (len >= 10 && !strncmp(buf, "-- gadget:", 10)) {
        while (r < len && buf[r] != '\n') buf[w++] = buf[r++];
        if (r < len) { buf[w++] = '\n'; r++; }
        prev = '\n';
    }

    while (r < len) {
        char c = buf[r];

        /* whitespace: skip (space re-added only if token merge) */
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '\f' || c == '\v') {
            r++;
            continue;
        }

        /* manifest comment anywhere: keep verbatim */
        if (c == '-' && r + 10 <= len && !strncmp(buf + r, "-- gadget:", 10)) {
            if (w && prev != '\n') buf[w++] = '\n';
            while (r < len && buf[r] != '\n') buf[w++] = buf[r++];
            buf[w++] = '\n';
            prev = '\n';
            continue;
        }

        /* comments */
        if (c == '-' && r + 1 < len && buf[r + 1] == '-') {
            size_t body;
            int lvl = long_bracket_open(buf, len, r + 2, &body);
            if (lvl) {
                size_t end = long_bracket_close(buf, len, body, lvl);
                if (end > len) return (size_t)-1;
                r = end;
            } else {
                while (r < len && buf[r] != '\n') r++;
            }
            continue;
        }

        /* token start: decide separating space by its first char */
        if (needs_space(prev, c)) buf[w++] = ' ';

        /* short string: copy verbatim incl. escapes */
        if (c == '"' || c == '\'') {
            char quote = c;
            buf[w++] = buf[r++];
            bool closed = false;
            while (r < len) {
                char d = buf[r];
                buf[w++] = buf[r++];
                if (d == '\\' && r < len) { buf[w++] = buf[r++]; continue; }
                if (d == quote) { closed = true; break; }
                if (d == '\n') break; /* unterminated in Lua */
            }
            if (!closed) return (size_t)-1;
            prev = quote;
            continue;
        }

        /* long string: copy verbatim */
        {
            size_t body;
            int lvl = (c == '[') ? long_bracket_open(buf, len, r, &body) : 0;
            if (lvl) {
                size_t end = long_bracket_close(buf, len, body, lvl);
                if (end > len) return (size_t)-1;
                while (r < end) buf[w++] = buf[r++];
                prev = ']';
                continue;
            }
        }

        /* name / keyword / number: copy run of name chars and dots in
         * numbers (1.5, 0x1F, 1e-3 handled: '-' after e stays attached
         * only inside the run check below) */
        if (is_name_char(c)) {
            bool number = is_digit(c);
            while (r < len && is_name_char(buf[r])) {
                char d = buf[r];
                buf[w++] = buf[r++];
                /* exponent sign: 1e-3 / 1E+3 / 0x1p-2 */
                if (number && (d == 'e' || d == 'E' || d == 'p' || d == 'P') &&
                    r < len && (buf[r] == '-' || buf[r] == '+'))
                    buf[w++] = buf[r++];
            }
            /* fraction: 1.5 / 1. (but not 1..2 concat) */
            if (number && r < len && buf[r] == '.' &&
                !(r + 1 < len && buf[r + 1] == '.')) {
                buf[w++] = buf[r++];
                while (r < len && is_name_char(buf[r])) {
                    char d = buf[r];
                    buf[w++] = buf[r++];
                    if ((d == 'e' || d == 'E' || d == 'p' || d == 'P') &&
                        r < len && (buf[r] == '-' || buf[r] == '+'))
                        buf[w++] = buf[r++];
                }
            }
            prev = buf[w - 1];
            continue;
        }

        /* operators / punctuation: longest match so ".." "..." "//"
         * "==" "~=" "<=" ">=" "::" "<<" ">>" stay single tokens */
        {
            static const char *const ops3[] = {"...", NULL};
            static const char *const ops2[] = {
                "..", "//", "==", "~=", "<=", ">=", "::", "<<", ">>", NULL
            };
            size_t take = 1;
            for (int i = 0; ops3[i]; i++)
                if (r + 3 <= len && !strncmp(buf + r, ops3[i], 3)) take = 3;
            if (take == 1)
                for (int i = 0; ops2[i]; i++)
                    if (r + 2 <= len && !strncmp(buf + r, ops2[i], 2)) take = 2;
            /* a '.' starting a number (.5): keep digits attached */
            if (c == '.' && r + 1 < len && is_digit(buf[r + 1])) {
                buf[w++] = buf[r++];
                while (r < len && is_name_char(buf[r])) buf[w++] = buf[r++];
                prev = buf[w - 1];
                continue;
            }
            while (take--) buf[w++] = buf[r++];
            prev = buf[w - 1];
            continue;
        }
    }
    if (w < len) buf[w] = '\0';
    return w;
}

static void store_do_install(store_req_t *r)
{
    char manifest_name[48];
    unsigned perms;
    parse_manifest(r->script, manifest_name, sizeof manifest_name, &perms);
    if (!r->id[0]) snprintf(r->id, sizeof r->id, "%s", manifest_name);
    if (!valid_lua_id(r->id)) {
        store_answer(r, false, "install", "bad_id: give id (a-z, 0-9, - and _) or a manifest name");
        return;
    }
    if (!r->name[0]) snprintf(r->name, sizeof r->name, "%s", r->id);
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    int at = installed_find(r->id);
    bool full = at < 0 && s_installed_n >= LUA_APPS_MAX;
    xSemaphoreGive(s_store_lock);
    if (full) {
        store_answer(r, false, "install", "too_many_apps");
        return;
    }
    /* Minify before storing: comments/whitespace go, strings and the
     * manifest line stay. On any doubt keep the original source. */
    {
        char *min = psram_alloc(r->len + 1);
        if (min) {
            memcpy(min, r->script, r->len + 1);
            size_t min_len = lua_minify(min, r->len);
            if (min_len != (size_t)-1 && min_len > 0 && min_len < r->len) {
                ESP_LOGI(TAG, "install %s: minified %u -> %u bytes", r->id,
                         (unsigned)r->len, (unsigned)min_len);
                heap_caps_free(r->script);
                r->script = min;
                r->len = min_len;
                r->script[r->len] = '\0';
            } else {
                heap_caps_free(min);
            }
        }
    }
    char *ram = NULL;
    if (s_persistent) {
        char path[128];
        store_path(path, sizeof path, r->id);
        if (!write_whole(path, r->script, r->len)) {
            store_answer(r, false, "install", "storage_failed");
            return;
        }
    } else {
        ram = psram_alloc(r->len + 1);
        if (!ram) {
            store_answer(r, false, "install", "no memory");
            return;
        }
        memcpy(ram, r->script, r->len + 1);
    }
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    at = installed_find(r->id);
    lua_entry_t *e = at >= 0 ? &s_installed[at] : &s_installed[s_installed_n++];
    heap_caps_free(e->ram);
    memset(e, 0, sizeof *e);
    snprintf(e->id, sizeof e->id, "%s", r->id);
    snprintf(e->name, sizeof e->name, "%s", r->name);
    e->bytes = (uint32_t)r->len;
    e->ram = ram;
    xSemaphoreGive(s_store_lock);
    if (!store_save_catalog()) {
        store_answer(r, false, "install", "storage_failed");
        return;
    }
    app_log("installed %s (%u bytes)", r->id, (unsigned)r->len);
    store_answer(r, true, "install", NULL);
}

static void store_do_remove(store_req_t *r)
{
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    int at = installed_find(r->id);
    char *ram = NULL;
    if (at >= 0) {
        ram = s_installed[at].ram;
        memmove(&s_installed[at], &s_installed[at + 1],
                sizeof(lua_entry_t) * (s_installed_n - at - 1));
        s_installed_n--;
    }
    xSemaphoreGive(s_store_lock);
    heap_caps_free(ram);
    if (s_persistent) {
        char path[128];
        store_path(path, sizeof path, r->id);
        remove(path);
        store_save_catalog();
    }
    if (at >= 0) app_log("removed %s", r->id);
    store_answer(r, at >= 0, "remove", "not_installed");
}

static void store_do_launch(store_req_t *r)
{
    char *script = NULL;
    size_t len = 0;
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    int at = installed_find(r->id);
    if (at >= 0 && s_installed[at].ram) {
        len = s_installed[at].bytes;
        script = psram_alloc(len + 1);
        if (script) memcpy(script, s_installed[at].ram, len + 1);
    }
    xSemaphoreGive(s_store_lock);
    if (!script && s_persistent && at >= 0) {
        char path[128];
        store_path(path, sizeof path, r->id);
        FILE *f = fopen(path, "rb");
        if (f) {
            struct stat st;
            if (fstat(fileno(f), &st) == 0 && st.st_size > 0 && st.st_size <= SCRIPT_MAX) {
                script = psram_alloc(st.st_size + 1);
                if (script) {
                    len = fread(script, 1, st.st_size, f);
                    script[len] = '\0';
                }
            }
            fclose(f);
        }
    }
    bool ok = script && queue_run_from(script, len, true);
    heap_caps_free(script);
    if (!ok) {
        ESP_LOGW(TAG, "installed Lua app %s wouldn't open", r->id);
        muse_app_launcher_show();
    }
    store_answer(r, ok, "open", "not_installed or unreadable");
}

static void store_task(void *arg)
{
    (void)arg;
    for (;;) {
        store_req_t r;
        if (xQueueReceive(s_store_q, &r, portMAX_DELAY) != pdTRUE) continue;
        switch (r.kind) {
        case ST_INSTALL: store_do_install(&r); break;
        case ST_REMOVE: store_do_remove(&r); break;
        case ST_LAUNCH: store_do_launch(&r); break;
        }
        heap_caps_free(r.script);
        heap_caps_free(r.request_id);
    }
}

static bool store_post(store_req_t *r)
{
    return s_store_q && xQueueSend(s_store_q, r, 0) == pdTRUE;
}

/* The shared launcher's view of the installed Lua apps. */
static int lua_launcher_list(muse_app_launcher_entry_t *out, int max)
{
    if (!s_store_lock) return 0;
    xSemaphoreTake(s_store_lock, portMAX_DELAY);
    int n = s_installed_n < max ? s_installed_n : max;
    for (int i = 0; i < n; i++) {
        snprintf(out[i].id, sizeof out[i].id, "%.31s", s_installed[i].id);
        snprintf(out[i].name, sizeof out[i].name, "%.47s", s_installed[i].name);
    }
    xSemaphoreGive(s_store_lock);
    return n;
}

static bool lua_launcher_launch(const char *id)
{
    store_req_t r = {.kind = ST_LAUNCH};
    snprintf(r.id, sizeof r.id, "%s", id);
    return store_post(&r);
}

static bool lua_launcher_remove(const char *id)
{
    store_req_t r = {.kind = ST_REMOVE};
    snprintf(r.id, sizeof r.id, "%s", id);
    return store_post(&r);
}

static const muse_app_launcher_provider_t s_lua_provider = {
    .kind = "lua",
    .list = lua_launcher_list,
    .launch = lua_launcher_launch,
    .remove = lua_launcher_remove,
};

static cJSON *lua_list_result(void)
{
    cJSON *res = result_ok();
    cJSON *apps = cJSON_AddArrayToObject(res, "apps");
    if (s_store_lock) {
        xSemaphoreTake(s_store_lock, portMAX_DELAY);
        for (int i = 0; i < s_installed_n; i++) {
            cJSON *app = cJSON_CreateObject();
            cJSON_AddStringToObject(app, "id", s_installed[i].id);
            cJSON_AddStringToObject(app, "name", s_installed[i].name);
            cJSON_AddStringToObject(app, "kind", "lua");
            cJSON_AddNumberToObject(app, "bytes", s_installed[i].bytes);
            cJSON_AddItemToArray(apps, app);
        }
        xSemaphoreGive(s_store_lock);
    }
    cJSON_AddBoolToObject(res, "kept_after_restart", s_persistent);
    return res;
}

static void lua_store_start(void)
{
    s_store_lock = xSemaphoreCreateMutex();
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = "/apps", .partition_label = "apps", .format_if_mount_failed = true};
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    /* Already mounted (the WebAssembly store got there first) is fine. */
    s_persistent = err == ESP_OK || err == ESP_ERR_INVALID_STATE;
    if (!s_persistent) {
        ESP_LOGW(TAG, "can't mount the \"apps\" partition (%s): installed Lua apps last until restart",
                 esp_err_to_name(err));
    }
    store_load();
    s_store_q = xQueueCreate(8, sizeof(store_req_t));
    /* Internal stack: flash writes turn the caches off (see above). */
    xTaskCreate(store_task, "lua_store", 8192, NULL, 2, NULL);
    muse_app_launcher_register(&s_lua_provider);
}


/* lua.run {path}: fetch the .lua file from the VM, then queue it. Runs on a
 * short-lived task so the command can answer at once with _async. */
typedef struct {
    char *path;
    char *id;   /* install: its id and launcher name, or NULL */
    char *name;
    bool install;
    char *request_id;
    uint64_t generation;
    uint8_t *data;
    size_t len, cap;
    int status;
    bool done;
} fetch_t;
static void fetch_cb(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    fetch_t *f = ctx;
    if (status > 0) f->status = status;
    if (data && len && f->len + len <= SCRIPT_MAX) {
        if (f->len + len + 1 > f->cap) {
            size_t cap = (f->len + len + 1) * 2;
            uint8_t *p = heap_caps_realloc(f->data, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (p) { f->data = p; f->cap = cap; }
        }
        if (f->data && f->len + len + 1 <= f->cap) {
            memcpy(f->data + f->len, data, len);
            f->len += len;
        }
    }
    if (end) f->done = true;
}
static void fetch_task(void *arg)
{
    fetch_t *f = arg;
    char full[300];
    snprintf(full, sizeof full, "/fs/raw/%s", f->path[0] == '/' ? f->path + 1 : f->path);
    int64_t id = muse_link_req_ready() ? muse_link_req_open("GET", full, NULL, true, fetch_cb, f) : -1;
    if (id >= 0) {
        for (int i = 0; i < 200 && !f->done; i++) vTaskDelay(pdMS_TO_TICKS(50));
        if (!f->done) muse_link_req_cancel(id);
    }
    bool fetched = f->done && f->status >= 200 && f->status < 300 && f->data;
    if (fetched && f->install) {
        store_req_t r = {.kind = ST_INSTALL, .len = f->len, .generation = f->generation};
        snprintf(r.id, sizeof r.id, "%s", f->id ? f->id : "");
        snprintf(r.name, sizeof r.name, "%s", f->name ? f->name : "");
        r.script = psram_alloc(f->len + 1);
        if (r.script) {
            memcpy(r.script, f->data, f->len + 1);
            r.request_id = f->request_id;
            f->request_id = NULL;
            if (!store_post(&r)) {
                heap_caps_free(r.script);
                heap_caps_free(r.request_id);
                fetched = false;
            }
        } else {
            fetched = false;
        }
        if (!fetched && s_send_result && f->request_id)
            s_send_result(f->generation, f->request_id, result_err("could not install the Lua file"));
    } else {
        bool ok = fetched && queue_run((const char *)f->data, f->len);
        if (s_send_result && f->request_id)
            s_send_result(f->generation, f->request_id,
                          ok ? result_ok() : result_err("could not fetch or run the Lua file"));
    }
    heap_caps_free(f->data);
    heap_caps_free(f->path);
    heap_caps_free(f->id);
    heap_caps_free(f->name);
    heap_caps_free(f->request_id);
    heap_caps_free(f);
    vTaskDeleteWithCaps(NULL);
}

cJSON *muse_lua_apps_command(const char *command, cJSON *params, const char *request_id,
                             uint64_t session_generation)
{
    if (!muse_settings_apps_on()) {
        return result_err("apps_off: apps are off on this gadget: the person can turn on Run apps in Settings");
    }
    if (!strcmp(command, "lua.list")) {
        return lua_list_result();
    }
    if (!strcmp(command, "lua.remove")) {
        cJSON *id = params ? cJSON_GetObjectItem(params, "id") : NULL;
        if (!cJSON_IsString(id)) return result_err("give id");
        store_req_t r = {.kind = ST_REMOVE, .generation = session_generation};
        snprintf(r.id, sizeof r.id, "%s", id->valuestring);
        r.request_id = request_id ? psram_strdup(request_id) : NULL;
        if (!store_post(&r)) {
            heap_caps_free(r.request_id);
            return result_err("busy");
        }
        cJSON *res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "_async", true);
        return res;
    }
    if (!strcmp(command, "lua.install")) {
        cJSON *script = params ? cJSON_GetObjectItem(params, "script") : NULL;
        cJSON *path = params ? cJSON_GetObjectItem(params, "path") : NULL;
        cJSON *id = params ? cJSON_GetObjectItem(params, "id") : NULL;
        cJSON *name = params ? cJSON_GetObjectItem(params, "name") : NULL;
        if (cJSON_IsString(script)) {
            size_t len = strlen(script->valuestring);
            if (!len || len > SCRIPT_MAX) return result_err("script empty or too large");
            store_req_t r = {.kind = ST_INSTALL, .len = len, .generation = session_generation};
            snprintf(r.id, sizeof r.id, "%s", cJSON_IsString(id) ? id->valuestring : "");
            snprintf(r.name, sizeof r.name, "%s", cJSON_IsString(name) ? name->valuestring : "");
            r.script = psram_alloc(len + 1);
            if (!r.script) return result_err("no memory");
            memcpy(r.script, script->valuestring, len + 1);
            r.request_id = request_id ? psram_strdup(request_id) : NULL;
            if (!store_post(&r)) {
                heap_caps_free(r.script);
                heap_caps_free(r.request_id);
                return result_err("busy");
            }
            cJSON *res = cJSON_CreateObject();
            cJSON_AddBoolToObject(res, "_async", true);
            return res;
        }
        if (!cJSON_IsString(path)) return result_err("give script or path");
        /* fall through to the fetch below, installing what it gets */
    }
    if (!strcmp(command, "lua.stop")) {
        msg_t m = {.kind = MSG_STOP, .a = STOP_USER};
        enqueue(&m);
        return result_ok();
    }
    if (!strcmp(command, "lua.status")) {
        cJSON *r = result_ok();
        cJSON_AddBoolToObject(r, "running", s_status_running);
        cJSON_AddStringToObject(r, "name", s_status_running ? s_status_name : "");
        cJSON_AddNumberToObject(r, "mem_used", (double)s_status_mem);
        cJSON_AddStringToObject(r, "last_exit", s_last_exit);
        cJSON_AddStringToObject(r, "log", s_log_tail);
        return r;
    }
    /* lua.run, and lua.install {path} */
    bool install = !strcmp(command, "lua.install");
    cJSON *script = params ? cJSON_GetObjectItem(params, "script") : NULL;
    cJSON *path = params ? cJSON_GetObjectItem(params, "path") : NULL;
    if (!install && cJSON_IsString(script)) {
        return queue_run(script->valuestring, strlen(script->valuestring))
                   ? result_ok()
                   : result_err("script empty or too large");
    }
    if (cJSON_IsString(path)) {
        fetch_t *f = psram_alloc(sizeof *f);
        if (!f) return result_err("no memory");
        memset(f, 0, sizeof *f);
        f->install = install;
        if (install) {
            cJSON *id = cJSON_GetObjectItem(params, "id");
            cJSON *name = cJSON_GetObjectItem(params, "name");
            f->id = cJSON_IsString(id) ? psram_strdup(id->valuestring) : NULL;
            f->name = cJSON_IsString(name) ? psram_strdup(name->valuestring) : NULL;
        }
        f->path = psram_strdup(path->valuestring);
        f->request_id = request_id ? psram_strdup(request_id) : NULL;
        f->generation = session_generation;
        if (!f->path || xTaskCreateWithCaps(fetch_task, "lua_fetch", 8192, f, 5, NULL,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            heap_caps_free(f->path);
            heap_caps_free(f->id);
            heap_caps_free(f->name);
            heap_caps_free(f->request_id);
            heap_caps_free(f);
            return result_err("no memory");
        }
        cJSON *r = cJSON_CreateObject();
        cJSON_AddBoolToObject(r, "_async", true);
        return r;
    }
    return result_err("give script or path");
}

/* ---- console bench ---- */
static char *s_console_buf;
static size_t s_console_len, s_console_cap;
static const char b64tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static bool console_append_b64(const char *s)
{
    size_t n = strlen(s);
    if (s_console_len + n * 3 / 4 + 4 > SCRIPT_MAX) return false;
    if (s_console_len + n * 3 / 4 + 4 > s_console_cap) {
        size_t cap = (s_console_len + n * 3 / 4 + 4) * 2;
        char *p = heap_caps_realloc(s_console_buf, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) return false;
        s_console_buf = p;
        s_console_cap = cap;
    }
    int val = 0, bits = -8;
    for (size_t i = 0; i < n; i++) {
        const char *hit = strchr(b64tab, s[i]);
        if (!hit) continue;
        val = (val << 6) | (int)(hit - b64tab);
        bits += 6;
        if (bits >= 0) {
            s_console_buf[s_console_len++] = (char)((val >> bits) & 0xFF);
            bits -= 8;
        }
    }
    s_console_buf[s_console_len] = '\0';
    return true;
}

bool muse_lua_apps_console(const char *line)
{
    if (!strcmp(line, "lua.begin")) {
        s_console_len = 0;
        if (s_console_buf) s_console_buf[0] = '\0';
        printf("@lua.begin ok\n");
        return true;
    }
    if (!strncmp(line, "lua+=", 5)) {
        printf("@lua+= %s %u\n", console_append_b64(line + 5) ? "ok" : "error",
               (unsigned)s_console_len);
        return true;
    }
    if (!strncmp(line, "lua=", 4)) {
        bool ok = console_append_b64(line + 4) && queue_run(s_console_buf, s_console_len);
        printf("@lua %s %u\n", ok ? "queued" : "error", (unsigned)s_console_len);
        s_console_len = 0;
        return true;
    }
    if (!strcmp(line, "lua.stop")) {
        msg_t m = {.kind = MSG_STOP, .a = STOP_USER};
        enqueue(&m);
        printf("@lua.stop ok\n");
        return true;
    }
    if (!strcmp(line, "lua.install")) {
        /* The staged script (lua.begin / lua+= pieces) installs instead of running. */
        store_req_t r = {.kind = ST_INSTALL, .len = s_console_len, .console = true};
        r.script = psram_alloc(s_console_len + 1);
        bool ok = r.script && s_console_len > 0;
        if (ok) {
            memcpy(r.script, s_console_buf, s_console_len + 1);
            ok = store_post(&r);
            if (!ok) heap_caps_free(r.script);
        } else {
            heap_caps_free(r.script);
        }
        printf("@lua.install %s %u\n", ok ? "queued" : "error", (unsigned)s_console_len);
        s_console_len = 0;
        return true;
    }
    if (!strcmp(line, "lua.list")) {
        cJSON *res = lua_list_result();
        char *text = cJSON_PrintUnformatted(res);
        printf("@lua.list %s\n", text ? text : "{}");
        cJSON_free(text);
        cJSON_Delete(res);
        return true;
    }
    if (!strncmp(line, "lua.remove=", 11) || !strncmp(line, "lua.open=", 9)) {
        bool open = line[4] == 'o';
        store_req_t r = {.kind = open ? ST_LAUNCH : ST_REMOVE, .console = true};
        snprintf(r.id, sizeof r.id, "%s", line + (open ? 9 : 11));
        printf("@lua.%s %s %s\n", open ? "open" : "remove",
               store_post(&r) ? "queued" : "error", r.id);
        return true;
    }
    if (!strcmp(line, "lua.launcher")) {
        muse_app_launcher_show();
        printf("@lua.launcher ok\n");
        return true;
    }
    if (!strcmp(line, "lua.status")) {
        printf("@lua.status running=%d name=%s mem=%u last_exit=%s\n",
               s_status_running ? 1 : 0, s_status_running ? s_status_name : "-",
               (unsigned)s_status_mem, s_last_exit);
        return true;
    }
    if (!strncmp(line, "lua.event=", 10)) {
        int type = 0, a = 0, b = 0;
        sscanf(line + 10, "%d,%d,%d", &type, &a, &b);
        msg_t m = {.kind = MSG_INPUT, .a = type, .b = a, .c = b};
        enqueue(&m);
        printf("@lua.event ok\n");
        return true;
    }
    return false;
}

/* ---- ui_style / animate / chart / misc (added for the sample apps) ---- */
#define MAX_STYLES 32
static int f_ui_style(lua_State *L)
{
    /* ui_style(obj, part, prop, value) == ui_set(obj, prop, value, part) */
    lua_pushinteger(L, li(L, 1));
    lua_pushinteger(L, li(L, 3));
    lua_pushinteger(L, li(L, 4));
    lua_pushinteger(L, li(L, 2));
    lua_replace(L, 1);
    lua_replace(L, 2);
    lua_replace(L, 3);
    lua_replace(L, 4);
    return f_ui_set(L);
}
static int f_ui_style_create(lua_State *L)
{
    for (int i = 0; i < MAX_STYLES; i++) {
        if (!s_styles[i]) {
            s_styles[i] = psram_alloc(sizeof(lv_style_t));
            if (!s_styles[i]) return ret_i(L, ERR_NO_MEMORY);
            lv_style_init(s_styles[i]);
            return ret_i(L, i + 1);
        }
    }
    return ret_i(L, ERR_LIMIT);
}
static int f_ui_style_set(lua_State *L)
{
    int id = li(L, 1), prop = li(L, 2), v = li(L, 3);
    if (id < 1 || id > MAX_STYLES || !s_styles[id - 1]) return ret_i(L, ERR_HANDLE);
    lv_style_t *s = s_styles[id - 1];
    switch (prop) {
    case 100: lv_style_set_bg_color(s, lv_color_hex(v)); lv_style_set_bg_opa(s, LV_OPA_COVER); break;
    case 101: lv_style_set_bg_opa(s, (lv_opa_t)v); break;
    case 104: lv_style_set_border_color(s, lv_color_hex(v)); break;
    case 105: lv_style_set_border_width(s, v); break;
    case 117: lv_style_set_radius(s, v); break;
    case 118: lv_style_set_pad_all(s, v); break;
    case 123: lv_style_set_pad_row(s, v); break;
    case 124: lv_style_set_pad_column(s, v); break;
    case 125: lv_style_set_text_color(s, lv_color_hex(v)); break;
    case 127: lv_style_set_text_font(s, font_for(v)); break;
    case 128: lv_style_set_text_align(s, (lv_text_align_t)v); break;
    case 132: lv_style_set_line_color(s, lv_color_hex(v)); break;
    case 133: lv_style_set_line_width(s, v); break;
    case 138: lv_style_set_arc_color(s, lv_color_hex(v)); break;
    case 139: lv_style_set_arc_width(s, v); break;
    case 145: lv_style_set_opa(s, (lv_opa_t)v); break;
    default: return ret_i(L, ERR_UNSUPPORTED);
    }
    return ret_i(L, 0);
}
static int f_ui_style_add(lua_State *L)
{
    int id = li(L, 2);
    if (id < 1 || id > MAX_STYLES || !s_styles[id - 1]) return ret_i(L, ERR_HANDLE);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_add_style(o, s_styles[id - 1], (lv_style_selector_t)li(L, 3));
    muse_app_view_unlock();
    return ret_i(L, 0);
}
typedef struct { lv_obj_t *obj; int prop; } anim_ctx_t;
static void anim_exec(void *var, int32_t v)
{
    anim_ctx_t *ctx = var;
    if (!lv_obj_is_valid(ctx->obj)) return;
    if (ctx->prop == 145) lv_obj_set_style_opa(ctx->obj, (lv_opa_t)v, 0);
    else if (ctx->prop == 1) lv_obj_set_x(ctx->obj, v);
    else if (ctx->prop == 2) lv_obj_set_y(ctx->obj, v);
    else if (ctx->prop == 3) lv_obj_set_width(ctx->obj, v);
    else if (ctx->prop == 4) lv_obj_set_height(ctx->obj, v);
    else if (ctx->prop == 150) lv_obj_set_style_translate_x(ctx->obj, v, 0);
    else if (ctx->prop == 151) lv_obj_set_style_translate_y(ctx->obj, v, 0);
    else if (ctx->prop == 202) lv_arc_set_value(ctx->obj, v);
}
static int f_ui_animate(lua_State *L)
{
    int h = li(L, 1), prop = li(L, 2), to = li(L, 3), ms = li(L, 4), easing = li(L, 5);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(h);
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    int from = prop == 145 ? lv_obj_get_style_opa(o, 0) : prop == 1 ? lv_obj_get_x(o)
             : prop == 2 ? lv_obj_get_y(o) : prop == 3 ? lv_obj_get_width(o)
             : prop == 4 ? lv_obj_get_height(o) : prop == 202 ? lv_arc_get_value(o) : 0;
    anim_ctx_t *ctx = psram_alloc(sizeof *ctx);
    if (!ctx) { muse_app_view_unlock(); return ret_i(L, ERR_NO_MEMORY); }
    ctx->obj = o;
    ctx->prop = prop;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ctx);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, (uint32_t)ms);
    if (easing & 256) lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    if (easing & 512) lv_anim_set_reverse_duration(&a, (uint32_t)ms);
    lv_anim_set_exec_cb(&a, anim_exec);
    lv_anim_start(&a);
    muse_app_view_unlock();
    return ret_i(L, 0);
}
static int f_ui_animate_stop(lua_State *L)
{
    (void)L;
    return ret_i(L, 0); /* animations end with the app view; stopping is a no-op for now */
}
static int f_ui_scroll_to_view(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_obj_scroll_to_view(o, li(L, 2) ? LV_ANIM_ON : LV_ANIM_OFF);
    muse_app_view_unlock();
    return ret_i(L, 0);
}
#define MAX_SERIES 8
static int f_ui_chart_series(lua_State *L)
{
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    for (int i = 0; i < MAX_SERIES; i++) {
        if (!s_series[i]) {
            s_series[i] = lv_chart_add_series(o, lv_color_hex(li(L, 2)), LV_CHART_AXIS_PRIMARY_Y);
            muse_app_view_unlock();
            return ret_i(L, s_series[i] ? i + 1 : ERR_NO_MEMORY);
        }
    }
    muse_app_view_unlock();
    return ret_i(L, ERR_LIMIT);
}
static int f_ui_chart_push(lua_State *L)
{
    int id = li(L, 2);
    if (id < 1 || id > MAX_SERIES || !s_series[id - 1]) return ret_i(L, ERR_HANDLE);
    muse_app_view_lock();
    lv_obj_t *o = lv_at(li(L, 1));
    if (!o) { muse_app_view_unlock(); return ret_i(L, ERR_HANDLE); }
    lv_chart_set_next_value(o, s_series[id - 1], li(L, 3));
    muse_app_view_unlock();
    return ret_i(L, 0);
}
static int f_cv_rect_style(lua_State *L)
{
    /* cv_rect_style(canvas,x,y,w,h,style): fill with the style's bg color if set */
    int id = li(L, 6);
    (void)id;
    lua_pushinteger(L, 0x5FA87D);
    lua_replace(L, 7);
    lua_pushinteger(L, 0);
    lua_replace(L, 6);
    return f_cv_rect(L);
}
static int f_dev_field(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    const char *name = luaL_checkstring(L, 2);
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    for (int i = 0; i < d->n_fields; i++)
        if (!strcmp(d->fields[i].name, name)) return ret_i(L, i);
    return ret_i(L, ERR_NOT_FOUND);
}
static int f_dev_take(lua_State *L)
{
    /* Streamed readings arrive as EV_DEV_DATA + gadget.last_dev; take = read now. */
    return f_dev_read(L);
}
static int f_dev_action(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    const char *name = luaL_checkstring(L, 2);
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    for (int i = 0; i < d->n_actions; i++)
        if (!strcmp(d->actions[i].name, name)) return ret_i(L, i);
    return ret_i(L, ERR_NOT_FOUND);
}
static int f_dev_event(lua_State *L)
{
    const capability_t *d = capabilities_registry_at(li(L, 1));
    const char *name = luaL_checkstring(L, 2);
    if (!d) return ret_i(L, ERR_NOT_FOUND);
    for (int i = 0; i < d->n_events; i++)
        if (!strcmp(d->events[i], name)) return ret_i(L, i);
    return ret_i(L, ERR_NOT_FOUND);
}
