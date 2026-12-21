#include "capture/tr_game_window.h"

#include "host/tr_steam.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static atomic_bool g_on;
static atomic_ullong g_big_picture; /* Big Picture's window, once seen */

void tr_capture_set_game_window(bool on) { atomic_store(&g_on, on); }
bool tr_capture_game_window(void) { return atomic_load(&g_on); }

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
