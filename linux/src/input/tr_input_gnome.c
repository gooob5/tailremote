#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "input/tr_input_gnome.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tr_input.h"
#include "input/tr_input_alt.h"
#include "tr_desktop.h"

#ifndef TAILREMOTE_HAS_GNOME

const tr_input_alt_ops_t *tr_input_gnome_ops(void) { return NULL; }

#else

#include "gnome/tr_mutter.h"

uint32_t tr_input_dom_code_to_evdev(const char *code);

enum {
    K_LEFTCTRL = 29, K_LEFTSHIFT = 42, K_RIGHTSHIFT = 54, K_LEFTALT = 56,
    K_RIGHTCTRL = 97, K_RIGHTALT = 100, K_LEFTMETA = 125, K_RIGHTMETA = 126,
};

static int dbg_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("TAILREMOTE_DEBUG_INPUT");
        v = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return v;
}
#define DBG(...) do { if (dbg_on()) fprintf(stderr, "[input/gnome] " __VA_ARGS__); } while (0)

struct tr_input_gnome {
    pthread_mutex_t mu;
    char     display_id[64];
    uint64_t pressed[4];     /* evdev keycodes 0..255 we hold down */
    uint64_t synth[4];       /* modifiers we pressed on the viewer's behalf */
    uint32_t held_buttons;
    tr_mutter_session_t *utility; /* input-only fallback when nothing is streaming */
};

static bool bit_get(const uint64_t b[4], uint32_t k) { return k < 256 && (b[k >> 6] >> (k & 63)) & 1u; }
static void bit_set(uint64_t b[4], uint32_t k, bool on) {
    if (k >= 256) return;
    if (on) b[k >> 6] |= 1ull << (k & 63);
    else b[k >> 6] &= ~(1ull << (k & 63));
}

static bool is_mod(uint32_t k) {
    return k == K_LEFTCTRL || k == K_RIGHTCTRL || k == K_LEFTSHIFT || k == K_RIGHTSHIFT ||
           k == K_LEFTALT || k == K_RIGHTALT || k == K_LEFTMETA || k == K_RIGHTMETA;
}

/* Session for the target display; falls back to any live one. New reference. */
static tr_mutter_session_t *session_for(tr_input_gnome_t *g) {
    tr_mutter_session_t *s = g->display_id[0] ? tr_mutter_registry_get(g->display_id) : NULL;
    if (!s) s = tr_mutter_registry_any();
    return s;
}

tr_input_gnome_t *tr_input_gnome_create(const char *display_id) {
    tr_input_gnome_t *g = (tr_input_gnome_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    pthread_mutex_init(&g->mu, NULL);
    if (display_id) snprintf(g->display_id, sizeof(g->display_id), "%s", display_id);
    return g;
}

void tr_input_gnome_set_output(tr_input_gnome_t *g, const char *display_id) {
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    snprintf(g->display_id, sizeof(g->display_id), "%s", display_id ? display_id : "");
    pthread_mutex_unlock(&g->mu);
}

void tr_input_gnome_mouse_move(tr_input_gnome_t *g, double nx, double ny) {
    if (!g) return;
    if (!isfinite(nx)) nx = 0;
    if (!isfinite(ny)) ny = 0;
    nx = nx < 0 ? 0 : nx > 1 ? 1 : nx;
    ny = ny < 0 ? 0 : ny > 1 ? 1 : ny;
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = session_for(g);
    pthread_mutex_unlock(&g->mu);
    if (!s) return;
    int w = 0, h = 0;
    tr_mutter_session_stream_size(s, &w, &h);
    if (w > 0 && h > 0) {
        /* Keep strictly inside the stream: Mutter ignores x == width. */
        double x = nx * (double)w, y = ny * (double)h;
        if (x > w - 0.5) x = w - 0.5;
        if (y > h - 0.5) y = h - 0.5;
        tr_mutter_pointer_abs(s, x, y);
        DBG("move %.1f,%.1f\n", x, y);
    }
    tr_mutter_session_unref(s);
}

void tr_input_gnome_mouse_button(tr_input_gnome_t *g, uint32_t idx, bool down) {
    if (!g) return;
    int32_t code = tr_mutter_button_code(idx);
    if (code < 0) return;
    pthread_mutex_lock(&g->mu);
    if (down) g->held_buttons |= 1u << idx;
    else g->held_buttons &= ~(1u << idx);
    tr_mutter_session_t *s = session_for(g);
    pthread_mutex_unlock(&g->mu);
    DBG("button %u %s session=%p\n", idx, down ? "down" : "up", (void *)s);
    if (!s) return;
    tr_mutter_pointer_button(s, code, down);
    tr_mutter_session_unref(s);
}

void tr_input_gnome_mouse_wheel(tr_input_gnome_t *g, double dx, double dy) {
    if (!g) return;
    if (!isfinite(dx)) dx = 0;
    if (!isfinite(dy)) dy = 0;
    if (dx == 0 && dy == 0) return;
    if (dx < -10000) dx = -10000;
    if (dx > 10000) dx = 10000;
    if (dy < -10000) dy = -10000;
    if (dy > 10000) dy = 10000;
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = session_for(g);
    pthread_mutex_unlock(&g->mu);
    if (!s) return;
    /* Same units as the wlroots path: wl_pointer axis "pixels"; Mutter's
     * native backend treats 10 units as one discrete wheel step. */
    tr_mutter_pointer_axis(s, dx, dy, TR_MUTTER_AXIS_SOURCE_CONTINUOUS);
    tr_mutter_session_unref(s);
}

static tr_mutter_session_t *kbd_session(tr_input_gnome_t *g) {
    tr_mutter_session_t *s = session_for(g);
    if (s) return s;
    /* No stream yet (e.g. keyboard before the first frame): keep a private
     * input session alive so keys are not lost. Mutter requires a stream for
     * absolute motion only. */
    if (!g->utility || tr_mutter_session_closed(g->utility)) {
        if (g->utility) tr_mutter_session_unref(g->utility);
        g->utility = tr_mutter_session_open_input_only();
    }
    if (g->utility) tr_mutter_session_ref(g->utility);
    return g->utility;
}

static void send_key(tr_input_gnome_t *g, tr_mutter_session_t *s, uint32_t k, bool down) {
    bit_set(g->pressed, k, down);
    tr_mutter_key_keycode(s, k, down);
}

void tr_input_gnome_key(tr_input_gnome_t *g, const char *dom_code, bool down, uint8_t mods) {
    if (!g || !dom_code) return;
    uint32_t k = tr_input_dom_code_to_evdev(dom_code);
    if (k == 0 || k >= 256) return;
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = kbd_session(g);
    DBG("key %s (%u) %s mods=%u session=%p\n", dom_code, k, down ? "down" : "up", mods, (void *)s);
    if (!s) {
        pthread_mutex_unlock(&g->mu);
        return;
    }
    if (!is_mod(k) && down) {
        /* Viewer-side modifiers the host has not seen pressed (sticky mobile
         * modifier bar, focus loss): press them now, release after the key. */
        static const struct { uint8_t bit; uint32_t l, r; } mm[] = {
            { TR_MOD_SHIFT, K_LEFTSHIFT, K_RIGHTSHIFT },
            { TR_MOD_CTRL,  K_LEFTCTRL,  K_RIGHTCTRL },
            { TR_MOD_ALT,   K_LEFTALT,   K_RIGHTALT },
            { TR_MOD_META,  K_LEFTMETA,  K_RIGHTMETA },
        };
        for (size_t i = 0; i < sizeof(mm) / sizeof(mm[0]); i++) {
            bool want = (mods & mm[i].bit) != 0;
            bool have = bit_get(g->pressed, mm[i].l) || bit_get(g->pressed, mm[i].r);
            if (want && !have) {
                send_key(g, s, mm[i].l, true);
                bit_set(g->synth, mm[i].l, true);
            } else if (!want && have && bit_get(g->synth, mm[i].l)) {
                send_key(g, s, mm[i].l, false);
                bit_set(g->synth, mm[i].l, false);
            }
        }
    }
    if (is_mod(k)) bit_set(g->synth, k, false); /* real event takes over */
    send_key(g, s, k, down);
    if (!is_mod(k) && !down) {
        for (uint32_t m = 0; m < 256; m++) {
            if (bit_get(g->synth, m)) {
                send_key(g, s, m, false);
                bit_set(g->synth, m, false);
            }
        }
    }
    pthread_mutex_unlock(&g->mu);
    tr_mutter_session_unref(s);
}

void tr_input_gnome_text(tr_input_gnome_t *g, const char *utf8) {
    if (!g || !utf8) return;
    size_t len = strnlen(utf8, 4096);
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = kbd_session(g);
    pthread_mutex_unlock(&g->mu);
    if (!s) return;
    size_t off = 0;
    while (off < len) {
        uint32_t cp = 0;
        size_t n = tr_utf8_next(utf8 + off, len - off, &cp);
        if (n == 0) break;
        off += n;
        uint32_t sym = tr_keysym_from_codepoint(cp);
        if (!sym) continue;
        tr_mutter_key_keysym(s, sym, true);
        tr_mutter_key_keysym(s, sym, false);
    }
    tr_mutter_session_unref(s);
}

void tr_input_gnome_release_all(tr_input_gnome_t *g) {
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = session_for(g);
    if (!s && g->utility) {
        s = g->utility;
        tr_mutter_session_ref(s);
    }
    if (s) {
        for (uint32_t i = 0; i < 5; i++) {
            if (g->held_buttons & (1u << i)) tr_mutter_pointer_button(s, tr_mutter_button_code(i), false);
        }
        for (uint32_t k = 0; k < 256; k++) {
            if (bit_get(g->pressed, k)) tr_mutter_key_keycode(s, k, false);
        }
    }
    g->held_buttons = 0;
    memset(g->pressed, 0, sizeof(g->pressed));
    memset(g->synth, 0, sizeof(g->synth));
    pthread_mutex_unlock(&g->mu);
    tr_mutter_session_unref(s);
}

void tr_input_gnome_destroy(tr_input_gnome_t *g) {
    if (!g) return;
    tr_input_gnome_release_all(g);
    if (g->utility) tr_mutter_session_unref(g->utility);
    pthread_mutex_destroy(&g->mu);
    free(g);
}

static void g_move_rel(void *impl, double dx, double dy) {
    tr_input_gnome_t *g = (tr_input_gnome_t *)impl;
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    tr_mutter_session_t *s = session_for(g);
    pthread_mutex_unlock(&g->mu);
    if (!s) return;
    tr_mutter_pointer_rel(s, dx, dy);
    tr_mutter_session_unref(s);
}

static void *g_create(const char *d) { return tr_input_gnome_create(d); }
static void g_set_output(void *g, const char *d) { tr_input_gnome_set_output(g, d); }
static void g_move(void *g, double x, double y) { tr_input_gnome_mouse_move(g, x, y); }
static void g_button(void *g, uint32_t b, bool d) { tr_input_gnome_mouse_button(g, b, d); }
static void g_wheel(void *g, double x, double y) { tr_input_gnome_mouse_wheel(g, x, y); }
static void g_key(void *g, const char *c, bool d, uint8_t m) { tr_input_gnome_key(g, c, d, m); }
static void g_text(void *g, const char *t) { tr_input_gnome_text(g, t); }
static void g_release(void *g) { tr_input_gnome_release_all(g); }
static void g_destroy(void *g) { tr_input_gnome_destroy(g); }

static const tr_input_alt_ops_t k_gnome_input = {
    "gnome", g_create, g_set_output, g_move, g_button, g_wheel, g_key, g_text, g_release, g_destroy,
    g_move_rel,
};

const tr_input_alt_ops_t *tr_input_gnome_ops(void) { return &k_gnome_input; }

#endif

#ifndef TAILREMOTE_HAS_X11
const tr_input_alt_ops_t *tr_input_x11_ops(void) { return NULL; }
#endif

const tr_input_alt_ops_t *tr_input_alt_active(void) {
    switch (tr_desktop_backend()) {
    case TR_DESKTOP_GNOME: return tr_input_gnome_ops();
    case TR_DESKTOP_X11: return tr_input_x11_ops();
    case TR_DESKTOP_PORTAL: return tr_input_portal_ops();
    default: return NULL;
    }
}
