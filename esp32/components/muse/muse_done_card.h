/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * Licensed under the Apache License, Version 2.0.
 */
#pragma once

/*
 * Wave Charm done-cards (pam.done_card): pure logic, no LVGL and no ESP-IDF, so
 * the host tests compile it as it is. Payload validation, the per-type table
 * (eyebrow, colours, sound), the one-slot queue and the show/dismiss timing live
 * here; muse_done_card.c draws and plays.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_DONE_CARD_MAIN_MAX 24
#define MUSE_DONE_CARD_SUB_MAX 40
#define MUSE_DONE_CARD_SHOW_MS 4000u
#define MUSE_DONE_CARD_QUEUE_MS 60000u
#define MUSE_DONE_CARD_NOTE_MS 90

typedef enum {
    MUSE_DONE_MONEY_OUT,
    MUSE_DONE_MONEY_IN,
    MUSE_DONE_MESSAGE_SENT,
    MUSE_DONE_REMINDER_SET,
    MUSE_DONE_DONE,
    MUSE_DONE_FAILED,
    MUSE_DONE_TYPES
} muse_done_type_t;

typedef enum {
    MUSE_DONE_OK,
    MUSE_DONE_BAD_TYPE,
    MUSE_DONE_BAD_MAIN,
    MUSE_DONE_BAD_SUBLINE
} muse_done_err_t;

typedef struct {
    uint8_t type;
    char main[MUSE_DONE_CARD_MAIN_MAX + 1];
    char subline[MUSE_DONE_CARD_SUB_MAX + 1];
} muse_done_card_t;

typedef struct { uint16_t hz; uint16_t ms; } muse_done_note_t;

typedef struct {
    const char *name;
    const char *eyebrow;
    uint32_t bg, accent;
    muse_done_note_t note[2];   /* ms 0: no note; two notes make ~180 ms */
} muse_done_style_t;

static const muse_done_style_t MUSE_DONE_STYLE[MUSE_DONE_TYPES] = {
    { "money_out",    "EXPENSE TRACKED", 0x3d0f14, 0xff6b6b, { { 160, 180 }, { 0, 0 } } },
    { "money_in",     "INCOME TRACKED",  0x0c2e1c, 0x3ddc84, { { 880, 90 }, { 1320, 90 } } },
    { "message_sent", "MESSAGE SENT",    0x10233f, 0x5aa9ff, { { 1000, 180 }, { 0, 0 } } },
    { "reminder_set", "REMINDER SET",    0x33200a, 0xffb340, { { 660, 90 }, { 880, 90 } } },
    { "done",         "DONE",            0x0b2b2b, 0x2dd4bf, { { 784, 180 }, { 0, 0 } } },
    { "failed",       "FAILED",          0x26262b, 0xff5252, { { 110, 180 }, { 0, 0 } } },
};

static inline bool muse_done_type_parse(const char *s, muse_done_type_t *out)
{
    if (!s) return false;
    for (int i = 0; i < MUSE_DONE_TYPES; i++) {
        if (!strcmp(s, MUSE_DONE_STYLE[i].name)) {
            *out = (muse_done_type_t)i;
            return true;
        }
    }
    return false;
}

/* Copies s into dst (cap chars, ASCII printable). With map, a middle dot (U+00B7)
 * becomes '|' and an em dash (U+2014) '-': the puck's Montserrat has neither glyph,
 * and a missing glyph would draw as tofu. Anything else non-ASCII, or a control
 * character, is refused. */
static inline bool muse_done_text_copy(char *dst, size_t cap, const char *s, bool map, size_t *len)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        char c;
        if (*p >= 0x20 && *p <= 0x7e) {
            c = (char)*p++;
        } else if (map && p[0] == 0xC2 && p[1] == 0xB7) {
            c = '|';
            p += 2;
        } else if (map && p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0x94) {
            c = '-';
            p += 3;
        } else {
            return false;
        }
        if (n >= cap) return false;
        dst[n++] = c;
    }
    dst[n] = '\0';
    *len = n;
    return true;
}

/* True when every character is in the headline subset font (A-Z a-z 0-9, space, + - . , : and the
 * apostrophe): muse_font_done_{56,44,36}, tools/muse/gen_done_card_fonts.sh. */
static inline bool muse_done_text_in_subset(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        bool ok = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
                  *p == ' ' || *p == '\'' || *p == '+' || *p == ',' || *p == '-' || *p == '.' || *p == ':';
        if (!ok) return false;
    }
    return true;
}

/* subline may be NULL (empty). Nothing is written to out unless MUSE_DONE_OK. */
static inline muse_done_err_t muse_done_card_parse(const char *type, const char *main_text,
                                                   const char *subline, muse_done_card_t *out)
{
    muse_done_card_t c;
    memset(&c, 0, sizeof(c));
    muse_done_type_t t;
    size_t n;
    if (!muse_done_type_parse(type, &t)) return MUSE_DONE_BAD_TYPE;
    c.type = (uint8_t)t;
    if (!main_text || !muse_done_text_copy(c.main, MUSE_DONE_CARD_MAIN_MAX, main_text, false, &n) || n < 1) {
        return MUSE_DONE_BAD_MAIN;
    }
    if (subline && !muse_done_text_copy(c.subline, MUSE_DONE_CARD_SUB_MAX, subline, true, &n)) {
        return MUSE_DONE_BAD_SUBLINE;
    }
    *out = c;
    return MUSE_DONE_OK;
}

typedef struct {
    bool in_call;
    bool recording;
    bool locked;
    bool asleep;
    bool screen_ineligible;   /* Settings, the menu, options, pairing or the update confirm */
} muse_done_guards_t;

static inline bool muse_done_blocked(const muse_done_guards_t *g)
{
    return g->in_call || g->recording || g->locked || g->asleep || g->screen_ineligible;
}

typedef enum { MUSE_DONE_NONE, MUSE_DONE_SHOW, MUSE_DONE_HIDE } muse_done_action_t;

/* One showing card and at most one waiting (newer replaces). Times are ms on any
 * wrapping uint32 clock. */
typedef struct {
    bool showing;
    uint32_t shown_at;
    bool pending;
    uint32_t pending_at;
    muse_done_card_t next;
} muse_done_ctl_t;

/* A card arrived. It waits for the next tick, which shows it at once when
 * eligible, so a newer card replaces a showing one and restarts its timer. */
static inline void muse_done_receive(muse_done_ctl_t *c, const muse_done_card_t *card, uint32_t now)
{
    c->next = *card;
    c->pending = true;
    c->pending_at = now;
}

/* Tap: the overlay goes, and the screen under it is the previous one. */
static inline void muse_done_dismiss(muse_done_ctl_t *c) { c->showing = false; }

static inline void muse_done_forget(muse_done_ctl_t *c)
{
    c->showing = false;
    c->pending = false;
}

/* SHOW: draw c->next now (caller copies it). HIDE: take the overlay down. */
static inline muse_done_action_t muse_done_tick(muse_done_ctl_t *c, const muse_done_guards_t *g, uint32_t now)
{
    bool blocked = muse_done_blocked(g);
    if (c->pending && (uint32_t)(now - c->pending_at) > MUSE_DONE_CARD_QUEUE_MS) c->pending = false;
    if (blocked) {
        if (c->showing) {
            c->showing = false;   /* a call, recording, lock or sleep started under it: never over them */
            return MUSE_DONE_HIDE;
        }
        return MUSE_DONE_NONE;
    }
    if (c->pending) {
        c->pending = false;
        c->showing = true;
        c->shown_at = now;
        return MUSE_DONE_SHOW;
    }
    if (c->showing && (uint32_t)(now - c->shown_at) >= MUSE_DONE_CARD_SHOW_MS) {
        c->showing = false;
        return MUSE_DONE_HIDE;
    }
    return MUSE_DONE_NONE;
}

/* Which sound note (0 or 1) is due since the card showed, or -1. Notes play in
 * order, one tick each; next is the count already played. Silent when muted. */
static inline int muse_done_note_due(muse_done_type_t t, int played, uint32_t since_show_ms, bool muted)
{
    if (muted || played < 0 || played > 1) return -1;
    const muse_done_note_t *n = MUSE_DONE_STYLE[t].note;
    if (!n[played].ms) return -1;
    uint32_t at = played ? n[0].ms : 0;
    return since_show_ms >= at ? played : -1;
}

#ifdef __cplusplus
}
#endif
