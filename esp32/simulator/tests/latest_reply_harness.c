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

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include "sim_board.h"
#include "sim_platform.h"
#include "sim_services.h"
#include "../../components/muse/muse_ui.c"
static bool fail_display_alloc;
static void *display_alloc(size_t size, uint32_t caps)
{
    return fail_display_alloc ? NULL : heap_caps_malloc(size, caps);
}
#define heap_caps_malloc display_alloc
#include "../../components/muse/muse_latest_reply.c"
#undef heap_caps_malloc

static lv_point_t pointer;
static bool pointer_down;
static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = pointer;
    data->state = pointer_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void swipe(int x1, int y1, int x2, int y2)
{
    pointer_down = true;
    for (int i = 0; i <= 12; i++) {
        pointer.x = x1 + (x2 - x1) * i / 12;
        pointer.y = y1 + (y2 - y1) * i / 12;
        sim_time_advance_us(20000);
        lv_indev_read(s_indev);
        lv_timer_handler();
    }
    pointer_down = false;
    lv_indev_read(s_indev);
    for (int i = 0; i < 30; i++) {
        sim_time_advance_us(20000);
        lv_timer_handler();
    }
}

static void advance_reply(unsigned ms)
{
    for (unsigned elapsed = 0; elapsed < ms; elapsed += 20) {
        sim_time_advance_us(20000);
        lv_timer_handler();
    }
}

static void open_latest(void)
{
    lv_tileview_set_tile(s_tv, muse_latest_reply_tile(), LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());
    assert(!muse_ui_face_active());
}

static void screenshot(const char *path)
{
    lv_obj_update_layout(lv_screen_active());
    lv_draw_buf_t *buf = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    assert(buf);
    FILE *file = fopen(path, "wb");
    assert(file);
    fprintf(file, "P6\n%u %u\n255\n", (unsigned)buf->header.w, (unsigned)buf->header.h);
    for (unsigned y = 0; y < buf->header.h; y++) {
        const uint16_t *row = (const uint16_t *)(buf->data + y * buf->header.stride);
        for (unsigned x = 0; x < buf->header.w; x++) {
            uint16_t pixel = row[x];
            unsigned char rgb[] = {(pixel >> 11) * 255 / 31, ((pixel >> 5) & 63) * 255 / 63, (pixel & 31) * 255 / 31};
            fwrite(rgb, 1, 3, file);
        }
    }
    fclose(file);
    lv_draw_buf_destroy(buf);
}

static char concurrent_text[2049];
static void *writer(void *unused)
{
    (void)unused;
    for (int i = 0; i < 400; i++) {
        memset(concurrent_text, i % 2 ? 'a' : 'b', sizeof(concurrent_text) - 1);
        muse_review_store(muse_review_turn(), concurrent_text);
    }
    return NULL;
}

static void inline_reply(void)
{
    static const char text[] = "Let's meet at three by the old clock in the train station. "
                               "If you get there early, look for the bookshop opposite the ticket office. "
                               "I will be waiting by the window with the green sign.";
    muse_ui_show_face();
    lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());
    muse_state_set_mode(MUSE_MODE_THINKING);
    muse_state_set_reader((muse_reader_t){ .waiting = true });
    advance_reply(440);
    assert(s_reading && s_answer == ANSWER_READ);
    assert(!lv_obj_has_flag(s_dots_wait[0], LV_OBJ_FLAG_HIDDEN));

    uint32_t turn = muse_review_turn();
    muse_review_store_reply(turn, "first", text, false);
    uint32_t key = muse_review_key(turn, "first");
    assert(key && !muse_review_key(turn, "unknown"));
    muse_review_store_reply(turn, "second", "Next message", false);
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_caption("Ordinary caption");
    muse_state_set_reader((muse_reader_t){ .key = key });
    fail_display_alloc = true;
    advance_reply(100);
    assert(!s_reading);
    fail_display_alloc = false;
    advance_reply(160);
    assert(s_reading && !strcmp(s_preview, text));
    assert(lv_obj_has_flag(s_dots_wait[1], LV_OBJ_FLAG_HIDDEN));
    assert(!strlen(lv_label_get_text(s_lines)) && strlen(lv_label_get_text(s_phrase)));
    assert(lv_obj_get_style_text_opa(s_phrase, 0) < LV_OPA_COVER);
    advance_reply(500);
    assert(lv_obj_get_style_text_opa(s_phrase, 0) == LV_OPA_COVER);

    muse_state_set_reader((muse_reader_t){ .key = key, .progress = .8f });
    advance_reply(800);
    assert(lv_obj_get_scroll_y(s_reader_box) > 0 && lv_obj_get_scroll_bottom(s_reader_box) == 0);
    swipe(230, 185, 230, 338);
    int y = lv_obj_get_scroll_y(s_reader_box);
    assert(!s_follow && lv_obj_get_scroll_bottom(s_reader_box) > 0);
    muse_state_set_reader((muse_reader_t){ .key = key, .progress = 1 });
    advance_reply(600);
    assert(lv_obj_get_scroll_y(s_reader_box) == y && s_next == strlen(text));
    swipe(230, 306, 230, 171);
    assert(lv_obj_get_scroll_bottom(s_reader_box) == 0 && s_follow);
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("%s", "");
    advance_reply(500);
    assert(s_reading);
    swipe(230, 181, 230, 310);
    assert(lv_obj_get_scroll_bottom(s_reader_box) > 0 && s_reading);
    advance_reply(READER_HOLD_MS);
    assert(!s_reading);

    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_reader((muse_reader_t){ .key = key, .progress = .5f });
    advance_reply(100);
    assert(s_reading);
    muse_review_drop("first");
    advance_reply(100);
    assert(!s_reading && !s_preview[0]);
    muse_state_set_reader((muse_reader_t){ .key = muse_review_key(turn, "second") });
    advance_reply(100);
    assert(s_reading && !strcmp(s_preview, "Next message"));
    muse_state_set_mode(MUSE_MODE_LISTENING);
    advance_reply(100);
    assert(!s_reading);
    /* A spoken reply at zero volume still uses its normal caption. */
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_caption("Spoken reply");
    advance_reply(400);
    assert(!s_reading && s_answer == ANSWER_HEARD);

    uint32_t second = muse_review_key(turn, "second");
    muse_state_set_reader((muse_reader_t){ .key = second, .progress = 1 });
    advance_reply(100);
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("Reply incomplete");
    advance_reply(100);
    assert(!s_reading);
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_reader((muse_reader_t){ .key = second });
    advance_reply(100);
    assert(s_reading);
    muse_review_forget();
    advance_reply(100);
    assert(!s_reading && !s_preview[0]);

    /* Leave space for the ellipsis without splitting a UTF-8 character. */
    char long_line[READER_CAP + 10];
    memset(long_line, 'a', READER_CAP - 2);
    strcpy(long_line + READER_CAP - 2, "\xc3\xa9" "more");
    turn = muse_review_turn();
    muse_review_store_reply(turn, "long", long_line, false);
    uint32_t long_key = muse_review_key(turn, "long");
    bool shortened;
    char copy[READER_CAP];
    assert(muse_review_copy(long_key, copy, sizeof(copy), &shortened));
    assert(shortened && strlen(copy) == READER_CAP - 2);
    muse_state_set_reader((muse_reader_t){ .key = long_key, .progress = 1 });
    advance_reply(500);
    assert(s_reading && !strcmp(s_preview + READER_CAP - 4, "..."));
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("%s", "");
    advance_reply(100);
    swipe(230, 210, 230, 210);
    assert(!s_reading);
}

int main(int argc, char **argv)
{
    sim_time_reset();
    sim_services_reset();
    lv_init();
    muse_state_init();
    assert(muse_review_init() == ESP_OK);
    muse_board = sim_board_get();
    assert(muse_ui_start() == ESP_OK);
    assert(lv_tileview_get_tile_active(s_tv) == s_face);
    fail_display_alloc = true;
    open_latest();
    assert(!strcmp(lv_label_get_text(s_label), "Latest reply unavailable"));
    lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    fail_display_alloc = false;
    open_latest();
    assert(!strcmp(lv_label_get_text(s_label), "No reply yet"));
    assert(lv_obj_has_flag(s_new, LV_OBJ_FLAG_HIDDEN));
    muse_ui_show_face();
    lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());
    static char answer[6000];
    for (int i = 0; i < 30; i++) strcat(answer, "A long answer stays available after its captions disappear. Scroll to read at your own pace.\n\n");
    uint32_t turn = muse_review_turn();
    muse_review_store(turn, answer);
    open_latest();
    assert(!strcmp(lv_label_get_text(s_label), answer));
    lv_area_t area;
    lv_obj_get_coords(s_scroll, &area);
    assert(area.x1 >= 70 && area.x2 <= 396 && area.y1 >= 100 && area.y2 <= 390);
    assert(lv_obj_get_scroll_bottom(s_scroll) > 0);
    assert(lv_obj_get_style_text_font(s_label, 0) == caption_font());
    assert(lv_obj_get_style_transform_scale_x(s_label, 0) == 256);
    /* The simulator's board has the v1.0 home: the latest reply, Status, the
     * home and Settings, four dots, the page on show's lit. */
    assert(s_home && s_status && s_ndots == 4);
    s_next_settings_tick = 0;
    update_chrome(1.0f);
    assert(lv_obj_get_style_bg_color(s_dots[0], 0).red == lv_color_hex(COLOR_DOT_ON).red);
    assert(lv_obj_get_style_bg_color(s_dots[2], 0).red == lv_color_hex(COLOR_DOT_OFF).red);
    assert(!lv_obj_has_flag(s_dots[0], LV_OBJ_FLAG_HIDDEN));
    assert(!muse_latest_reply_bench("invalid"));
    assert(muse_latest_reply_bench("ui.reply=down"));
    muse_latest_reply_tick();
    assert(lv_obj_get_scroll_y(s_scroll) > 0);
    assert(muse_latest_reply_bench("ui.reply=new"));
    muse_latest_reply_tick();
    advance_reply(420);
    assert(lv_obj_get_scroll_y(s_scroll) == 0);
    lv_indev_set_read_cb(s_indev, read_pointer);
    swipe(230, 320, 230, 150);
    assert(lv_obj_get_scroll_y(s_scroll) > 0);
    assert(lv_tileview_get_tile_active(s_tv) == s_tile);
    int reread_y = lv_obj_get_scroll_y(s_scroll);
    swipe(350, 220, 100, 220);
    assert(lv_tileview_get_tile_active(s_tv) == s_status);   /* the next page right: Status */
    swipe(100, 220, 350, 220);
    assert(lv_tileview_get_tile_active(s_tv) == s_tile);
    assert(lv_obj_get_scroll_y(s_scroll) == reread_y);

    lv_obj_scroll_to_y(s_scroll, 240, LV_ANIM_OFF);
    int scroll = lv_obj_get_scroll_y(s_scroll);
    assert(scroll > 0);
    muse_review_store(muse_review_turn(), "A new answer\n\nSecond paragraph.");
    muse_latest_reply_tick();
    assert(!lv_obj_has_flag(s_new, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_label_get_text(s_label), answer));
    assert(lv_obj_get_scroll_y(s_scroll) == scroll);
    lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    open_latest();
    muse_latest_reply_tick();
    assert(!strcmp(lv_label_get_text(s_label), answer));
    assert(lv_obj_get_scroll_y(s_scroll) == scroll);
    assert(!lv_obj_has_flag(s_new, LV_OBJ_FLAG_HIDDEN));
    if (argc > 1) screenshot(argv[1]);
    fail_display_alloc = true;
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    assert(!s_transition && !strcmp(lv_label_get_text(s_label), answer));
    assert(lv_obj_get_scroll_y(s_scroll) == scroll);
    fail_display_alloc = false;
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    assert(s_transition && s_previous_label && s_previous_display);
    assert(!strcmp(lv_label_get_text(s_previous_label), answer));
    int start_y = lv_obj_get_scroll_y(s_scroll);
    assert(start_y > scroll);
    advance_reply(160);
    assert(lv_obj_get_scroll_y(s_scroll) > 0 && lv_obj_get_scroll_y(s_scroll) < start_y);
    advance_reply(260);
    assert(!s_transition && !s_previous_label && !s_previous_display);
    assert(!strcmp(lv_label_get_text(s_label), "A new answer\n\nSecond paragraph."));
    assert(lv_obj_get_scroll_y(s_scroll) == 0);
    assert(lv_obj_has_flag(s_new, LV_OBJ_FLAG_HIDDEN));
    muse_review_store(muse_review_turn(), "“café” — a reply");
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    advance_reply(420);
    assert(!strcmp(lv_label_get_text(s_label), "\"cafe\" -- a reply"));
    char original[64];
    muse_review_snapshot_t original_info;
    muse_review_snapshot(original, sizeof(original), &original_info);
    assert(!strcmp(original, "“café” — a reply"));
    turn = muse_review_turn();
    muse_review_store(turn, "First part");
    muse_review_store(turn, "Second part");
    muse_latest_reply_tick();
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    advance_reply(420);
    assert(!strcmp(lv_label_get_text(s_label), "First part\n\nSecond part"));
    muse_review_store(muse_review_turn(), "");
    muse_latest_reply_tick();
    assert(lv_obj_has_flag(s_new, LV_OBJ_FLAG_HIDDEN));
    muse_review_store_complete(muse_review_turn(), "A shortened reply", true);
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    advance_reply(420);
    assert(!strcmp(lv_label_get_text(s_label), "A shortened reply..."));
    muse_review_snapshot(original, sizeof(original), &original_info);
    assert(!strcmp(original, "A shortened reply"));
    /* Navigating away during the animation safely completes the selection. */
    muse_review_store(muse_review_turn(), "Selected before leaving");
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    assert(s_transition);
    lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    assert(!s_transition && !s_previous_label && !s_previous_display);
    open_latest();
    assert(!strcmp(lv_label_get_text(s_label), "Selected before leaving"));
    assert(lv_obj_get_scroll_y(s_scroll) == 0);
    /* A full buffer must remain scrollable through its final line. */
    char *full = malloc(40000);
    for (int i = 0; i < 39999; i++) full[i] = i % 32 == 31 ? '\n' : 'a';
    full[39999] = 0;
    muse_review_store(muse_review_turn(), full);
    lv_obj_send_event(s_new, LV_EVENT_CLICKED, NULL);
    advance_reply(420);
    lv_obj_update_layout(s_scroll);
    assert(strlen(lv_label_get_text(s_label)) == MUSE_REVIEW_CAP - 1);
    assert(!strcmp(lv_label_get_text(s_label) + MUSE_REVIEW_CAP - 4, "..."));
    lv_obj_scroll_to_y(s_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    assert(lv_obj_get_scroll_bottom(s_scroll) == 0);
    free(full);
    muse_state_set_asleep(true);
    assert(update_sleep());
    assert(lv_tileview_get_tile_active(s_tv) == s_face);
    muse_state_set_asleep(false);
    update_sleep();
    open_latest();
    assert(strlen(lv_label_get_text(s_label)) == MUSE_REVIEW_CAP - 1);
    assert(!strcmp(lv_label_get_text(s_label) + MUSE_REVIEW_CAP - 4, "..."));
    muse_ui_show_face();
    s_next_settings_tick = 0;
    update_chrome(2.0f);
    assert(lv_obj_get_style_bg_color(s_dots[2], 0).red == lv_color_hex(COLOR_DOT_ON).red);
    assert(lv_obj_get_style_bg_color(s_dots[0], 0).red == lv_color_hex(COLOR_DOT_OFF).red);
    lv_tileview_set_tile(s_tv, s_status, LV_ANIM_OFF);
    s_next_settings_tick = 0;
    update_chrome(2.5f);
    assert(lv_obj_get_style_bg_color(s_dots[1], 0).red == lv_color_hex(COLOR_DOT_ON).red);
    lv_tileview_set_tile(s_tv, s_settings, LV_ANIM_OFF);
    s_next_settings_tick = 0;
    update_chrome(3.0f);
    /* None on the home's Settings list (the cards run to the bottom). */
    for (int i = 0; i < s_ndots; i++) assert(lv_obj_has_flag(s_dots[i], LV_OBJ_FLAG_HIDDEN));
    assert(!muse_ui_face_active());
    muse_ui_show_face();
    lv_obj_update_layout(lv_screen_active());
    assert(lv_tileview_get_tile_active(s_tv) == s_face);
    /* The hardware bench fixture must truncate and keep the end reachable. */
    assert(muse_latest_reply_bench("ui.reply=test-long"));
    muse_latest_reply_tick();
    advance_reply(420);
    assert(strlen(lv_label_get_text(s_label)) == MUSE_REVIEW_CAP - 1);
    assert(!strcmp(lv_label_get_text(s_label) + MUSE_REVIEW_CAP - 4, "..."));
    assert(muse_latest_reply_bench("ui.reply=end"));
    muse_latest_reply_tick();
    assert(lv_obj_get_scroll_bottom(s_scroll) == 0);
    int full_y = lv_obj_get_scroll_y(s_scroll);
    muse_ui_show_face();
    open_latest();
    assert(lv_obj_get_scroll_y(s_scroll) == full_y);
    /* Snapshot copies must never mix two answers during a concurrent store. */
    memset(concurrent_text, 'a', sizeof(concurrent_text) - 1);
    muse_review_store(muse_review_turn(), concurrent_text);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, writer, NULL));
    static char copy[MUSE_REVIEW_CAP];
    for (int i = 0; i < 400; i++) {
        muse_review_snapshot_t snapshot;
        muse_review_snapshot(copy, sizeof(copy), &snapshot);
        assert(snapshot.available && strlen(copy) == sizeof(concurrent_text) - 1);
        for (size_t j = 0; j < strlen(copy); j++) assert(copy[j] == copy[0]);
    }
    assert(!pthread_join(thread, NULL));
    inline_reply();
    return 0;
}
