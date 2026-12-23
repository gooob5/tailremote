#include "input/tr_gamepad.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

void tr_new_pad_start(tr_new_pad_t *w, uint64_t now) {
    memset(w, 0, sizeof(*w));
    w->until = now + TR_PAD_OPEN_MS;
}

bool tr_new_pad_put(tr_new_pad_t *w, const tr_gamepad_state_t *st) {
    if (!w->until) return false;
    if (st->buttons && !w->sent) {  /* later ones just go on: quick taps must not add up to a held button */
        w->press = *st;
        w->pressed = true;
    }
    w->now = *st;
    return true;
}

bool tr_new_pad_step(tr_new_pad_t *w, uint64_t now, tr_gamepad_state_t *out) {
    if (!w->until || now < w->until) return false;
    *out = w->pressed ? w->press : w->now;
    w->until = w->pressed ? now + TR_PAD_PRESS_MS : 0;
    w->sent = true;
    w->pressed = false;
    return true;
}

#define RUMBLE_AGAIN_MS 1000
#define RUMBLE_MAX_MS   2000

void tr_rumble_init(tr_rumble_t *r) {
    memset(r, 0, sizeof(*r));
    r->gain = 0xffff;
}

void tr_rumble_play(tr_rumble_t *r, unsigned id, int times, uint64_t now) {
    if (id >= TR_GAMEPAD_EFFECTS) return;
    r->fx[id].playing = times > 0;
    r->fx[id].start = now + r->fx[id].delay;
    /* Length 0: until it's stopped. */
    r->fx[id].end = r->fx[id].length ? now + (uint64_t)(r->fx[id].delay + r->fx[id].length) * (unsigned)(times > 0 ? times : 0) : UINT64_MAX;
}

bool tr_rumble_step(tr_rumble_t *r, uint64_t now, uint16_t *strong, uint16_t *weak, unsigned *ms) {
    uint32_t st = 0, wk = 0;
    uint64_t end = 0;
    for (int i = 0; i < TR_GAMEPAD_EFFECTS; i++) {
        if (r->fx[i].playing && now >= r->fx[i].end) r->fx[i].playing = false;
        if (!r->fx[i].playing || now < r->fx[i].start) continue;
        if (r->fx[i].strong > st) st = r->fx[i].strong;
        if (r->fx[i].weak > wk) wk = r->fx[i].weak;
        if (r->fx[i].end > end) end = r->fx[i].end;
    }
    st = st * r->gain / 0xffff;
    wk = wk * r->gain / 0xffff;
    const bool change = st != r->strong || wk != r->weak;
    if (!change && (!(st | wk) || now - r->sent < RUMBLE_AGAIN_MS)) return false;
    r->strong = (uint16_t)st;
    r->weak = (uint16_t)wk;
    r->sent = now;
    *strong = r->strong;
    *weak = r->weak;
    *ms = !(st | wk) ? 0 : end - now > RUMBLE_MAX_MS ? RUMBLE_MAX_MS : (unsigned)(end - now);
    return true;
}

#ifdef TR_HAVE_UINPUT

bool tr_gamepad_available(void) { return access("/dev/uinput", W_OK) == 0; }

struct tr_gamepads {
    pthread_mutex_t mu;
    int fd[TR_GAMEPAD_PADS];
    tr_gamepad_state_t last[TR_GAMEPAD_PADS];
    tr_new_pad_t fresh[TR_GAMEPAD_PADS];
    tr_rumble_t rumble[TR_GAMEPAD_PADS];
    pthread_mutex_t fn_mu; /* fn, and held while it runs; never together with mu */
    tr_gamepad_rumble_fn fn;
    void *ctx;
    pthread_t thread;
    atomic_bool stop;
};

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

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
    int fd = open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0 &&
              ioctl(fd, UI_SET_EVBIT, EV_SYN) == 0 &&
              ioctl(fd, UI_SET_EVBIT, EV_FF) == 0 && ioctl(fd, UI_SET_FFBIT, FF_RUMBLE) == 0 &&
              ioctl(fd, UI_SET_FFBIT, FF_GAIN) == 0;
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
        us.ff_effects_max = TR_GAMEPAD_EFFECTS;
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

/* A game's force feedback requests for pad i (g->mu held). The game waits in its
 * upload call until this answers. */
static void ff_events(tr_gamepads_t *g, int i) {
    struct input_event ev;
    tr_rumble_t *r = &g->rumble[i];
    while (g->fd[i] >= 0 && read(g->fd[i], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_UINPUT && ev.code == UI_FF_UPLOAD) {
            struct uinput_ff_upload up;
            memset(&up, 0, sizeof(up));
            up.request_id = (uint32_t)ev.value;
            if (ioctl(g->fd[i], UI_BEGIN_FF_UPLOAD, &up) != 0) continue;
            const int id = up.effect.id;
            if (up.effect.type == FF_RUMBLE && id >= 0 && id < TR_GAMEPAD_EFFECTS) {
                r->fx[id].strong = up.effect.u.rumble.strong_magnitude;
                r->fx[id].weak = up.effect.u.rumble.weak_magnitude;
                r->fx[id].length = up.effect.replay.length;
                r->fx[id].delay = up.effect.replay.delay;
                up.retval = 0;
            } else {
                up.retval = -EINVAL;
            }
            ioctl(g->fd[i], UI_END_FF_UPLOAD, &up);
        } else if (ev.type == EV_UINPUT && ev.code == UI_FF_ERASE) {
            struct uinput_ff_erase er;
            memset(&er, 0, sizeof(er));
            er.request_id = (uint32_t)ev.value;
            if (ioctl(g->fd[i], UI_BEGIN_FF_ERASE, &er) != 0) continue;
            if (er.effect_id < TR_GAMEPAD_EFFECTS) memset(&r->fx[er.effect_id], 0, sizeof(r->fx[0]));
            er.retval = 0;
            ioctl(g->fd[i], UI_END_FF_ERASE, &er);
        } else if (ev.type == EV_FF && ev.code == FF_GAIN) {
            r->gain = (uint16_t)ev.value;
        } else if (ev.type == EV_FF) {
            tr_rumble_play(r, ev.code, ev.value, now_ms());
        }
    }
}

/* g->mu held */
static void send_state(tr_gamepads_t *g, unsigned i, const tr_gamepad_state_t *st) {
    tr_gamepad_event_t ev[24];
    int n = tr_gamepad_diff(&g->last[i], st, ev, 24);
    if (n > 0) write_events(g->fd[i], ev, n);
    g->last[i] = *st;
}

static void *rumble_thread(void *arg) {
    tr_gamepads_t *g = arg;
    while (!atomic_load(&g->stop)) {
        struct pollfd p[TR_GAMEPAD_PADS];
        bool on = false;
        pthread_mutex_lock(&g->mu);
        for (int i = 0; i < TR_GAMEPAD_PADS; i++) {
            p[i] = (struct pollfd){ .fd = g->fd[i], .events = POLLIN };
            for (int k = 0; k < TR_GAMEPAD_EFFECTS; k++) on = on || g->rumble[i].fx[k].playing;
        }
        pthread_mutex_unlock(&g->mu);
        /* A pad made meanwhile is looked at in the next round; a rumble ends on time. */
        poll(p, TR_GAMEPAD_PADS, on ? 10 : 50);
        for (int i = 0; i < TR_GAMEPAD_PADS; i++) {
            uint16_t strong, weak;
            unsigned ms;
            pthread_mutex_lock(&g->mu);
            ff_events(g, i);
            tr_gamepad_state_t st;
            if (g->fd[i] >= 0 && tr_new_pad_step(&g->fresh[i], now_ms(), &st)) send_state(g, (unsigned)i, &st);
            const bool tell = tr_rumble_step(&g->rumble[i], now_ms(), &strong, &weak, &ms);
            pthread_mutex_unlock(&g->mu);
            if (!tell) continue;
            pthread_mutex_lock(&g->fn_mu);
            if (g->fn) g->fn(g->ctx, (unsigned)i, strong, weak, ms);
            pthread_mutex_unlock(&g->fn_mu);
        }
    }
    return NULL;
}

tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn fn, void *ctx) {
    tr_gamepads_t *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    pthread_mutex_init(&g->mu, NULL);
    pthread_mutex_init(&g->fn_mu, NULL);
    for (int i = 0; i < TR_GAMEPAD_PADS; i++) {
        g->fd[i] = -1;
        tr_rumble_init(&g->rumble[i]);
    }
    g->fn = fn;
    g->ctx = ctx;
    /* Also without fn: a game waits in its upload call for the answer. */
    if (pthread_create(&g->thread, NULL, rumble_thread, g) != 0) {
        pthread_mutex_destroy(&g->mu);
        pthread_mutex_destroy(&g->fn_mu);
        free(g);
        return NULL;
    }
    return g;
}

bool tr_gamepads_update(tr_gamepads_t *g, unsigned index, const tr_gamepad_state_t *st) {
    if (!g || index >= TR_GAMEPAD_PADS || !st) return false;
    pthread_mutex_lock(&g->mu);
    if (g->fd[index] < 0) {
        g->fd[index] = open_pad(index);
        memset(&g->last[index], 0, sizeof(g->last[index]));
        tr_new_pad_start(&g->fresh[index], now_ms());
    }
    bool ok = g->fd[index] >= 0;
    if (ok && !tr_new_pad_put(&g->fresh[index], st)) send_state(g, index, st);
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
    for (int k = 0; k < TR_GAMEPAD_EFFECTS; k++) g->rumble[i].fx[k].playing = false; /* the thread says stop */
}

void tr_gamepads_remove(tr_gamepads_t *g, unsigned index) {
    if (!g || index >= TR_GAMEPAD_PADS) return;
    pthread_mutex_lock(&g->mu);
    close_pad_locked(g, index);
    pthread_mutex_unlock(&g->mu);
}

void tr_gamepads_quiet(tr_gamepads_t *g) {
    if (!g) return;
    pthread_mutex_lock(&g->fn_mu);
    g->fn = NULL;
    pthread_mutex_unlock(&g->fn_mu);
}

void tr_gamepads_destroy(tr_gamepads_t *g) {
    if (!g) return;
    atomic_store(&g->stop, true);
    pthread_join(g->thread, NULL);
    pthread_mutex_lock(&g->mu);
    for (unsigned i = 0; i < TR_GAMEPAD_PADS; i++) close_pad_locked(g, i);
    pthread_mutex_unlock(&g->mu);
    pthread_mutex_destroy(&g->mu);
    pthread_mutex_destroy(&g->fn_mu);
    free(g);
}

#else

bool tr_gamepad_available(void) { return false; }
tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn fn, void *ctx) { (void)fn; (void)ctx; return NULL; }
bool tr_gamepads_update(tr_gamepads_t *g, unsigned i, const tr_gamepad_state_t *s) { (void)g; (void)i; (void)s; return false; }
void tr_gamepads_remove(tr_gamepads_t *g, unsigned i) { (void)g; (void)i; }
void tr_gamepads_quiet(tr_gamepads_t *g) { (void)g; }
void tr_gamepads_destroy(tr_gamepads_t *g) { (void)g; }

#endif
