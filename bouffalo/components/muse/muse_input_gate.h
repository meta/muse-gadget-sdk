#pragma once
#include <stdbool.h>
#include <stdint.h>
/* The caller supplies the union of physical and software presses. A stable
 * release is mandatory after startup, pairing or cancellation. */
typedef struct {
    bool candidate, down, ready;
    uint32_t epoch;
    int64_t changed;
} muse_input_gate_t;
enum { MUSE_KEY_NONE, MUSE_KEY_DOWN, MUSE_KEY_UP, MUSE_KEY_CANCEL };
static inline int muse_input_gate_step(muse_input_gate_t *g, bool raw, bool blocked, uint32_t epoch,
                                       int64_t now)
{
    if (blocked || epoch != g->epoch) {
        bool was_down = g->down;
        g->epoch = epoch;
        g->down = false;
        g->ready = false;
        g->candidate = raw;
        g->changed = now;
        return was_down ? MUSE_KEY_CANCEL : MUSE_KEY_NONE;
    }
    if (raw != g->candidate) {
        g->candidate = raw;
        g->changed = now;
    }
    if (now - g->changed < 40000)
        return MUSE_KEY_NONE;
    if (!raw) {
        g->ready = true;
        if (g->down) {
            g->down = false;
            return MUSE_KEY_UP;
        }
    } else if (g->ready && !g->down) {
        g->down = true;
        return MUSE_KEY_DOWN;
    }
    return MUSE_KEY_NONE;
}
