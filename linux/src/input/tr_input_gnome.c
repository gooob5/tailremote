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

uint32_t tr_keysym_from_codepoint(uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    switch (cp) {
    case '\n': case '\r': return 0xff0d; /* Return */
    case '\t': return 0xff09;            /* Tab */
    case '\b': return 0xff08;            /* BackSpace */
    case 0x1b: return 0xff1b;            /* Escape */
    case 0x7f: return 0xffff;            /* Delete */
    default: break;
    }
    if (cp < 0x20) return 0;
    /* Latin-1 keysyms equal their code point. */
    if ((cp >= 0x20 && cp <= 0x7e) || (cp >= 0xa0 && cp <= 0xff)) return cp;
    /* Everything else uses the Unicode keysym range. */
    return 0x01000000u | cp;
}

size_t tr_utf8_next(const char *s, size_t len, uint32_t *cp_out) {
    if (!s || len == 0) return 0;
    const unsigned char *u = (const unsigned char *)s;
    uint32_t cp;
    size_t n;
    if (u[0] < 0x80) { cp = u[0]; n = 1; }
    else if ((u[0] & 0xE0) == 0xC0) { cp = u[0] & 0x1F; n = 2; }
    else if ((u[0] & 0xF0) == 0xE0) { cp = u[0] & 0x0F; n = 3; }
    else if ((u[0] & 0xF8) == 0xF0) { cp = u[0] & 0x07; n = 4; }
    else { if (cp_out) *cp_out = 0; return 1; }
    if (n > len) { if (cp_out) *cp_out = 0; return 1; }
    for (size_t i = 1; i < n; i++) {
        if ((u[i] & 0xC0) != 0x80) { if (cp_out) *cp_out = 0; return 1; }
        cp = (cp << 6) | (u[i] & 0x3F);
    }
    /* Reject overlong encodings. */
    if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000)) cp = 0;
    if (cp_out) *cp_out = cp;
    return n;
}

#ifndef TAILREMOTE_HAS_GNOME

tr_input_gnome_t *tr_input_gnome_create(const char *d) { (void)d; return NULL; }
void tr_input_gnome_set_output(tr_input_gnome_t *g, const char *d) { (void)g; (void)d; }
void tr_input_gnome_mouse_move(tr_input_gnome_t *g, double x, double y) { (void)g; (void)x; (void)y; }
void tr_input_gnome_mouse_button(tr_input_gnome_t *g, uint32_t b, bool d) { (void)g; (void)b; (void)d; }
void tr_input_gnome_mouse_wheel(tr_input_gnome_t *g, double x, double y) { (void)g; (void)x; (void)y; }
void tr_input_gnome_key(tr_input_gnome_t *g, const char *c, bool d, uint8_t m) { (void)g; (void)c; (void)d; (void)m; }
void tr_input_gnome_text(tr_input_gnome_t *g, const char *t) { (void)g; (void)t; }
void tr_input_gnome_release_all(tr_input_gnome_t *g) { (void)g; }
void tr_input_gnome_destroy(tr_input_gnome_t *g) { (void)g; }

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

#endif
