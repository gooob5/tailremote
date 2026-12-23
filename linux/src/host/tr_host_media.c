#include "tr_host_internal.h"
#include "tr_proc.h"
#include "host/tr_rec.h"
#include "tr_steam.h"
#include "host/tr_mic.h"
#include "capture/tr_game_window.h"
#include "tr_steam_tasks.h"
#include "input/tr_gamepad.h"
#include "input/tr_steamdeck.h"
#include "transfer_pacer.h"

#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>
#include <dirent.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float read_le_f32(const uint8_t *p) {
    uint32_t u = read_le32(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static void on_encoded_packet(const tr_encoded_pkt_t *pkt, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !s->rtc || !pkt || !pkt->data || pkt->size == 0) return;

    if (s->first_video_pts_us == 0) s->first_video_pts_us = pkt->pts_us;
    int64_t delta_us = pkt->pts_us - s->first_video_pts_us;
    if (delta_us < 0) delta_us = 0;
    uint32_t rtp_ts = (uint32_t)(((uint64_t)delta_us * 90ULL) / 1000ULL);

    tailrtc_video_frame_t vf;
    memset(&vf, 0, sizeof(vf));
    vf.codec = (s->codec == TR_CODEC_HEVC) ? TAILRTC_CODEC_H265 : TAILRTC_CODEC_H264;
    vf.data = pkt->data;
    vf.len = pkt->size;
    vf.is_avcc = 0; /* Annex-B bitstream from tr_encoder */
    vf.rtp_timestamp_90khz = rtp_ts;
    vf.is_keyframe = pkt->is_keyframe ? 1 : 0;

    tailrtc_send_video_frame_ex(s->rtc, &vf);
    tr_rec_video(s, pkt->data, pkt->size, pkt->is_keyframe, s->codec == TR_CODEC_HEVC, s->frame_width, s->frame_height,
                 pkt->encode_ms, s->frame_repeat);
    atomic_fetch_add(&s->frames_encoded, 1);
    s->total_encode_sec += pkt->encode_ms / 1000.0;
}

static void on_capture_frame(const tr_frame_t *frame, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !frame || frame->width == 0 || frame->height == 0) return;
    if (!atomic_load(&s->connected) || atomic_load(&s->tearing_down)) return;

    pthread_mutex_lock(&s->media_mu);
    int cur_fps = s->fps > 0 ? s->fps : 60;
    uint32_t enc_w = frame->width;
    uint32_t enc_h = frame->height;
    tr_capture_fit_size(frame->width, frame->height, cur_fps,
                        &s->capture_limits, s->max_capture_width, s->max_capture_height,
                        &enc_w, &enc_h);

    if (!s->enc || s->frame_width != enc_w || s->frame_height != enc_h || s->enc_fps != cur_fps) {
        if (s->enc) {
            tr_encoder_destroy(s->enc);
            s->enc = NULL;
        }
        tr_encoder_cfg_t ecfg;
        memset(&ecfg, 0, sizeof(ecfg));
        ecfg.codec = s->codec;
        ecfg.width = enc_w;
        ecfg.height = enc_h;
        ecfg.fps = (uint32_t)cur_fps;
        ecfg.bitrate_bps = s->target_bitrate_bps > 0 ? s->target_bitrate_bps : s->max_bitrate_bps;
        ecfg.h264_profile_idc = 100; /* High profile */
        ecfg.h264_profile_iop = 0;

        s->enc = tr_encoder_create(&ecfg, on_encoded_packet, s);
        if (!s->enc) {
            snprintf(s->last_error, sizeof(s->last_error), "Hardware encoder initialization failed");
            pthread_mutex_unlock(&s->media_mu);
            return;
        }
        s->frame_width = enc_w;
        s->frame_height = enc_h;
        s->enc_fps = cur_fps;
        const char *bname = tr_encoder_backend_name(s->enc);
        snprintf(s->backend, sizeof(s->backend), "%s", bname ? bname : "hw");
        atomic_store(&s->force_idr, true);
    }

    bool idr = atomic_exchange(&s->force_idr, false);
    s->frame_repeat = frame->is_repeat;
    if (tr_encoder_encode(s->enc, frame, idr) != 0) {
        if (frame->is_dmabuf && s->cap) {
            atomic_store(&s->capture_dmabuf, false);
            tr_capture_disable_dmabuf(s->cap);
        } else {
            snprintf(s->last_error, sizeof(s->last_error), "Frame encode error");
        }
    } else {
        atomic_store(&s->capture_dmabuf, frame->is_dmabuf);
    }
    pthread_mutex_unlock(&s->media_mu);
}

static void on_audio_packet(const uint8_t *opus_data, size_t opus_len,
                            int64_t pts_us, void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !s->rtc || !opus_data || opus_len == 0) return;
    if (s->first_audio_pts_us == 0) s->first_audio_pts_us = pts_us;
    int64_t delta_us = pts_us - s->first_audio_pts_us;
    if (delta_us < 0) delta_us = 0;
    uint32_t rtp_ts = (uint32_t)(((uint64_t)delta_us * 48ULL) / 1000ULL);
    tailrtc_send_audio_packet(s->rtc, opus_data, opus_len, rtp_ts);
    tr_rec_audio(s, opus_data, opus_len);
}

static void on_rtc_connected(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || atomic_load(&s->tearing_down)) return;
    atomic_store(&s->connected, true);
    tr_rec_event(s, "host", "\"type\":\"connected\"");
    atomic_store(&s->disconnected_ms, 0);
    atomic_store(&s->force_idr, true);
    pthread_mutex_lock(&s->media_mu);
    if (!atomic_load(&s->tearing_down)) {
        if (!atomic_exchange(&s->pacer_active, true)) {
            tailhttp_pacer_session_started();
        }
        if (s->cap) {
            tr_capture_request_settle(s->cap);
        }
    }
    pthread_mutex_unlock(&s->media_mu);
    pthread_mutex_lock(&s->host->mu);
    tr_host_refresh_idle_inhibit_locked(s->host);
    pthread_mutex_unlock(&s->host->mu);
}

static void on_rtc_disconnected(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    atomic_store(&s->connected, false);
    atomic_store(&s->disconnected_ms, tr_host_now_ms());
    tr_rec_event(s, "host", "\"type\":\"disconnected\"");
    pthread_mutex_lock(&s->media_mu);
    if (atomic_exchange(&s->pacer_active, false)) {
        tailhttp_pacer_session_ended();
    }
    pthread_mutex_unlock(&s->media_mu);
    if (atomic_load(&s->tearing_down)) return;
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);
    if (in) {
        tr_input_release_all(in);
    }
    pthread_mutex_lock(&s->host->mu);
    tr_host_refresh_idle_inhibit_locked(s->host);
    pthread_mutex_unlock(&s->host->mu);
}

static void on_rtc_request_keyframe(void *userdata) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    atomic_store(&s->force_idr, true);
    tr_rec_event(s, "host", "\"type\":\"keyframe-asked\"");
    /* PLI/FIR on a static desktop: damage-driven capture (Mutter, screencopy
     * with damage) produces no new frame, so re-emit the last one to carry the
     * IDR. trylock: this callback may run inside a send under media_mu, in
     * which case the frame being encoded already picks up force_idr. */
    if (pthread_mutex_trylock(&s->media_mu) == 0) {
        if (s->cap) tr_capture_request_settle(s->cap);
        pthread_mutex_unlock(&s->media_mu);
    }
}

static void on_rtc_target_bitrate(void *userdata, uint32_t bitrate_bps) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s) return;
    pthread_mutex_lock(&s->media_mu);
    uint32_t cap = s->max_bitrate_bps > 0 ? s->max_bitrate_bps : bitrate_bps;
    uint32_t clamped = bitrate_bps < 300000u ? 300000u : bitrate_bps;
    if (cap > 0 && clamped > cap) {
        clamped = cap;
    }
    uint32_t effective_prev = (cap > 0 && s->target_bitrate_bps > cap) ? cap : s->target_bitrate_bps;
    const bool congested = tr_pacer_bitrate_dropped(effective_prev, clamped);
    s->target_bitrate_bps = clamped;
    if (s->enc) {
        tr_encoder_set_bitrate(s->enc, clamped);
    }
    pthread_mutex_unlock(&s->media_mu);
    if (clamped != effective_prev) tr_rec_event(s, "host", "\"type\":\"bitrate\",\"kbps\":%u", clamped / 1000);
    if (congested) {
        tailhttp_pacer_note_congestion();
    }
}

static void on_rtc_datachannel_open(void *userdata, const char *label) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !s->rtc || !label) return;
    if (strcmp(label, "input") == 0) {
        const char *msg = "{\"type\":\"cursor-embedded\",\"embedded\":false}";
        tailrtc_send_datachannel(s->rtc, msg, strlen(msg));
    }
}

/* Lower/upper hex to bytes; 0 on any bad digit or overflow. */
static size_t hex_decode(const char *hex, uint8_t *out, size_t cap) {
    size_t n = strlen(hex);
    if (n % 2 || n / 2 > cap) return 0;
    for (size_t i = 0; i < n / 2; i++) {
        unsigned v = 0;
        for (int k = 0; k < 2; k++) {
            char c = hex[2 * i + k];
            unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0')
                       : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
                       : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 16u;
            if (d > 15) return 0;
            v = v * 16 + d;
        }
        out[i] = (uint8_t)v;
    }
    return n / 2;
}

static atomic_bool g_app_watch;
static char g_watch_app[24];
static void watch_send(tr_host_t *host, const char *msg) {
    if (strlen(msg) < 1800) tr_rec_event(NULL, "steam", "\"type\":\"game\",\"msg\":%s", msg);
    pthread_mutex_lock(&host->mu);
    for (int k = 0; k < TR_MAX_SESSIONS; k++) {
        tr_session_t *o = host->sessions[k];
        if (o && o->rtc) tailrtc_send_datachannel(o->rtc, msg, strlen(msg));
    }
    pthread_mutex_unlock(&host->mu);
}
static long long acf_num(const char *line, const char *key) {
    const char *k = strstr(line, key);
    if (!k) return -1;
    const char *q = strchr(k + strlen(key), '"');
    return q ? atoll(q + 1) : -1;
}
/* 1 installed (or unknown), 0 not installed, 2 downloading/updating. */
static int app_install_state(const char *appid, long long *done, long long *total) {
    const char *home = getenv("HOME");
    const char *roots[] = {"/.steam/steam", "/.local/share/Steam", "/.var/app/com.valvesoftware.Steam/.local/share/Steam"};
    static char lib[32][512];
    int nlib = 0;
    char p[1100], line[1024];
    if (!home) return 1;
    for (int r = 0; r < 3 && nlib < 32; r++) {
        snprintf(p, sizeof(p), "%s%s/steamapps/libraryfolders.vdf", home, roots[r]);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        snprintf(lib[nlib++], 512, "%s%s", home, roots[r]);
        while (fgets(line, sizeof(line), f) && nlib < 32) {
            char *k = strstr(line, "\"path\"");
            char *a = k ? strchr(k + 6, '"') : NULL;
            char *b = a ? strchr(a + 1, '"') : NULL;
            if (b && b - a - 1 < 500) { memcpy(lib[nlib], a + 1, (size_t)(b - a - 1)); lib[nlib][b - a - 1] = 0; nlib++; }
        }
        fclose(f);
    }
    if (!nlib) return 1;
    for (int i = 0; i < nlib; i++) {
        snprintf(p, sizeof(p), "%s/steamapps/appmanifest_%s.acf", lib[i], appid);
        FILE *m = fopen(p, "r");
        if (!m) continue;
        long long flags = 0, v;
        *done = *total = 0;
        while (fgets(line, sizeof(line), m)) {
            if ((v = acf_num(line, "\"StateFlags\"")) >= 0) flags = v;
            if ((v = acf_num(line, "\"BytesDownloaded\"")) >= 0) *done = v;
            if ((v = acf_num(line, "\"BytesToDownload\"")) >= 0) *total = v;
        }
        fclose(m);
        return (flags & 4) && !(flags & 2) && !(flags & 1024) ? 1 : 2;
    }
    return 0;
}
/* A viewer started a game from the Deck's library: say when it's missing, downloading
 * (installs on the host first, then starts it), running and done, as Remote Play does. */
static atomic_bool g_launch_cancel;
static atomic_bool g_answer_cancel; /* the viewer backed out of Steam's launch question */
/* Steam's Vulkan shader pre-processing runs fossilize_replay; sig 0 only counts. */
static int shader_procs(int sig) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    struct dirent *e;
    int n = 0;
    char p[300], c[64];
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        snprintf(p, sizeof(p), "/proc/%s/comm", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        if (fgets(c, sizeof(c), f) && strncmp(c, "fossilize_repla", 15) == 0) {
            n++;
            if (sig) kill((pid_t)atoi(e->d_name), sig);
        }
        fclose(f);
    }
    closedir(d);
    return n;
}
static void task_send(void *h, const char *m) { watch_send((tr_host_t *)h, m); }
/* Busy: the viewer chose to quit the host's running game for its own; start it once that one has gone. */
static atomic_bool g_launch_after_quit;
static atomic_bool g_viewer_started; /* a viewer started the game the host runs */
static atomic_bool g_exit_requested; /* the viewer chose Exit: close the game and Big Picture */
static atomic_bool g_viewer_busy;    /* the viewer was only told the host is busy: its Exit is a cancel */
static atomic_bool g_keep_game;      /* Disconnect: leave what is running */
static atomic_bool g_close_forced;   /* "close the host's game" pressed on purpose, even one only joined */

/* The same across a restart of the host, for a game that keeps running meanwhile. */
static bool game_note(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) return false;
    snprintf(out, cap, "%s/tailremote-game", rt);
    return true;
}

static bool viewer_started(void) {
    char f[256];
    return atomic_load(&g_viewer_started) || (game_note(f, sizeof(f)) && tr_steam_noted_game_in("/proc", f));
}

static void viewer_started_no(void) {
    char f[256];
    atomic_store(&g_viewer_started, false);
    if (game_note(f, sizeof(f))) (void)unlink(f);
}

void tr_host_viewer_keep(void) { atomic_store(&g_keep_game, true); }

void tr_host_viewer_exit(void) {
    if (!atomic_load(&g_viewer_busy)) atomic_store(&g_exit_requested, true);
}

static atomic_int g_viewer_gen;

void tr_host_viewer_new(void) {
    atomic_fetch_add(&g_viewer_gen, 1);
    atomic_store(&g_keep_game, false);
    atomic_store(&g_exit_requested, false);
    atomic_store(&g_viewer_busy, false);
    atomic_store(&g_close_forced, false);
}

/* A viewer asked for Big Picture while a game ran: it opens when that game ends, or only black is left. */
static void *bigpicture_later_thread(void *p) {
    tr_host_t *host = (tr_host_t *)p;
    const int gen = atomic_load(&g_viewer_gen);
    for (int gone = 0; gone < 2;) {
        sleep(1);
        bool viewer = false;
        pthread_mutex_lock(&host->mu);
        if (!host->stopping && host->game_active) {
            for (int i = 0; i < TR_MAX_SESSIONS && !viewer; ++i) viewer = host->sessions[i] != NULL;
        }
        pthread_mutex_unlock(&host->mu);
        if (!viewer || atomic_load(&g_viewer_gen) != gen) return NULL;
        gone = tr_steam_signal_games_in("/proc", 0, NULL, 0) > 0 ? 0 : gone + 1;
    }
    fprintf(stderr, "[tailremote] steam: the game ended; opening Big Picture for the viewer\n");
    (void)tr_steam_launch_bigpicture();
    return NULL;
}

void tr_host_bigpicture_later(tr_host_t *host) {
    pthread_t t;
    if (pthread_create(&t, NULL, bigpicture_later_thread, host) == 0) pthread_detach(t);
}

/* Each launch from a viewer gets a new watch generation: an older watch (and its cancel)
 * stops as soon as a newer launch starts, so it can never touch the new game. */
static atomic_int g_watch_gen;
static atomic_bool g_task_run[8];
static bool watch_current(int gen) { return atomic_load(&g_watch_gen) == gen; }
/* Signal only the processes of one Steam app (environ SteamGameId=appid). */
static int signal_app_procs(const char *appid, int sig) {
    DIR *d = opendir("/proc");
    if (!d || !appid[0]) { if (d) closedir(d); return 0; }
    struct dirent *e;
    char id[24];
    int n = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        if (!tr_steam_proc_gameid("/proc", e->d_name, id, sizeof(id)) || strcmp(id, appid) != 0) continue;
        n++;
        if (sig) kill((pid_t)atoi(e->d_name), sig);
    }
    closedir(d);
    return n;
}
/* Run ~/.config/tailremote/trsteam.py with plain-word arguments; first output line in out. */
static bool trsteam_run(const char *verb, const char *appid, char *out, size_t cap) {
    const char *home = getenv("HOME");
    char cmd[700];
    if (out && cap) out[0] = 0;
    if (!home || !appid[0] || strspn(appid, "0123456789") != strlen(appid)) return false;
    snprintf(cmd, sizeof(cmd), "timeout 6 python3 \"%s/.config/tailremote/trsteam.py\" %s %s 2>>/tmp/trsteam.err", home, verb, appid);
    FILE *p = popen(cmd, "r");
    if (!p) return false;
    char tmp[4096];
    if (!fgets(tmp, sizeof(tmp), p)) tmp[0] = 0;
    pclose(p);
    tmp[strcspn(tmp, "\r\n")] = 0;
    if (out && cap) snprintf(out, cap, "%s", tmp);
    return tmp[0] == '{';
}
/* An app the host starts itself (~/.config/tailremote/native-apps), not through Steam. */
static bool is_native_app(const char *appid) {
    const char *home = getenv("HOME");
    char path[512], line[1024];
    size_t al = strlen(appid);
    if (!home || !al) return false;
    snprintf(path, sizeof(path), "%s/.config/tailremote/native-apps", home);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool hit = false;
    while (!hit && fgets(line, sizeof(line), f))
        hit = strncmp(line, appid, al) == 0 && (line[al] == ' ' || line[al] == '\t');
    fclose(f);
    return hit;
}
static void *app_watch_thread(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    char appid[24], msg[200];
    const int gen = atomic_load(&g_watch_gen);
    atomic_bool *task_run = &g_task_run[gen & 7];
    atomic_store(task_run, true);
    snprintf(appid, sizeof(appid), "%s", g_watch_app);
    char sst[4096], last_sst[4096] = "";
    time_t started_at = 0;
    long long done = 0, total = 0;
    int st = app_install_state(appid, &done, &total), last = -2, idle = 0;
    char cid[24];
    if (is_native_app(appid) || tr_steam_client_appid(appid, cid, sizeof(cid))) st = 1; /* no Steam install record: it's ready */
    bool waiting = st != 1, seen = false, reported = false;
    tr_capture_set_game_drawn(false);
    int gone = 0, cancel_ticks = 0, alone = 0;
    bool shaders = false;
    atomic_store(&g_launch_cancel, false);
    atomic_store(&g_answer_cancel, false);
    atomic_store(&g_steam_waiting, false);
    tr_capture_set_steam_waiting(false);
    atomic_store(&g_steam_shader_step, false);
    if (st == 0 && trsteam_run("status", appid, sst, sizeof(sst)) && strstr(sst, "\"installed\":true")) {
        /* No manifest found where we looked, but the host's Steam says it's installed: trust Steam. */
        fprintf(stderr, "[tailremote] steam: app %s has no manifest in the libraries read, but Steam says installed\n", appid);
        st = 1;
        waiting = false;
    }
    if (atomic_exchange(&g_launch_after_quit, false)) {
        /* Past the forced close (KILL_AFTER_S), so a game that ignores the request is gone too. */
        for (int w = 0; w < 64 && watch_current(gen) && tr_steam_signal_games_in("/proc", 0, NULL, 0) > 0; w++) usleep(500 * 1000);
        fprintf(stderr, "[tailremote] steam: previous game closed, starting %s\n", appid);
        (void)tr_steam_launch_app(appid);
    }
    tr_steam_tasks_watch(appid, task_send, host, task_run);
    fprintf(stderr, "[tailremote] steam: app %s install state %d\n", appid, st);
    for (int i = 0; i < 7200 && !host->stopping && watch_current(gen); i++) {
        if (waiting) {
            st = app_install_state(appid, &done, &total);
            if (st == 1) {
                waiting = false;
                watch_send(host, "{\"type\":\"game-state\",\"state\":\"installed\"}");
                fprintf(stderr, "[tailremote] steam: app %s installed, starting it\n", appid);
                (void)tr_steam_launch_app(appid);
                i = 0;
            } else if (st == 2) {
                int pct = total > 0 ? (int)(done * 100 / total) : 0;
                if (pct != last) {
                    last = pct;
                    snprintf(msg, sizeof(msg), "{\"type\":\"game-state\",\"state\":\"downloading\",\"done\":%lld,\"total\":%lld}", done, total);
                    watch_send(host, msg);
                }
                idle = 0;
            } else {
                if (last != -1) { last = -1; watch_send(host, "{\"type\":\"game-state\",\"state\":\"not-installed\"}"); }
                if (++idle > 300) break; /* nothing started in 10 minutes */
            }
            sleep(2);
            continue;
        }
        sleep(2);
        if (atomic_load(&g_launch_cancel) && !seen) {
            /* Exit pressed while Steam was still getting the game ready: cancel Steam's launch,
             * and stop only this app's processes (never another game's). */
            if (cancel_ticks == 0) (void)trsteam_run("cancel", appid, NULL, 0);
            int k = shader_procs(SIGTERM);
            int gm = signal_app_procs(appid, SIGTERM);
            if (k || gm || cancel_ticks == 0)
                fprintf(stderr, "[tailremote] steam: launch of %s cancelled (shaders %d, game %d)\n", appid, k, gm);
            if (++cancel_ticks >= 15) break;
            continue;
        }
        /* Steam's own view of the launch (install, update, launch step, running), for the
         * viewer's launch screen: sent when it changes, until the game is up. */
        if (!seen && !atomic_load(&g_steam_shader_step) && (i % 2 == 0) && trsteam_run("status", appid, sst, sizeof(sst)) && strcmp(sst, last_sst) != 0) {
            snprintf(last_sst, sizeof(last_sst), "%s", sst);
            watch_send(host, sst);
        }
        /* Only during this launch's own shader step: Steam also processes shaders in the background. */
        int sp = !seen && atomic_load(&g_steam_shader_step); /* the step, not the worker: it pauses between batches */
        if (sp > 0 && !shaders) {
            shaders = true;
            watch_send(host, "{\"type\":\"game-state\",\"state\":\"shaders\"}");
            fprintf(stderr, "[tailremote] steam: processing Vulkan shaders for %s\n", appid);
        } else if (sp == 0 && shaders) {
            shaders = false;
            watch_send(host, "{\"type\":\"game-state\",\"state\":\"launching\"}");
            fprintf(stderr, "[tailremote] steam: shaders done for %s\n", appid);
        }
        if (sp > 0) {
            i = 0;
            continue;
        }
        /* A launch question waits on the user: no time limit while it's open, as with Remote Play. */
        if (!seen && atomic_load(&g_steam_waiting)) i = 0;
        int n = tr_steam_signal_games_in("/proc", 0, NULL, 0);
        /* The question was declined, or everybody left it open: this launch is over, and a start at this
         * machine must not find the Deck's settings. */
        bool viewer = false;
        pthread_mutex_lock(&host->mu);
        for (int k = 0; k < TR_MAX_SESSIONS && !viewer; ++k) viewer = host->sessions[k] != NULL;
        pthread_mutex_unlock(&host->mu);
        alone = !viewer && atomic_load(&g_steam_waiting) ? alone + 1 : 0;
        if (!seen && n == 0 && (atomic_load(&g_answer_cancel) || alone >= 8)) {
            fprintf(stderr, "[tailremote] steam: launch of %s given up: %s\n", appid, alone ? "nobody is left to answer" : "declined");
            break;
        }
        if (n > 0) {
            if (!seen) {
                started_at = time(NULL);
                char f[256];
                if (atomic_load(&g_viewer_started) && game_note(f, sizeof(f))) (void)tr_steam_note_game_in("/proc", f);
                fprintf(stderr, "[tailremote] steam: the game a viewer started is running\n");
            }
            seen = true;
            /* The viewer keeps its launching screen until the game itself has drawn (90 s at most). */
            if (!reported && (!tr_capture_game_window() || tr_capture_game_drawn() || time(NULL) - started_at >= 90)) {
                reported = true;
                watch_send(host, "{\"type\":\"game-started\"}");
                fprintf(stderr, "[tailremote] steam: the game is on screen\n");
            }
            tr_capture_set_steam_waiting(false);
            gone = 0;
        } else if (!seen && i >= 90) {
            /* Steam never started the game in 3 minutes: say so, don't leave the viewer guessing. */
            watch_send(host, "{\"type\":\"game-state\",\"state\":\"not-started\"}");
            fprintf(stderr, "[tailremote] steam: app %s never started\n", appid);
            break;
        } else if (seen && ++gone >= 3) {
            snprintf(msg, sizeof(msg), "{\"type\":\"game-ended\",\"secs\":%lld}", (long long)(time(NULL) - started_at));
            watch_send(host, msg);
            viewer_started_no();
            fprintf(stderr, "[tailremote] steam: the game a viewer started has exited\n");
            break;
        }
    }
    tr_capture_set_steam_waiting(false);
    if (!seen && watch_current(gen)) tr_steam_profile_restore(appid); /* it didn't start: this PC's settings back at once */
    if (!seen && !atomic_load(&g_launch_cancel)) {
        /* The game never started: drop Steam's unanswered launch question (launch option, EULA),
         * or Steam ignores every later start of this game. */
        if (trsteam_run("cancel", appid, NULL, 0))
            fprintf(stderr, "[tailremote] steam: cancelled the unanswered launch of %s\n", appid);
    }
    atomic_store(task_run, false);
    if (watch_current(gen)) atomic_store(&g_app_watch, false);
    return NULL;
}

/* Rumble for one of the viewer's other controllers. */
static void send_pad_rumble(tr_session_t *s, unsigned index, uint16_t strong, uint16_t weak, unsigned ms) {
    char m[128];
    const int n = snprintf(m, sizeof(m), "{\"type\":\"pad-rumble\",\"index\":%u,\"strong\":%.3f,\"weak\":%.3f,\"ms\":%u}", index,
                           strong / 65535.0, weak / 65535.0, ms);
    if (!s->rtc || !atomic_load(&s->connected)) return;
    tailrtc_send_datachannel(s->rtc, m, (size_t)n);
    tr_rec_event(s, "input", "\"type\":\"rumble\",\"pad\":%u,\"strong\":%.2f,\"weak\":%.2f", index + 1, strong / 65535.0, weak / 65535.0);
}

/* Who has the first controller, when there are both? */
static bool pads_holder_is(tr_session_t *s, int who) {
    pthread_mutex_lock(&s->pad_mu);
    const bool r = s->padmix.holder == who && s->padmix.here[TR_PAD_EXT];
    pthread_mutex_unlock(&s->pad_mu);
    return r;
}

static void send_haptic(void *ctx, const uint8_t report[TR_DECK_REPORT]);

/* A game's rumble on one of the virtual Xbox pads (tr_gamepad's thread). */
static void on_pad_rumble(void *ctx, unsigned index, uint16_t strong, uint16_t weak, unsigned ms) {
    tr_session_t *s = (tr_session_t *)ctx;
    /* The extra pad, and the first one where there is no virtual Deck, are whoever has them now. */
    const bool ext_first = pads_holder_is(s, TR_PAD_EXT);
    const bool deck = index == TR_GAMEPAD_EXTRA ? ext_first : index == 0 && !ext_first && s->padmix.here[TR_PAD_DECK];
    if (deck) {
        uint8_t r[TR_DECK_REPORT];
        tr_steamdeck_make_rumble(strong, weak, r);
        send_haptic(s, r);
        return;
    }
    send_pad_rumble(s, index == TR_GAMEPAD_EXTRA ? 0 : index, strong, weak, ms);
}

static tr_gamepads_t *session_pads(tr_session_t *s) {
    if (!s->gamepads && tr_gamepad_available()) s->gamepads = tr_gamepads_create(on_pad_rumble, s);
    return s->gamepads;
}

/* The virtual Deck's haptics: rumble goes to the controller that is driving it. */
static void on_deck_haptic(void *ctx, const uint8_t report[TR_DECK_REPORT]) {
    tr_session_t *s = (tr_session_t *)ctx;
    uint16_t strong, weak;
    if (tr_steamdeck_rumble(report, &strong, &weak) && pads_holder_is(s, TR_PAD_EXT)) {
        pthread_mutex_lock(&s->pad_mu);
        s->rumble_strong = strong;
        s->rumble_weak = weak;
        s->rumble_ms = tr_host_now_ms();
        pthread_mutex_unlock(&s->pad_mu);
        send_pad_rumble(s, 0, strong, weak, strong | weak ? 2000 : 0);
        return;
    }
    send_haptic(ctx, report);
}

/* The first controller, whichever device that is here. */
static void first_pad(tr_session_t *s, const tr_gamepad_state_t *st) {
    if (s->steamdeck) tr_steamdeck_gamepad(s->steamdeck, st);
    else tr_gamepads_update(session_pads(s), 0, st);
}

/* The holder changed: nothing the last one held may stay held, and nothing keeps rumbling. */
static void pads_changed(tr_session_t *s, const tr_padmix_t *m) {
    static const tr_gamepad_state_t none;
    uint8_t stop[TR_DECK_REPORT];
    first_pad(s, &none);
    if (!m->two) tr_gamepads_remove(s->gamepads, TR_GAMEPAD_EXTRA);
    if (m->holder == TR_PAD_EXT) {
        tr_steamdeck_make_rumble(0, 0, stop);
        send_haptic(s, stop);
    } else {
        send_pad_rumble(s, 0, 0, 0, 0);
    }
    const char *who = m->holder == TR_PAD_EXT ? "the connected controller" : "the viewer's own controls";
    fprintf(stderr, "[tailremote] controller: %s: player 1%s\n", who, m->two ? "; the other one has its own (two people)" : "");
    tr_rec_event(s, "input", "\"type\":\"player1\",\"who\":\"%s\",\"two\":%d", m->holder == TR_PAD_EXT ? "controller" : "deck", m->two);
}

static tr_pad_route_t pads_route(tr_session_t *s, int who, bool active) {
    bool changed;
    pthread_mutex_lock(&s->pad_mu);
    const bool pair = s->padmix.here[!who];
    const tr_pad_route_t r = tr_padmix_input(&s->padmix, who, active, tr_host_now_ms(), &changed);
    const tr_padmix_t m = s->padmix;
    /* Steam says start and stop once each; the viewer's effects end by themselves, so a rumble that
     * lasts is told again, and one whose stop got lost ends anyway. */
    const uint16_t strong = s->rumble_strong, weak = s->rumble_weak;
    bool again = false;
    if (changed || m.holder != TR_PAD_EXT) s->rumble_strong = s->rumble_weak = 0;
    else if ((strong | weak) && tr_host_now_ms() - s->rumble_ms >= 1000) {
        s->rumble_ms = tr_host_now_ms();
        again = true;
    }
    pthread_mutex_unlock(&s->pad_mu);
    if (again) send_pad_rumble(s, 0, strong, weak, 2000);
    if (changed && pair) pads_changed(s, &m);
    return r;
}

static void send_haptic(void *ctx, const uint8_t report[TR_DECK_REPORT]) {
    tr_session_t *s = (tr_session_t *)ctx;
    char m[64 + 2 * TR_DECK_REPORT];
    int n = snprintf(m, sizeof(m), "{\"type\":\"deck-haptic\",\"data\":\"");
    for (int i = 0; i < TR_DECK_REPORT; i++) n += snprintf(m + n, sizeof(m) - (size_t)n, "%02x", report[i]);
    n += snprintf(m + n, sizeof(m) - (size_t)n, "\"}");
    if (s->rtc && atomic_load(&s->connected)) {
        tailrtc_send_datachannel(s->rtc, m, (size_t)n);
        tr_rec_event(s, "input", "\"type\":\"haptic\",\"id\":\"%02x%02x%02x%02x\"", report[0], report[1], report[2], report[3]);
        static atomic_uint sent;
        unsigned k = atomic_fetch_add(&sent, 1) + 1;
        if (k == 1 || k % 500 == 0)
            fprintf(stderr, "[tailremote] controller: %u haptic report(s) sent to the viewer (last 0x%02x)\n", k, report[0]);
    }
}

/* The one controller a game sees: a virtual Steam Deck (28DE:1205), made when the
 * session starts so it is there before the game. */
void tr_host_controller_start(tr_session_t *s) {
    pthread_mutex_lock(&s->media_mu);
    if (!s->steamdeck && !s->controller_failed && !atomic_load(&s->tearing_down)) {
        if (tr_steamdeck_available()) s->steamdeck = tr_steamdeck_create(NULL, 0, NULL, 0);
        tr_steamdeck_set_haptics(s->steamdeck, on_deck_haptic, s);
        if (s->steamdeck) fprintf(stderr, "[tailremote] controller: virtual Steam Deck 28DE:1205 created\n");
        else fprintf(stderr, "[tailremote] controller: no virtual USB for 28DE:1205 (vhci_hcd); FALLBACK to Xbox 360\n");
        s->controller_failed = !s->steamdeck;
    }
    pthread_mutex_unlock(&s->media_mu);
}

static void handle_json_input(tr_session_t *s, const char *data, size_t len) {
    tr_jv_t *root = tr_json_parse(data, len);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return;
    }
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);
    const char *type = tr_jv_str(tr_jv_get(root, "type"), "");
    if (strcmp(type, "pointer") == 0 && in) {
        const char *action = tr_jv_str(tr_jv_get(root, "action"), "");
        double x = tr_jv_num(tr_jv_get(root, "x"), 0.5);
        double y = tr_jv_num(tr_jv_get(root, "y"), 0.5);
        uint32_t btn = (uint32_t)tr_jv_i64(tr_jv_get(root, "button"), 0);
        tr_input_mouse_move(in, x, y);
        if (strcmp(action, "down") == 0 || strcmp(action, "up") == 0)
            tr_rec_event(s, "input", "\"type\":\"mouse\",\"down\":%d,\"button\":%u,\"x\":%.3f,\"y\":%.3f", action[0] == 'd', btn, x, y);
        if (strcmp(action, "down") == 0) tr_input_mouse_button(in, btn, true);
        else if (strcmp(action, "up") == 0) tr_input_mouse_button(in, btn, false);
    } else if (strcmp(type, "wheel") == 0 && in) {
        const tr_jv_t *jx = tr_jv_get(root, "x");
        const tr_jv_t *jy = tr_jv_get(root, "y");
        if (tr_jv_is_num(jx) && tr_jv_is_num(jy)) {
            tr_input_mouse_move(in, tr_jv_num(jx, 0.5), tr_jv_num(jy, 0.5));
        }
        double dx = tr_jv_num(tr_jv_get(root, "dx"), 0.0);
        double dy = tr_jv_num(tr_jv_get(root, "dy"), 0.0);
        tr_input_mouse_wheel(in, dx, dy);
    } else if (strcmp(type, "key") == 0 && in) {
        const char *action = tr_jv_str(tr_jv_get(root, "action"), "");
        const char *code = tr_jv_str(tr_jv_get(root, "code"), "");
        uint8_t mods = (uint8_t)tr_jv_i64(tr_jv_get(root, "modifiers"), 0);
        if (code[0]) {
            tr_rec_event(s, "input", "\"type\":\"key\",\"down\":%d,\"key\":\"%s\"", strcmp(action, "down") == 0, tr_rec_key_name(code));
            tr_input_key(in, code, strcmp(action, "down") == 0, mods);
        }
    } else if (strcmp(type, "steamdeck-hello") == 0) {
        /* Viewer opened its Steam Deck controller (WebHID): make the virtual
         * one, answering Steam's queries with the real controller's replies. */
        uint8_t attrs[TR_DECK_REPORT], serial[TR_DECK_REPORT];
        size_t al = hex_decode(tr_jv_str(tr_jv_get(root, "attrs"), ""), attrs, sizeof(attrs));
        size_t sl = hex_decode(tr_jv_str(tr_jv_get(root, "serial"), ""), serial, sizeof(serial));
        tr_host_controller_start(s);
        tr_steamdeck_set_ids(s->steamdeck, attrs, al, serial, sl);
    } else if (strcmp(type, "steamdeck-off") == 0) {
        /* Always on: the controller stays until the session ends. */
    } else if (strcmp(type, "rec") == 0) {
        tr_rec_viewer(s, data, len);
    } else if (strcmp(type, "rec-enable") == 0) {
        const bool on = tr_rec_set_enabled(tr_jv_bool(tr_jv_get(root, "on"), true));
        if (on && s->rec_kind) tr_rec_start(s, s->rec_kind); /* nothing to do if it already records */
        else if (!on) tr_rec_stop(s, "switched off");
        fprintf(stderr, "[tailremote] rec: recording streams is %s\n", on ? "on" : "off");
    } else if (strcmp(type, "steam-launch-app") == 0) {
  const char *appid = tr_jv_str(tr_jv_get(root, "appid"), "");
        /* Remote Play parity: the host already running another game -> ask the viewer (busy);
         * the same game -> stream it; force -> quit that one, then start this one. */
        char running[24] = "";
        bool force = tr_jv_bool(tr_jv_get(root, "force"), false);
        bool ok;
        (void)tr_steam_running_appid(running, sizeof(running));
        tr_host_viewer_new();
        if (running[0] && strcmp(running, appid) != 0 && !force) {
            char m[200];
            snprintf(m, sizeof(m), "{\"type\":\"game-state\",\"state\":\"busy\",\"running\":\"%s\"}", running);
            if (s->rtc) tailrtc_send_datachannel(s->rtc, m, strlen(m));
            fprintf(stderr, "[tailremote] steam: app %s asked for, but the host is running %s; asked the viewer\n", appid, running);
            atomic_store(&g_viewer_busy, true);
            ok = false;
        } else if (tr_capture_set_game_window(true), false) {
            ok = false;
        } else if (running[0] && strcmp(running, appid) == 0) {
            ok = true; /* already running: the watch reports it at once */
        } else if (running[0]) {
            int k = tr_steam_close_games();
            fprintf(stderr, "[tailremote] steam: closing %s (%d process(es)) for %s\n", running, k, appid);
            atomic_store(&g_launch_after_quit, true);
            atomic_store(&g_viewer_started, true);
            ok = true;
        } else {
            ok = tr_steam_launch_app(appid);
            if (ok) atomic_store(&g_viewer_started, true);
        }
        snprintf(g_watch_app, sizeof(g_watch_app), "%s", appid);
  fprintf(stderr, "[tailremote] steam: viewer asked to start app %s: %s\n", appid, ok ? "ok" : "refused");
        if (strspn(appid, "0123456789") == strlen(appid))
            tr_rec_event(s, "host", "\"type\":\"launch\",\"appid\":\"%s\",\"joined\":%d,\"ok\":%d", appid, running[0] && strcmp(running, appid) == 0, ok);
  if (ok && s->host) {
            /* A new launch replaces any earlier watch and its cancel (see g_watch_gen). */
            atomic_fetch_add(&g_watch_gen, 1);
            atomic_store(&g_launch_cancel, false);
            atomic_store(&g_app_watch, true);
            pthread_t t;
            if (pthread_create(&t, NULL, app_watch_thread, s->host) == 0) pthread_detach(t);
            else atomic_store(&g_app_watch, false);
        }
    } else if (strcmp(type, "steam-prompt-answer") == 0) {
        /* The Steam Deck answered Steam's launch question in its own dialog: apply it on
         * the host's Steam (trsteam.py, local debug port). Only known answers, plain words. */
        const char *appid = tr_jv_str(tr_jv_get(root, "appid"), "");
        const char *action = tr_jv_str(tr_jv_get(root, "action"), "");
        const char *kind = tr_jv_str(tr_jv_get(root, "kind"), "");
        const char *value = tr_jv_str(tr_jv_get(root, "value"), "");
        bool okk = strcmp(kind, "eula") == 0 || strcmp(kind, "option") == 0 || strcmp(kind, "cancel") == 0 ||
                   strcmp(kind, "continue") == 0 || strcmp(kind, "cloud") == 0;
        bool oka = appid[0] && strlen(appid) < 16 && strspn(appid, "0123456789") == strlen(appid) &&
                   strlen(action) < 16 && strspn(action, "0123456789") == strlen(action);
        bool okv = strlen(value) < 40 && strspn(value, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") == strlen(value);
        const char *home = getenv("HOME");
        if (okk && oka && okv && home) {
            char helper[512];
            snprintf(helper, sizeof(helper), "%s/.config/tailremote/trsteam.py", home);
            if (strcmp(kind, "cancel") == 0 && atomic_load(&g_app_watch) && strcmp(appid, g_watch_app) == 0) atomic_store(&g_answer_cancel, true);
            fprintf(stderr, "[tailremote] steam: viewer answered app %s action %s: %s %s\n", appid, action[0] ? action : "?", kind, value);
            pid_t pid = fork();
            if (pid == 0) {
                if (fork() == 0) {
                    tr_proc_close_fds_from(3);
                    execlp("timeout", "timeout", "15", "python3", helper, "answer", appid, action[0] ? action : "0", kind,
                           value[0] ? value : "-", (char *)NULL);
                    _exit(127);
                }
                _exit(0);
            } else if (pid > 0) {
                waitpid(pid, NULL, 0);
            }
        } else {
            fprintf(stderr, "[tailremote] steam: ignored a malformed launch answer from the viewer\n");
        }
 } else if (strcmp(type, "audio-gain") == 0) {
        tr_audio_set_gain(s->audio, tr_jv_num(tr_jv_get(root, "gain"), 1.0));
    } else if (strcmp(type, "steam-skip-shaders") == 0) {
        if (atomic_load(&g_app_watch)) {
            bool ok = trsteam_run("skip", g_watch_app, NULL, 0);
            fprintf(stderr, "[tailremote] steam: viewer skipped shader processing for %s: %s\n", g_watch_app, ok ? "sent" : "failed");
        }
    } else if (strcmp(type, "steam-close-game") == 0) {
        char joined[24] = "";
        const bool force = tr_jv_bool(tr_jv_get(root, "force"), false);
        if (atomic_load(&g_viewer_busy) && force) {
            /* "Close it and launch mine" from the busy question: only the game goes, the
             * viewer stays for its own launch. */
            atomic_store(&g_viewer_busy, false);
            int n = tr_steam_close_games();
            fprintf(stderr, "[tailremote] steam: viewer chose to close the host's game; signalled %d process(es)\n", n);
        } else if (atomic_load(&g_viewer_busy)) {
            fprintf(stderr, "[tailremote] steam: close ignored: the viewer never joined the host's game\n");
        } else if (!force && !viewer_started() &&
                   tr_steam_running_appid(joined, sizeof(joined))) {
            /* Remote Play parity: leaving a game that was only joined leaves it running. */
            fprintf(stderr, "[tailremote] steam: viewer left the joined game %s; left running\n", joined);
        } else {
            atomic_store(&g_close_forced, force);
            tr_host_viewer_exit();
            if (atomic_load(&g_app_watch)) atomic_store(&g_launch_cancel, true);
            int n = tr_steam_close_games();
            fprintf(stderr, "[tailremote] steam: viewer asked to close the game; signalled %d process(es)\n", n);
        }
    } else if (strcmp(type, "gamepad-off") == 0) {
        int64_t idx = tr_jv_i64(tr_jv_get(root, "index"), -1);
        if (idx == 0) {
            pthread_mutex_lock(&s->pad_mu);
            const bool changed = tr_padmix_gone(&s->padmix, TR_PAD_EXT);
            const tr_padmix_t m = s->padmix;
            pthread_mutex_unlock(&s->pad_mu);
            if (changed) pads_changed(s, &m);
        }
        if (idx >= 0 && idx < TR_GAMEPAD_MAX) {
            /* Without a virtual Deck the first pad stays for the viewer's own controls. */
            if (idx > 0 || !s->padmix.here[TR_PAD_DECK]) tr_gamepads_remove(s->gamepads, (unsigned)idx);
            if (s->pads_seen & (1u << idx)) tr_rec_event(s, "input", "\"type\":\"pad-gone\",\"pad\":%d", (int)idx + 1);
            s->pads_seen &= ~(1u << idx);
        }
    } else if (strcmp(type, "pad-players") == 0) {
        /* The viewer's choice for its own controls next to a connected controller. */
        const char *mode = tr_jv_str(tr_jv_get(root, "mode"), "auto");
        pthread_mutex_lock(&s->pad_mu);
        const bool changed = tr_padmix_mode(&s->padmix, strcmp(mode, "one") == 0 ? TR_PADS_ONE : strcmp(mode, "two") == 0 ? TR_PADS_TWO : TR_PADS_AUTO);
        const tr_padmix_t m = s->padmix;
        pthread_mutex_unlock(&s->pad_mu);
        if (changed) pads_changed(s, &m);
    } else if (strcmp(type, "text") == 0 && in) {
        /* Soft keyboard / IME commit text (web/input-touch.js). */
        const char *text = tr_jv_str(tr_jv_get(root, "text"), "");
        if (text[0]) {
            tr_input_text(in, text);
        }
    }
    tr_json_free(root);
}

/* No virtual Deck: an Xbox 360 pad from the Deck's reports, and the right
 * trackpad as a relative mouse. Gyro, left trackpad and back buttons are lost. */
static void deck_fallback(tr_session_t *s, const uint8_t *r) {
    if (!tr_steamdeck_valid_input(r, TR_DECK_REPORT)) return;
    tr_gamepad_state_t st;
    tr_steamdeck_to_gamepad(r, &st);
    tr_gamepads_update(session_pads(s), 0, &st);
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);
    const bool touch = r[10] & 0x10;
    const int x = (int16_t)(r[20] | r[21] << 8), y = (int16_t)(r[22] | r[23] << 8);
    if (touch && s->pad_down && in) {
        /* A full swipe across the pad is about 1400 pixels. */
        s->pad_rx += (x - s->pad_x) * (1400.0 / 65536.0);
        s->pad_ry -= (y - s->pad_y) * (1400.0 / 65536.0);
        const int dx = (int)s->pad_rx, dy = (int)s->pad_ry;
        if (dx || dy) tr_input_mouse_move_rel(in, dx, dy);
        s->pad_rx -= dx;
        s->pad_ry -= dy;
    }
    s->pad_down = touch;
    s->pad_x = x;
    s->pad_y = y;
}

static void on_rtc_datachannel_message(void *userdata, const uint8_t *data, size_t len) {
    tr_session_t *s = (tr_session_t *)userdata;
    if (!s || !data || len == 0) return;

    /* Binary input frames from web/input-sender.js (opcodes 0x01..0x06) */
    uint8_t op = data[0];
    tr_input_t *in = s->input ? s->input : (s->host ? s->host->input : NULL);

    if (op == 0x01 && len == 10 && in) {
        /* BIN_MOUSE_MOVE: [0]=1, [1]=mods, [2..3]=u16 x, [4..5]=u16 y, [6..9]=u32 seq */
        uint32_t seq = read_le32(data + 6);
        if (seq != 0 && s->last_pointer_seq != 0 && (int32_t)(seq - s->last_pointer_seq) <= 0) {
            return;
        }
        s->last_pointer_seq = seq;
        double nx = (double)read_le16(data + 2) / 65535.0;
        double ny = (double)read_le16(data + 4) / 65535.0;
        tr_input_mouse_move(in, nx, ny);
        return;
    }
    if ((op == 0x02 || op == 0x03) && len == 11 && in) {
        /* BIN_MOUSE_DOWN / UP: [0]=2/3, [1]=mods, [2]=button, [3..4]=u16 x, [5..6]=u16 y, [7..10]=u32 seq */
        uint8_t button = data[2];
        double nx = (double)read_le16(data + 3) / 65535.0;
        double ny = (double)read_le16(data + 5) / 65535.0;
        s->last_pointer_seq = read_le32(data + 7);
        tr_input_mouse_move(in, nx, ny);
        tr_rec_event(s, "input", "\"type\":\"mouse\",\"down\":%d,\"button\":%u,\"x\":%.3f,\"y\":%.3f", op == 0x02, button, nx, ny);
        tr_input_mouse_button(in, button, op == 0x02);
        return;
    }
    if (op == 0x04 && len == 15 && in) {
        /* BIN_WHEEL: [0]=4, [1]=mods, [2]=flags, [3..4]=u16 x, [5..6]=u16 y, [7..10]=f32 dx, [11..14]=f32 dy */
        uint8_t flags = data[2];
        if (flags & 0x02) {
            double nx = (double)read_le16(data + 3) / 65535.0;
            double ny = (double)read_le16(data + 5) / 65535.0;
            tr_input_mouse_move(in, nx, ny);
        }
        float dx = read_le_f32(data + 7);
        float dy = read_le_f32(data + 11);
        tr_input_mouse_wheel(in, (double)dx, (double)dy);
        return;
    }
    if ((op == 0x05 || op == 0x06) && len >= 5 && in) {
        /* BIN_KEY_DOWN / UP: [0]=5/6, [1]=mods, [2]=repeat, [3]=code_len, [4..]=code */
        uint8_t mods = data[1];
        uint8_t code_len = data[3];
        if ((size_t)4 + code_len <= len) {
            char code[256];
            memcpy(code, data + 4, code_len);
            code[code_len] = '\0';
            if (!data[2]) tr_rec_event(s, "input", "\"type\":\"key\",\"down\":%d,\"key\":\"%s\"", op == 0x05, tr_rec_key_name(code));
            tr_input_key(in, code, op == 0x05, mods);
        }
        return;
    }

    /* Game input (sent only when /api/status advertises relativePointer /
     * gamepads). 0x40 BIN_MOUSE_REL: [1]=mods [2..3]=i16 dx [4..5]=i16 dy.
     * 0x41 BIN_BUTTON: [1]=button [2]=down (no pointer move: pointer lock).
     * 0x42 BIN_GAMEPAD: see tr_gamepad_parse_frame. */
    if (op == 0x40 && len == 6 && in) {
        int16_t dx = (int16_t)read_le16(data + 2);
        int16_t dy = (int16_t)read_le16(data + 4);
        tr_input_mouse_move_rel(in, (double)dx, (double)dy);
        return;
    }
    if (op == 0x41 && len == 3 && in) {
        tr_input_mouse_button(in, data[1], data[2] != 0);
        return;
    }
    if (op == 0x43 && len == 1 + TR_DECK_REPORT) {
        /* BIN_STEAMDECK: [1..64] = raw Deck input report from WebHID. */
        tr_rec_pad(s, data + 1);
        if (!tr_steamdeck_valid_input(data + 1, TR_DECK_REPORT)) return;
        const tr_pad_route_t route = pads_route(s, TR_PAD_DECK, tr_padmix_deck_active(data + 1));
        if (route == TR_PAD_OWN) {
            tr_gamepad_state_t st;
            tr_steamdeck_to_gamepad(data + 1, &st);
            tr_gamepads_update(session_pads(s), TR_GAMEPAD_EXTRA, &st);
        } else if (route == TR_PAD_FIRST) {
            if (s->steamdeck) tr_steamdeck_input(s->steamdeck, data + 1, TR_DECK_REPORT);
            else deck_fallback(s, data + 1);
        }
        return;
    }
    if (op == 0x44 && len > 1) {
        /* BIN_MIC: [1..] = the viewer's microphone, TR_MIC_RATE mono s16le. */
        tr_mic_write(data + 1, len - 1);
        return;
    }
    if (op == 0x42) {
        unsigned idx;
        tr_gamepad_state_t st;
        if (tr_gamepad_parse_frame(data, len, &idx, &st)) {
            if (!(s->pads_seen & (1u << idx))) {
                s->pads_seen |= 1u << idx;
                fprintf(stderr, "[tailremote] controller: the viewer's controller %u is here\n", idx + 1);
                tr_rec_event(s, "input", "\"type\":\"pad-here\",\"pad\":%u", idx + 1);
            }
            if (memcmp(&s->pad_last[idx], &st, sizeof(st)) != 0) {
                s->pad_last[idx] = st;
                tr_rec_event(s, "pads", "\"type\":\"pad\",\"pad\":%u,\"b\":%u,\"a\":[%d,%d,%d,%d],\"lt\":%u,\"rt\":%u", idx + 1, st.buttons,
                             st.axes[0], st.axes[1], st.axes[2], st.axes[3], st.lt, st.rt);
            }
            if (idx > 0) {
                tr_gamepads_update(session_pads(s), idx, &st);
                return;
            }
            tr_host_controller_start(s);
            const tr_pad_route_t route = pads_route(s, TR_PAD_EXT, tr_padmix_gamepad_active(&st));
            if (route == TR_PAD_FIRST) first_pad(s, &st);
            else if (route == TR_PAD_OWN) tr_gamepads_update(session_pads(s), TR_GAMEPAD_EXTRA, &st);
        }
        return;
    }

    /* Plain text control messages */
    if (len == 16 && memcmp(data, "request-keyframe", 16) == 0) {
        atomic_store(&s->force_idr, true);
        pthread_mutex_lock(&s->media_mu);
        if (s->cap) tr_capture_request_settle(s->cap);
        pthread_mutex_unlock(&s->media_mu);
        return;
    }
    if (len == 11 && memcmp(data, "video-ready", 11) == 0) {
        return;
    }

    /* JSON control / input payload */
    if (data[0] == '{') {
        handle_json_input(s, (const char *)data, len);
    }
}

tailrtc_t *tr_host_create_rtc(tr_session_t *s) {
    tailrtc_config_t rcfg;
    memset(&rcfg, 0, sizeof(rcfg));
    rcfg.user_data = s;
    rcfg.on_connected = on_rtc_connected;
    rcfg.on_disconnected = on_rtc_disconnected;
    rcfg.on_request_keyframe = on_rtc_request_keyframe;
    rcfg.on_target_bitrate = on_rtc_target_bitrate;
    rcfg.on_datachannel_open = on_rtc_datachannel_open;
    rcfg.on_datachannel_message = on_rtc_datachannel_message;
    rcfg.max_bitrate_bps = s->max_bitrate_bps;
    rcfg.min_bitrate_bps = 300000u;
    rcfg.mtu = 1200; rcfg.consent_timeout_ms = s->quick_leave ? 10000u : 0u;
    rcfg.tailscale_only = (!s->direct && !s->host->cfg.allow_local_offer) ? 1 : 0;

    return tailrtc_create(&rcfg);
}

tr_capture_t *tr_host_create_capture(tr_session_t *s) {
    tr_capture_t *new_cap = tr_capture_create(s->display_id, s->fps, on_capture_frame, s);
    if (new_cap) tr_capture_set_show_cursor(new_cap, s->show_cursor);
    return new_cap;
}

void tr_host_start_audio(tr_session_t *s) {
    s->audio = tr_audio_create(on_audio_packet, s);
    if (s->audio) tr_audio_start(s->audio);
}

/* The last viewer of a Steam Big Picture session is gone: close the game and
 * Big Picture, and take the virtual display away at once so the monitors come
 * back, like Moonlight does on quit. Skipped while the host itself stops (an
 * update must not kill a game) and while another viewer is still connected. */
void tr_host_teardown_session_lost(tr_session_t *s) {
    t_viewer_lost = true;
    tr_host_teardown_session_resources(s);
    t_viewer_lost = false;
}

void tr_host_game_session_left(tr_host_t *host) {
    if (!host) return;
    const bool exit_asked = atomic_load(&g_exit_requested);
    if (atomic_exchange(&g_keep_game, false)) {
        fprintf(stderr, "[tailremote] steam: viewer disconnected; game and Big Picture left running\n");
        return;
    }
    if (t_viewer_lost && !exit_asked) {
        /* Remote Play parity: a viewer that vanished (Deck asleep, network drop) leaves its
         * game running; it picks the game back up when it reconnects. */
        bool active;
        pthread_mutex_lock(&host->mu);
        active = host->game_active;
        pthread_mutex_unlock(&host->mu);
        if (active) fprintf(stderr, "[tailremote] steam: viewer lost; game and Big Picture left running for its return\n");
        return;
    }
    bool others = false, stopping = false, wake = false;
    pthread_mutex_lock(&host->mu);
    if (!host->game_active) {
        pthread_mutex_unlock(&host->mu);
        return;
    }
    stopping = host->stopping;
    others = host->pending_offers > 0;
    for (int i = 0; i < TR_MAX_SESSIONS && !others; ++i) {
        if (host->sessions[i]) others = true;
    }
    if (!stopping && !others) {
        host->game_active = false;
        host->vdisp_fast_cleanup = true;
        host->vdisp_lease_until_ms = 0;
        wake = tr_host_update_idle_state_locked(host);
    }
    pthread_mutex_unlock(&host->mu);
    if (stopping || others) return;
    char running[24] = "";
    const bool started = viewer_started();
    viewer_started_no();
    atomic_store(&g_exit_requested, false);
    const bool forced = atomic_exchange(&g_close_forced, false);
    (void)exit_asked;
    if (!forced && !started && tr_steam_running_appid(running, sizeof(running))) {
        fprintf(stderr, "[tailremote] steam: viewer left without starting a game; the host's game %s left running\n", running);
        if (wake) tr_host_wake_reaper(host);
        return;
    }
    (void)tr_steam_close_session();
    if (wake) tr_host_wake_reaper(host);
}

void tr_host_teardown_session_resources(tr_session_t *s) {
    if (!s) return;
    tr_rec_stop(s, s->host && s->host->stopping ? "host stopping" : t_viewer_lost && !atomic_load(&g_exit_requested) ? "viewer lost"
                   : atomic_load(&g_keep_game) ? "disconnect" : "exit");
    atomic_store(&s->tearing_down, true);
    atomic_store(&s->connected, false);
    if (s->audio) {
        tr_audio_stop(s->audio);
        tr_audio_destroy(s->audio);
        s->audio = NULL;
    }
    pthread_mutex_lock(&s->media_mu);
    tr_capture_t *cap = s->cap;
    s->cap = NULL;
    pthread_mutex_unlock(&s->media_mu);
    if (cap) {
        tr_capture_stop(cap);
        tr_capture_destroy(cap);
    }
    tr_steamdeck_set_haptics(s->steamdeck, NULL, NULL); /* it sends through rtc */
    tr_gamepads_quiet(s->gamepads);                     /* so do these */
    if (s->rtc) {
        tailrtc_destroy(s->rtc);
        s->rtc = NULL;
    }
    if (s->input) {
        tr_input_destroy(s->input);
        s->input = NULL;
    }
    /* After the RTC is gone no gamepad frame can arrive; releases held buttons. */
    tr_gamepads_destroy(s->gamepads);
    s->gamepads = NULL;
    tr_steamdeck_destroy(s->steamdeck);
    s->steamdeck = NULL;
    pthread_mutex_lock(&s->media_mu);
    if (atomic_exchange(&s->pacer_active, false)) {
        tailhttp_pacer_session_ended();
    }
    if (s->enc) {
        tr_encoder_destroy(s->enc);
        s->enc = NULL;
    }
    pthread_mutex_unlock(&s->media_mu);
    pthread_mutex_destroy(&s->media_mu);
    pthread_mutex_destroy(&s->pad_mu);
    tr_host_game_session_left(s->host);
    if (s->host) {
        bool watching = false;
        pthread_mutex_lock(&s->host->mu);
        for (int i = 0; i < TR_MAX_SESSIONS; ++i) watching = watching || s->host->sessions[i] != NULL;
        pthread_mutex_unlock(&s->host->mu);
        if (!watching) {
            tr_steam_fps_cap(0);
            tr_mic_close();
        }
    }
    free(s);
}
