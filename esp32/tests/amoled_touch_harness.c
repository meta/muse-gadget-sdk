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

#include <assert.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>

typedef struct { int x, y; } lv_point_t;
typedef struct { lv_point_t point; int state; bool continue_reading; } lv_indev_data_t;
typedef int lv_indev_t;
typedef lv_indev_t lv_event_t;
typedef void (*lv_indev_read_cb_t)(lv_indev_t *, lv_indev_data_t *);
#define ESP_OK 0
#define ESP_LOGW(...) ((void)0)
#define LV_INDEV_STATE_PRESSED 1
#define lv_indev_active() NULL
#define lv_event_get_user_data(e) (e)
#define lv_indev_get_read_timer(i) (i)
#define lv_timer_ready(t) (++*(t))
#define lv_indev_wait_release(i) (--*(i))
static int reads;
static int64_t now;
static uint32_t seq;
static lv_indev_data_t device;
static int64_t esp_timer_get_time(void) {return now;}
uint32_t muse_link_prompt_seq(void) {return seq;}
static void read_panel(lv_indev_t *i, lv_indev_data_t *out) {
    assert(i);
    ++reads;
    *out = device;
}
typedef int lv_timer_t;
typedef int lv_display_t;
typedef struct { struct { int int_gpio_num; } config; } panel_t, *esp_lcd_touch_handle_t;
#define GPIO_NUM_NC (-1)
#define LV_DEF_REFR_PERIOD 15
#define LV_EVENT_FLUSH_START 7
static int period;
static lv_indev_read_cb_t installed;
#define lv_indev_get_read_cb(i) read_panel
#define lv_indev_set_read_cb(i, cb) (installed = (cb))
#define lv_timer_set_period(t, ms) (period = (ms))
#define lv_display_add_event_cb(d, cb, code, i) assert((d) && (code) == LV_EVENT_FLUSH_START)
#include "muse_amoled_touch.h"

int main(void) {
    lv_indev_t input = 0;
    lv_display_t display = 0;
    panel_t hw = {{GPIO_NUM_NC}};
    touch_capture(&display, &input, &hw);
    assert(!installed);
    hw.config.int_gpio_num = 3;
    touch_capture(&display, &input, &hw);
    assert(installed == touch_read && period == 8);
    lv_indev_data_t out = {0};
    device = (lv_indev_data_t){{70, 220}, 1, false};
    touch_between_strips(&input);
    device.point.x = 155;
    touch_between_strips(&input);
    assert(reads == 1 && input == 1);
    installed(&input, &out);
    assert(out.point.x == 70 && out.continue_reading && reads == 1);
    touch_between_strips(&input);
    installed(&input, &out);
    assert(out.point.x == 155 && reads == 2);
    device.state = 0;
    installed(&input, &out);
    assert(!out.state);
    /* A short tap inside one refresh is delivered in order. */
    device.state = 1;
    touch_between_strips(&input);
    device.state = 0;
    installed(&input, &out);
    assert(out.state && out.continue_reading);
    installed(&input, &out);
    assert(!out.state);
    /* A held finger that predates a prompt must wait for release. */
    device.state = 1;
    touch_between_strips(&input);
    ++seq;
    int before = input;
    installed(&input, &out);
    assert(input == before - 1);
    device.state = 0;
    installed(&input, &out);
    device.state = 1;
    touch_between_strips(&input);
    now += 100000;
    device.state = 0;
    installed(&input, &out);
    assert(!out.state);
    device.state = 1;
    touch_between_strips(&input);
    touch_pause(true);
    assert(!s_pending && period == LV_DEF_REFR_PERIOD);
    touch_between_strips(&input);
    assert(!s_pending);
    touch_pause(false);
    assert(period == 8);
}
