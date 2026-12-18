#include "input/tr_gamepad.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#define TR_HAVE_UINPUT 1
#else
#define EV_KEY 0x01
#define EV_ABS 0x03
#endif

#ifndef BTN_SOUTH
#define BTN_SOUTH  0x130
#define BTN_EAST   0x131
#define BTN_NORTH  0x133
#define BTN_WEST   0x134
#define BTN_TL     0x136
#define BTN_TR     0x137
#define BTN_SELECT 0x13a
#define BTN_START  0x13b
#define BTN_MODE   0x13c
#define BTN_THUMBL 0x13d
#define BTN_THUMBR 0x13e
#define ABS_X      0x00
#define ABS_Y      0x01
#define ABS_Z      0x02
#define ABS_RX     0x03
#define ABS_RY     0x04
#define ABS_RZ     0x05
#define ABS_HAT0X  0x10
#define ABS_HAT0Y  0x11
#endif

/* Button codes as the Linux xpad driver reports an Xbox 360 pad (X is
 * BTN_NORTH, Y is BTN_WEST there). Triggers and the D-pad are axes. */
static const struct { int bit; uint16_t code; } k_buttons[] = {
    { TR_GP_A, BTN_SOUTH },  { TR_GP_B, BTN_EAST },     { TR_GP_X, BTN_NORTH },
    { TR_GP_Y, BTN_WEST },   { TR_GP_LB, BTN_TL },      { TR_GP_RB, BTN_TR },
    { TR_GP_BACK, BTN_SELECT }, { TR_GP_START, BTN_START }, { TR_GP_GUIDE, BTN_MODE },
    { TR_GP_LS, BTN_THUMBL }, { TR_GP_RS, BTN_THUMBR },
};
static const uint16_t k_stick_codes[4] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };

static int hat(uint32_t buttons, int neg_bit, int pos_bit) {
    int v = 0;
    if (buttons & (1u << neg_bit)) v -= 1;
    if (buttons & (1u << pos_bit)) v += 1;
    return v;
}

int tr_gamepad_diff(const tr_gamepad_state_t *prev, const tr_gamepad_state_t *cur,
                    tr_gamepad_event_t *out, int max) {
    int n = 0;
#define EMIT(t, c, v) do { if (n < max) { out[n].type = (t); out[n].code = (c); out[n].value = (v); n++; } } while (0)
    for (size_t i = 0; i < sizeof(k_buttons) / sizeof(k_buttons[0]); i++) {
        uint32_t bit = 1u << k_buttons[i].bit;
        if ((prev->buttons ^ cur->buttons) & bit) EMIT(EV_KEY, k_buttons[i].code, (cur->buttons & bit) ? 1 : 0);
    }
    for (int i = 0; i < 4; i++) {
        if (prev->axes[i] != cur->axes[i]) EMIT(EV_ABS, k_stick_codes[i], cur->axes[i]);
    }
    if (prev->lt != cur->lt) EMIT(EV_ABS, ABS_Z, cur->lt);
    if (prev->rt != cur->rt) EMIT(EV_ABS, ABS_RZ, cur->rt);
    int hx0 = hat(prev->buttons, TR_GP_LEFT, TR_GP_RIGHT), hx1 = hat(cur->buttons, TR_GP_LEFT, TR_GP_RIGHT);
    int hy0 = hat(prev->buttons, TR_GP_UP, TR_GP_DOWN), hy1 = hat(cur->buttons, TR_GP_UP, TR_GP_DOWN);
    if (hx0 != hx1) EMIT(EV_ABS, ABS_HAT0X, hx1);
    if (hy0 != hy1) EMIT(EV_ABS, ABS_HAT0Y, hy1);
#undef EMIT
    return n;
}

static int16_t rd16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

bool tr_gamepad_parse_frame(const uint8_t *d, size_t len, unsigned *index, tr_gamepad_state_t *st) {
    /* [0]=0x42 [1]=index [2..5]=u32 buttons [6..13]=4 x i16 axes [14]=lt [15]=rt */
    if (!d || len != 16 || d[0] != 0x42 || d[1] >= TR_GAMEPAD_MAX) return false;
    *index = d[1];
    st->buttons = ((uint32_t)d[2] | ((uint32_t)d[3] << 8) | ((uint32_t)d[4] << 16) | ((uint32_t)d[5] << 24)) &
                  ((1u << TR_GP_NUM_BUTTONS) - 1);
    for (int i = 0; i < 4; i++) {
        int16_t v = rd16(d + 6 + 2 * i);
        st->axes[i] = v < -32767 ? -32767 : v;
    }
    st->lt = d[14];
    st->rt = d[15];
    return true;
}

#ifdef TR_HAVE_UINPUT

bool tr_gamepad_available(void) { return access("/dev/uinput", W_OK) == 0; }

struct tr_gamepads {
    pthread_mutex_t mu;
    int fd[TR_GAMEPAD_MAX];
    tr_gamepad_state_t last[TR_GAMEPAD_MAX];
};

static int abs_setup(int fd, uint16_t code, int32_t min, int32_t max, int32_t fuzz, int32_t flat) {
    struct uinput_abs_setup a;
    memset(&a, 0, sizeof(a));
    a.code = code;
    a.absinfo.minimum = min;
    a.absinfo.maximum = max;
    a.absinfo.fuzz = fuzz;
    a.absinfo.flat = flat;
    return ioctl(fd, UI_ABS_SETUP, &a);
}

static int open_pad(unsigned index) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0 &&
              ioctl(fd, UI_SET_EVBIT, EV_SYN) == 0;
    for (size_t i = 0; ok && i < sizeof(k_buttons) / sizeof(k_buttons[0]); i++) {
        ok = ioctl(fd, UI_SET_KEYBIT, k_buttons[i].code) == 0;
    }
    static const uint16_t axes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y };
    for (size_t i = 0; ok && i < sizeof(axes) / sizeof(axes[0]); i++) ok = ioctl(fd, UI_SET_ABSBIT, axes[i]) == 0;
    /* Same ranges as xpad: sticks 16-bit, triggers 8-bit, hat -1..1. */
    for (int i = 0; ok && i < 4; i++) ok = abs_setup(fd, k_stick_codes[i], -32768, 32767, 16, 128) == 0;
    if (ok) ok = abs_setup(fd, ABS_Z, 0, 255, 0, 0) == 0 && abs_setup(fd, ABS_RZ, 0, 255, 0, 0) == 0;
    if (ok) ok = abs_setup(fd, ABS_HAT0X, -1, 1, 0, 0) == 0 && abs_setup(fd, ABS_HAT0Y, -1, 1, 0, 0) == 0;
    if (ok) {
        struct uinput_setup us;
        memset(&us, 0, sizeof(us));
        us.id.bustype = BUS_USB;
        us.id.vendor = 0x045e;  /* Microsoft */
        us.id.product = 0x028e; /* Xbox 360 Controller */
        us.id.version = 0x0114;
        snprintf(us.name, sizeof(us.name), "TailRemote Gamepad %u (Xbox 360)", index + 1);
        ok = ioctl(fd, UI_DEV_SETUP, &us) == 0 && ioctl(fd, UI_DEV_CREATE) == 0;
    }
    if (!ok) {
        fprintf(stderr, "[tailremote] gamepad: uinput setup failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void write_events(int fd, const tr_gamepad_event_t *ev, int n) {
    struct input_event buf[24];
    int k = 0;
    for (int i = 0; i < n && k < 23; i++) {
        memset(&buf[k], 0, sizeof(buf[k]));
        buf[k].type = ev[i].type;
        buf[k].code = ev[i].code;
        buf[k].value = ev[i].value;
        k++;
    }
    memset(&buf[k], 0, sizeof(buf[k]));
    buf[k].type = EV_SYN;
    buf[k].code = SYN_REPORT;
    k++;
    ssize_t w = write(fd, buf, sizeof(buf[0]) * (size_t)k);
    (void)w;
}

tr_gamepads_t *tr_gamepads_create(void) {
    tr_gamepads_t *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    pthread_mutex_init(&g->mu, NULL);
    for (int i = 0; i < TR_GAMEPAD_MAX; i++) g->fd[i] = -1;
    return g;
}

bool tr_gamepads_update(tr_gamepads_t *g, unsigned index, const tr_gamepad_state_t *st) {
    if (!g || index >= TR_GAMEPAD_MAX || !st) return false;
    pthread_mutex_lock(&g->mu);
    if (g->fd[index] < 0) {
        g->fd[index] = open_pad(index);
        memset(&g->last[index], 0, sizeof(g->last[index]));
    }
    bool ok = g->fd[index] >= 0;
    if (ok) {
        tr_gamepad_event_t ev[24];
        int n = tr_gamepad_diff(&g->last[index], st, ev, 24);
        if (n > 0) write_events(g->fd[index], ev, n);
        g->last[index] = *st;
    }
    pthread_mutex_unlock(&g->mu);
    return ok;
}

static void close_pad_locked(tr_gamepads_t *g, unsigned i) {
    if (g->fd[i] < 0) return;
    /* Release everything first so nothing stays held in the game. */
    tr_gamepad_state_t zero;
    memset(&zero, 0, sizeof(zero));
    tr_gamepad_event_t ev[24];
    int n = tr_gamepad_diff(&g->last[i], &zero, ev, 24);
    if (n > 0) write_events(g->fd[i], ev, n);
    ioctl(g->fd[i], UI_DEV_DESTROY);
    close(g->fd[i]);
    g->fd[i] = -1;
}

void tr_gamepads_remove(tr_gamepads_t *g, unsigned index) {
    if (!g || index >= TR_GAMEPAD_MAX) return;
    pthread_mutex_lock(&g->mu);
    close_pad_locked(g, index);
    pthread_mutex_unlock(&g->mu);
}

void tr_gamepads_destroy(tr_gamepads_t *g) {
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    for (unsigned i = 0; i < TR_GAMEPAD_MAX; i++) close_pad_locked(g, i);
    pthread_mutex_unlock(&g->mu);
    pthread_mutex_destroy(&g->mu);
    free(g);
}

#else

bool tr_gamepad_available(void) { return false; }
tr_gamepads_t *tr_gamepads_create(void) { return NULL; }
bool tr_gamepads_update(tr_gamepads_t *g, unsigned i, const tr_gamepad_state_t *s) { (void)g; (void)i; (void)s; return false; }
void tr_gamepads_remove(tr_gamepads_t *g, unsigned i) { (void)g; (void)i; }
void tr_gamepads_destroy(tr_gamepads_t *g) { (void)g; }

#endif
