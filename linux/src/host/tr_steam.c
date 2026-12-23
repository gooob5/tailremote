#include "tr_steam.h"

#include "capture/tr_game_window.h"
#include "tr_proc.h"
#include "host/tr_rec.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define STEAM_URL "steam://open/bigpicture"
#define FLATPAK_ID "com.valvesoftware.Steam"
#define LAUNCH_GAP_MS 60000ULL
#define GAP_ENV "TAILREMOTE_STEAM_LAUNCH_GAP_MS" /* tests only */

static bool is_exec_file(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0;
}

static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Find name in the colon-separated list; out gets the full path. */
static bool find_in_path(const char *path_env, const char *name, char *out, size_t cap) {
    if (!path_env || !name) return false;
    const char *p = path_env;
    while (*p) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > 0 && p[0] == '/' && len < cap - strlen(name) - 2) {
            char cand[512];
            int n = snprintf(cand, sizeof(cand), "%.*s/%s", (int)len, p, name);
            if (n > 0 && (size_t)n < sizeof(cand) && is_exec_file(cand)) {
                snprintf(out, cap, "%s", cand);
                return true;
            }
        }
        if (!end) break;
        p = end + 1;
    }
    return false;
}

tr_steam_kind_t tr_steam_detect_in(const char *path_env, const char *home, const char *system_flatpak_dir,
                                   char *exe_out, size_t cap) {
    if (!exe_out || cap < 2) return TR_STEAM_NONE;
    exe_out[0] = '\0';
    char found[512];
    if (find_in_path(path_env, "steam", found, sizeof(found))) {
        snprintf(exe_out, cap, "%s", found);
        return TR_STEAM_NATIVE;
    }
    static const char *const fixed[] = {"/usr/games/steam", "/usr/bin/steam", "/snap/bin/steam"};
    if (!path_env || strstr(path_env, "/usr/bin") != NULL || path_env[0] == '\0') {
        for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
            if (is_exec_file(fixed[i])) {
                snprintf(exe_out, cap, "%s", fixed[i]);
                return TR_STEAM_NATIVE;
            }
        }
    }
    char app[512];
    bool have_app = false;
    if (home && home[0] == '/') {
        snprintf(app, sizeof(app), "%s/.local/share/flatpak/app/%s", home, FLATPAK_ID);
        have_app = is_dir(app);
    }
    if (!have_app) {
        snprintf(app, sizeof(app), "%s/app/%s", system_flatpak_dir ? system_flatpak_dir : "/var/lib/flatpak", FLATPAK_ID);
        have_app = is_dir(app);
    }
    if (have_app && find_in_path(path_env, "flatpak", found, sizeof(found))) {
        snprintf(exe_out, cap, "%s", found);
        return TR_STEAM_FLATPAK;
    }
    return TR_STEAM_NONE;
}

tr_steam_kind_t tr_steam_detect(char *exe_out, size_t cap) {
    return tr_steam_detect_in(getenv("PATH"), getenv("HOME"), NULL, exe_out, cap);
}

bool tr_steam_available(void) {
    char exe[512];
    return tr_steam_detect(exe, sizeof(exe)) != TR_STEAM_NONE;
}

int tr_steam_command(tr_steam_kind_t kind, const char *exe, const char *argv_out[6]) {
    if (!exe || !exe[0] || !argv_out) return 0;
    int n = 0;
    argv_out[n++] = exe;
    if (kind == TR_STEAM_FLATPAK) {
        argv_out[n++] = "run";
        argv_out[n++] = FLATPAK_ID;
    } else if (kind != TR_STEAM_NATIVE) {
        return 0;
    }
    argv_out[n++] = STEAM_URL;
    argv_out[n] = NULL;
    return n;
}

bool tr_steam_gap_ok(uint64_t last_ms, uint64_t now_ms, uint64_t min_gap_ms) {
    return last_ms == 0 || now_ms < last_ms || now_ms - last_ms >= min_gap_ms;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool spawn_detached(const char *const *argv);

static pthread_mutex_t g_bigpicture_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_bigpicture_ms; /* when it was last opened; 0 once closed */

bool tr_steam_launch_bigpicture(void) {
    char exe[512];
    tr_steam_kind_t kind = tr_steam_detect(exe, sizeof(exe));
    const char *argv[6];
    if (tr_steam_command(kind, exe, argv) == 0) return false;

    pthread_mutex_lock(&g_bigpicture_mu);
    uint64_t now = mono_ms();
    uint64_t gap = LAUNCH_GAP_MS;
    const char *gap_env = getenv(GAP_ENV);
    if (gap_env && gap_env[0]) gap = strtoull(gap_env, NULL, 10);
    if (!tr_steam_gap_ok(g_bigpicture_ms, now, gap)) {
        pthread_mutex_unlock(&g_bigpicture_mu);
        return false;
    }
    g_bigpicture_ms = now;
    pthread_mutex_unlock(&g_bigpicture_mu);

    return spawn_detached(argv);
}

/* Stopping a systemd service ends everything in its control group, forked away or not. */
static bool in_a_service(void) {
    char line[512] = {0};
    FILE *f = fopen("/proc/self/cgroup", "r");
    if (!f) return false;
    bool yes = fgets(line, sizeof(line), f) != NULL;
    fclose(f);
    line[strcspn(line, "\n")] = 0;
    size_t n = strlen(line);
    return yes && n > 8 && strcmp(line + n - 8, ".service") == 0;
}

static bool spawn_detached_env(const char *const *argv, const char *ename, const char *eval) {
    /* A scope of its own, so that Steam and the game outlive a restart of the host's service. */
    static const char *const scope[] = {"/usr/bin/systemd-run", "--user", "--scope", "--quiet", "--collect",
                                        "--slice=app.slice", "--"};
    enum { SCOPE_N = sizeof(scope) / sizeof(scope[0]) };
    const char *scoped[SCOPE_N + 17] = {0};
    size_t argc = 0;
    while (argv[argc]) argc++;
    bool use_scope = argc <= 16 && is_exec_file(scope[0]) && in_a_service();
    if (use_scope) {
        memcpy(scoped, scope, sizeof(scope));
        memcpy(scoped + SCOPE_N, argv, argc * sizeof(argv[0]));
    }
    /* Double fork: the host never has to reap Steam. */
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        pid_t pid2 = fork();
        if (pid2 != 0) _exit(pid2 < 0 ? 1 : 0);
        setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, 0);
            dup2(nul, 1);
            dup2(nul, 2);
            if (nul > 2) close(nul);
        }
        /* The host's listening socket among them: Steam would keep the port after the host ended. */
        tr_proc_close_fds_from(3);
        signal(SIGPIPE, SIG_DFL);
        if (ename) setenv(ename, eval, 1);
        if (use_scope) execv(scoped[0], (char *const *)scoped);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    int last = 0;
    while (argv[last + 1]) last++;
    fprintf(stderr, "[tailremote] steam: ran %s %s\n", argv[0], argv[last]);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool spawn_detached(const char *const *argv) { return spawn_detached_env(argv, NULL, NULL); }

bool tr_steam_spawn(const char *const *argv) { return spawn_detached(argv); }

/* ~/.config/tailremote/trprofile.py swaps in the game's settings for the Deck before it starts; its own
 * watcher puts this machine's settings back once the game has ended, whether or not the host still runs. */
static void profile_apply(const char *appid) {
    const char *home = getenv("HOME");
    char cmd[700], line[400];
    if (!home) return;
    snprintf(cmd, sizeof(cmd), "%s/.config/tailremote/trprofile.py", home);
    if (access(cmd, R_OK) != 0) return;
    snprintf(cmd, sizeof(cmd), "timeout 12 /usr/bin/python3 \"%s/.config/tailremote/trprofile.py\" apply %s 2>&1", home, appid);
    FILE *p = popen(cmd, "re");
    if (!p) return;
    while (fgets(line, sizeof(line), p)) {
        line[strcspn(line, "\r\n")] = 0;
        fprintf(stderr, "[tailremote] profile: %s\n", line);
    }
    pclose(p);
    snprintf(cmd, sizeof(cmd), "%s/.config/tailremote/trprofile.py", home);
    const char *argv[] = {"/usr/bin/python3", cmd, "watch", appid, NULL};
    (void)spawn_detached(argv);
}

void tr_steam_profile_restore(const char *appid) {
    const char *home = getenv("HOME");
    char script[600];
    if (!home || snprintf(script, sizeof(script), "%s/.config/tailremote/trprofile.py", home) >= (int)sizeof(script)) return;
    if (access(script, R_OK) != 0) return;
    const char *argv[] = {"/usr/bin/python3", script, "restore", appid, NULL};
    (void)spawn_detached(argv);
}

/* Apps the host starts itself, for the Steam Deck's own entries of games the host has outside Steam
 * (~/.config/tailremote/native-apps: "<numeric id> <absolute path> [args...]" per line).
 * They run with SteamGameId=<id>, so running, busy and close work as for Steam games.
 * Returns 1 started, 0 failed, -1 not a native app. */
static int launch_native(const char *appid) {
    const char *home = getenv("HOME");
    if (!home) return -1;
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/tailremote/native-apps", home);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[1024];
    int rc = -1;
    while (rc < 0 && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *save = NULL;
        char *tok = strtok_r(line, " \t", &save);
        if (!tok || tok[0] == '#' || strcmp(tok, appid) != 0) continue;
        const char *argv[16];
        int n = 0;
        while (n < 15 && (tok = strtok_r(NULL, " \t", &save)) != NULL) argv[n++] = tok;
        argv[n] = NULL;
        rc = (n > 0 && argv[0][0] == '/' && spawn_detached_env(argv, "SteamGameId", appid)) ? 1 : 0;
        fprintf(stderr, "[tailremote] steam: native app %s %s\n", appid, rc ? "started" : "failed to start");
    }
    fclose(f);
    return rc;
}

bool tr_steam_launch_app(const char *appid) {
 if (!appid || !appid[0] || strlen(appid) > 20) return false;
 for (const char *p = appid; *p; p++) if (*p < '0' || *p > '9') return false;
 profile_apply(appid);
 int nat = launch_native(appid);
 if (nat >= 0) return nat == 1;
 char exe[512], url[64]; const char *argv[6];
 tr_steam_kind_t kind = tr_steam_detect(exe, sizeof(exe));
 int argc = tr_steam_command(kind, exe, argv);
 if (argc <= 0) return false;
 snprintf(url, sizeof(url), "steam://rungameid/%s", appid);
 argv[argc - 1] = url;
 return spawn_detached(argv);
}
bool tr_steam_running_in(const char *proc_dir) {
    DIR *d = opendir(proc_dir);
    if (!d) return false;
    bool found = false;
    struct dirent *e;
    while (!found && (e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[300];
        snprintf(path, sizeof(path), "%s/%s/comm", proc_dir, e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        char comm[32] = {0};
        if (fgets(comm, sizeof(comm), f)) {
            comm[strcspn(comm, "\n")] = 0;
            found = strcmp(comm, "steam") == 0;
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

bool tr_steam_running(void) { return tr_steam_running_in("/proc"); }

void tr_steam_fps_cap(int fps) {
    static atomic_int last = -1;
    const char *home = getenv("HOME");
    char path[512];
    if (atomic_exchange(&last, fps) == fps || !home) return;
    snprintf(path, sizeof(path), "%s/.config/tailremote/mangohud.conf", home);
    FILE *f = fopen(path, "w");
    if (!f) return;
    char rec[600];
    if (fps > 0 && tr_rec_dir(rec, sizeof(rec))) {
        /* Every frame's time, for the recording. With no_display the log never starts, so: an empty, clear display. */
        fprintf(f, "legacy_layout=0\nalpha=0\nbackground_alpha=0\noutput_folder=%s\nautostart_log=1\nlog_interval=0\n", rec);
    } else {
        fprintf(f, "no_display\n");
    }
    fprintf(f, "fps_limit=%d\n", fps);
    fclose(f);
    fprintf(stderr, "[tailremote] steam: game frame limit %d\n", fps);
}

bool tr_steam_proc_gameid(const char *proc_dir, const char *pid, char *out, size_t cap) {
    char path[300];
    snprintf(path, sizeof(path), "%s/%s/environ", proc_dir, pid);
    FILE *f = fopen(path, "r"); /* only readable for this user's own processes */
    if (!f) return false;
    char *v = NULL;
    size_t n = 0;
    bool hit = false;
    while (!hit && getdelim(&v, &n, '\0', f) > 0) {
        if (strncmp(v, "SteamGameId=", 12) == 0 && v[12] && strcmp(v + 12, "0") != 0 && strlen(v + 12) < cap) {
            strcpy(out, v + 12);
            hit = true;
        }
    }
    free(v);
    fclose(f);
    return hit;
}

bool tr_steam_client_appid(const char *gameid, char *out, size_t cap) {
    unsigned long long id = strtoull(gameid, NULL, 10);
    bool shortcut = id > 0xffffffffULL && (id & 0xffffffffULL) == 0x02000000ULL;
    if (shortcut) snprintf(out, cap, "%llu", id >> 32);
    else snprintf(out, cap, "%s", gameid);
    return shortcut;
}

/* A game's window is asked to close first, so the game can save and end by itself; then its
 * processes are asked to end, and those still there after a grace period are forced. */
#define ASK_WINDOW_S 6
#define KILL_AFTER_S 25
#define KILL_MAX 256
typedef struct { int n; bool asked; int pid[KILL_MAX]; char id[KILL_MAX][24]; } kill_list_t;

static int kill_listed(const kill_list_t *k, int sig) {
    int n = 0;
    for (int i = 0; i < k->n; i++) {
        char pid[16], id[24];
        snprintf(pid, sizeof(pid), "%d", k->pid[i]);
        /* Same pid still carrying the same game id: not a reused pid or a new game. */
        if (tr_steam_proc_gameid("/proc", pid, id, sizeof(id)) && strcmp(id, k->id[i]) == 0 &&
            kill((pid_t)k->pid[i], sig) == 0)
            n++;
    }
    return n;
}

static void *kill_late_thread(void *p) {
    kill_list_t *k = (kill_list_t *)p;
    if (k->asked) {
        int left = k->n;
        for (int i = 0; i < ASK_WINDOW_S * 4 && left > 0; i++) {
            usleep(250 * 1000);
            left = kill_listed(k, 0);
        }
        if (left > 0) left = kill_listed(k, SIGTERM);
        fprintf(stderr, left ? "[tailremote] steam: asked %d game process(es) still there to end\n"
                             : "[tailremote] steam: the game closed by itself\n", left);
    }
    sleep(k->asked ? KILL_AFTER_S - ASK_WINDOW_S : KILL_AFTER_S);
    int n = kill_listed(k, SIGKILL);
    if (n) fprintf(stderr, "[tailremote] steam: forced %d game process(es) that did not close\n", n);
    free(k);
    return NULL;
}

/* False: the games still have to be asked to end by the caller. */
static bool kill_late(bool asked) {
    kill_list_t *k = (kill_list_t *)calloc(1, sizeof(*k));
    if (!k) return false;
    k->asked = asked;
    k->n = tr_steam_signal_games_in("/proc", 0, k->pid, KILL_MAX);
    if (k->n > KILL_MAX) k->n = KILL_MAX;
    for (int i = 0; i < k->n; i++) {
        char pid[16];
        snprintf(pid, sizeof(pid), "%d", k->pid[i]);
        (void)tr_steam_proc_gameid("/proc", pid, k->id[i], sizeof(k->id[i]));
    }
    pthread_t th;
    if (!k->n || pthread_create(&th, NULL, kill_late_thread, k) != 0) { free(k); return false; }
    pthread_detach(th);
    return asked;
}

int tr_steam_signal_games_in(const char *proc_dir, int sig, int *pids_out, int max) {
    DIR *d = opendir(proc_dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        long pid = strtol(e->d_name, NULL, 10);
        if (pid <= 1 || pid == (long)getpid()) continue;
        char id[24];
        if (!tr_steam_proc_gameid(proc_dir, e->d_name, id, sizeof(id))) continue;
        if (sig > 0 && kill((pid_t)pid, sig) != 0) continue;
        if (pids_out && n < max) pids_out[n] = (int)pid;
        n++;
    }
    closedir(d);
    return n;
}

int tr_steam_close_games(void) {
    const int n = tr_steam_signal_games_in("/proc", 0, NULL, 0);
    if (n == 0) return 0;
    if (kill_late(tr_game_window_close(tr_game_window_find()))) return n;
    return tr_steam_signal_games_in("/proc", SIGTERM, NULL, 0);
}

int tr_steam_close_session(void) {
    int n = tr_steam_close_games();
    char exe[512];
    const char *argv[6];
    tr_steam_kind_t kind = tr_steam_detect(exe, sizeof(exe));
    int argc = tr_steam_command(kind, exe, argv);
    if (argc > 0) {
        argv[argc - 1] = "steam://close/bigpicture";
        (void)spawn_detached(argv);
        pthread_mutex_lock(&g_bigpicture_mu);
        g_bigpicture_ms = 0; /* a viewer that comes right back gets it again */
        pthread_mutex_unlock(&g_bigpicture_mu);
    }
    fprintf(stderr, "[tailremote] steam: session over; asked %d game process(es) and Big Picture to close\n", n);
    return n;
}

/* When a process started (field 22 of its stat), 0 when it's gone. */
static unsigned long long proc_start(const char *proc_dir, int pid) {
    char path[300], b[1024];
    snprintf(path, sizeof(path), "%s/%d/stat", proc_dir, pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    const size_t n = fread(b, 1, sizeof(b) - 1, f);
    fclose(f);
    b[n] = 0;
    const char *q = strrchr(b, ')'); /* the name before it can hold anything */
    unsigned long long t = 0;
    if (!q || sscanf(q + 1, " %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &t) != 1) return 0;
    return t;
}

enum { NOTE_MAX = 64 };

bool tr_steam_note_game_in(const char *proc_dir, const char *path) {
    int pid[NOTE_MAX];
    int n = tr_steam_signal_games_in(proc_dir, 0, pid, NOTE_MAX);
    if (n > NOTE_MAX) n = NOTE_MAX;
    FILE *f = n > 0 ? fopen(path, "w") : NULL;
    if (!f) return false;
    for (int i = 0; i < n; i++) {
        const unsigned long long t = proc_start(proc_dir, pid[i]);
        if (t) fprintf(f, "%d %llu\n", pid[i], t);
    }
    return fclose(f) == 0;
}

bool tr_steam_noted_game_in(const char *proc_dir, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool yes = false;
    int pid;
    unsigned long long t;
    while (!yes && fscanf(f, "%d %llu", &pid, &t) == 2) yes = t && proc_start(proc_dir, pid) == t;
    fclose(f);
    return yes;
}
