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

#define TR_GAMEPAD_MAX 4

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
tr_gamepads_t *tr_gamepads_create(void);
/* Creates the virtual pad on first use. Returns false if uinput failed. */
bool tr_gamepads_update(tr_gamepads_t *g, unsigned index, const tr_gamepad_state_t *st);
void tr_gamepads_remove(tr_gamepads_t *g, unsigned index);
void tr_gamepads_destroy(tr_gamepads_t *g);
