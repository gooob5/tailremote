#pragma once

/*
 * Two controllers, one player? A viewer can have controls of its own (a Steam
 * Deck) and another controller connected to it. Games often read only the
 * first controller, so whichever of the two is in use drives that one, without
 * a setting and without unplugging anything in the middle of a game. Both in
 * use at the same moment means two people: from then on the one who joined has
 * a controller of their own.
 */

#include <stdbool.h>
#include <stdint.h>
#include "input/tr_gamepad.h"

enum { TR_PAD_DECK = 0, TR_PAD_EXT = 1 };                                    /* who */
enum { TR_PADS_AUTO = 0, TR_PADS_ONE, TR_PADS_TWO };                         /* the viewer's choice */
typedef enum { TR_PAD_DROP = 0, TR_PAD_FIRST, TR_PAD_OWN } tr_pad_route_t;   /* where its input goes */

typedef struct {
    int      mode;       /* TR_PADS_* */
    int      holder;     /* who drives the first controller */
    bool     two;        /* two people: the other one has its own */
    bool     here[2];
    bool     active[2];
    uint64_t seen[2];    /* last input, ms */
    uint64_t used[2];    /* last time in use, ms */
    uint64_t taken;      /* when the holder took over from the other one, 0 = it didn't */
    uint64_t both_since; /* both in use since, 0 = not */
} tr_padmix_t;

/* Input from one of the two; active: a control is held. *changed: the holder or
 * `two` is not what it was (the caller lets go of what the other one held). */
tr_pad_route_t tr_padmix_input(tr_padmix_t *m, int who, bool active, uint64_t now_ms, bool *changed);
/* The viewer's choice changed: two people are worked out afresh. True when something changed. */
bool tr_padmix_mode(tr_padmix_t *m, int mode);
/* That controller is gone; the other one drives the first controller. True when something changed. */
bool tr_padmix_gone(tr_padmix_t *m, int who);

/* Is any control held (a resting or drifting stick doesn't count)? */
bool tr_padmix_gamepad_active(const tr_gamepad_state_t *st);
bool tr_padmix_deck_active(const uint8_t report[64]);
