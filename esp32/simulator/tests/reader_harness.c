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
#include "esp_heap_caps.h"
#include "sim_board.h"
#include "sim_platform.h"
#include "sim_services.h"
static bool fail_display_alloc;
static void *display_alloc(size_t size, uint32_t caps)
{
    return fail_display_alloc ? NULL : heap_caps_malloc(size, caps);
}
#define heap_caps_malloc display_alloc
#include "../../components/muse/muse_ui.c"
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

static const char *reply;
static uint32_t current;

bool muse_chat_reader_copy(uint32_t key, char *out, size_t cap, bool *shortened)
{
    if (!key || key != current) return false;
    if (out) *shortened = strlcpy(out, reply, cap) >= cap;
    return true;
}

static void visit(const char *page)
{
    muse_ui_goto(page);
    advance_reply(120);
    assert(lv_tileview_get_tile_active(s_tv) == (!strcmp(page, "settings") ? s_settings : s_face));
}

static void play(uint32_t key, float progress)
{
    current = key;
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = key, .progress = progress });
}

static void test_settings_return(const char *text)
{
    /* The last frame arrives while Settings covers Main. Neither visit
     * to Settings should reset the deadline or drop the rest of the text. */
    reply = text;
    play(4, .5f);
    advance_reply(120);
    assert(s_reading && s_next < strlen(text));
    visit("settings");
    play(4, 1);
    advance_reply(300);
    muse_state_set_mode(MUSE_MODE_IDLE);
    uint32_t ended = lv_tick_get();
    advance_reply(100);
    visit("main");
    assert(s_reading && s_key == current && s_next == strlen(text));
    advance_reply(560);
    assert(s_follow && lv_obj_get_scroll_bottom(s_reader_box) == 0);
    visit("settings");
    advance_reply(3000);
    visit("main");
    advance_reply(READER_HOLD_MS - lv_tick_elaps(ended) - 200);
    assert(s_reading);
    advance_reply(400);
    assert(!s_reading);

    /* A new message can finish without a single intervening Main frame. */
    play(5, 1);
    advance_reply(120);
    visit("settings");
    reply = "Last message";
    play(6, 1);
    muse_state_set_mode(MUSE_MODE_IDLE);
    visit("main");
    assert(s_reading && s_key == current && !strcmp(s_preview, reply));

    visit("settings");
    current = 0;   /* withdrawn while away */
    visit("main");
    assert(!s_reading && !s_preview[0]);

    /* 99% is still in flight. An interruption must not start a hold. */
    play(7, .99f);
    advance_reply(120);
    visit("settings");
    muse_state_set_mode(MUSE_MODE_IDLE);
    visit("main");
    assert(!s_reading);

    visit("settings");
    play(8, 1);
    muse_state_set_mode(MUSE_MODE_IDLE);
    advance_reply(READER_HOLD_MS + 100);
    visit("main");
    assert(!s_reading);
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    sim_time_reset();
    sim_services_reset();
    lv_init();
    muse_state_init();
    const char *cjk = "我们去，书店见。";
    assert(reader_phrase_len(cjk, strlen(cjk)) == strlen("我们去，"));
    const char *english = "Let's meet at three";
    assert(reader_phrase_len(english, strlen(english)) == strlen("Let's meet "));
    assert(reader_phrase_len(english, 5) == 5);  /* wrapped after the first word */
    muse_board_t board = *sim_board_get();
    board.width = atoi(argv[1]);
    board.height = atoi(argv[2]);
    board.round = atoi(argv[3]);
    board.touch = atoi(argv[4]);
    muse_board = &board;
    assert(muse_ui_start() == ESP_OK);
    muse_ui_show_face();
    if (s_tv) lv_tileview_set_tile(s_tv, s_face, LV_ANIM_OFF);
    lv_obj_update_layout(lv_screen_active());
    muse_state_set_mode(MUSE_MODE_THINKING);
    muse_state_set_reader((muse_reader_t){ .waiting = true });
    advance_reply(440);
    if (!board.touch || !s_reply_lbl) {
        assert(!s_reading && !s_reader_box);
        muse_state_set_mode(MUSE_MODE_SPEAKING);
        muse_state_set_caption("Hello");
        muse_state_set_reader((muse_reader_t){ .text_only = true });
        advance_reply(120);
        assert(s_text_reply && !s_reading && !s_preview);
        lv_obj_t *label = s_reply_lbl ? s_reply_lbl : s_caption_lbl;
        assert(!strcmp(lv_label_get_text(label), "Hello"));
        if (s_reply_lbl) assert(s_answer == ANSWER_READ && s_page_for == ANSWER_READ);
        muse_state_set_mode(MUSE_MODE_LISTENING);
        advance_reply(120);
        assert(!s_text_reply);
        return 0;
    }
    /* An odd-width page still includes its rightmost pixel. */
    int original = muse_settings_text_size();
    for (int size = 0; size < MUSE_TEXT_SIZES; size++) {
        muse_settings_set_text_size(size);
        advance_reply(120);
        if (!s_reading) continue;
        lv_area_t bounds = reply_area(&s_answers[ANSWER_READ]);
        lv_area_t actual = tile_coords(s_reader_box);
        assert(actual.x1 == bounds.x1 && actual.x2 == bounds.x2);
    }
    muse_settings_set_text_size(original);
    advance_reply(120);
    lv_indev_set_read_cb(s_indev, read_pointer);
    static const char part[] = "Let's meet at three by the old clock in the train station. "
                               "If you get there early, look for the bookshop opposite the ticket office. "
                               "I will be waiting by the window with the green sign.";
    /* Force overflow even on the taller rectangular displays. */
    char text[READER_CAP] = "";
    for (int i = 0; i < 4; i++) strlcat(text, part, sizeof(text));
    assert(s_reading && s_answer == ANSWER_READ);
    assert(lv_obj_is_visible(s_dots_wait[0]));
    if (s_ndots) assert(lv_obj_has_flag(s_dots[0], LV_OBJ_FLAG_HIDDEN));
    /* The first reply can arrive while still in THINKING, before playback. */
    muse_state_set_reader((muse_reader_t){0});
    advance_reply(120);
    assert(!s_reading && !lv_obj_is_visible(s_dots_wait[0]));

    reply = text;
    uint32_t key = current = 1;
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_caption("Ordinary caption");
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = key });
    fail_display_alloc = true;
    advance_reply(100);
    assert(!s_reading && s_text_reply && s_answer == ANSWER_READ);
    assert(!strcmp(lv_label_get_text(s_reply_lbl), "Ordinary caption"));
    fail_display_alloc = false;
    advance_reply(160);
    assert(s_reading && !strcmp(s_preview, text));
    assert(lv_obj_has_flag(s_dots_wait[1], LV_OBJ_FLAG_HIDDEN));
    assert(!strlen(lv_label_get_text(s_lines)) && strlen(lv_label_get_text(s_phrase)));
    assert(lv_obj_get_style_text_opa(s_phrase, 0) < LV_OPA_COVER);
    advance_reply(500);
    assert(lv_obj_get_style_text_opa(s_phrase, 0) == LV_OPA_COVER);
    if (board.width == 466) {
        /* The second phrase fades on the same line without shifting the first. */
        assert(!strcmp(lv_label_get_text(s_phrase), "Let's meet") && s_next < s_line_end);
        int x = lv_obj_get_x(s_phrase);
        play(key, (float)(s_next + 1) / strlen(text));
        advance_reply(160);
        assert(!strcmp(lv_label_get_text(s_prefix), "Let's meet") && lv_obj_get_x(s_prefix) == x);
        assert(!strcmp(lv_label_get_text(s_phrase), "at three") && lv_obj_get_x(s_phrase) > x);
        assert(lv_obj_get_y(s_phrase) > lv_obj_get_y(s_prefix));
        assert(lv_obj_get_style_text_opa(s_prefix, 0) == LV_OPA_COVER);
        lv_opa_t opacity = lv_obj_get_style_text_opa(s_phrase, 0);
        assert(opacity > 0 && opacity < LV_OPA_COVER);
        advance_reply(520);
        assert(lv_obj_get_y(s_phrase) == lv_obj_get_y(s_prefix));
        assert(!lv_obj_is_visible(s_dots_wait[0]));
    }

    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = key, .progress = .8f });
    advance_reply(800);
    assert(lv_obj_get_scroll_y(s_reader_box) > 0 && lv_obj_get_scroll_bottom(s_reader_box) == 0);
    lv_area_t box = tile_coords(s_reader_box);
    lv_area_t page = reply_area(&s_answers[ANSWER_READ]);
    assert(box.x1 >= page.x1 && box.x2 <= page.x2 && box.y1 >= page.y1 && box.y2 <= page.y2);
    int x = s_w / 2, top = box.y1 + 10, bottom = box.y2 - 10;
    swipe(x, top, x, bottom);
    int y = lv_obj_get_scroll_y(s_reader_box);
    assert(!s_follow && lv_obj_get_scroll_bottom(s_reader_box) > 0);
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = key, .progress = 1 });
    advance_reply(600);
    assert(lv_obj_get_scroll_y(s_reader_box) == y && s_next == strlen(text));
    /* A narrow screen wraps more lines. Follow resumes only at the bottom. */
    for (int i = 0; i < 24 && lv_obj_get_scroll_bottom(s_reader_box) > 0; i++) {
        int before = lv_obj_get_scroll_bottom(s_reader_box);
        swipe(x, bottom, x, top);
        assert(lv_obj_get_scroll_bottom(s_reader_box) < before);
    }
    assert(lv_obj_get_scroll_bottom(s_reader_box) == 0 && s_follow);
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("%s", "");
    advance_reply(500);
    assert(s_reading);
    swipe(x, top, x, bottom);
    assert(lv_obj_get_scroll_bottom(s_reader_box) > 0 && s_reading);
    advance_reply(READER_HOLD_MS - 1000);   /* the swipe extended the original deadline */
    assert(s_reading);
    advance_reply(1000);
    assert(!s_reading);

    /* After a scrolled reply expires the next wait starts in the viewport. */
    muse_state_set_mode(MUSE_MODE_THINKING);
    muse_state_set_reader((muse_reader_t){ .waiting = true });
    advance_reply(440);
    assert(s_reading && lv_obj_is_visible(s_dots_wait[0]));
    assert(lv_obj_get_scroll_y(s_reader_box) == 0);
    for (int i = 0; i < 3; i++) {
        assert(lv_obj_is_visible(s_dots_wait[i]) && lv_obj_get_style_bg_opa(s_dots_wait[i], 0) > 0);
    }
    int waiting_y = s_muse_y;
    int dot_y = lv_obj_get_y(s_dots_wait[1]);
    advance_reply(300);
    assert(lv_obj_get_y(s_dots_wait[1]) != dot_y);
    play(key, 0);
    advance_reply(160);
    assert(!lv_obj_is_visible(s_dots_wait[1]) && lv_obj_get_style_translate_y(s_phrase, 0) > 0);
    advance_reply(500);
    assert(s_muse_y < waiting_y && lv_obj_get_style_translate_y(s_phrase, 0) == 0);

    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = key, .progress = .5f });
    advance_reply(100);
    assert(s_reading);
    current = 0;  /* withdrawn */
    advance_reply(100);
    assert(!s_reading && !s_preview[0]);
    reply = "Next message";
    uint32_t second = current = 2;
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = second });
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

    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = second, .progress = 1 });
    advance_reply(100);
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("Reply incomplete");
    advance_reply(100);
    assert(!s_reading);
    muse_state_set_mode(MUSE_MODE_SPEAKING);
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = second });
    advance_reply(100);
    assert(s_reading);
    sim_services_set_call(true);
    advance_reply(120);
    assert(!s_reading && !s_text_reply);
    sim_services_set_call(false);
    advance_reply(120);
    assert(s_reading);
    current = 0;  /* account changed */
    advance_reply(100);
    assert(!s_reading && !s_preview[0]);

    char long_line[READER_CAP + 10];
    memset(long_line, 'a', sizeof(long_line) - 1);
    long_line[sizeof(long_line) - 1] = 0;
    reply = long_line;
    current = 3;
    muse_state_set_reader((muse_reader_t){ .text_only = true, .key = current, .progress = 1 });
    advance_reply(500);
    assert(s_reading && !strcmp(s_preview + READER_CAP - 4, "..."));
    muse_state_set_mode(MUSE_MODE_IDLE);
    muse_state_set_caption("%s", "");
    advance_reply(100);
    swipe(x, top, x, top);
    assert(!s_reading);

    /* A replacement may start before the previous scroll animation ends,
     * even without a waiting or idle frame. */
    reply = text;
    play(10, .75f);
    advance_reply(620);
    assert(s_follow && lv_obj_get_scroll_bottom(s_reader_box) == 0);
    play(10, (float)(s_line_end + 1) / strlen(text));
    advance_reply(160);
    assert(lv_obj_get_scroll_bottom(s_reader_box) > 0);
    play(11, .8f);
    advance_reply(700);
    assert(s_reading && s_key == 11 && s_follow && lv_obj_get_scroll_bottom(s_reader_box) == 0);
    /* A silent and a spoken message can share the same SPEAKING mode. */
    muse_state_set_reader((muse_reader_t){0});
    muse_state_set_caption("Spoken again");
    advance_reply(440);
    assert(!s_reading && s_answer == ANSWER_HEARD && !lv_obj_is_visible(s_dots_wait[0]));
    assert(lv_obj_is_visible(s_canvas) && !strcmp(lv_label_get_text(s_reply_lbl), "Spoken again"));
    muse_state_set_caption("%s", "");
    if (s_tv) test_settings_return(text);
    return 0;
}
