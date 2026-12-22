#include "capture/tr_game_window.h"

#include "host/tr_steam.h"

#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_bool g_on;
static atomic_bool g_waiting;
static atomic_ullong g_big_picture; /* Big Picture's window, once seen */

void tr_capture_set_game_window(bool on) { atomic_store(&g_on, on); }
bool tr_capture_game_window(void) { return atomic_load(&g_on); }
void tr_capture_set_steam_waiting(bool on) { atomic_store(&g_waiting, on); }
bool tr_capture_steam_waiting(void) { return atomic_load(&g_waiting); }

static bool run(const char *cmd, char *out, size_t cap) {
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = 0;
    return pclose(p) == 0 && n > 0;
}

uint64_t tr_game_window_focused(uint64_t current) {
    char out[1024], cmd[128];
    if (!run("xprop -root _NET_ACTIVE_WINDOW 2>/dev/null", out, sizeof(out))) return 0;
    const char *h = strstr(out, "0x");
    uint64_t id = h ? strtoull(h, NULL, 16) : 0;
    if (!id) {
        /* A Wayland window has focus: the game, if one runs and Steam was on screen until now. */
        bool from_steam = !current || current == atomic_load(&g_big_picture);
        return from_steam && tr_steam_signal_games_in("/proc", 0, NULL, 0) > 0 ? 1 : 0;
    }
    snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_CLASS _NET_WM_PID WM_NAME 2>/dev/null", (unsigned long long)id);
    if (!run(cmd, out, sizeof(out))) return 0;
    if (strstr(out, "\"Steam Big Picture Mode\"")) {
        atomic_store(&g_big_picture, id);
        return id;
    }
    if (strstr(out, "\"steam_app_")) return id;
    const char *pid = strstr(out, "_NET_WM_PID(CARDINAL) = ");
    if (pid) {
        char num[16], game[24];
        snprintf(num, sizeof(num), "%ld", strtol(pid + 24, NULL, 10));
        if (tr_steam_proc_gameid("/proc", num, game, sizeof(game))) return id;
    }
    return 0;
}

uint64_t tr_game_window_find(void) {
    char list[4096], out[1024], cmd[128];
    if (!run("xprop -root _NET_CLIENT_LIST 2>/dev/null", list, sizeof(list))) return 0;
    uint64_t found = 0;
    for (const char *h = strstr(list, "0x"); h; h = strstr(h + 2, "0x")) {
        uint64_t id = strtoull(h, NULL, 16);
        snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_CLASS _NET_WM_PID 2>/dev/null", (unsigned long long)id);
        if (!run(cmd, out, sizeof(out))) continue;
        if (strstr(out, "\"steam_app_")) { found = id; continue; }
        const char *pid = strstr(out, "_NET_WM_PID(CARDINAL) = ");
        if (pid) {
            char num[16], game[24];
            snprintf(num, sizeof(num), "%ld", strtol(pid + 24, NULL, 10));
            if (tr_steam_proc_gameid("/proc", num, game, sizeof(game))) found = id;
        }
    }
    return found;
}

static int ignore_x_error(void *display, void *error) {
    (void)display;
    (void)error;
    return 0;
}

static bool is_steam_window(uint64_t id) {
    char out[512], cmd[128];
    snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_CLASS _NET_WM_STATE 2>/dev/null", (unsigned long long)id);
    return run(cmd, out, sizeof(out)) && strstr(out, "\"steam\"") && !strstr(out, "_NET_WM_STATE_HIDDEN");
}

uint64_t tr_game_window_steam(void) {
    char list[4096];
    if (run("xprop -root _NET_ACTIVE_WINDOW 2>/dev/null", list, sizeof(list))) {
        const char *h = strstr(list, "0x");
        uint64_t id = h ? strtoull(h, NULL, 16) : 0;
        if (id && is_steam_window(id)) return id;
    }
    if (!run("xprop -root _NET_CLIENT_LIST 2>/dev/null", list, sizeof(list))) return 0;
    uint64_t found = 0;
    for (const char *h = strstr(list, "0x"); h; h = strstr(h + 2, "0x")) {
        uint64_t id = strtoull(h, NULL, 16);
        if (is_steam_window(id)) found = id;
    }
    return found;
}

bool tr_game_window_rect(uint64_t window, int *x, int *y, int *w, int *h) {
    char out[1024], cmd[128];
    if (window <= 1) return false;
    snprintf(cmd, sizeof(cmd), "xwininfo -id 0x%llx 2>/dev/null", (unsigned long long)window);
    if (!run(cmd, out, sizeof(out))) return false;
    const char *px = strstr(out, "Absolute upper-left X:"), *py = strstr(out, "Absolute upper-left Y:");
    const char *pw = strstr(out, "Width:"), *ph = strstr(out, "Height:");
    if (!px || !py || !pw || !ph) return false;
    *x = atoi(px + 22);
    *y = atoi(py + 22);
    *w = atoi(pw + 6) & ~1;
    *h = atoi(ph + 7) & ~1;
    return *w >= 64 && *h >= 64;
}

/* XSetInputFocus, through libX11 loaded at run time. Mutter ignores _NET_ACTIVE_WINDOW from the host. */
void tr_game_window_refocus(uint64_t window) {
    if (window <= 1 || window == atomic_load(&g_big_picture)) return;
    static void *lib;
    if (!lib) lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    typedef int (*handler_fn)(void *, void *);
    void *(*open_d)(const char *) = (void *(*)(const char *))dlsym(lib, "XOpenDisplay");
    int (*close_d)(void *) = (int (*)(void *))dlsym(lib, "XCloseDisplay");
    handler_fn (*on_error)(handler_fn) = (handler_fn (*)(handler_fn))dlsym(lib, "XSetErrorHandler");
    int (*raise)(void *, unsigned long) = (int (*)(void *, unsigned long))dlsym(lib, "XRaiseWindow");
    int (*focus)(void *, unsigned long, int, unsigned long) =
        (int (*)(void *, unsigned long, int, unsigned long))dlsym(lib, "XSetInputFocus");
    int (*sync)(void *, int) = (int (*)(void *, int))dlsym(lib, "XSync");
    if (!open_d || !close_d || !on_error || !raise || !focus || !sync) return;
    void *d = open_d(NULL);
    if (!d) return;
    /* The window can close or be unmapped first: that error must not end the host. */
    handler_fn before = on_error(ignore_x_error);
    raise(d, (unsigned long)window);
    focus(d, (unsigned long)window, 2 /* RevertToParent */, 0 /* CurrentTime */);
    sync(d, 0);
    on_error(before);
    close_d(d);
}
