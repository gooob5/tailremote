#ifndef TR_PACE_H
#define TR_PACE_H
#include <stdbool.h>
#include <stdint.h>

/* When the next picture may be sent, so that the stream averages the target rate and no more: a viewer
 * whose screen runs at that rate has to throw every extra picture away, which shows as a stutter.
 * A source at the same rate with uneven timing (a 60 fps game on a 240 Hz screen) passes undelayed. */
typedef struct {
    int64_t interval; /* us, 0: no limit */
    int64_t due;      /* a new picture may go from here on */
    int64_t last;     /* when the last one went, 0: none yet */
    bool    repeated; /* the last one was the same picture again */
} tr_pace_t;

static inline void tr_pace_init(tr_pace_t *p, int fps) {
    p->interval = fps > 0 ? 1000000 / fps : 0;
    p->due = p->last = 0;
    p->repeated = false;
}

/* us until a waiting picture may go, 0: now. */
static inline int64_t tr_pace_wait(const tr_pace_t *p, int64_t now) {
    return p->interval && p->last && p->due > now ? p->due - now : 0;
}

/* us until the last picture is sent again when no new one comes. The first repeat leaves room for a
 * picture that is only a little late; a still screen then keeps the full rate. */
static inline int64_t tr_pace_repeat(const tr_pace_t *p, int64_t now) {
    int64_t at = p->last + p->interval + (p->repeated ? 0 : p->interval * 2 / 5);
    return at > now ? at - now : 0;
}

static inline void tr_pace_sent(tr_pace_t *p, int64_t now, bool repeat) {
    int64_t from = now - p->interval * 3 / 10; /* how early the next may come after a late one */
    p->due = (p->last && p->due > from ? p->due : from) + p->interval;
    p->last = now;
    p->repeated = repeat;
}
#endif
