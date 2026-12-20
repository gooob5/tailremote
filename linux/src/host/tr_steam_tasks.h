#pragma once
/*
 * Steam launch tasks for a game a viewer started (Steam Deck library, Remote Play style).
 *
 * Steam writes each step of a launch to logs/console_log.txt:
 *   [2026-12-18 22:14:38] GameAction [AppID 2835570, ActionID 34] : LaunchApp changed task to ShowEula with ""
 *   [...] GameAction [AppID 2835570, ActionID 34] : LaunchApp waiting for user response to ShowInterstitials ""
 *   [...] GameAction [AppID 2835570, ActionID 34] : LaunchApp continues with user response "..."
 * The Steam Deck client shows these steps while Remote Play starts a game, and shows the
 * host's question (EULA, launch options, cloud conflict) when Steam stops for one. This
 * follows the log for one app id and sends each change to the viewers as
 *   {"type":"game-state","state":"task","task":"ShowEula","waiting":true,"detail":"..."}
 * Header-only: included once, by tr_host_media.c.
 */

#include <pthread.h>
#include <stdatomic.h>
/* Steam on the host is waiting on the user (a launch question shown on the viewer). */
static atomic_bool g_steam_waiting;
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>

typedef void (*tr_task_send_fn)(void *ctx, const char *json);

typedef struct {
    char appid[24];
    char task[48];
    char detail[160];
    char action[16]; /* Steam's ActionID for this launch */
    bool waiting;
    bool failed;
    bool done;  /* Completed / Failed / Cancelled */
} tr_steam_task_state_t;

/* Parse one console_log line for appid. Returns true when the state changed. */
static bool tr_steam_task_line(tr_steam_task_state_t *t, const char *line) {
    char tag[48];
    snprintf(tag, sizeof(tag), "[AppID %s,", t->appid);
    const char *a = strstr(line, tag);
    if (!a) return false;
    const char *ai = strstr(a, "ActionID ");
    if (ai) {
        size_t n = strspn(ai + 9, "0123456789");
        if (n > 0 && n < sizeof(t->action)) { memcpy(t->action, ai + 9, n); t->action[n] = 0; }
    }
    const char *l = strstr(a, "LaunchApp ");
    if (!l) return false;
    l += 10;
    const char *q;
    if (strncmp(l, "changed task to ", 16) == 0) {
        l += 16;
        size_t n = strcspn(l, " \r\n");
        if (n == 0 || n >= sizeof(t->task)) return false;
        memcpy(t->task, l, n);
        t->task[n] = 0;
        t->detail[0] = 0;
        if ((q = strchr(l + n, '"'))) {
            size_t m = strcspn(q + 1, "\"\r\n");
            if (m >= sizeof(t->detail)) m = sizeof(t->detail) - 1;
            memcpy(t->detail, q + 1, m);
            t->detail[m] = 0;
        }
        t->waiting = false;
        t->failed = strcmp(t->task, "Failed") == 0;
        t->done = t->failed || strcmp(t->task, "Completed") == 0 || strcmp(t->task, "Cancelled") == 0;
        return true;
    }
    if (strncmp(l, "waiting for user response", 25) == 0) {
        const char *to = strstr(l, " to ");
        if (to) {
            to += 4;
            size_t n = strcspn(to, " \"\r\n");
            if (n > 0 && n < sizeof(t->task)) { memcpy(t->task, to, n); t->task[n] = 0; }
        }
        t->waiting = true;
        return true;
    }
    if (strncmp(l, "continues with user response", 28) == 0) {
        bool was = t->waiting;
        t->waiting = false;
        return was;
    }
    return false;
}

static void tr_steam_task_json(const tr_steam_task_state_t *t, char *out, size_t cap) {
    char d[2 * sizeof(t->detail)];
    size_t j = 0;
    for (size_t i = 0; t->detail[i] && j + 2 < sizeof(d); i++) {
        unsigned char c = (unsigned char)t->detail[i];
        if (c == '"' || c == '\\') d[j++] = '\\';
        d[j++] = c < 0x20 ? ' ' : (char)c;
    }
    d[j] = 0;
    snprintf(out, cap, "{\"type\":\"game-state\",\"state\":\"task\",\"task\":\"%s\",\"waiting\":%s,\"detail\":\"%s\"}",
             t->task, t->waiting ? "true" : "false", d);
}

static bool tr_steam_console_log_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    const char *roots[] = {"/.steam/steam", "/.local/share/Steam", "/.var/app/com.valvesoftware.Steam/.local/share/Steam"};
    struct stat sb;
    if (!home) return false;
    for (int r = 0; r < 3; r++) {
        snprintf(out, cap, "%s%s/logs/console_log.txt", home, roots[r]);
        if (stat(out, &sb) == 0) return true;
    }
    return false;
}

/* App id of a Steam game running for this user (environ SteamGameId), "" if none. */
static bool tr_steam_running_appid(char *out, size_t cap) {
    DIR *d = opendir("/proc");
    if (!d) return false;
    struct dirent *e;
    char p[300], buf[8192];
    out[0] = 0;
    while (!out[0] && (e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(p, sizeof(p), "/proc/%s/environ", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        size_t len = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        for (size_t i = 0; i < len;) {
            const char *v = buf + i;
            size_t vl = strnlen(v, len - i);
            if (strncmp(v, "SteamGameId=", 12) == 0 && v[12] && strcmp(v + 12, "0") != 0 && vl - 12 < cap) {
                memcpy(out, v + 12, vl - 12);
                out[vl - 12] = 0;
                break;
            }
            i += vl + 1;
        }
    }
    closedir(d);
    return out[0] != 0;
}

/* GNOME's lock screen is up (org.gnome.ScreenSaver.GetActive). */
static bool tr_host_screen_locked(void) {
    FILE *p = popen("gdbus call --session --dest org.gnome.ScreenSaver --object-path /org/gnome/ScreenSaver "
                    "--method org.gnome.ScreenSaver.GetActive 2>/dev/null", "r");
    if (!p) return false;
    char b[64] = "";
    if (!fgets(b, sizeof(b), p)) b[0] = 0;
    pclose(p);
    return strstr(b, "true") != NULL;
}

/* Local time of a console_log line ("[2026-12-18 22:14:38] ..."), 0 if none. */
static time_t tr_steam_line_time(const char *line) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (sscanf(line, "[%d-%d-%d %d:%d:%d]", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    return mktime(&tm);
}

/* Steam's own question for this launch (EULA, launch options, cloud), read from the host's Steam
 * through its local debug port by ~/.config/tailremote/trsteam.py, as one JSON line:
 *   {"type":"game-state","state":"prompt","request":"ShowEula","actionId":"34",...}
 * The viewer shows it as the Steam Deck's own Remote Play dialog and sends the answer back
 * (steam-prompt-answer). Missing helper or debug port: nothing is sent, and the viewer falls
 * back to showing the host's screen. */
static bool tr_steam_prompt_describe(const char *appid, const char *action, const char *task, char *out, size_t cap) {
    const char *home = getenv("HOME");
    char cmd[700];
    out[0] = 0;
    if (!home || strspn(appid, "0123456789") != strlen(appid) || strspn(action, "0123456789") != strlen(action) ||
        strspn(task, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != strlen(task) || !appid[0])
        return false;
    snprintf(cmd, sizeof(cmd), "timeout 8 python3 \"%s/.config/tailremote/trsteam.py\" describe %s %s %s 2>>/tmp/trsteam.err",
             home, appid, action[0] ? action : "0", task);
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    if (!fgets(out, (int)cap, p)) out[0] = 0;
    pclose(p);
    out[strcspn(out, "\r\n")] = 0;
    return out[0] == '{';
}

typedef struct {
    char appid[24];
    tr_task_send_fn send;
    void *ctx;
    atomic_bool *running; /* the app watch's flag: stop when it drops */
} tr_steam_tasks_arg_t;

static void *tr_steam_tasks_thread(void *p) {
    tr_steam_tasks_arg_t *a = (tr_steam_tasks_arg_t *)p;
    char path[600], line[1024], msg[400];
    tr_steam_task_state_t t;
    memset(&t, 0, sizeof(t));
    snprintf(t.appid, sizeof(t.appid), "%s", a->appid);
    FILE *f = NULL;
    long off = 0;
    if (tr_steam_console_log_path(path, sizeof(path)) && (f = fopen(path, "r"))) {
        /* Start a little before the end: the launch was asked for just now. */
        fseek(f, 0, SEEK_END);
        off = ftell(f) > 4096 ? ftell(f) - 4096 : 0;
        fseek(f, off, SEEK_SET);
        if (off && !fgets(line, sizeof(line), f)) clearerr(f); /* skip the partial line */
    }
    if (!f) fprintf(stderr, "[tailremote] steam: no console_log.txt; launch steps not reported\n");
    bool last_wait = false;
    bool locked = false;
    time_t t0 = time(NULL);
    int wait_ticks = 0;
    bool described = false;
    char prompt[8192];
    char last_task[48] = "";
    for (int i = 0; f && i < 20 * 60 * 60 && atomic_load(a->running); i++) {
        struct stat sb;
        if (stat(path, &sb) == 0 && sb.st_size < ftell(f)) { fseek(f, 0, SEEK_SET); } /* Steam restarted the log */
        bool changed = false;
        while (fgets(line, sizeof(line), f)) {
            if (!strchr(line, '\n')) { fseek(f, -(long)strlen(line), SEEK_CUR); break; } /* partial: retry */
            time_t lt = tr_steam_line_time(line);
            if (lt && lt < t0 - 3) continue; /* an earlier launch's steps, still in the backlog */
            if (tr_steam_task_line(&t, line)) changed = true;
        }
        clearerr(f);
        if (changed && (t.waiting != last_wait || strcmp(t.task, last_task) != 0)) {
            if (!t.waiting || strcmp(t.task, last_task) != 0) { wait_ticks = 0; described = false; }
            last_wait = t.waiting;
            atomic_store(&g_steam_waiting, t.waiting);
            snprintf(last_task, sizeof(last_task), "%s", t.task);
            tr_steam_task_json(&t, msg, sizeof(msg));
            a->send(a->ctx, msg);
            fprintf(stderr, "[tailremote] steam: launch step %s%s%s%s\n", t.task, t.waiting ? " (waiting on the user)" : "",
                    t.detail[0] ? ": " : "", t.detail);
        }
        /* Steam settles its own quick checks at once; a question still open after 1 s is the user's. */
        if (t.waiting && !described && ++wait_ticks >= 4) {
            described = true;
            if (tr_steam_prompt_describe(t.appid, t.action, t.task, prompt, sizeof(prompt))) {
                a->send(a->ctx, prompt);
                fprintf(stderr, "[tailremote] steam: sent Steam's %s question (action %s) to the viewer (%zu bytes)\n", t.task, t.action, strlen(prompt));
            } else {
                fprintf(stderr, "[tailremote] steam: no details for Steam's %s question (trsteam.py / debug port); viewer shows the host's screen\n", t.task);
            }
        }
        if (i % 4 == 0) {
            bool lk = tr_host_screen_locked();
            if (lk != locked) {
                locked = lk;
                a->send(a->ctx, lk ? "{\"type\":\"game-state\",\"state\":\"task\",\"task\":\"HostLocked\",\"waiting\":true,\"detail\":\"\"}"
                                   : "{\"type\":\"game-state\",\"state\":\"task\",\"task\":\"HostUnlocked\",\"waiting\":false,\"detail\":\"\"}");
                fprintf(stderr, "[tailremote] steam: the host screen %s during the launch\n", lk ? "locked" : "unlocked");
            }
        }
        if (t.done && strcmp(t.task, "Completed") == 0 && !locked) break; /* the game watch takes it from here */
        usleep(250 * 1000);
    }
    if (f) fclose(f);
    free(a);
    return NULL;
}

/* Follow appid's launch steps on a detached thread until *running drops or the launch ends. */
static void tr_steam_tasks_watch(const char *appid, tr_task_send_fn send, void *ctx, atomic_bool *running) {
    tr_steam_tasks_arg_t *a = (tr_steam_tasks_arg_t *)calloc(1, sizeof(*a));
    if (!a) return;
    snprintf(a->appid, sizeof(a->appid), "%s", appid);
    a->send = send;
    a->ctx = ctx;
    a->running = running;
    pthread_t th;
    if (pthread_create(&th, NULL, tr_steam_tasks_thread, a) != 0) { free(a); return; }
    pthread_detach(th);
}

/* Set while tr_host_teardown_session_lost tears a session down: the viewer vanished
 * (Deck asleep, Wi-Fi drop) rather than leaving, so its game keeps running, as with
 * Steam Remote Play, and the viewer picks it back up when it reconnects. */
static _Thread_local bool t_viewer_lost;
