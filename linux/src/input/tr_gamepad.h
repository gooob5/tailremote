#pragma once

/*
 * Viewer gamepads as virtual Xbox 360 controllers through /dev/uinput, so
 * Steam, SDL and other games map them without setup. No root: /dev/uinput
 * must already be writable by the user (Steam's udev rules, package
 * steam-devices, grant this to the logged-in user).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TR_GAMEPAD_MAX 4     /* a viewer's controllers */
#define TR_GAMEPAD_EXTRA 4   /* one more here: the second person of tr_padmix */
#define TR_GAMEPAD_PADS 5

/* W3C "standard" gamepad layout, as the browser reports it. */
enum {
    TR_GP_A = 0, TR_GP_B, TR_GP_X, TR_GP_Y, TR_GP_LB, TR_GP_RB, TR_GP_LT, TR_GP_RT,
    TR_GP_BACK, TR_GP_START, TR_GP_LS, TR_GP_RS, TR_GP_UP, TR_GP_DOWN, TR_GP_LEFT,
    TR_GP_RIGHT, TR_GP_GUIDE, TR_GP_NUM_BUTTONS
};

typedef struct {
    uint32_t buttons;  /* bit i = standard button i pressed */
    int16_t  axes[4];  /* LX, LY, RX, RY; -32767..32767, up/left negative */
    uint8_t  lt, rt;   /* analog triggers 0..255 */
} tr_gamepad_state_t;

typedef struct {
    uint16_t type, code;
    int32_t  value;
} tr_gamepad_event_t;

/* Pure: the evdev events that take a pad from prev to cur (EV_SYN not
 * included). Returns the count written (at most max). */
int tr_gamepad_diff(const tr_gamepad_state_t *prev, const tr_gamepad_state_t *cur,
                    tr_gamepad_event_t *out, int max);

/* Parse the viewer's binary frame (opcode 0x42, 16 bytes). */
bool tr_gamepad_parse_frame(const uint8_t *data, size_t len, unsigned *index, tr_gamepad_state_t *st);

bool tr_gamepad_available(void);

typedef struct tr_gamepads tr_gamepads_t;
/* A game's rumble for a pad: motor strengths 0..65535 for ms (both 0 = stop). Sent again
 * about once a second while it lasts, so a lost message can't leave a controller rumbling.
 * Runs on the pads' own thread. */
typedef void (*tr_gamepad_rumble_fn)(void *ctx, unsigned index, uint16_t strong, uint16_t weak, unsigned ms);
tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn fn, void *ctx);
/* Creates the virtual pad on first use. Returns false if uinput failed. */
bool tr_gamepads_update(tr_gamepads_t *g, unsigned index, const tr_gamepad_state_t *st);
void tr_gamepads_remove(tr_gamepads_t *g, unsigned index);
/* No more calls of the rumble function; returns after a running one. */
void tr_gamepads_quiet(tr_gamepads_t *g);
void tr_gamepads_destroy(tr_gamepads_t *g);

/* A pad made just now: games need a moment to open it, and the press that made it would be
 * over by then. So its first press waits, and lasts long enough to be seen. */
#define TR_PAD_OPEN_MS  500
#define TR_PAD_PRESS_MS 80
typedef struct {
    uint64_t until;  /* 0 = nothing waits */
    bool pressed;    /* `press` is still to be sent */
    bool sent;       /* it has been */
    tr_gamepad_state_t press, now;
} tr_new_pad_t;
void tr_new_pad_start(tr_new_pad_t *w, uint64_t now_ms);
/* Pure: true when st is kept for tr_new_pad_step, false when it can go out at once. */
bool tr_new_pad_put(tr_new_pad_t *w, const tr_gamepad_state_t *st);
/* Pure: true when *out has to be sent now. */
bool tr_new_pad_step(tr_new_pad_t *w, uint64_t now_ms, tr_gamepad_state_t *out);

/* Rumble effects of one pad, as the game uploads and plays them. */
#define TR_GAMEPAD_EFFECTS 16
typedef struct {
    struct { uint16_t strong, weak, length, delay; bool playing; uint64_t start, end; } fx[TR_GAMEPAD_EFFECTS];
    uint16_t gain; /* 0..65535 */
    uint16_t strong, weak;
    uint64_t sent;
} tr_rumble_t;
void tr_rumble_init(tr_rumble_t *r);
void tr_rumble_play(tr_rumble_t *r, unsigned id, int times, uint64_t now_ms);
/* Pure: true when the viewer has to be told (a change, or the reminder); ms = how long to rumble. */
bool tr_rumble_step(tr_rumble_t *r, uint64_t now_ms, uint16_t *strong, uint16_t *weak, unsigned *ms);
