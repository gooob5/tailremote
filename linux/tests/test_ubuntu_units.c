/*
 * Unit tests for the pure helpers of the Ubuntu desktop backends:
 * backend selection, keysym/UTF-8 text input, clipboard MIME choice, Mutter
 * button codes, BGRx->I420 conversion, systemd is-enabled parsing.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "tr_audio_gain.h"
#include "capture/tr_game_window.h"
#include "capture/tr_pace.h"
#include "encoder/tr_scale.h"
#include "host/tr_rec.h"
#include "tr_desktop.h"
#include "encoder/tr_sw_convert.h"
#include "gnome/tr_clipboard_gnome.h"
#include "gnome/tr_mutter.h"
#include "input/tr_input_gnome.h"
#include "tr_autostart.h"
#include "x11/tr_x11.h"
#include "portal/tr_portal.h"
#include "tr_user_dirs.h"
#include "host/tr_clipwatch.h"
#include "gnome/tr_mutter_layout.h"
#include "input/tr_gamepad.h"
#include "input/tr_padmix.h"
#include "input/tr_steamdeck.h"
#include "host/tr_steam.h"
#include <linux/input.h>

static int g_checks, g_fail;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); } } while (0)

static void test_desktop_decide(void) {
    tr_desktop_env_t e;
    memset(&e, 0, sizeof(e));
    CHECK(tr_desktop_decide(NULL) == TR_DESKTOP_HYPRLAND);
    /* Nothing known: original host behaviour. */
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);

    /* Hyprland signature wins over Mutter (nested / mixed environments). */
    e.gnome_built = true; e.mutter_available = true; e.hyprland_signature = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    e.hyprland_signature = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_GNOME);

    /* GNOME on Xorg still uses Mutter. */
    e.session_type = "x11"; e.x11_display = true; e.x11_built = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_GNOME);
    /* No Mutter (KDE X11 / Xfce): X11 backend when built. */
    e.mutter_available = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_X11);
    e.x11_built = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    /* DISPLAY only (no WAYLAND_DISPLAY, no session type) counts as X11. */
    e.session_type = ""; e.x11_built = true; e.wayland_display = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_X11);
    e.wayland_display = true; /* XWayland DISPLAY in a Wayland session is not an X11 session */
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);

    /* Mutter present but GNOME backend not compiled in. */
    memset(&e, 0, sizeof(e));
    e.mutter_available = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);

    /* Overrides, case-insensitive; ignored when the backend is not built. */
    memset(&e, 0, sizeof(e));
    e.gnome_built = true; e.mutter_available = true;
    e.override = "HyPrLaNd";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    e.override = "wlroots";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    e.override = "x11";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_GNOME); /* x11 not built: auto */
    e.hyprland_signature = true; e.override = "GNOME";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_GNOME);
    e.override = "bogus";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);

    CHECK(strcmp(tr_desktop_name(TR_DESKTOP_GNOME), "gnome") == 0);
    CHECK(strcmp(tr_desktop_name(TR_DESKTOP_HYPRLAND), "hyprland") == 0);
    CHECK(strcmp(tr_desktop_name(TR_DESKTOP_X11), "x11") == 0);
    CHECK(strcmp(tr_desktop_name(TR_DESKTOP_PORTAL), "portal") == 0);

    /* KDE Plasma Wayland: no Mutter, portal offers RemoteDesktop. */
    memset(&e, 0, sizeof(e));
    e.gnome_built = true; e.x11_built = true;
    e.session_type = "wayland"; e.wayland_display = true; e.x11_display = true; /* XWayland */
    e.current_desktop = "KDE"; e.portal_available = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_PORTAL);
    /* Mutter wins over the portal (GNOME also has portal RemoteDesktop). */
    e.mutter_available = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_GNOME);
    e.mutter_available = false;
    /* Hyprland wins over the portal. */
    e.hyprland_signature = true;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    e.hyprland_signature = false;
    /* sway etc. (portal without RemoteDesktop): wlroots path. */
    e.portal_available = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    /* X11 session never picks the portal. */
    e.portal_available = true; e.session_type = "x11"; e.wayland_display = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_X11);
    /* Needs sd-bus (GNOME build option). */
    e.session_type = "wayland"; e.wayland_display = true; e.gnome_built = false;
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_HYPRLAND);
    /* Override. */
    e.gnome_built = true; e.portal_available = false; e.override = "Portal";
    CHECK(tr_desktop_decide(&e) == TR_DESKTOP_PORTAL);
}

static void test_user_dirs(void) {
    const char *f =
        "# This file is written by xdg-user-dirs-update\n"
        "XDG_DESKTOP_DIR=\"$HOME/Bureau\"\n"
        "XDG_DOWNLOAD_DIR=\"$HOME/Téléchargements\"\n"
        "  XDG_MUSIC_DIR=\"/srv/music\"  \n"
        "XDG_PUBLICSHARE_DIR=\"$HOME/\"\n"
        "XDG_TEMPLATES_DIR=\"$HOME\"\n"
        "XDG_VIDEOS_DIR=\"relative/path\"\n"
        "XDG_PICTURES_DIR=\"$HOME/My \\\"Pics\\\"\"\n"
        "XDG_DOCUMENTS_DIR=\"$HOME/../etc\"\n"
        "#XDG_FOO_DIR=\"$HOME/x\"\n";
    char out[256];
    CHECK(tr_user_dirs_parse(f, "XDG_DOWNLOAD_DIR", "/home/u", out, sizeof(out)));
    CHECK(strcmp(out, "/home/u/Téléchargements") == 0);
    CHECK(tr_user_dirs_parse(f, "XDG_DESKTOP_DIR", "/home/u", out, sizeof(out)) && strcmp(out, "/home/u/Bureau") == 0);
    CHECK(tr_user_dirs_parse(f, "XDG_MUSIC_DIR", "/home/u", out, sizeof(out)) && strcmp(out, "/srv/music") == 0);
    CHECK(!tr_user_dirs_parse(f, "XDG_PUBLICSHARE_DIR", "/home/u", out, sizeof(out))); /* = $HOME: disabled */
    CHECK(!tr_user_dirs_parse(f, "XDG_TEMPLATES_DIR", "/home/u", out, sizeof(out)));
    CHECK(!tr_user_dirs_parse(f, "XDG_VIDEOS_DIR", "/home/u", out, sizeof(out)));
    CHECK(tr_user_dirs_parse(f, "XDG_PICTURES_DIR", "/home/u", out, sizeof(out)) &&
          strcmp(out, "/home/u/My \"Pics\"") == 0);
    CHECK(!tr_user_dirs_parse(f, "XDG_DOCUMENTS_DIR", "/home/u", out, sizeof(out))); /* traversal */
    CHECK(!tr_user_dirs_parse(f, "XDG_FOO_DIR", "/home/u", out, sizeof(out)));     /* commented */
    CHECK(!tr_user_dirs_parse(f, "XDG_DOWNLOAD", "/home/u", out, sizeof(out)));    /* prefix only */
    CHECK(!tr_user_dirs_parse(f, "XDG_DOWNLOAD_DIR", NULL, out, sizeof(out)));
    CHECK(!tr_user_dirs_parse(f, "XDG_DOWNLOAD_DIR", "/home/u", out, 10));         /* truncation */
    CHECK(!tr_user_dirs_parse(NULL, "XDG_DOWNLOAD_DIR", "/home/u", out, sizeof(out)));
    CHECK(!tr_user_dirs_parse("XDG_DOWNLOAD_DIR=\"$HOME/x", "XDG_DOWNLOAD_DIR", "/home/u", out, sizeof(out)));
}

static void test_clipwatch(void) {
    const uint8_t t[] = "héllo";
    CHECK(tr_clipwatch_classify("text/plain;charset=utf-8", t, sizeof(t) - 1) == TR_CLIPMSG_TEXT_INLINE);
    CHECK(tr_clipwatch_classify("UTF8_STRING", t, sizeof(t) - 1) == TR_CLIPMSG_TEXT_INLINE);
    CHECK(tr_clipwatch_classify("", t, sizeof(t) - 1) == TR_CLIPMSG_TEXT_INLINE);
    CHECK(tr_clipwatch_classify("text/plain", t, 0) == TR_CLIPMSG_NONE);           /* empty */
    CHECK(tr_clipwatch_classify("text/plain", NULL, 0) == TR_CLIPMSG_NONE);
    const uint8_t bad[] = { 'a', 0xC3 };                                             /* truncated UTF-8 */
    CHECK(tr_clipwatch_classify("text/plain", bad, sizeof(bad)) == TR_CLIPMSG_NONE);
    const uint8_t sur[] = { 0xED, 0xA0, 0x80 };                                      /* surrogate */
    CHECK(tr_clipwatch_classify("text/plain", sur, sizeof(sur)) == TR_CLIPMSG_NONE);
    const uint8_t ovl[] = { 0xC0, 0xAF };                                            /* overlong */
    CHECK(tr_clipwatch_classify("text/plain", ovl, sizeof(ovl)) == TR_CLIPMSG_NONE);
    const uint8_t nul[] = { 'a', 0, 'b' };
    CHECK(tr_clipwatch_classify("text/plain", nul, sizeof(nul)) == TR_CLIPMSG_NONE);
    const uint8_t emoji[] = { 0xF0, 0x9F, 0x98, 0x80 };
    CHECK(tr_clipwatch_classify("text/plain", emoji, sizeof(emoji)) == TR_CLIPMSG_TEXT_INLINE);
    CHECK(tr_clipwatch_classify("image/png", t, 3) == TR_CLIPMSG_RICH);
    CHECK(tr_clipwatch_classify("text/uri-list", t, 3) == TR_CLIPMSG_RICH);
    CHECK(tr_clipwatch_classify("text/html", t, 3) == TR_CLIPMSG_RICH);
    CHECK(tr_clipwatch_classify("image/png", NULL, 0) == TR_CLIPMSG_NONE);
    size_t big = TR_CLIPWATCH_INLINE_MAX + 1;
    uint8_t *b = malloc(TR_CLIPWATCH_TEXT_MAX + 1);
    memset(b, 'x', TR_CLIPWATCH_TEXT_MAX + 1);
    CHECK(tr_clipwatch_classify("text/plain", b, TR_CLIPWATCH_INLINE_MAX) == TR_CLIPMSG_TEXT_INLINE);
    CHECK(tr_clipwatch_classify("text/plain", b, big) == TR_CLIPMSG_TEXT_FETCH);
    CHECK(tr_clipwatch_classify("text/plain", b, TR_CLIPWATCH_TEXT_MAX) == TR_CLIPMSG_TEXT_FETCH);
    CHECK(tr_clipwatch_classify("text/plain", b, TR_CLIPWATCH_TEXT_MAX + 1) == TR_CLIPMSG_NONE);
    free(b);
    CHECK(tr_clipwatch_hash("text/plain", t, 3) == tr_clipwatch_hash("text/plain", t, 3));
    CHECK(tr_clipwatch_hash("text/plain", t, 3) != tr_clipwatch_hash("text/plain", t, 4));
    CHECK(tr_clipwatch_hash("text/plain", t, 3) != tr_clipwatch_hash("image/png", t, 3));
    CHECK(tr_clipwatch_hash("ab", NULL, 0) != tr_clipwatch_hash("a", (const uint8_t *)"b", 1));
}

static void test_uri_list(void) {
    char p[256];
#define FF(lit) tr_clipwatch_first_file((const uint8_t *)(lit), sizeof(lit) - 1, p, sizeof(p))
    CHECK(FF("file:///home/u/a%20b.txt\r\n") && strcmp(p, "/home/u/a b.txt") == 0);
    CHECK(FF("# comment\nfile:///x/y\nfile:///z") && strcmp(p, "/x/y") == 0);
    CHECK(FF("file://localhost/etc/hosts") && strcmp(p, "/etc/hosts") == 0);
    CHECK(FF("file:///caf%C3%A9") && strcmp(p, "/caf\xc3\xa9") == 0);
    CHECK(!FF("file://otherhost/x"));                   /* remote host */
    CHECK(!FF("https://example.com/x"));
    CHECK(!FF("file:///a%00b"));                        /* embedded NUL */
    CHECK(!FF("file:///a%2"));                          /* truncated escape */
    CHECK(!FF("file:///a%zzb"));
    CHECK(!FF(""));
    CHECK(FF("smb://h/x\nfile:///ok") && strcmp(p, "/ok") == 0);
    char small[4];
    CHECK(!tr_clipwatch_first_file((const uint8_t *)"file:///long", 12, small, sizeof(small)));
#undef FF
    CHECK(!tr_clipwatch_lookup_download("deadbeefdeadbeefdeadbeefdeadbeef", p, sizeof(p), p, sizeof(p)));
    CHECK(!tr_clipwatch_lookup_download("short", p, sizeof(p), p, sizeof(p)));
    /* register -> lookup; the oldest of 9 offers is evicted. */
    char tmpl[] = "/tmp/tr-dl-XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0 && write(fd, "x", 1) == 1);
    close(fd);
    char tok[9][33], name[64];
    for (int i = 0; i < 9; i++) CHECK(tr_clipwatch_register_download(tmpl, tok[i], sizeof(tok[i])));
    CHECK(strlen(tok[8]) == 32 && strcmp(tok[7], tok[8]) != 0);
    CHECK(tr_clipwatch_lookup_download(tok[8], p, sizeof(p), name, sizeof(name)) &&
          strcmp(p, tmpl) == 0 && strcmp(name, strrchr(tmpl, '/') + 1) == 0);
    CHECK(tr_clipwatch_lookup_download(tok[1], p, sizeof(p), name, sizeof(name)));
    CHECK(!tr_clipwatch_lookup_download(tok[0], p, sizeof(p), name, sizeof(name)));  /* evicted */
    tok[8][0] ^= 1;
    CHECK(!tr_clipwatch_lookup_download(tok[8], p, sizeof(p), name, sizeof(name)));  /* altered */
    unlink(tmpl);
    CHECK(!tr_clipwatch_lookup_download(tok[7], p, sizeof(p), name, sizeof(name)));  /* file gone */
}

static void test_host_write_echo(void) {
    const uint8_t a[] = "pasted by viewer", b[] = "copied on host";
    CHECK(!tr_clipwatch_is_host_write(a, sizeof(a) - 1));
    tr_clipwatch_note_host_write(a, sizeof(a) - 1);
    CHECK(tr_clipwatch_is_host_write(a, sizeof(a) - 1));
    CHECK(!tr_clipwatch_is_host_write(b, sizeof(b) - 1));
    for (int i = 0; i < 4; i++) tr_clipwatch_note_host_write((const uint8_t *)&i, sizeof(i));
    CHECK(!tr_clipwatch_is_host_write(a, sizeof(a) - 1)); /* aged out of the ring */
}

static void test_portal_helpers(void) {
    char p[256];
    CHECK(tr_portal_request_path(":1.42", "tailremote1_7", p, sizeof(p)));
    CHECK(strcmp(p, "/org/freedesktop/portal/desktop/request/1_42/tailremote1_7") == 0);
    CHECK(tr_portal_request_path("1.5", "t", p, sizeof(p)));
    CHECK(strcmp(p, "/org/freedesktop/portal/desktop/request/1_5/t") == 0);
    CHECK(!tr_portal_request_path(":1.42", "bad-token", p, sizeof(p))); /* '-' not allowed in object paths */
    CHECK(!tr_portal_request_path(":1.42", "", p, sizeof(p)));
    CHECK(!tr_portal_request_path(":1.42", "t", p, 20)); /* truncated */
    CHECK(!tr_portal_request_path(NULL, "t", p, sizeof(p)));

    CHECK(tr_portal_token_valid("235721fd-47eb-4568-86f9-b9fe9c726334"));
    CHECK(!tr_portal_token_valid(""));
    CHECK(!tr_portal_token_valid(NULL));
    CHECK(!tr_portal_token_valid("has space"));
    CHECK(!tr_portal_token_valid("new\nline"));
    char big[300];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK(!tr_portal_token_valid(big)); /* > 256 chars */
}

static void test_keysym(void) {
    CHECK(tr_keysym_from_codepoint('a') == 'a');
    CHECK(tr_keysym_from_codepoint(' ') == 0x20);
    CHECK(tr_keysym_from_codepoint(0xE9) == 0xE9);          /* é: Latin-1 identity */
    CHECK(tr_keysym_from_codepoint(0x20AC) == 0x010020AC);  /* € */
    CHECK(tr_keysym_from_codepoint(0x1F600) == 0x0101F600); /* emoji */
    CHECK(tr_keysym_from_codepoint('\n') == 0xff0d);        /* Return */
    CHECK(tr_keysym_from_codepoint('\r') == 0xff0d);
    CHECK(tr_keysym_from_codepoint('\t') == 0xff09);
    CHECK(tr_keysym_from_codepoint(0x08) == 0xff08);
    CHECK(tr_keysym_from_codepoint(0x1b) == 0xff1b);
    CHECK(tr_keysym_from_codepoint(0x7f) == 0xffff);
    CHECK(tr_keysym_from_codepoint(0x01) == 0);             /* other C0 controls: nothing */
    CHECK(tr_keysym_from_codepoint(0x110000) == 0);         /* beyond Unicode */
    CHECK(tr_keysym_from_codepoint(0xD800) == 0);           /* surrogate */
}

static void test_utf8(void) {
    uint32_t cp = 0;
    CHECK(tr_utf8_next("A", 1, &cp) == 1 && cp == 'A');
    CHECK(tr_utf8_next("\xc3\xa9", 2, &cp) == 2 && cp == 0xE9);
    CHECK(tr_utf8_next("\xe2\x82\xac", 3, &cp) == 3 && cp == 0x20AC);
    CHECK(tr_utf8_next("\xf0\x9f\x98\x80", 4, &cp) == 4 && cp == 0x1F600);
    /* Truncated / bad continuation: consume 1 byte, cp 0 (resync on next byte). */
    CHECK(tr_utf8_next("\xe2\x82", 2, &cp) == 1 && cp == 0);
    CHECK(tr_utf8_next("\xe2\x41\x41", 3, &cp) == 1 && cp == 0);
    /* Well-formed shape but invalid value (overlong, surrogate, > U+10FFFF):
     * whole sequence consumed, cp 0, so it is dropped rather than typed. */
    CHECK(tr_utf8_next("\xc0\xaf", 2, &cp) == 2 && cp == 0);
    CHECK(tr_utf8_next("\xe0\x80\xaf", 3, &cp) == 3 && cp == 0);
    CHECK(tr_utf8_next("\xed\xa0\x80", 3, &cp) == 3 && cp == 0);
    CHECK(tr_utf8_next("\xf4\x90\x80\x80", 4, &cp) == 4 && cp == 0);
    CHECK(tr_utf8_next("\x80", 1, &cp) == 1 && cp == 0);
    CHECK(tr_utf8_next("", 0, &cp) == 0);
    /* Whole-string walk */
    const char *s = "h\xc3\xa9\xe2\x82\xac!";
    size_t off = 0, n = strlen(s), count = 0;
    uint32_t seq[8];
    while (off < n) {
        size_t k = tr_utf8_next(s + off, n - off, &cp);
        CHECK(k > 0);
        if (k == 0) break;
        seq[count++] = cp;
        off += k;
    }
    CHECK(count == 4 && seq[0] == 'h' && seq[1] == 0xE9 && seq[2] == 0x20AC && seq[3] == '!');
}

static void test_pick_mime(void) {
    CHECK(tr_clipboard_pick_mime(NULL, NULL) == NULL);
    CHECK(tr_clipboard_pick_mime("", NULL) == NULL);
    const char *offer = "text/html\nimage/png\ntext/plain\nUTF8_STRING";
    CHECK(strcmp(tr_clipboard_pick_mime(offer, NULL), "text/plain") == 0);
    CHECK(strcmp(tr_clipboard_pick_mime(offer, "image/png"), "image/png") == 0);
    CHECK(strcmp(tr_clipboard_pick_mime(offer, "application/x-missing"), "text/plain") == 0);
    CHECK(strcmp(tr_clipboard_pick_mime("UTF8_STRING\ntext/plain;charset=utf-8", NULL),
                 "text/plain;charset=utf-8") == 0);
    CHECK(strcmp(tr_clipboard_pick_mime("STRING\nTEXT", NULL), "STRING") == 0);
    CHECK(strcmp(tr_clipboard_pick_mime("image/png", NULL), "image/png") == 0);
    CHECK(tr_clipboard_pick_mime("application/octet-stream", NULL) == NULL);
    /* Whole-entry match only: "text/plain" must not match "text/plainx". */
    CHECK(tr_clipboard_pick_mime("text/plainx\ntext/plai", NULL) == NULL);
}

static void test_button_codes(void) {
    CHECK(tr_mutter_button_code(0) == 0x110); /* BTN_LEFT */
    CHECK(tr_mutter_button_code(1) == 0x112); /* BTN_MIDDLE (DOM button 1) */
    CHECK(tr_mutter_button_code(2) == 0x111); /* BTN_RIGHT */
    CHECK(tr_mutter_button_code(3) == 0x113); /* BTN_SIDE (back) */
    CHECK(tr_mutter_button_code(4) == 0x114); /* BTN_EXTRA (forward) */
    CHECK(tr_mutter_button_code(5) == -1);
    CHECK(tr_mutter_button_code(UINT32_MAX) == -1);
}

static void bt601(uint8_t r, uint8_t g, uint8_t b, int *y, int *u, int *v) {
    *y = (int)lround(16 + (65.481 * r + 128.553 * g + 24.966 * b) / 255.0);
    *u = (int)lround(128 + (-37.797 * r - 74.203 * g + 112.0 * b) / 255.0);
    *v = (int)lround(128 + (112.0 * r - 93.786 * g - 18.214 * b) / 255.0);
}

static void test_sw_convert(void) {
    /* Solid colours at 1:1: compare against the BT.601 limited-range formula. */
    const uint8_t cols[][3] = { {0,0,0}, {255,255,255}, {255,0,0}, {0,255,0}, {0,0,255}, {128,64,200} };
    for (size_t ci = 0; ci < sizeof(cols) / sizeof(cols[0]); ci++) {
        uint32_t w = 8, h = 4, stride = w * 4 + 16; /* padded stride */
        uint8_t *src = malloc((size_t)stride * h);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                uint8_t *p = src + (size_t)y * stride + x * 4;
                p[0] = cols[ci][2]; p[1] = cols[ci][1]; p[2] = cols[ci][0]; p[3] = 0xAA;
            }
        uint8_t Y[32], U[8], V[8];
        CHECK(tr_sw_bgrx_to_i420(src, w, h, stride, 0, Y, w, U, w / 2, V, w / 2, w, h) == 0);
        int ey, eu, ev;
        bt601(cols[ci][0], cols[ci][1], cols[ci][2], &ey, &eu, &ev);
        int maxd = 0;
        for (int i = 0; i < 32; i++) { int d = abs(Y[i] - ey); if (d > maxd) maxd = d; }
        for (int i = 0; i < 8; i++) {
            int d = abs(U[i] - eu); if (d > maxd) maxd = d;
            d = abs(V[i] - ev); if (d > maxd) maxd = d;
        }
        if (maxd > 1) fprintf(stderr, "colour %zu: max deviation %d\n", ci, maxd);
        CHECK(maxd <= 1);
        free(src);
    }

    /* Vertical gradient: y_invert flips rows; 2x downscale picks source rows. */
    uint32_t w = 4, h = 8;
    uint8_t src[4 * 4 * 8];
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t g = (uint8_t)(y * 32);
            uint8_t *p = src + (y * w + x) * 4;
            p[0] = p[1] = p[2] = g; p[3] = 0;
        }
    uint8_t Y[32], U[8], V[8], Yi[32];
    CHECK(tr_sw_bgrx_to_i420(src, w, h, w * 4, 0, Y, w, U, 2, V, 2, w, h) == 0);
    CHECK(tr_sw_bgrx_to_i420(src, w, h, w * 4, 1, Yi, w, U, 2, V, 2, w, h) == 0);
    CHECK(Y[0] < Y[(h - 1) * w]);
    CHECK(Yi[0] == Y[(h - 1) * w] && Yi[(h - 1) * w] == Y[0]);
    uint8_t Ys[8], Us[2], Vs[2];
    CHECK(tr_sw_bgrx_to_i420(src, w, h, w * 4, 0, Ys, 2, Us, 1, Vs, 1, 2, 4) == 0);
    CHECK(Ys[0] <= Ys[2] && Ys[2] <= Ys[4] && Ys[4] <= Ys[6]);

    /* Invalid arguments */
    CHECK(tr_sw_bgrx_to_i420(NULL, w, h, w * 4, 0, Y, w, U, 2, V, 2, w, h) == -1);
    CHECK(tr_sw_bgrx_to_i420(src, w, h, w * 4, 0, Y, w, U, 2, V, 2, 3, 4) == -1); /* odd */
    CHECK(tr_sw_bgrx_to_i420(src, w, h, w * 4, 0, Y, w, U, 2, V, 2, 0, 0) == -1);
    CHECK(tr_sw_bgrx_to_i420(src, w, h, 2, 0, Y, w, U, 2, V, 2, w, h) == -1);     /* stride < w*4 */
}

static void test_autostart_parse(void) {
    CHECK(tr_autostart_parse_is_enabled("enabled\n"));
    CHECK(tr_autostart_parse_is_enabled("enabled-runtime\n"));
    CHECK(!tr_autostart_parse_is_enabled("disabled\n"));
    CHECK(!tr_autostart_parse_is_enabled("static\n"));
    CHECK(!tr_autostart_parse_is_enabled("masked\n"));
    CHECK(!tr_autostart_parse_is_enabled(""));
    CHECK(!tr_autostart_parse_is_enabled(NULL));
}

static void test_x11_helpers(void) {
    CHECK(tr_x11_button(0) == 1 && tr_x11_button(1) == 2 && tr_x11_button(2) == 3);
    CHECK(tr_x11_button(3) == 8 && tr_x11_button(4) == 9 && tr_x11_button(5) == 0);

    double acc = 0;
    CHECK(tr_x11_wheel_clicks(&acc, 30) == 0);   /* below one notch: carried */
    CHECK(tr_x11_wheel_clicks(&acc, 30) == 1);   /* 60 -> 1 click, 10 left */
    CHECK(fabs(acc - 10) < 1e-9);
    CHECK(tr_x11_wheel_clicks(&acc, -20) == 0);  /* direction change drops leftover */
    CHECK(fabs(acc + 20) < 1e-9);
    CHECK(tr_x11_wheel_clicks(&acc, -280) == -6);
    CHECK(tr_x11_wheel_clicks(&acc, NAN) == 0);
    acc = 0;
    CHECK(tr_x11_wheel_clicks(&acc, 1e9) == 200); /* clamped to 10000 px */
    CHECK(tr_x11_wheel_clicks(NULL, 100) == 0);

    /* Cursor blend: 4x4 grey frame, 2x2 cursor: opaque red, 50% white, transparent, clipped. */
    uint8_t fr[4 * 4 * 4];
    memset(fr, 100, sizeof(fr));
    uint32_t cur[4] = { 0xffff0000u, 0x80808080u, 0x00000000u, 0xff00ff00u };
    tr_x11_blend_cursor(fr, 4, 4, 16, cur, 2, 2, 1, 1);
    const uint8_t *p11 = fr + 1 * 16 + 1 * 4, *p21 = fr + 1 * 16 + 2 * 4, *p12 = fr + 2 * 16 + 1 * 4, *p22 = fr + 2 * 16 + 2 * 4;
    CHECK(p11[0] == 0 && p11[1] == 0 && p11[2] == 255);        /* B G R */
    CHECK(p21[0] == 0x80 + 50 && p21[2] == 0x80 + 50);         /* 128 + 100*127/255 */
    CHECK(p12[0] == 100 && p12[1] == 100 && p12[2] == 100);    /* transparent */
    CHECK(p22[1] == 255 && p22[0] == 0);
    CHECK(fr[0] == 100);                                       /* untouched */
    /* Fully off-frame and negative positions do not write out of bounds. */
    uint8_t before[sizeof(fr)];
    memcpy(before, fr, sizeof(fr));
    tr_x11_blend_cursor(fr, 4, 4, 16, cur, 2, 2, -5, -5);
    tr_x11_blend_cursor(fr, 4, 4, 16, cur, 2, 2, 10, 10);
    CHECK(memcmp(before, fr, sizeof(fr)) == 0);
    tr_x11_blend_cursor(fr, 4, 4, 16, cur, 2, 2, -1, -1); /* only cur[3] lands at (0,0) */
    CHECK(fr[1] == 255 && fr[0] == 0);
    tr_x11_blend_cursor(fr, 4, 4, 8, cur, 2, 2, 0, 0); /* stride too small: ignored */
}

static void test_monitor_layout(void) {
    /* the host-like: landscape primary at 180 Hz, portrait (rotated) secondary at 75 Hz. */
    tr_layout_t l;
    memset(&l, 0, sizeof(l));
    l.has_layout_mode = true;
    l.layout_mode = 1;
    l.n_lm = 2;
    l.lm[0] = (tr_layout_lm_t){ .x = 0, .y = 0, .scale = 1.25, .transform = 0, .primary = true, .n_mon = 1 };
    snprintf(l.lm[0].mon[0].connector, 64, "DP-1");
    snprintf(l.lm[0].mon[0].mode_id, 64, "2560x1440@179.999");
    l.lm[1] = (tr_layout_lm_t){ .x = 2048, .y = -200, .scale = 1.0, .transform = 1, .primary = false, .n_mon = 1 };
    snprintf(l.lm[1].mon[0].connector, 64, "HDMI-1");
    snprintf(l.lm[1].mon[0].mode_id, 64, "1600x900@74.977");
    char text[1024];
    CHECK(tr_layout_to_text(&l, text, sizeof(text)));
    tr_layout_t r;
    CHECK(tr_layout_from_text(text, &r));
    CHECK(r.n_lm == 2 && r.has_layout_mode && r.layout_mode == 1);
    CHECK(r.lm[0].primary && !r.lm[1].primary);
    CHECK(r.lm[0].scale == 1.25 && r.lm[1].transform == 1);
    CHECK(r.lm[1].x == 2048 && r.lm[1].y == -200);
    CHECK(strcmp(r.lm[0].mon[0].mode_id, "2560x1440@179.999") == 0);
    CHECK(strcmp(r.lm[1].mon[0].connector, "HDMI-1") == 0);
    CHECK(tr_layout_has_connector(&r, "HDMI-1") && !tr_layout_has_connector(&r, "Meta-0"));
    /* Round trip is exact. */
    char text2[1024];
    CHECK(tr_layout_to_text(&r, text2, sizeof(text2)) && strcmp(text, text2) == 0);
    /* Too small a buffer fails instead of truncating. */
    CHECK(!tr_layout_to_text(&l, text2, 40));

    /* Malformed or hostile files are rejected. */
    CHECK(!tr_layout_from_text("", &r));
    CHECK(!tr_layout_from_text("tailremote-layout 2\nlm 0 0 1 0 1\nmon DP-1 m\n", &r));
    CHECK(!tr_layout_from_text("tailremote-layout 1\nmon DP-1 m\n", &r));            /* mon before lm */
    CHECK(!tr_layout_from_text("tailremote-layout 1\nlm 0 0 1 0 1\n", &r));          /* lm without mon */
    CHECK(!tr_layout_from_text("tailremote-layout 1\nlm 0 0 0 0 1\nmon A m\n", &r)); /* scale 0 */
    CHECK(!tr_layout_from_text("tailremote-layout 1\nlm 0 0 1 9 1\nmon A m\n", &r)); /* transform */
    CHECK(!tr_layout_from_text("tailremote-layout 1\nlm 0 0 1 0 1\nmon A m extra\n", &r));
    CHECK(!tr_layout_from_text("tailremote-layout 1\nlm 0 0 nan 0 1\nmon A m\n", &r));
    CHECK(!tr_layout_from_text("tailremote-layout 1\nbogus\n", &r));
    /* A mode id with a space cannot be written. */
    snprintf(l.lm[0].mon[0].mode_id, 64, "bad id");
    CHECK(!tr_layout_to_text(&l, text, sizeof(text)));

    /* Scale choice for the lone virtual display. */
    const double sc[] = { 1.0, 1.25, 1.5, 1.75, 2.0 };
    CHECK(tr_layout_pick_scale(2.0, sc, 5) == 2.0);
    CHECK(tr_layout_pick_scale(3.0, sc, 5) == 2.0);
    CHECK(tr_layout_pick_scale(1.1, sc, 5) == 1.0);
    CHECK(tr_layout_pick_scale(2.0, NULL, 0) == 1.0);
}

static void test_gamepad(void) {
    /* Frame parse: index, buttons masked to the 17 standard ones, axes, triggers. */
    uint8_t f[16] = { 0x42, 1, 0x01, 0x00, 0x01, 0xff, 0x00, 0x80, 0xff, 0x7f, 0x10, 0x00, 0xf0, 0xff, 200, 7 };
    unsigned idx = 9;
    tr_gamepad_state_t st;
    CHECK(tr_gamepad_parse_frame(f, sizeof(f), &idx, &st));
    CHECK(idx == 1);
    CHECK(st.buttons == (0x1u | 0x10000u)); /* A and Guide; bits above 16 dropped */
    CHECK(st.axes[0] == -32767);            /* -32768 clamped to the symmetric range */
    CHECK(st.axes[1] == 32767 && st.axes[2] == 16 && st.axes[3] == -16);
    CHECK(st.lt == 200 && st.rt == 7);
    CHECK(!tr_gamepad_parse_frame(f, 15, &idx, &st));
    f[1] = TR_GAMEPAD_MAX;
    CHECK(!tr_gamepad_parse_frame(f, sizeof(f), &idx, &st));
    f[1] = 0; f[0] = 0x41;
    CHECK(!tr_gamepad_parse_frame(f, sizeof(f), &idx, &st));

    /* Diff: xpad codes (X = BTN_NORTH, Y = BTN_WEST), D-pad as hat axes. */
    tr_gamepad_state_t a, b;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    tr_gamepad_event_t ev[32];
    CHECK(tr_gamepad_diff(&a, &b, ev, 32) == 0);
    b.buttons = (1u << TR_GP_X) | (1u << TR_GP_Y) | (1u << TR_GP_UP) | (1u << TR_GP_RIGHT);
    b.axes[1] = -32767;
    b.rt = 255;
    int n = tr_gamepad_diff(&a, &b, ev, 32);
    CHECK(n == 6);
    bool north = false, west = false, hx = false, hy = false, ly = false, rz = false;
    for (int i = 0; i < n; i++) {
        if (ev[i].type == EV_KEY && ev[i].code == BTN_NORTH && ev[i].value == 1) north = true;
        if (ev[i].type == EV_KEY && ev[i].code == BTN_WEST && ev[i].value == 1) west = true;
        if (ev[i].type == EV_ABS && ev[i].code == ABS_HAT0X && ev[i].value == 1) hx = true;
        if (ev[i].type == EV_ABS && ev[i].code == ABS_HAT0Y && ev[i].value == -1) hy = true;
        if (ev[i].type == EV_ABS && ev[i].code == ABS_Y && ev[i].value == -32767) ly = true;
        if (ev[i].type == EV_ABS && ev[i].code == ABS_RZ && ev[i].value == 255) rz = true;
    }
    CHECK(north && west && hx && hy && ly && rz);
    /* Up and down together cancel; releasing emits value 0. */
    a = b;
    b.buttons = (1u << TR_GP_UP) | (1u << TR_GP_DOWN);
    n = tr_gamepad_diff(&a, &b, ev, 32);
    bool hy0 = false, xrel = false;
    for (int i = 0; i < n; i++) {
        if (ev[i].code == ABS_HAT0Y && ev[i].value == 0) hy0 = true;
        if (ev[i].code == BTN_NORTH && ev[i].value == 0) xrel = true;
    }
    CHECK(hy0 && xrel);
    /* Output bound is respected. */
    CHECK(tr_gamepad_diff(&a, &b, ev, 2) == 2);
}

static uint64_t mix_t;
/* Both send for ms, as they do for real (the Deck every 4 ms, the other every 100). */
static void mix_run(tr_padmix_t *m, int deck, int ext, int ms, tr_pad_route_t *rd, tr_pad_route_t *re) {
    bool ch;
    for (int i = 0; i < ms; i += 4, mix_t += 4) {
        if (deck >= 0) *rd = tr_padmix_input(m, TR_PAD_DECK, deck, mix_t, &ch);
        if (ext >= 0 && i % 100 == 0) *re = tr_padmix_input(m, TR_PAD_EXT, ext, mix_t, &ch);
    }
}

static void test_padmix(void) {
    tr_padmix_t m;
    tr_pad_route_t d = TR_PAD_DROP, e = TR_PAD_DROP;
    mix_t = 5000;
    /* Only another controller (a browser on a PC): it is the first one. */
    memset(&m, 0, sizeof(m));
    mix_run(&m, -1, 0, 200, &d, &e);
    CHECK(e == TR_PAD_FIRST);
    /* One person: whichever is in use drives it, back and forth. */
    memset(&m, 0, sizeof(m));
    mix_run(&m, 1, -1, 1000, &d, &e);
    CHECK(d == TR_PAD_FIRST);
    mix_run(&m, 0, 0, 1000, &d, &e);
    CHECK(d == TR_PAD_FIRST && e == TR_PAD_DROP);
    mix_run(&m, 0, 1, 1000, &d, &e);
    CHECK(d == TR_PAD_DROP && e == TR_PAD_FIRST);
    mix_run(&m, 0, 0, 30000, &d, &e);
    CHECK(d == TR_PAD_DROP && e == TR_PAD_FIRST);
    mix_run(&m, 1, 0, 200, &d, &e);
    CHECK(d == TR_PAD_FIRST && e == TR_PAD_DROP && !m.two);
    /* A knock on the other one while playing isn't a second person. */
    mix_run(&m, 1, 1, 120, &d, &e);
    mix_run(&m, 1, 0, 300, &d, &e);
    CHECK(!m.two && m.holder == TR_PAD_DECK);
    /* Two people: the one who joins gets their own, and it stays that way. */
    mix_run(&m, 1, 0, 11000, &d, &e);
    mix_run(&m, 1, 1, 600, &d, &e);
    CHECK(m.two && d == TR_PAD_FIRST && e == TR_PAD_OWN);
    mix_run(&m, 0, 1, 60000, &d, &e);
    CHECK(d == TR_PAD_FIRST && e == TR_PAD_OWN);
    /* It is switched off: the Deck alone, then one person again. */
    CHECK(tr_padmix_gone(&m, TR_PAD_EXT) && !m.two);
    CHECK(!tr_padmix_gone(&m, TR_PAD_EXT));
    mix_run(&m, 1, -1, 100, &d, &e);
    CHECK(d == TR_PAD_FIRST);
    mix_run(&m, 0, 1, 1000, &d, &e);
    CHECK(e == TR_PAD_FIRST && d == TR_PAD_DROP);
    /* The holder goes away. */
    CHECK(tr_padmix_gone(&m, TR_PAD_EXT) && m.holder == TR_PAD_DECK);
    /* The Deck joins someone on the other controller. */
    memset(&m, 0, sizeof(m));
    mix_run(&m, 0, 1, 1000, &d, &e);
    mix_run(&m, 1, 1, 600, &d, &e);
    CHECK(m.two && e == TR_PAD_FIRST && d == TR_PAD_OWN);
    /* The same when they joined between two presses: who was there first stays player 1. */
    memset(&m, 0, sizeof(m));
    mix_run(&m, 0, 1, 1000, &d, &e);
    mix_run(&m, 0, 0, 400, &d, &e);
    mix_run(&m, 1, 0, 200, &d, &e);
    CHECK(m.holder == TR_PAD_DECK);
    mix_run(&m, 1, 1, 600, &d, &e);
    CHECK(m.two && e == TR_PAD_FIRST && d == TR_PAD_OWN);
    /* The Deck's link stops while a button is held: the other one can take over. */
    memset(&m, 0, sizeof(m));
    mix_run(&m, 1, 0, 1000, &d, &e);
    mix_run(&m, -1, 1, 1500, &d, &e);
    CHECK(e == TR_PAD_FIRST && !m.two);
    /* The viewer's own choice. */
    memset(&m, 0, sizeof(m));
    m.mode = TR_PADS_ONE;
    mix_run(&m, 1, 1, 3000, &d, &e);
    CHECK(!m.two && d == TR_PAD_FIRST && e == TR_PAD_DROP);
    m.mode = TR_PADS_TWO;
    mix_run(&m, 0, 0, 200, &d, &e);
    CHECK(m.two && d == TR_PAD_FIRST && e == TR_PAD_OWN);
    CHECK(tr_padmix_mode(&m, TR_PADS_AUTO) && !tr_padmix_mode(&m, TR_PADS_AUTO));
    mix_run(&m, 0, 1, 1000, &d, &e);
    CHECK(!m.two && e == TR_PAD_FIRST && d == TR_PAD_DROP);

    /* In use: not a drifting stick, not a thumb resting on one. */
    tr_gamepad_state_t st;
    memset(&st, 0, sizeof(st));
    st.axes[0] = 9000;
    CHECK(!tr_padmix_gamepad_active(&st));
    st.axes[3] = -20000;
    CHECK(tr_padmix_gamepad_active(&st));
    uint8_t r[64] = {1, 0, 9, 0x40};
    r[13] = 0xc0;
    CHECK(!tr_padmix_deck_active(r));
    r[10] = 0x10;
    CHECK(tr_padmix_deck_active(r));
}

static void test_new_pad(void) {
    tr_new_pad_t w;
    tr_gamepad_state_t none, a, out;
    memset(&none, 0, sizeof(none));
    a = none;
    a.buttons = 1u << TR_GP_A;
    /* The press that made the pad is over before a game has opened it. */
    tr_new_pad_start(&w, 1000);
    CHECK(tr_new_pad_put(&w, &a) && tr_new_pad_put(&w, &none));
    CHECK(!tr_new_pad_step(&w, 1000 + TR_PAD_OPEN_MS - 1, &out));
    CHECK(tr_new_pad_step(&w, 1500, &out) && out.buttons == a.buttons);
    CHECK(tr_new_pad_put(&w, &none) && !tr_new_pad_step(&w, 1500 + TR_PAD_PRESS_MS - 1, &out));
    CHECK(tr_new_pad_step(&w, 1500 + TR_PAD_PRESS_MS, &out) && out.buttons == 0);
    /* From here on nothing waits. */
    CHECK(!tr_new_pad_put(&w, &a) && !tr_new_pad_step(&w, 9000, &out));
    /* Quick taps right after it don't keep the button held. */
    tr_new_pad_start(&w, 1000);
    CHECK(tr_new_pad_put(&w, &a) && tr_new_pad_step(&w, 1500, &out));
    CHECK(tr_new_pad_put(&w, &none) && tr_new_pad_put(&w, &a) && tr_new_pad_put(&w, &none));
    CHECK(tr_new_pad_step(&w, 1580, &out) && out.buttons == 0 && !w.until);
    /* Still held: it stays held. A stick alone just arrives when the pad is ready. */
    tr_new_pad_start(&w, 1000);
    CHECK(tr_new_pad_put(&w, &a) && tr_new_pad_step(&w, 1500, &out) && out.buttons == a.buttons);
    CHECK(tr_new_pad_step(&w, 1580, &out) && out.buttons == a.buttons && !w.until);
    tr_new_pad_start(&w, 1000);
    none.axes[0] = 9000;
    CHECK(tr_new_pad_put(&w, &none) && tr_new_pad_step(&w, 1500, &out) && out.axes[0] == 9000 && !w.until);
}

static void test_rumble(void) {
    tr_rumble_t r;
    uint16_t st = 1, wk = 1;
    unsigned ms = 1;
    tr_rumble_init(&r);
    CHECK(!tr_rumble_step(&r, 1000, &st, &wk, &ms));
    r.fx[2].strong = 0x8000;
    r.fx[2].weak = 0x100;
    r.fx[2].length = 300;
    tr_rumble_play(&r, 2, 1, 1000);
    CHECK(tr_rumble_step(&r, 1000, &st, &wk, &ms) && st == 0x8000 && wk == 0x100 && ms == 300);
    CHECK(!tr_rumble_step(&r, 1200, &st, &wk, &ms));
    CHECK(tr_rumble_step(&r, 1300, &st, &wk, &ms) && st == 0 && wk == 0 && ms == 0);
    CHECK(!tr_rumble_step(&r, 9000, &st, &wk, &ms));
    /* No length: until stopped, said again every second. */
    r.fx[2].length = 0;
    tr_rumble_play(&r, 2, 1, 10000);
    CHECK(tr_rumble_step(&r, 10000, &st, &wk, &ms) && ms == 2000);
    CHECK(!tr_rumble_step(&r, 10900, &st, &wk, &ms));
    CHECK(tr_rumble_step(&r, 11000, &st, &wk, &ms) && st == 0x8000 && ms == 2000);
    tr_rumble_play(&r, 2, 0, 11500);
    CHECK(tr_rumble_step(&r, 11500, &st, &wk, &ms) && st == 0);
    tr_rumble_play(&r, 99, 1, 11500);
    /* The Deck's own command, there and back. */
    uint8_t d[64];
    tr_steamdeck_make_rumble(0x1234, 0xfedc, d);
    CHECK(tr_steamdeck_rumble(d, &st, &wk) && st == 0x1234 && wk == 0xfedc);
    d[0] = 0x8f;
    CHECK(!tr_steamdeck_rumble(d, &st, &wk));
}

static void touch_exec(const char *path) {
    FILE *f = fopen(path, "w");
    if (f) { fputs("#!/bin/sh\nexit 0\n", f); fclose(f); }
    chmod(path, 0755);
}

static void test_steam(void) {
    char root[] = "/tmp/tr-steam-XXXXXX";
    CHECK(mkdtemp(root) != NULL);
    char bin[256], home[256], sysfp[256], app[512], exe[512], p[512];
    snprintf(bin, sizeof(bin), "%s/bin", root);
    snprintf(home, sizeof(home), "%s/home", root);
    snprintf(sysfp, sizeof(sysfp), "%s/flatpak", root);
    mkdir(bin, 0755); mkdir(home, 0755); mkdir(sysfp, 0755);

    /* Nothing installed. */
    CHECK(tr_steam_detect_in(bin, home, sysfp, exe, sizeof(exe)) == TR_STEAM_NONE);

    /* A native steam on PATH. */
    snprintf(p, sizeof(p), "%s/steam", bin);
    touch_exec(p);
    CHECK(tr_steam_detect_in(bin, home, sysfp, exe, sizeof(exe)) == TR_STEAM_NATIVE);
    CHECK(strcmp(exe, p) == 0);
    const char *argv[6];
    CHECK(tr_steam_command(TR_STEAM_NATIVE, exe, argv) == 2);
    CHECK(strcmp(argv[0], p) == 0 && strcmp(argv[1], "steam://open/bigpicture") == 0 && argv[2] == NULL);
    unlink(p);

    /* A file that is not executable does not count. */
    FILE *f = fopen(p, "w"); if (f) fclose(f);
    chmod(p, 0644);
    CHECK(tr_steam_detect_in(bin, home, sysfp, exe, sizeof(exe)) == TR_STEAM_NONE);
    unlink(p);

    /* The Flatpak app needs flatpak itself on PATH too. */
    snprintf(app, sizeof(app), "%s/app", sysfp); mkdir(app, 0755);
    snprintf(app, sizeof(app), "%s/app/com.valvesoftware.Steam", sysfp); mkdir(app, 0755);
    CHECK(tr_steam_detect_in(bin, home, sysfp, exe, sizeof(exe)) == TR_STEAM_NONE);
    snprintf(p, sizeof(p), "%s/flatpak", bin);
    touch_exec(p);
    CHECK(tr_steam_detect_in(bin, home, sysfp, exe, sizeof(exe)) == TR_STEAM_FLATPAK);
    CHECK(tr_steam_command(TR_STEAM_FLATPAK, exe, argv) == 4);
    CHECK(strcmp(argv[1], "run") == 0 && strcmp(argv[2], "com.valvesoftware.Steam") == 0 &&
          strcmp(argv[3], "steam://open/bigpicture") == 0 && argv[4] == NULL);
    CHECK(tr_steam_command(TR_STEAM_NONE, exe, argv) == 0);
    CHECK(tr_steam_command(TR_STEAM_NATIVE, "", argv) == 0);

    /* No relaunch inside the gap, even if the clock steps back. */
    CHECK(tr_steam_gap_ok(0, 5, 60000));
    CHECK(!tr_steam_gap_ok(1000, 30000, 60000));
    CHECK(tr_steam_gap_ok(1000, 61000, 60000));
    CHECK(tr_steam_gap_ok(90000, 1000, 60000));

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    if (system(cmd) != 0) {}
}

static void test_steamdeck(void) {
    uint8_t r[64] = { 0x01, 0x00, 0x09, 0x40 };
    CHECK(tr_steamdeck_valid_input(r, 64));
    CHECK(!tr_steamdeck_valid_input(r, 63));
    r[2] = 0x01; /* not a Deck state report */
    CHECK(!tr_steamdeck_valid_input(r, 64));

    size_t dl = 0;
    const uint8_t *desc = tr_steamdeck_descriptor(&dl);
    CHECK(dl > 10 && desc[0] == 0x06 && desc[dl - 1] == 0xC0);

    uint8_t out[64];
    /* Attribute query: the real controller's reply is replayed verbatim. */
    uint8_t set83[64] = { 0x83, 0x00 };
    uint8_t attrs[64] = { 0x83, 0x05, 0x01, 0x05, 0x12, 0x00, 0x00, 0xAA };
    tr_steamdeck_feature_reply(set83, 64, attrs, 64, NULL, 0, out);
    CHECK(memcmp(out, attrs, 64) == 0);
    /* A leading report-ID byte on the SET is tolerated. */
    uint8_t set83id[65] = { 0x00, 0x83 };
    tr_steamdeck_feature_reply(set83id, 65, attrs, 64, NULL, 0, out);
    CHECK(out[0] == 0x83 && out[7] == 0xAA);
    /* Without one: generic attributes carrying the Deck product id. */
    tr_steamdeck_feature_reply(set83, 64, NULL, 0, NULL, 0, out);
    CHECK(out[0] == 0x83 && out[7] == 0x01 && out[8] == 0x05 && out[9] == 0x12);

    /* Serial query: cached reply only when the attribute index matches. */
    uint8_t setAE[64] = { 0xAE, 0x15, 0x01 };
    uint8_t serial[64] = { 0xAE, 0x15, 0x01, 'F', 'V', 'A', 'A' };
    tr_steamdeck_feature_reply(setAE, 64, NULL, 0, serial, 64, out);
    CHECK(memcmp(out, serial, 64) == 0);
    setAE[2] = 0x00;
    tr_steamdeck_feature_reply(setAE, 64, NULL, 0, serial, 64, out);
    CHECK(out[0] == 0xAE && out[2] == 0x00 && memcmp(out + 3, "TRDECK", 6) == 0);

    /* Settings, lizard mode, haptics: echoed as accepted. */
    uint8_t set87[64] = { 0x87, 0x03, 0x09, 0x00, 0x00 };
    tr_steamdeck_feature_reply(set87, 64, attrs, 64, serial, 64, out);
    CHECK(memcmp(out, set87, 64) == 0);
    tr_steamdeck_feature_reply(NULL, 0, NULL, 0, NULL, 0, out);
    CHECK(out[0] == 0 && out[63] == 0);
}

static void test_steam_running(void) {
    char dir[] = "/tmp/tr-proc-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "mkdir -p %s/45 %s/123 %s/self && printf 'steamwebhelper\\n' > %s/45/comm && printf 'bash\\n' > %s/123/comm", dir, dir, dir, dir, dir);
    CHECK(system(cmd) == 0);
    CHECK(!tr_steam_running_in(dir));
    snprintf(cmd, sizeof(cmd), "printf 'steam\\n' > %s/123/comm", dir);
    CHECK(system(cmd) == 0);
    CHECK(tr_steam_running_in(dir));
    CHECK(!tr_steam_running_in("/nonexistent-proc"));
    snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
    CHECK(system(cmd) == 0);
}

static void test_steam_close_games(void) {
    /* Two real processes: a "game" (SteamGameId in its environment) and an
     * unrelated one. Only the game is asked to end. They are looked up through a
     * directory linking to just these two, so a game being played on this
     * computer is never touched. */
    pid_t game = fork();
    if (game == 0) {
        char *const env[] = {"SteamGameId=730", NULL};
        execle("/bin/sleep", "sleep", "60", (char *)NULL, env);
        _exit(127);
    }
    pid_t other = fork();
    if (other == 0) {
        char *const env[] = {"SteamGameId=0", NULL}; /* 0 = no game */
        execle("/bin/sleep", "sleep", "60", (char *)NULL, env);
        _exit(127);
    }
    CHECK(game > 0 && other > 0);
    usleep(300000);
    char dir[] = "/tmp/tr-games-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    const pid_t both[2] = {game, other};
    for (int i = 0; i < 2; ++i) {
        char from[64], to[96];
        snprintf(from, sizeof(from), "/proc/%d", (int)both[i]);
        snprintf(to, sizeof(to), "%s/%d", dir, (int)both[i]);
        CHECK(symlink(from, to) == 0);
    }
    int pids[16];
    int n = tr_steam_signal_games_in(dir, 0, pids, 16); /* count only */
    bool saw_game = false, saw_other = false;
    for (int i = 0; i < n && i < 16; ++i) {
        if (pids[i] == game) saw_game = true;
        if (pids[i] == other) saw_other = true;
    }
    CHECK(saw_game && !saw_other);
    /* Who started it is still known after the host restarted, but not of a later run. */
    char note[64];
    snprintf(note, sizeof(note), "%s-note", dir);
    CHECK(!tr_steam_noted_game_in(dir, note));
    CHECK(tr_steam_note_game_in(dir, note) && tr_steam_noted_game_in(dir, note));
    FILE *nf = fopen(note, "w");
    CHECK(nf != NULL);
    if (nf) { fprintf(nf, "%d 1\n", (int)game); fclose(nf); } /* same pid, another process */
    CHECK(!tr_steam_noted_game_in(dir, note));
    CHECK(tr_steam_note_game_in(dir, note));
    CHECK(tr_steam_signal_games_in(dir, SIGTERM, NULL, 0) == 1);
    int st = 0;
    CHECK(waitpid(game, &st, 0) == game && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
    CHECK(!tr_steam_noted_game_in(dir, note) && unlink(note) == 0);
    CHECK(kill(other, 0) == 0); /* still alive */
    kill(other, SIGKILL);
    waitpid(other, &st, 0);
    for (int i = 0; i < 2; ++i) {
        char to[96];
        snprintf(to, sizeof(to), "%s/%d", dir, (int)both[i]);
        unlink(to);
    }
    rmdir(dir);
}

static void test_wayland_game(void) {
    char dir[] = "/tmp/tr-wayland-XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL);
    const char *const pid[] = {"71", "72"}, *const env[] = {"SteamGameId=236390", "HOME=/x"};
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, pid[i]);
        CHECK(mkdir(path, 0700) == 0);
        snprintf(path, sizeof(path), "%s/%s/environ", dir, pid[i]);
        FILE *f = fopen(path, "w");
        CHECK(f != NULL);
        if (f) { fputs(env[i], f); fputc(0, f); fclose(f); }
    }
#define GAME_X "u_str ESTAB 0 0 * 900 * 901 users:((\"aces\",pid=71,fd=9))\n" \
               "u_str ESTAB 0 0 @/tmp/.X11-unix/X0 901 * 900 users:((\"Xwayland\",pid=5,fd=8))\n"
#define TERMINAL "u_str ESTAB 0 0 * 501 * 500 users:((\"ptyxis\",pid=72,fd=5))\n" \
                 "u_str ESTAB 0 0 /run/user/1000/wayland-0 500 * 501 users:((\"gnome-shell\",pid=4,fd=7))\n"
    /* The client's line may come before or after the server's. */
    CHECK(tr_game_window_wayland_in(GAME_X TERMINAL "u_str ESTAB 0 0 * 701 * 700 users:((\"aces\",pid=71,fd=53))\n"
                                    "u_str ESTAB 0 0 /run/user/1000/wayland-0 700 * 701 users:((\"gnome-shell\",pid=4,fd=6))\n", dir));
    /* An X11 game next to a Wayland terminal is not a Wayland game. */
    CHECK(!tr_game_window_wayland_in(GAME_X TERMINAL, dir));
    CHECK(!tr_game_window_wayland_in("", dir));
    CHECK(!tr_game_window_wayland_in("u_str LISTEN 0 4096 /run/user/1000/wayland-0 30 * 0\n", dir));
    /* A Flatpak game that hides its processes: 71 is its helper, 73 the closed one. */
#define HIDDEN "u_str ESTAB 0 0 /run/user/1000/wayland-0 800 * 801 users:((\"gnome-shell\",pid=4,fd=6))\n" \
               "u_str ESTAB 0 0 * 801 * 800\n"
    const char *const app = "0::/user.slice/app.slice/app-flatpak-org.example.Game-1.scope\n";
    CHECK(!tr_game_window_wayland_in(HIDDEN, dir)); /* someone else's */
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, i ? "73" : "71");
        if (i) CHECK(mkdir(path, 0700) == 0);
        snprintf(path, sizeof(path), "%s/%s/cgroup", dir, i ? "73" : "71");
        FILE *f = fopen(path, "w");
        CHECK(f != NULL);
        if (f) { fputs(app, f); fclose(f); }
    }
    snprintf(path, sizeof(path), "%s/73/environ", dir);
    FILE *closed = fopen(path, "w");
    CHECK(closed != NULL);
    if (closed) fclose(closed);
    CHECK(!tr_game_window_wayland_in(HIDDEN, dir)); /* readable, and not a game */
    CHECK(chmod(path, 0) == 0);
    if (geteuid() != 0) CHECK(tr_game_window_wayland_in(HIDDEN, dir));
    CHECK(!tr_game_window_wayland_in(TERMINAL, dir)); /* no unnamed client */
    remove(path);
    snprintf(path, sizeof(path), "%s/73/cgroup", dir);
    remove(path);
    snprintf(path, sizeof(path), "%s/73", dir);
    remove(path);
    snprintf(path, sizeof(path), "%s/71/cgroup", dir);
    remove(path);
#undef HIDDEN
#undef GAME_X
#undef TERMINAL
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/%s/environ", dir, pid[i]);
        remove(path);
        snprintf(path, sizeof(path), "%s/%s", dir, pid[i]);
        remove(path);
    }
    remove(dir);
}

static void test_audio_gain(void) {
    enum { N = 960 };
    float pcm[N * 2];
    float level = 0.0f, max = 0.0f;
    /* Quiet sound: simply 3x louder. */
    for (int i = 0; i < N * 2; ++i) pcm[i] = (i / 2 % 48 < 24) ? 0.1f : -0.1f;
    tr_audio_apply_gain(pcm, N, 2, 3.0f, &level);
    CHECK(fabsf(pcm[N] - 0.3f) < 0.001f || fabsf(pcm[N] + 0.3f) < 0.001f);
    /* Then loud: turned down, not cut off, once the short ramp is over. */
    for (int k = 0; k < 3; ++k) {
        for (int i = 0; i < N * 2; ++i) pcm[i] = (i / 2 % 48 < 24) ? 0.6f : -0.6f;
        tr_audio_apply_gain(pcm, N, 2, 3.0f, &level);
    }
    for (int i = 0; i < N * 2; ++i) max = fmaxf(max, fabsf(pcm[i]));
    CHECK(max <= 0.95f && max > 0.85f);
    /* Quiet again: back to the asked level, step by step. */
    for (int k = 0; k < 40; ++k) {
        for (int i = 0; i < N * 2; ++i) pcm[i] = 0.1f;
        tr_audio_apply_gain(pcm, N, 2, 3.0f, &level);
        if (k == 0) CHECK(pcm[N * 2 - 1] < 0.2f);
    }
    CHECK(fabsf(pcm[N * 2 - 1] - 0.3f) < 0.001f);
    /* Full-scale sound at normal level is untouched. */
    level = 0.0f;
    for (int i = 0; i < N * 2; ++i) pcm[i] = 1.0f;
    tr_audio_apply_gain(pcm, N, 2, 1.0f, &level);
    CHECK(pcm[0] == 1.0f && pcm[N * 2 - 1] == 1.0f);
}

static void test_rec(void) {
    /* Typed text never reaches a recording. */
    CHECK(strcmp(tr_rec_key_name("KeyA"), "(character)") == 0);
    CHECK(strcmp(tr_rec_key_name("Digit7"), "(character)") == 0);
    CHECK(strcmp(tr_rec_key_name("Enter"), "Enter") == 0);
    static uint8_t in[5000], out[8000];
    for (size_t i = 0; i < sizeof(in); i++) in[i] = (uint8_t)(i * 7);
    tr_rec_ts_t ts = {{0}};
    int bad = 0;
    for (size_t len = 1; len <= sizeof(in); len += len < 600 ? 1 : 97) {
        const size_t n = tr_rec_ts_frame(&ts, out, sizeof(out), in, len, 123456, len % 2, false);
        size_t got = 0;
        if (!n || n % 188 || n > tr_rec_ts_size(len)) bad++;
        for (size_t p = 0; p < n; p += 188) {
            const uint8_t *k = out + p;
            if (k[0] != 0x47) bad++;
            if ((k[1] & 0x1f) != 1 || k[2]) continue; /* tables */
            size_t at = 4 + ((k[3] & 0x20) ? 1u + k[4] : 0) + ((k[1] & 0x40) ? 14 : 0);
            for (; at < 188; at++, got++) if (got >= len || k[at] != in[got]) bad++;
        }
        if (got != len) bad++;
    }
    CHECK(bad == 0);
    CHECK(tr_rec_ts_frame(&ts, out, 188, in, 4000, 0, true, false) == 0);
    char dir[64];
    CHECK(!tr_rec_dir(dir, sizeof(dir)));
}

/* The capture worker's loop on a simulated clock: the source draws on a 240 Hz screen every `src_us`
 * (0: only once), 20 s. Returns pictures sent; repeats and the longest wait of a new picture too. */
static int pace_run(int64_t src_us, int *repeats, int64_t *longest) {
    tr_pace_t p;
    tr_pace_init(&p, 60);
    int sent = 0, k = 0;
    bool pending = false;
    int64_t arrived = 0, next = 0;
    *repeats = 0;
    *longest = 0;
    for (int64_t now = 1000000; now < 21000000; now += 50) {
        int64_t t = now - 1000000;
        if (t >= next && (src_us || !k)) {
            pending = true;
            arrived = now;
            k++;
            /* Shown at the screen's next refresh, with uneven drawing time on top. */
            next = src_us ? (k * src_us + (k * 7919 % 13) * 200 + 4166) / 4167 * 4167 : 0;
        }
        if (pending && tr_pace_wait(&p, now) == 0) {
            tr_pace_sent(&p, now, false);
            if (now - arrived > *longest) *longest = now - arrived;
            pending = false;
            sent++;
        } else if (!pending && p.last && tr_pace_repeat(&p, now) == 0) {
            tr_pace_sent(&p, now, true);
            sent++;
            (*repeats)++;
        }
    }
    return sent;
}

static void test_pace(void) {
    int rep;
    int64_t w;
    int n = pace_run(16667, &rep, &w); /* a game at 60: every picture once, nothing extra, hardly delayed */
    printf("pace 60: %d sent, %d repeats, longest wait %lld us\n", n, rep, (long long)w);
    CHECK(n >= 1195 && n <= 1201 && rep <= 3 && w < 6000);
    n = pace_run(4167, &rep, &w); /* 240 fps: cut to 60 */
    CHECK(n >= 1195 && n <= 1201 && rep == 0);
    n = pace_run(33333, &rep, &w); /* 30 fps: filled up, never over */
    printf("pace 30: %d sent, %d repeats, longest wait %lld us\n", n, rep, (long long)w);
    CHECK(n >= 1100 && n <= 1201 && w < 12000);
    n = pace_run(0, &rep, &w); /* a still screen */
    CHECK(n >= 1190 && n <= 1201 && rep == n - 1);
}

/* The plain way to do it, which tr_scale_rgb32 has to match exactly. */
static void scale_plain(const uint8_t *src, uint32_t src_stride,
                                 uint32_t src_w, uint32_t src_h,
                                 uint8_t *dst, uint32_t dst_w, uint32_t dst_h) {
    for (uint32_t dy = 0; dy < dst_h; ++dy) {
        int64_t num_y = (2LL * (int64_t)dy + 1) * (int64_t)src_h - (int64_t)dst_h;
        if (num_y < 0) num_y = 0;
        int64_t max_y = 2LL * (int64_t)(src_h - 1U) * (int64_t)dst_h;
        if (num_y > max_y) num_y = max_y;
        int64_t pos_y = (num_y << 8) / (2LL * (int64_t)dst_h);
        uint32_t y0 = (uint32_t)(pos_y >> 8);
        uint32_t y1 = (y0 + 1U < src_h) ? (y0 + 1U) : (src_h - 1U);
        int wy = (int)(pos_y & 0xFF);
        int inv_wy = 256 - wy;

        const uint8_t *row0 = src + (size_t)y0 * src_stride;
        const uint8_t *row1 = src + (size_t)y1 * src_stride;
        uint8_t *out_row = dst + (size_t)dy * (size_t)dst_w * 4U;

        for (uint32_t dx = 0; dx < dst_w; ++dx) {
            int64_t num_x = (2LL * (int64_t)dx + 1) * (int64_t)src_w - (int64_t)dst_w;
            if (num_x < 0) num_x = 0;
            int64_t max_x = 2LL * (int64_t)(src_w - 1U) * (int64_t)dst_w;
            if (num_x > max_x) num_x = max_x;
            int64_t pos_x = (num_x << 8) / (2LL * (int64_t)dst_w);
            uint32_t x0 = (uint32_t)(pos_x >> 8);
            uint32_t x1 = (x0 + 1U < src_w) ? (x0 + 1U) : (src_w - 1U);
            int wx = (int)(pos_x & 0xFF);
            int inv_wx = 256 - wx;

            const uint8_t *p00 = row0 + (size_t)x0 * 4U;
            const uint8_t *p01 = row0 + (size_t)x1 * 4U;
            const uint8_t *p10 = row1 + (size_t)x0 * 4U;
            const uint8_t *p11 = row1 + (size_t)x1 * 4U;
            uint8_t *out = out_row + (size_t)dx * 4U;
            for (int c = 0; c < 3; ++c) {
                int top = p00[c] * inv_wx + p01[c] * wx;
                int bot = p10[c] * inv_wx + p11[c] * wx;
                out[c] = (uint8_t)((top * inv_wy + bot * wy + 32768) >> 16);
            }
            out[3] = 255;
        }
    }
}

static double scale_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void test_scale(void) {
    static const uint32_t sizes[][4] = {{2560, 1440, 1280, 720}, {1920, 1200, 1280, 800}, {642, 362, 1280, 800}, {101, 67, 50, 33}, {2, 2, 7, 5}};
    for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        const uint32_t *z = sizes[k];
        const uint32_t stride = z[0] * 4 + 64;
        uint8_t *src = malloc((size_t)stride * z[1]), *a = calloc(z[2] * z[3], 4), *b = calloc(z[2] * z[3], 4);
        uint32_t r = 1;
        for (size_t i = 0; i < (size_t)stride * z[1]; i++) src[i] = (uint8_t)((r = r * 1103515245u + 12345u) >> 16);
        const double t0 = scale_ms();
        scale_plain(src, stride, z[0], z[1], a, z[2], z[3]);
        const double t1 = scale_ms();
        tr_scale_rgb32(src, stride, z[0], z[1], b, z[2], z[3]);
        printf("scale %ux%u: %.1f ms, was %.1f\n", z[0], z[1], scale_ms() - t1, t1 - t0);
        CHECK(memcmp(a, b, (size_t)z[2] * z[3] * 4) == 0);
        free(src);
        free(a);
        free(b);
    }
}

int main(void) {
    test_scale();
    test_pace();
    test_rec();
    test_audio_gain();
    test_wayland_game();
    test_monitor_layout();
    test_gamepad();
    test_padmix();
    test_new_pad();
    test_rumble();
    test_steamdeck();
    test_steam();
    test_x11_helpers();
    test_desktop_decide();
    test_portal_helpers();
    test_user_dirs();
    test_clipwatch();
    test_uri_list();
    test_host_write_echo();
    test_keysym();
    test_utf8();
    test_pick_mime();
    test_button_codes();
    test_sw_convert();
    test_autostart_parse();
    test_steam_running();
    test_steam_close_games();
    if (g_fail) {
        fprintf(stderr, "[test_ubuntu_units] FAIL (%d of %d checks)\n", g_fail, g_checks);
        return 1;
    }
    printf("[test_ubuntu_units] PASS (%d checks)\n", g_checks);
    return 0;
}
