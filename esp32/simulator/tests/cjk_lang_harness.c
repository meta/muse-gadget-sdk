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

/* CJK beside the screen language's letters, with the production UI in a Brazilian Portuguese or Vietnamese build
 * with the CJK caption font (CMakeLists.txt builds this once with each, each with one of the CJK fonts): a reply page
 * at every Text size and the home's state line draw every character the CJK font has from that font, never as a box;
 * a reply page at a Montserrat size still draws the language's letters from its own font at that size, and a state
 * line without CJK keeps the panel's type. */
#undef NDEBUG
#include <assert.h>
#include "sim_board.h"
#include "sim_platform.h"
#include "sim_services.h"
#include "../../components/muse/muse_ui.c"
#include "muse_type.h"

#if CONFIG_MUSE_UI_LANG_PT_BR
#define LANGUAGE "Portuguese"
#define LETTERS "não, ação"
#else
#define LANGUAGE "Vietnamese"
#define LETTERS "Việt Nam"
#endif
#define CJK_TEXT "안녕하세요 你好 こんにちは"

static int failures;

static uint32_t next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = p[0];
    int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n > 1) {
        c &= 0xFF >> (n + 1);
        for (int i = 1; i < n && p[i]; i++) {
            c = (c << 6) | (p[i] & 0x3F);
        }
    }
    *s += n;
    return c;
}

/* The font in `font`'s chain that draws c (NULL: none, a box). */
static const lv_font_t *drawn_by(const lv_font_t *font, uint32_t c)
{
    lv_font_glyph_dsc_t g;
    return lv_font_get_glyph_dsc(font, &g, c, 0) && !g.is_placeholder ? g.resolved_font : NULL;
}

/* Each of text's characters that the CJK font has is drawn from it; returns how many. */
static int check_cjk(const lv_font_t *font, const char *text, const char *where)
{
    int n = 0;
    for (const char *s = text; *s;) {
        uint32_t c = next_cp(&s);
        lv_font_glyph_dsc_t g;
        if (c < 0x80 || !CJK_FONT.get_glyph_dsc(&CJK_FONT, &g, c, 0)) {
            continue;   /* not the CJK font's (Noto has no Hangul) */
        }
        n++;
        const lv_font_t *by = drawn_by(font, c);
        if (!by || by->dsc != CJK_FONT.dsc) {
            fprintf(stderr, "FAIL %s: U+%04X %s\n", where, (unsigned)c, by ? "drawn from another font" : "drawn as a box");
            failures++;
        }
    }
    return n;
}

/* Each accented letter of LETTERS is drawn, from `lang` where it's given. */
static void check_letters(const lv_font_t *font, const lv_font_t *lang, const char *where)
{
    for (const char *s = LETTERS; *s;) {
        uint32_t c = next_cp(&s);
        if (c < 0x80) {
            continue;
        }
        const lv_font_t *by = drawn_by(font, c);
        if (!by || (lang && by->dsc != lang->dsc)) {
            fprintf(stderr, "FAIL %s: U+%04X %s\n", where, (unsigned)c,
                    by ? "not drawn from the language's font at this size" : "drawn as a box");
            failures++;
        }
    }
}

/* The reply page at Text size `size` (the speaker off: the read layout). */
static void check_reply(int size, float now)
{
    static const lv_font_t *const MONTSERRAT[] = {
        [MUSE_TEXT_XSMALL] = &lv_font_montserrat_14,
        [MUSE_TEXT_SMALL] = &lv_font_montserrat_16,
        [MUSE_TEXT_MEDIUM] = &lv_font_montserrat_20,
        [MUSE_TEXT_LARGE] = &lv_font_montserrat_28,
    };
    char text[128], where[64];
    snprintf(text, sizeof(text), "%s %s %d", CJK_TEXT, LETTERS, size);
    snprintf(where, sizeof(where), "reply page, Text size %d", size);
    muse_settings_set_text_size(size);
    muse_state_set_caption("%s", text);
    update_status(MUSE_MODE_SPEAKING, now);
    lv_obj_update_layout(lv_screen_active());
    assert(s_answer == ANSWER_READ && s_read_size == size);
    assert(strstr(lv_label_get_text(s_reply_lbl), "你好"));
    const lv_font_t *font = lv_obj_get_style_text_font(s_reply_lbl, 0);
    assert(check_cjk(font, text, where) >= 7);
    const lv_font_t *lang = NULL;
    if (size < MUSE_TEXT_XLARGE) {
        const lv_font_t *with_letters = muse_lang_montserrat(MONTSERRAT[size]);
        lang = with_letters != MONTSERRAT[size] ? with_letters->fallback : NULL;
        const lv_font_t *m = drawn_by(font, 'M');
        assert(m && m->dsc == MONTSERRAT[size]->dsc);   /* the page's own size */
    }
    check_letters(font, lang, where);
}

/* The visible label under `obj` (but not `skip`) whose text has `has`. */
static lv_obj_t *find_label(lv_obj_t *obj, const char *has, const lv_obj_t *skip)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) {
        return NULL;
    }
    if (obj != skip && lv_obj_check_type(obj, &lv_label_class) && strstr(lv_label_get_text(obj), has)) {
        return obj;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        lv_obj_t *l = find_label(lv_obj_get_child(obj, (int32_t)i), has, skip);
        if (l) {
            return l;
        }
    }
    return NULL;
}

/* The home's state line showing `text` as a caption. */
static const lv_font_t *home_line_font(const char *text, const char *has, float now)
{
    muse_state_set_caption("%s", text);
    update_chrome(now);
    lv_obj_update_layout(lv_screen_active());
    lv_obj_t *line = find_label(lv_screen_active(), has, s_reply_lbl);
    assert(line);
    return lv_obj_get_style_text_font(line, 0);
}

int main(void)
{
    sim_time_reset();
    sim_services_reset();
    lv_init();
    muse_state_init();
    muse_board = sim_board_get();
    assert(muse_ui_start() == ESP_OK);
    assert(s_home);
    sim_services_set_paired(true);
    sim_services_set_call(true);
    sim_services_set_speaker(false);

    float now = 1.0f;
    for (int size = MUSE_TEXT_XSMALL; size <= MUSE_TEXT_XLARGE; size++) {
        check_reply(size, now);
        now += 1.0f;
    }
    muse_state_set_caption("%s", "");
    update_status(MUSE_MODE_IDLE, now);

    /* The state line: the heard words of a hands-free call, as any caption. */
    const muse_type_t *type = muse_type(s_w < s_h ? s_w : s_h);
    const lv_font_t *font = home_line_font(LETTERS, LETTERS, now += 1.0f);
    assert(font == type->date || font == type->conn || font == type->row);
    font = home_line_font(CJK_TEXT " " LETTERS, "你好", now += 1.0f);
    assert(check_cjk(font, CJK_TEXT, "state line") >= 7);
    check_letters(font, NULL, "state line");

    lv_deinit();
    if (failures) {
        fprintf(stderr, "%d characters not drawn as they should be\n", failures);
        return 1;
    }
    printf("CJK beside " LANGUAGE " letters: reply pages at every Text size and the state line draw it from the CJK font\n");
    return 0;
}
