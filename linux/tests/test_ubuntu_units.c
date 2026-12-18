/*
 * Unit tests for the pure helpers of the Ubuntu desktop backends:
 * backend selection, keysym/UTF-8 text input, clipboard MIME choice, Mutter
 * button codes, BGRx->I420 conversion, systemd is-enabled parsing.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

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
#include "input/tr_steamdeck.h"
#include "input/tr_vusb_deck.h"
#include "tr_setup_controller.h"
#include <sys/socket.h>
#include <poll.h>
#include "host/tr_steam.h"
#include "host/tr_stream_watch.h"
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
    /* HCPC-like: landscape primary at 180 Hz, portrait (rotated) secondary at 75 Hz. */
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

/* The kernel's side of a USB/IP link: send CMD_SUBMIT / CMD_UNLINK, read replies. */
static void vu_put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }
static uint32_t vu_get32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static bool vu_read(int fd, uint8_t *b, size_t n) {
    size_t got = 0;
    while (got < n) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 2000) <= 0) return false;
        ssize_t k = recv(fd, b + got, n - got, 0);
        if (k <= 0) return false;
        got += (size_t)k;
    }
    return true;
}
static bool vu_submit(int fd, uint32_t seq, uint32_t dir, uint32_t ep, int32_t tlen, const uint8_t *setup,
                      const uint8_t *data, size_t dlen) {
    uint8_t h[48] = { 0 };
    vu_put32(h, 1); vu_put32(h + 4, seq); vu_put32(h + 8, 0x10002); vu_put32(h + 12, dir); vu_put32(h + 16, ep);
    vu_put32(h + 24, (uint32_t)tlen);
    vu_put32(h + 32, 0xffffffffu);
    if (setup) memcpy(h + 40, setup, 8);
    uint8_t buf[48 + 128];
    memcpy(buf, h, 48);
    if (dlen) memcpy(buf + 48, data, dlen);
    return send(fd, buf, 48 + dlen, MSG_NOSIGNAL) == (ssize_t)(48 + dlen);
}
/* Reply header + payload (actual_length bytes for an IN transfer). */
static int vu_reply(int fd, uint32_t *seq, int32_t *status, uint8_t *data, size_t cap, int expect_data) {
    uint8_t h[48];
    if (!vu_read(fd, h, 48)) return -1;
    if (seq) *seq = vu_get32(h + 4);
    if (status) *status = (int32_t)vu_get32(h + 20);
    uint32_t cmd = vu_get32(h);
    if (cmd != 3) return cmd == 4 ? 0 : -1;
    uint32_t actual = vu_get32(h + 24);
    if (expect_data && actual) {
        if (actual > cap || !vu_read(fd, data, actual)) return -1;
    }
    return (int)actual;
}
static int vu_control(int fd, uint32_t seq, const uint8_t setup[8], const uint8_t *out_data, size_t out_len,
                      int32_t *status, uint8_t *data, size_t cap) {
    bool in = setup[0] & 0x80;
    uint16_t wlen = (uint16_t)(setup[6] | (setup[7] << 8));
    if (!vu_submit(fd, seq, in ? 1 : 0, 0, wlen, setup, out_data, out_len)) return -1;
    return vu_reply(fd, NULL, status, data, cap, in);
}

static void test_vusb(void) {
    uint8_t dev[64], cfg[128];
    CHECK(tr_vusb_device_descriptor(dev, sizeof(dev)) == 18);
    CHECK(dev[8] == 0xde && dev[9] == 0x28 && dev[10] == 0x05 && dev[11] == 0x12);
    size_t cl = tr_vusb_config_descriptor(cfg, sizeof(cfg));
    CHECK(cl == 9 + 3 * 25 && cfg[2] == cl && cfg[4] == 3);
    CHECK(cfg[9 + 25 * 2 + 2] == 2 && cfg[9 + 25 * 2 + 5] == 3); /* interface 2 is HID */
    CHECK(cfg[9 + 25 * 2 + 9 + 6] == 0x22);
    CHECK(cfg[9 + 25 * 2 + 18 + 2] == 0x83);                     /* its endpoint */
    uint8_t str[64];
    CHECK(tr_vusb_string_descriptor(0, str, sizeof(str)) == 4);
    size_t sl = tr_vusb_string_descriptor(2, str, sizeof(str));
    CHECK(sl == 2 + 2 * strlen("Steam Deck Controller") && str[2] == 'S' && str[3] == 0);
    CHECK(tr_vusb_string_descriptor(9, str, sizeof(str)) == 0);

    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    uint8_t attrs[64] = { 0x83, 0x05, 0x01, 0x05, 0x12, 0x00, 0x00, 0xAA };
    tr_vusb_deck_t *d = tr_vusb_create_on_fd(sv[1], attrs, 64, NULL, 0);
    CHECK(d != NULL);
    int k = sv[0];
    uint8_t buf[256];
    int32_t st = 99;

    const uint8_t get_dev[8] = { 0x80, 6, 0, 1, 0, 0, 64, 0 };
    CHECK(vu_control(k, 1, get_dev, NULL, 0, &st, buf, sizeof(buf)) == 18 && st == 0 && buf[1] == 1);
    const uint8_t get_cfg_short[8] = { 0x80, 6, 0, 2, 0, 0, 9, 0 };
    CHECK(vu_control(k, 2, get_cfg_short, NULL, 0, &st, buf, sizeof(buf)) == 9 && buf[2] == cl);
    const uint8_t get_cfg[8] = { 0x80, 6, 0, 2, 0, 0, 255, 0 };
    CHECK(vu_control(k, 3, get_cfg, NULL, 0, &st, buf, sizeof(buf)) == (int)cl && memcmp(buf, cfg, cl) == 0);
    const uint8_t set_cfg[8] = { 0x00, 9, 1, 0, 0, 0, 0, 0 };
    CHECK(vu_control(k, 4, set_cfg, NULL, 0, &st, buf, sizeof(buf)) == 0 && st == 0);
    /* The controller interface's report descriptor is the Deck descriptor. */
    size_t dl = 0;
    const uint8_t *desc = tr_steamdeck_descriptor(&dl);
    const uint8_t get_rd[8] = { 0x81, 6, 0, 0x22, 2, 0, 255, 0 };
    CHECK(vu_control(k, 5, get_rd, NULL, 0, &st, buf, sizeof(buf)) == (int)dl && memcmp(buf, desc, dl) == 0);
    /* Keyboard and mouse interfaces exist too. */
    const uint8_t get_kbd[8] = { 0x81, 6, 0, 0x22, 0, 0, 255, 0 };
    CHECK(vu_control(k, 6, get_kbd, NULL, 0, &st, buf, sizeof(buf)) == 63 && buf[0] == 0x05);
    /* A request it does not know is stalled, not answered. */
    const uint8_t weird[8] = { 0xC0, 0x77, 0, 0, 0, 0, 8, 0 };
    CHECK(vu_control(k, 7, weird, NULL, 0, &st, buf, sizeof(buf)) == 0 && st == -32);

    /* Steam's command and reply over feature reports: 0x83 returns the real attributes. */
    uint8_t cmd83[64] = { 0x83 };
    const uint8_t set_rep[8] = { 0x21, 9, 0, 3, 2, 0, 64, 0 };
    CHECK(vu_control(k, 8, set_rep, cmd83, 64, &st, buf, sizeof(buf)) == 64 && st == 0);
    const uint8_t get_rep[8] = { 0xA1, 1, 0, 3, 2, 0, 64, 0 };
    CHECK(vu_control(k, 9, get_rep, NULL, 0, &st, buf, sizeof(buf)) == 64 && memcmp(buf, attrs, 64) == 0);
    /* Settings and lizard-mode commands are accepted and echoed. */
    uint8_t cmd81[64] = { 0x81 };
    CHECK(vu_control(k, 10, set_rep, cmd81, 64, &st, buf, sizeof(buf)) == 64 && st == 0);
    CHECK(vu_control(k, 11, get_rep, NULL, 0, &st, buf, sizeof(buf)) == 64 && buf[0] == 0x81);

    /* A state report with every byte distinct crosses unchanged, in both orders. */
    uint8_t rep[64];
    for (int i = 0; i < 64; i++) rep[i] = (uint8_t)(0xA0 ^ (i * 7));
    rep[0] = 0x01; rep[1] = 0x00; rep[2] = 0x09;
    CHECK(vu_submit(k, 20, 1, 3, 64, NULL, NULL, 0)); /* the kernel's read is waiting */
    usleep(50000);
    tr_vusb_input(d, rep, 64);
    uint32_t seq = 0;
    CHECK(vu_reply(k, &seq, &st, buf, sizeof(buf), 1) == 64 && seq == 20 && memcmp(buf, rep, 64) == 0);
    uint8_t rep2[64];
    memcpy(rep2, rep, 64);
    for (int i = 3; i < 64; i++) rep2[i] = (uint8_t)~rep[i];
    tr_vusb_input(d, rep2, 64);  /* no read waiting: kept ... */
    tr_vusb_input(d, rep, 64);   /* ... newest wins */
    CHECK(vu_submit(k, 21, 1, 3, 64, NULL, NULL, 0));
    CHECK(vu_reply(k, &seq, &st, buf, sizeof(buf), 1) == 64 && seq == 21 && memcmp(buf, rep, 64) == 0);
    /* A read buffer smaller than the report truncates; a bad report is ignored. */
    uint8_t bad[64] = { 0x02 };
    tr_vusb_input(d, bad, 64);
    CHECK(vu_submit(k, 22, 1, 3, 16, NULL, NULL, 0));
    usleep(50000);
    tr_vusb_input(d, rep2, 64);
    CHECK(vu_reply(k, &seq, &st, buf, sizeof(buf), 1) == 16 && seq == 22 && memcmp(buf, rep2, 16) == 0);
    /* Unlinking a read that is waiting cancels it. */
    CHECK(vu_submit(k, 23, 1, 3, 64, NULL, NULL, 0));
    usleep(50000);
    uint8_t ul[48] = { 0 };
    vu_put32(ul, 2); vu_put32(ul + 4, 24); vu_put32(ul + 20, 23);
    CHECK(send(k, ul, 48, MSG_NOSIGNAL) == 48);
    CHECK(vu_reply(k, &seq, &st, buf, sizeof(buf), 0) == 0 && seq == 24 && st == -104);
    tr_vusb_input(d, rep, 64); /* nothing waits: no reply, no crash */

    tr_vusb_stats_t stats;
    tr_vusb_stats(d, &stats);
    CHECK(stats.configured == 1 && stats.feature_sets == 2 && stats.feature_gets == 2 && stats.reports_out == 3);
    CHECK(tr_vusb_port(d) == -1);
    tr_vusb_destroy(d);
    close(sv[0]);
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
     * unrelated one. Only the game is asked to end. */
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
    int pids[16];
    int n = tr_steam_signal_games_in("/proc", 0, pids, 16); /* count only */
    bool saw_game = false, saw_other = false;
    for (int i = 0; i < n && i < 16; ++i) {
        if (pids[i] == game) saw_game = true;
        if (pids[i] == other) saw_other = true;
    }
    CHECK(saw_game && !saw_other);
    CHECK(tr_steam_signal_games_in("/proc", SIGTERM, NULL, 0) >= 1);
    int st = 0;
    CHECK(waitpid(game, &st, 0) == game && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM);
    CHECK(kill(other, 0) == 0); /* still alive */
    kill(other, SIGKILL);
    waitpid(other, &st, 0);
}

static void test_setup_controller(void) {
    CHECK(tr_setup_user_ok("owen"));
    CHECK(tr_setup_user_ok("a.b_c-d9"));
    CHECK(!tr_setup_user_ok(NULL) && !tr_setup_user_ok("") && !tr_setup_user_ok("root"));
    CHECK(!tr_setup_user_ok("-rf") && !tr_setup_user_ok("a b") && !tr_setup_user_ok("a;b") && !tr_setup_user_ok("a'b"));
    char r[1024];
    size_t n = tr_setup_udev_rules("owen", r, sizeof(r));
    CHECK(n > 0 && strstr(r, "chown owen /sys%p/attach /sys%p/detach") != NULL);
    CHECK(strstr(r, "KERNEL==\"vhci_hcd.0\"") != NULL && strstr(r, "uhid") != NULL);
    CHECK(tr_setup_udev_rules("a;b", r, sizeof(r)) == 0);
    CHECK(tr_setup_udev_rules("owen", r, 20) == 0);
}

static void test_stream_watch(void) {
    tr_watch_state_t w;
    memset(&w, 0, sizeof(w));
    CHECK(tr_watch_step(&w, 100, 50) == 0); /* first sample only primes */
    CHECK(tr_watch_step(&w, 160, 110) == 0); /* healthy */
    CHECK(tr_watch_step(&w, 220, 110) == 0); /* frames in, none out: 1 */
    CHECK(tr_watch_step(&w, 280, 110) == 0); /* 2 */
    CHECK(tr_watch_step(&w, 340, 110) == 1); /* 3: act */
    CHECK(tr_watch_step(&w, 400, 110) == 0); /* counting restarts */
    CHECK(tr_watch_step(&w, 460, 170) == 0); /* recovered */
    /* A still screen (few or no frames in) is not a stall. */
    for (int i = 0; i < 10; i++) CHECK(tr_watch_step(&w, 460 + (uint64_t)i, 170) == 0);
    /* An interrupted run of stalls does not add up. */
    memset(&w, 0, sizeof(w));
    tr_watch_step(&w, 0, 0);
    CHECK(tr_watch_step(&w, 60, 0) == 0);
    CHECK(tr_watch_step(&w, 120, 0) == 0);
    CHECK(tr_watch_step(&w, 180, 30) == 0);
    CHECK(tr_watch_step(&w, 240, 30) == 0);
    CHECK(tr_watch_step(&w, 300, 30) == 0);
    CHECK(tr_watch_step(&w, 360, 30) == 1);
}

int main(void) {
    test_monitor_layout();
    test_gamepad();
    test_steamdeck();
    test_vusb();
    test_setup_controller();
    test_steam_running();
    test_steam_close_games();
    test_stream_watch();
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
    if (g_fail) {
        fprintf(stderr, "[test_ubuntu_units] FAIL (%d of %d checks)\n", g_fail, g_checks);
        return 1;
    }
    printf("[test_ubuntu_units] PASS (%d checks)\n", g_checks);
    return 0;
}
