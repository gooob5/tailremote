#include "capture/tr_game_window.h"

#include "host/tr_steam.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static atomic_bool g_on;
static atomic_bool g_waiting;
static atomic_bool g_drawn;
static atomic_ullong g_big_picture; /* Big Picture's window, once seen */

void tr_capture_set_game_window(bool on) { atomic_store(&g_on, on); }
bool tr_capture_game_window(void) { return atomic_load(&g_on); }
void tr_capture_set_game_drawn(bool on) { atomic_store(&g_drawn, on); }
bool tr_capture_game_drawn(void) { return atomic_load(&g_drawn); }
void tr_capture_set_steam_waiting(bool on) { atomic_store(&g_waiting, on); }
bool tr_capture_steam_waiting(void) { return atomic_load(&g_waiting); }

static bool run(const char *cmd, char *out, size_t cap) {
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = 0;
    return pclose(p) == 0 && n > 0;
}

/* The Flatpak a process runs in, as its control group; false outside one. Readable for every process. */
static bool flatpak_scope(const char *proc_dir, const char *pid, char *out, size_t cap) {
    char path[300];
    snprintf(path, sizeof(path), "%s/%s/cgroup", proc_dir, pid);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    const bool hit = fgets(out, (int)cap, f) && strstr(out, "/app-flatpak-");
    fclose(f);
    return hit;
}

/* A game in a Flatpak can keep its processes closed to us (Sober does): its client has no name then, and
 * no environment to read. The Flatpak's helpers do carry the game's id, in the same control group. */
static bool hidden_flatpak_game(const char *proc_dir) {
    enum { MAX = 8 };
    char scopes[MAX][256], scope[256], id[24], path[300];
    int n = 0;
    bool hidden = false;
    for (int pass = 0; pass < 2 && !hidden && (pass == 0 || n > 0); pass++) {
        DIR *d = opendir(proc_dir);
        if (!d) return false;
        struct dirent *e;
        while (!hidden && (e = readdir(d)) != NULL) {
            if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
            if (pass == 0) {
                if (n < MAX && tr_steam_proc_gameid(proc_dir, e->d_name, id, sizeof(id)) &&
                    flatpak_scope(proc_dir, e->d_name, scopes[n], sizeof(scopes[n]))) n++;
                continue;
            }
            if (!flatpak_scope(proc_dir, e->d_name, scope, sizeof(scope))) continue;
            snprintf(path, sizeof(path), "%s/%s/environ", proc_dir, e->d_name);
            FILE *f = fopen(path, "r");
            if (f) { fclose(f); continue; }
            for (int i = 0; i < n && !hidden; i++) hidden = errno == EACCES && strcmp(scopes[i], scope) == 0;
        }
        closedir(d);
    }
    return hidden;
}

/* `ss -xpH`: "u_str ESTAB 0 0 /run/user/1000/wayland-0 33521 * 33522 users:((...))" is the server's
 * end; the client's has the two numbers swapped and names the program. */
bool tr_game_window_wayland_in(const char *sockets, const char *proc_dir) {
    enum { MAX = 512 };
    unsigned long long clients[MAX], own = 0, peer = 0;
    char path[256];
    int n = 0;
    bool unnamed = false;
    for (const char *l = sockets; l && *l && n < MAX; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        if (sscanf(l, "%*s %*s %*s %*s %255s %llu %*s %llu", path, &own, &peer) != 3 || !peer) continue;
        const char *name = strrchr(path, '/');
        if (name && strncmp(name, "/wayland-", 9) == 0) clients[n++] = peer;
    }
    for (const char *l = sockets; n && l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        if (sscanf(l, "%*s %*s %*s %*s %255s %llu %*s %llu", path, &own, &peer) != 3) continue;
        int i = 0;
        while (i < n && clients[i] != own) i++;
        if (i == n) continue;
        const char *end = strchr(l, '\n');
        const char *users = strstr(l, "users:");
        if (!users || (end && users > end)) unnamed = true;
        for (const char *p = strstr(l, "pid="); p && (!end || p < end); p = strstr(p + 4, "pid=")) {
            char num[16], game[24];
            snprintf(num, sizeof(num), "%ld", strtol(p + 4, NULL, 10));
            if (tr_steam_proc_gameid(proc_dir, num, game, sizeof(game))) return true;
        }
    }
    return unnamed && hidden_flatpak_game(proc_dir);
}

/* Whether the game that runs draws through Wayland itself, without an X window. Only once it has been
 * connected for a few seconds: before its window opens, the desktop would show. Looks at most twice a second. */
static bool wayland_game(void) {
    static struct timespec looked, since;
    static bool found;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long ms = (now.tv_sec - looked.tv_sec) * 1000 + (now.tv_nsec - looked.tv_nsec) / 1000000;
    if (!looked.tv_sec || ms >= 500) {
        enum { CAP = 2 << 20 };
        char *all = malloc(CAP);
        const bool was = found;
        found = all && tr_steam_signal_games_in("/proc", 0, NULL, 0) > 0 && run("ss -xpH 2>/dev/null", all, CAP) &&
                tr_game_window_wayland_in(all, "/proc");
        free(all);
        if (found && !was) since = now;
        looked = now;
    }
    return found && now.tv_sec - since.tv_sec >= 4;
}

uint64_t tr_game_window_focused(void) {
    char out[1024], cmd[128];
    if (!run("xprop -root _NET_ACTIVE_WINDOW 2>/dev/null", out, sizeof(out))) return 0;
    const char *h = strstr(out, "0x");
    uint64_t id = h ? strtoull(h, NULL, 16) : 0;
    snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_CLASS _NET_WM_PID WM_NAME 2>/dev/null", (unsigned long long)id);
    /* A Wayland window has focus: none is named, or (GNOME 50) a bare placeholder without properties. */
    if (!id || !run(cmd, out, sizeof(out)) ||
        (strstr(out, "WM_CLASS:  not found") && strstr(out, "_NET_WM_PID:  not found") && strstr(out, "WM_NAME:  not found"))) {
        return wayland_game() ? 1 : 0;
    }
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

bool tr_game_window_rect(uint64_t window, int *x, int *y, int *w, int *h, uint64_t *surface) {
    char out[1024], cmd[128];
    if (window <= 1) return false;
    *surface = window;
    snprintf(cmd, sizeof(cmd), "xwininfo -id 0x%llx 2>/dev/null", (unsigned long long)window);
    if (!run(cmd, out, sizeof(out))) return false;
    const char *px = strstr(out, "Absolute upper-left X:"), *py = strstr(out, "Absolute upper-left Y:");
    const char *pw = strstr(out, "Width:"), *ph = strstr(out, "Height:");
    if (!px || !py || !pw || !ph) return false;
    *x = atoi(px + 22);
    *y = atoi(py + 22);
    *w = atoi(pw + 6) & ~1;
    *h = atoi(ph + 7) & ~1;
    /* A windowed Proton game draws its title bar and frame inside the window: the picture is the
     * large child window. Lines read "0xID (...): ()  WxH+x+y  +X+Y". */
    char tree[4096];
    snprintf(cmd, sizeof(cmd), "xwininfo -children -id 0x%llx 2>/dev/null", (unsigned long long)window);
    if (run(cmd, tree, sizeof(tree))) {
        const long whole = (long)*w * *h;
        for (const char *line = strstr(tree, "\n     0x"); line; line = strstr(line + 1, "\n     0x")) {
            const char *geo = strstr(line + 1, "  +");
            const char *end = strchr(line + 1, '\n');
            if (!geo || (end && geo > end)) continue;
            const char *size = geo;
            while (size > line + 1 && size[-1] != ' ') size--;
            int cw = 0, ch = 0, rx = 0, ry = 0, cx = 0, cy = 0;
            if (sscanf(size, "%dx%d+%d+%d +%d+%d", &cw, &ch, &rx, &ry, &cx, &cy) == 6 && rx >= 0 && ry >= 0 &&
                (long)cw * ch < whole && (long)cw * ch * 10 >= whole * 7) {
                *x = cx;
                *y = cy;
                *w = cw & ~1;
                *h = ch & ~1;
                *surface = strtoull(line + 1, NULL, 16);
                break;
            }
        }
    }
    return *w >= 64 && *h >= 64;
}

static int ignore_x_error(void *display, void *error) {
    (void)display;
    (void)error;
    return 0;
}


bool tr_game_window_visible(uint64_t window) {
    char out[2048], cmd[128];
    if (window <= 1) return true;
    snprintf(cmd, sizeof(cmd), "xwininfo -id 0x%llx 2>/dev/null", (unsigned long long)window);
    return run(cmd, out, sizeof(out)) && strstr(out, "IsViewable");
}

bool tr_game_window_real(uint64_t window) {
    char out[1024], cmd[160];
    if (window <= 1) return true;
    snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_CLASS _NET_WM_STATE _MOTIF_WM_HINTS 2>/dev/null",
             (unsigned long long)window);
    if (!run(cmd, out, sizeof(out))) return false;
    if (strstr(out, "\"steam\"") || strstr(out, "steamwebhelper")) return false; /* Steam and Big Picture */
    if (strstr(out, "_NET_WM_STATE_FULLSCREEN")) return true;
    /* A splash screen is a window that offers neither resizing nor minimizing. */
    const char *m = strstr(out, "_MOTIF_WM_HINTS(_MOTIF_WM_HINTS) = ");
    if (!m) return true;
    char *end = NULL;
    const unsigned long flags = strtoul(strchr(m, '=') + 1, &end, 16);
    if (!(flags & 1) || !end || *end != ',') return true;
    const unsigned long functions = strtoul(end + 1, NULL, 16);
    return (functions & (1 | 2 | 8)) != 0; /* all, resize, minimize */
}

static bool banners_marker(char *path, size_t cap) {
    const char *home = getenv("HOME");
    return home && snprintf(path, cap, "%s/.config/tailremote/banners-off", home) < (int)cap;
}

void tr_game_banners_off(void) {
    char path[512], was[32];
    if (!banners_marker(path, sizeof(path))) return;
    FILE *f = fopen(path, "r");
    if (f) { fclose(f); return; } /* already off */
    if (!run("gsettings get org.gnome.desktop.notifications show-banners 2>/dev/null", was, sizeof(was))) return;
    f = fopen(path, "w");
    if (!f) return;
    fputs(was, f);
    fclose(f);
    if (system("gsettings set org.gnome.desktop.notifications show-banners false") != 0) remove(path);
}

void tr_game_banners_restore(void) {
    char path[512], was[32] = "";
    if (!banners_marker(path, sizeof(path))) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    const bool on = fgets(was, sizeof(was), f) && strncmp(was, "true", 4) == 0;
    fclose(f);
    if (on && system("gsettings set org.gnome.desktop.notifications show-banners true") != 0) return;
    remove(path);
}

/* The start of XWindowAttributes, as far as map_state; the rest is padding. */
typedef struct {
    int x, y, width, height, border_width, depth;
    void *visual;
    unsigned long root;
    int class_, bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed, map_state;
    char rest[128];
} attributes_t;

bool tr_game_window_mapped(uint64_t window) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static void *d;
    static int (*attributes)(void *, unsigned long, attributes_t *);
    if (window <= 1) return true;
    pthread_mutex_lock(&mu);
    if (!d) {
        void *lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
        if (lib) {
            void *(*open_d)(const char *) = (void *(*)(const char *))dlsym(lib, "XOpenDisplay");
            void *(*on_error)(int (*)(void *, void *)) = (void *(*)(int (*)(void *, void *)))dlsym(lib, "XSetErrorHandler");
            attributes = (int (*)(void *, unsigned long, attributes_t *))dlsym(lib, "XGetWindowAttributes");
            if (open_d && on_error && attributes) {
                on_error(ignore_x_error);
                d = open_d(NULL);
            }
        }
    }
    attributes_t a = {0};
    const bool mapped = !d || (attributes(d, (unsigned long)window, &a) && a.map_state == 2 /* IsViewable */);
    pthread_mutex_unlock(&mu);
    return mapped;
}

/* The start of Xlib's XImage, up to the function that frees it. */
typedef struct image {
    int width, height, xoffset, format;
    char *data;
    int byte_order, bitmap_unit, bitmap_bit_order, bitmap_pad, depth, bytes_per_line, bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    char *obdata;
    void *(*create_image)(void);
    int (*destroy_image)(struct image *);
} image_t;

bool tr_game_window_painted(uint64_t surface) {
    static void *lib;
    if (!lib) lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return true;
    typedef int (*handler_fn)(void *, void *);
    void *(*open_d)(const char *) = (void *(*)(const char *))dlsym(lib, "XOpenDisplay");
    int (*close_d)(void *) = (int (*)(void *))dlsym(lib, "XCloseDisplay");
    handler_fn (*on_error)(handler_fn) = (handler_fn (*)(handler_fn))dlsym(lib, "XSetErrorHandler");
    int (*geometry)(void *, unsigned long, unsigned long *, int *, int *, unsigned *, unsigned *, unsigned *, unsigned *) =
        (int (*)(void *, unsigned long, unsigned long *, int *, int *, unsigned *, unsigned *, unsigned *, unsigned *))
            dlsym(lib, "XGetGeometry");
    image_t *(*get)(void *, unsigned long, int, int, unsigned, unsigned, unsigned long, int) =
        (image_t *(*)(void *, unsigned long, int, int, unsigned, unsigned, unsigned long, int))dlsym(lib, "XGetImage");
    unsigned long (*pixel)(image_t *, int, int) = (unsigned long (*)(image_t *, int, int))dlsym(lib, "XGetPixel");
    if (!open_d || !close_d || !on_error || !geometry || !get || !pixel) return true;
    void *d = open_d(NULL);
    if (!d) return true;
    on_error(ignore_x_error); /* kept: see tr_game_window_mapped */
    unsigned long root = 0;
    int gx = 0, gy = 0;
    unsigned w = 0, h = 0, border = 0, depth = 0;
    bool painted = true; /* a surface that cannot be read is not held back */
    if (geometry(d, (unsigned long)surface, &root, &gx, &gy, &w, &h, &border, &depth) && w >= 64 && h >= 6) {
        bool lit = false, read = false;
        for (unsigned row = 1; row <= 5 && !lit; row++) {
            image_t *im = get(d, (unsigned long)surface, 0, (int)(h * row / 6), w, 1, ~0UL, 2 /* ZPixmap */);
            if (!im) continue;
            read = true;
            for (unsigned x = 0; x < w && !lit; x += w / 64) lit = (pixel(im, (int)x, 0) & 0xffffffUL) != 0;
            im->destroy_image(im);
        }
        painted = lit || !read;
    }
    close_d(d);
    return painted;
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
    on_error(ignore_x_error); /* kept: see tr_game_window_mapped */
    raise(d, (unsigned long)window);
    focus(d, (unsigned long)window, 2 /* RevertToParent */, 0 /* CurrentTime */);
    sync(d, 0);
    close_d(d);
}

/* Start of Xlib's XClientMessageEvent, padded to a whole XEvent. */
typedef union {
    struct { int type; unsigned long serial; int send_event; void *display; unsigned long window, message_type; int format; long l[5]; } c;
    long pad[24];
} client_event_t;

void tr_game_window_move_y(uint64_t window, int dy) {
    char out[1024], cmd[128];
    if (window <= 1 || !dy) return;
    snprintf(cmd, sizeof(cmd), "xwininfo -id 0x%llx 2>/dev/null", (unsigned long long)window);
    if (!run(cmd, out, sizeof(out))) return;
    const char *px = strstr(out, "Absolute upper-left X:"), *py = strstr(out, "Absolute upper-left Y:");
    static void *lib;
    if (!lib) lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!px || !py || !lib) return;
    typedef int (*handler_fn)(void *, void *);
    void *(*open_d)(const char *) = (void *(*)(const char *))dlsym(lib, "XOpenDisplay");
    int (*close_d)(void *) = (int (*)(void *))dlsym(lib, "XCloseDisplay");
    handler_fn (*on_error)(handler_fn) = (handler_fn (*)(handler_fn))dlsym(lib, "XSetErrorHandler");
    unsigned long (*atom)(void *, const char *, int) = (unsigned long (*)(void *, const char *, int))dlsym(lib, "XInternAtom");
    unsigned long (*root)(void *) = (unsigned long (*)(void *))dlsym(lib, "XDefaultRootWindow");
    int (*send)(void *, unsigned long, int, long, client_event_t *) =
        (int (*)(void *, unsigned long, int, long, client_event_t *))dlsym(lib, "XSendEvent");
    int (*sync)(void *, int) = (int (*)(void *, int))dlsym(lib, "XSync");
    if (!open_d || !close_d || !on_error || !atom || !root || !send || !sync) return;
    void *d = open_d(NULL);
    if (!d) return;
    on_error(ignore_x_error);
    client_event_t e = { .c = { .type = 33 /* ClientMessage */, .window = (unsigned long)window, .format = 32 } };
    e.c.message_type = atom(d, "_NET_MOVERESIZE_WINDOW", 0);
    e.c.l[0] = 10 /* StaticGravity */ | 1 << 8 /* x */ | 1 << 9 /* y */ | 2 << 12 /* asked for by the user */;
    e.c.l[1] = atoi(px + 22);
    e.c.l[2] = atoi(py + 22) + dy;
    send(d, root(d), 0, 1L << 19 | 1L << 20 /* SubstructureNotify | SubstructureRedirect */, &e);
    sync(d, 0);
    close_d(d);
}

bool tr_game_window_close(uint64_t window) {
    if (window <= 1) return false;
    char out[1024], cmd[128];
    snprintf(cmd, sizeof(cmd), "xprop -id 0x%llx WM_PROTOCOLS 2>/dev/null", (unsigned long long)window);
    if (!run(cmd, out, sizeof(out)) || !strstr(out, "WM_DELETE_WINDOW")) return false;
    static void *lib;
    if (!lib) lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return false;
    typedef int (*handler_fn)(void *, void *);
    void *(*open_d)(const char *) = (void *(*)(const char *))dlsym(lib, "XOpenDisplay");
    int (*close_d)(void *) = (int (*)(void *))dlsym(lib, "XCloseDisplay");
    handler_fn (*on_error)(handler_fn) = (handler_fn (*)(handler_fn))dlsym(lib, "XSetErrorHandler");
    unsigned long (*atom)(void *, const char *, int) = (unsigned long (*)(void *, const char *, int))dlsym(lib, "XInternAtom");
    int (*send)(void *, unsigned long, int, long, client_event_t *) =
        (int (*)(void *, unsigned long, int, long, client_event_t *))dlsym(lib, "XSendEvent");
    int (*sync)(void *, int) = (int (*)(void *, int))dlsym(lib, "XSync");
    if (!open_d || !close_d || !on_error || !atom || !send || !sync) return false;
    void *d = open_d(NULL);
    if (!d) return false;
    on_error(ignore_x_error); /* kept: see tr_game_window_mapped */
    client_event_t e;
    memset(&e, 0, sizeof(e));
    e.c.type = 33; /* ClientMessage */
    e.c.window = (unsigned long)window;
    e.c.message_type = atom(d, "WM_PROTOCOLS", 0);
    e.c.format = 32;
    e.c.l[0] = (long)atom(d, "WM_DELETE_WINDOW", 0);
    const bool ok = send(d, (unsigned long)window, 0, 0, &e) != 0;
    sync(d, 0);
    close_d(d);
    return ok;
}
