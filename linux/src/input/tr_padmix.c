#include "input/tr_padmix.h"

#include <stdlib.h>

#define TOGETHER_MS 250 /* both held this long: two people */
#define QUIET_MS    250 /* the other one untouched this long: take over */
#define STALE_MS    200 /* no input at all (a used controller repeats itself): whatever it held does not count */
#define JOINED_MS   10000 /* two people this soon after a take-over: that was the second one joining */
#define STICK       16000
#define TRIGGER     60

tr_pad_route_t tr_padmix_input(tr_padmix_t *m, int who, bool active, uint64_t now, bool *changed) {
    const int other = !who, holder0 = m->holder;
    const bool two0 = m->two;
    if (!m->here[who]) {
        m->here[who] = true;
        if (!m->here[other]) m->holder = who;
    }
    m->active[who] = active;
    m->seen[who] = now;
    if (active) m->used[who] = now;
    const bool other_on = m->here[other] && m->active[other] && now - m->seen[other] < STALE_MS;

    if (m->mode == TR_PADS_ONE) m->two = false;
    else if (m->mode == TR_PADS_TWO) m->two = m->here[0] && m->here[1];
    else if (!m->two) {
        if (!active || !other_on) {
            /* Only the one whose control was let go can end it; the other's report says nothing new. */
            m->both_since = 0;
        } else if (!m->both_since) {
            m->both_since = now ? now : 1;
        } else if (now - m->both_since >= TOGETHER_MS) {
            m->two = true;
            /* Whoever was playing already stays the first player. */
            if (m->taken && now - m->taken < JOINED_MS) m->holder = !m->holder;
        }
    }
    if (!m->two && m->holder != who && active && !other_on &&
        (!m->used[other] || now - m->used[other] >= QUIET_MS)) {
        m->holder = who;
        m->taken = m->used[other] ? now : 0;
    }
    if (changed) *changed = m->holder != holder0 || m->two != two0;
    if (m->holder == who) return TR_PAD_FIRST;
    return m->two ? TR_PAD_OWN : TR_PAD_DROP;
}

bool tr_padmix_mode(tr_padmix_t *m, int mode) {
    if (m->mode == mode) return false;
    const bool changed = m->two;
    m->mode = mode;
    m->two = false;
    m->both_since = m->taken = 0;
    return changed;
}

bool tr_padmix_gone(tr_padmix_t *m, int who) {
    if (!m->here[who]) return false;
    const bool changed = m->two || m->holder == who;
    m->here[who] = m->active[who] = false;
    m->used[who] = m->seen[who] = m->both_since = m->taken = 0;
    m->two = false;
    m->holder = !who;
    return changed;
}

bool tr_padmix_gamepad_active(const tr_gamepad_state_t *st) {
    if (st->buttons || st->lt > TRIGGER || st->rt > TRIGGER) return true;
    for (int i = 0; i < 4; i++)
        if (abs(st->axes[i]) > STICK) return true;
    return false;
}

bool tr_padmix_deck_active(const uint8_t r[64]) {
    /* Buttons, back buttons and trackpads; not the sticks' touch sensors (byte 13, top bits). */
    if (r[8] | r[9] | r[10] | r[11] | (r[13] & 0x3f) | r[14]) return true;
    for (int o = 44; o < 56; o += 2) {
        const int v = (int16_t)(r[o] | r[o + 1] << 8);
        if (abs(v) > STICK) return true;
    }
    return false;
}
