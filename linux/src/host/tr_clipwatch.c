#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "host/tr_clipwatch.h"

#include <pthread.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host/tr_host_internal.h"
#include "tr_desktop.h"
#include "tr_input.h"
#include "tr_json.h"

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t thread;
    bool started;
    bool stop;
    tr_host_t *host;
} W = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static int live_sessions(tr_host_t *host) {
    int n = 0;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; i++) {
        if (host->sessions[i] && host->sessions[i]->rtc) n++;
    }
    pthread_mutex_unlock(&host->mu);
    return n;
}

static void broadcast(tr_host_t *host, const char *msg, size_t len) {
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; i++) {
        tr_session_t *s = host->sessions[i];
        if (s && s->rtc) tailrtc_send_datachannel(s->rtc, msg, len);
    }
    pthread_mutex_unlock(&host->mu);
}

static void push(tr_host_t *host, tr_clipmsg_kind_t kind, const uint8_t *data, size_t len) {
    tr_jb_t jb;
    tr_jb_init(&jb, kind == TR_CLIPMSG_TEXT_INLINE ? len + 64 : 64);
    tr_jb_obj_begin(&jb);
    if (kind == TR_CLIPMSG_RICH) {
        tr_jb_kv_str(&jb, "type", "clipboard-rich");
    } else {
        tr_jb_kv_str(&jb, "type", "clipboard-text");
        if (kind == TR_CLIPMSG_TEXT_INLINE) {
            tr_jb_key(&jb, "text");
            tr_jb_strn(&jb, (const char *)data, len);
        } else {
            tr_jb_key(&jb, "fetch");
            tr_jb_bool(&jb, true);
        }
    }
    tr_jb_obj_end(&jb);
    size_t n = 0;
    char *msg = tr_jb_take(&jb, &n);
    tr_jb_free(&jb);
    if (!msg) return;
    /* JSON escaping can grow text up to 6x; stay well under the SCTP
     * message limit and let the viewer fetch it instead. */
    if (n > 200u * 1024u && kind == TR_CLIPMSG_TEXT_INLINE) {
        free(msg);
        push(host, TR_CLIPMSG_TEXT_FETCH, NULL, 0);
        return;
    }
    broadcast(host, msg, n);
    free(msg);
}

/* A copied file: offer the first one (as the Windows host does). */
static bool push_file(tr_host_t *host, const uint8_t *uris, size_t len) {
    char path[4096], token[33];
    struct stat st;
    if (!tr_clipwatch_first_file(uris, len, path, sizeof(path))) return false;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    if (!tr_clipwatch_register_download(path, token, sizeof(token))) return false;
    const char *slash = strrchr(path, '/');
    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "type", "clipboard-file");
    tr_jb_kv_str(&jb, "name", slash ? slash + 1 : path);
    tr_jb_kv_uint(&jb, "size", (uint64_t)st.st_size);
    tr_jb_kv_str(&jb, "token", token);
    tr_jb_obj_end(&jb);
    size_t n = 0;
    char *msg = tr_jb_take(&jb, &n);
    tr_jb_free(&jb);
    if (!msg) return false;
    broadcast(host, msg, n);
    free(msg);
    return true;
}

static bool wait_ms(int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&W.mu);
    if (!W.stop) pthread_cond_timedwait(&W.cv, &W.mu, &ts);
    bool stop = W.stop;
    pthread_mutex_unlock(&W.mu);
    return !stop;
}

static void *watch_main(void *arg) {
    tr_host_t *host = (tr_host_t *)arg;
    bool have_base = false;
    uint64_t base_hash = 0, last_gen = 0;
    bool have_gen = false;
    while (wait_ms(have_base ? 500 : 1000)) {
        if (live_sessions(host) == 0) {
            have_base = false; /* re-baseline on the next connection */
            have_gen = false;
            continue;
        }
        uint64_t gen = 0;
        bool gen_ok = tr_clipboard_change_generation(&gen);
        if (gen_ok && have_gen && gen == last_gen && have_base) continue;
        if (!gen_ok && have_base) {
            /* No change signal: poll content at most once a second. */
            if (!wait_ms(500)) break;
        }
        char mime[128] = "text/uri-list"; /* preferred when offered */
        uint8_t *data = NULL;
        size_t len = 0;
        if (tr_clipboard_read(mime, sizeof(mime), &data, &len) != 0) {
            free(data);
            data = NULL;
            len = 0;
            mime[0] = '\0';
        }
        uint64_t h = tr_clipwatch_hash(mime, data, len);
        if (gen_ok) { last_gen = gen; have_gen = true; }
        if (!have_base) {
            /* Connecting must not overwrite the viewer's own clipboard. */
            base_hash = h;
            have_base = true;
        } else if (h != base_hash) {
            base_hash = h;
            if (len && tr_clipwatch_is_host_write(data, len)) { free(data); continue; }
            bool sent = strcmp(mime, "text/uri-list") == 0 && push_file(host, data, len);
            tr_clipmsg_kind_t k = sent ? TR_CLIPMSG_NONE : tr_clipwatch_classify(mime, data, len);
            if (k != TR_CLIPMSG_NONE) push(host, k, data, len);
        }
        free(data);
    }
    return NULL;
}

void tr_clipwatch_start(tr_host_t *host) {
    if (!host || tr_desktop_backend() == TR_DESKTOP_HYPRLAND) return;
    if (getenv("TAILREMOTE_NO_CLIPBOARD_SYNC")) return;
    pthread_mutex_lock(&W.mu);
    if (W.started) { pthread_mutex_unlock(&W.mu); return; }
    W.stop = false;
    W.host = host;
    W.started = pthread_create(&W.thread, NULL, watch_main, host) == 0;
    pthread_mutex_unlock(&W.mu);
}

void tr_clipwatch_stop(void) {
    pthread_mutex_lock(&W.mu);
    if (!W.started) { pthread_mutex_unlock(&W.mu); return; }
    W.stop = true;
    pthread_cond_broadcast(&W.cv);
    pthread_mutex_unlock(&W.mu);
    pthread_join(W.thread, NULL);
    pthread_mutex_lock(&W.mu);
    W.started = false;
    pthread_mutex_unlock(&W.mu);
}
