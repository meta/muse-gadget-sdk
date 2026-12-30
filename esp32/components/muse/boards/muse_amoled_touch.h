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

#include "esp_timer.h"
#include "muse_press_order.h"

/* A single IRQ-backed panel, owned by the LVGL task. Preserve the
 * adapter's normal read path, including mirror and lost-press handling. */
static lv_timer_t *s_input_timer;
static bool s_dark;
static lv_indev_read_cb_t s_adapter_read;
static bool s_pressed, s_pending;
static lv_point_t s_first;
static uint32_t s_first_seq;
static int64_t s_first_us;

/* The adapter coalesces interrupts. Sample it between strips while LVGL
 * is drawing, so a fast drag doesn't start halfway across the screen.
 * No IRQ means this only checks a semaphore. Never dispatch UI events
 * inside a flush, or consume a second report before delivering the first. */
static void touch_between_strips(lv_event_t *event)
{
    if (s_dark || s_pressed || s_pending || lv_indev_active()) return;
    lv_indev_t *input = lv_event_get_user_data(event);
    lv_indev_data_t sample = {0};
    uint32_t seq = muse_link_prompt_seq();
    s_adapter_read(input, &sample);
    if (sample.state != LV_INDEV_STATE_PRESSED) return;
    s_first = sample.point;
    s_first_seq = seq;
    s_first_us = esp_timer_get_time();
    s_pending = true;
    lv_timer_ready(s_input_timer);
}

static void touch_read(lv_indev_t *input, lv_indev_data_t *data)
{
    bool pending = s_pending;
    s_pending = false;
    if (pending && !s_dark && s_first_seq == muse_link_prompt_seq() &&
        esp_timer_get_time() - s_first_us < 100000) {
        data->state = LV_INDEV_STATE_PRESSED;
        data->point = s_first;
        data->continue_reading = true;  /* consume the latest move or lift now */
    } else {
        s_adapter_read(input, data);
        if (pending && data->state == LV_INDEV_STATE_PRESSED) lv_indev_wait_release(input);
    }
    s_pressed = data->state == LV_INDEV_STATE_PRESSED;
}

static void touch_capture(lv_display_t *display, lv_indev_t *input, esp_lcd_touch_handle_t panel)
{
    if (!input || panel->config.int_gpio_num == GPIO_NUM_NC) return;
    s_adapter_read = lv_indev_get_read_cb(input);
    s_input_timer = lv_indev_get_read_timer(input);
    if (!s_adapter_read || !s_input_timer) return;
    lv_indev_set_read_cb(input, touch_read);
    if (LV_DEF_REFR_PERIOD > 8) lv_timer_set_period(s_input_timer, 8);
    lv_display_add_event_cb(display, touch_between_strips, LV_EVENT_FLUSH_START, input);
}

static void touch_pause(bool sleep)
{
    s_dark = sleep;
    s_pending = false;
    if (s_input_timer && LV_DEF_REFR_PERIOD > 8) lv_timer_set_period(s_input_timer, sleep ? LV_DEF_REFR_PERIOD : 8);
}
