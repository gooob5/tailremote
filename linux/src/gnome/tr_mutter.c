#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_mutter.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_GNOME
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include "capture/tr_pw_video.h"
#include "gnome/tr_mutter_layout.h"
#include "tr_settings.h"
#endif

/* linux/input-event-codes.h values; kept local to avoid a kernel-header dependency. */


#ifndef TAILREMOTE_HAS_GNOME

bool tr_mutter_available(void) { return false; }
int tr_mutter_list_displays(tr_display_t *o, int m) { (void)o; (void)m; return -1; }
tr_mutter_session_t *tr_mutter_session_open(const char *c, int m) { (void)c; (void)m; return NULL; }
tr_mutter_session_t *tr_mutter_session_open_input_only(void) { return NULL; }
tr_mutter_session_t *tr_mutter_session_open_area(int x, int y, int w, int h, int m) { (void)x; (void)y; (void)w; (void)h; (void)m; return NULL; }
void tr_mutter_session_set_stream_size(tr_mutter_session_t *s, int w, int h) { (void)s; (void)w; (void)h; }
void tr_mutter_session_set_origin(tr_mutter_session_t *s, int x, int y) { (void)s; (void)x; (void)y; }
uint32_t tr_mutter_session_node_id(tr_mutter_session_t *s) { (void)s; return 0; }
bool tr_mutter_session_closed(tr_mutter_session_t *s) { (void)s; return true; }
void tr_mutter_session_stream_size(tr_mutter_session_t *s, int *w, int *h) { (void)s; *w = 0; *h = 0; }
bool tr_mutter_session_connector(tr_mutter_session_t *s, char *o, size_t c) { (void)s; (void)o; (void)c; return false; }
void tr_mutter_session_ref(tr_mutter_session_t *s) { (void)s; }
void tr_mutter_session_unref(tr_mutter_session_t *s) { (void)s; }
void tr_mutter_session_stop(tr_mutter_session_t *s) { (void)s; }
int tr_mutter_pointer_abs(tr_mutter_session_t *s, double x, double y) { (void)s; (void)x; (void)y; return -1; }
int tr_mutter_pointer_button(tr_mutter_session_t *s, int32_t b, bool p) { (void)s; (void)b; (void)p; return -1; }
int tr_mutter_pointer_axis(tr_mutter_session_t *s, double x, double y, uint32_t f) { (void)s; (void)x; (void)y; (void)f; return -1; }
int tr_mutter_pointer_axis_discrete(tr_mutter_session_t *s, uint32_t a, int32_t n) { (void)s; (void)a; (void)n; return -1; }
int tr_mutter_key_keycode(tr_mutter_session_t *s, uint32_t k, bool p) { (void)s; (void)k; (void)p; return -1; }
int tr_mutter_key_keysym(tr_mutter_session_t *s, uint32_t k, bool p) { (void)s; (void)k; (void)p; return -1; }
int tr_mutter_clipboard_enable(tr_mutter_session_t *s) { (void)s; return -1; }
int tr_mutter_clipboard_read(tr_mutter_session_t *s, const char *m, uint8_t **d, size_t *l) { (void)s; (void)m; (void)d; (void)l; return -1; }
int tr_mutter_clipboard_write(tr_mutter_session_t *s, const char *m, const uint8_t *d, size_t l) { (void)s; (void)m; (void)d; (void)l; return -1; }
int tr_mutter_clipboard_mimes(tr_mutter_session_t *s, char *o, size_t c) { (void)s; (void)o; (void)c; return -1; }
bool tr_mutter_clipboard_owned(tr_mutter_session_t *s) { (void)s; return false; }
uint64_t tr_mutter_clipboard_generation(tr_mutter_session_t *s) { (void)s; return 0; }
void tr_mutter_registry_put(const char *d, tr_mutter_session_t *s) { (void)d; (void)s; }
void tr_mutter_registry_drop(const char *d, tr_mutter_session_t *s) { (void)d; (void)s; }
tr_mutter_session_t *tr_mutter_registry_get(const char *d) { (void)d; return NULL; }
tr_mutter_session_t *tr_mutter_registry_any(void) { return NULL; }
int tr_mutter_virtual_ensure(const char *n, int w, int h, int f) { (void)n; (void)w; (void)h; (void)f; return -1; }
int tr_mutter_virtual_remove(const char *n) { (void)n; return -1; }
int tr_mutter_virtual_set_sink(const char *n, tr_frame_cb c, void *u) { (void)n; (void)c; (void)u; return -1; }
void tr_mutter_virtual_request_settle(const char *n) { (void)n; }
bool tr_mutter_virtual_exists(const char *n) { (void)n; return false; }
bool tr_mutter_virtual_name_for_connector(const char *c, char *o, size_t n) { (void)c; (void)o; (void)n; return false; }
int tr_mutter_display_save(void) { return -1; }
int tr_mutter_display_solo(const char *n, double s) { (void)n; (void)s; return -1; }
int tr_mutter_display_restore(void) { return 0; }
bool tr_mutter_display_saved(void) { return false; }
void tr_mutter_display_restore_stale(void) {}

#else

#define RD_BUS     "org.gnome.Mutter.RemoteDesktop"
#define RD_PATH    "/org/gnome/Mutter/RemoteDesktop"
#define RD_IFACE   "org.gnome.Mutter.RemoteDesktop"
#define RDS_IFACE  "org.gnome.Mutter.RemoteDesktop.Session"
#define SC_BUS     "org.gnome.Mutter.ScreenCast"
#define SC_PATH    "/org/gnome/Mutter/ScreenCast"
#define SC_IFACE   "org.gnome.Mutter.ScreenCast"
#define SCS_IFACE  "org.gnome.Mutter.ScreenCast.Session"
#define SCST_IFACE "org.gnome.Mutter.ScreenCast.Stream"
#define DC_BUS     "org.gnome.Mutter.DisplayConfig"
#define DC_PATH    "/org/gnome/Mutter/DisplayConfig"
#define DC_IFACE   "org.gnome.Mutter.DisplayConfig"

#define TR_CLIP_MAX (32u * 1024u * 1024u)

struct tr_mutter_session {
    atomic_int      refs;
    atomic_bool     pointer_primed;
    pthread_mutex_t mu;      /* guards bus */
    pthread_cond_t  cv;
    sd_bus         *bus;
    sd_bus_slot    *slot_stream_added;
    sd_bus_slot    *slot_closed;
    sd_bus_slot    *slot_sel_transfer;
    sd_bus_slot    *slot_sel_owner;
    char            rd_path[256];
    char            sc_path[256];
    char            stream_path[256];
    char            connector[64];
    uint32_t        node_id;
    bool            has_node;
    atomic_bool     closed;
    int             stream_w;
    int             stream_h;
    atomic_int      origin_x, origin_y;

    /* Clipboard state (guarded by mu). */
    bool            clip_enabled;
    char            clip_offer_mime[128];
    uint8_t        *clip_offer;
    size_t          clip_offer_len;
    char            clip_owner_mimes[1024];
    bool            clip_we_own;
    uint64_t        clip_gen;    /* SelectionOwnerChanged count */

    pthread_t       thread;
    bool            thread_started;
    int             stop_fd;
};


/* Bounded copy that always terminates (connector/display names are short;
 * avoids -Wformat-truncation false positives under _FORTIFY_SOURCE=3). */
static void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t n = src ? strnlen(src, cap - 1) : 0;
    if (n) memcpy(dst, src, n);
    dst[n] = '\0';
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------------- availability ---------------- */

static pthread_mutex_t g_avail_mu = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_avail_checked_ms = 0;
static bool g_avail = false;

bool tr_mutter_available(void) {
    pthread_mutex_lock(&g_avail_mu);
    int64_t now = mono_ms();
    if (g_avail_checked_ms && now - g_avail_checked_ms < 5000) {
        bool v = g_avail;
        pthread_mutex_unlock(&g_avail_mu);
        return v;
    }
    bool ok = false;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) >= 0) {
        int has = 0;
        sd_bus_message *reply = NULL;
        if (sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                               "org.freedesktop.DBus", "NameHasOwner", NULL, &reply, "s", RD_BUS) >= 0) {
            if (sd_bus_message_read(reply, "b", &has) < 0) has = 0;
            sd_bus_message_unref(reply);
        }
        ok = has != 0;
        sd_bus_flush_close_unref(bus);
    }
    g_avail = ok;
    g_avail_checked_ms = now;
    pthread_mutex_unlock(&g_avail_mu);
    return ok;
}

/* ---------------- a{sv} helpers ---------------- */

static int append_dict_begin(sd_bus_message *m) { return sd_bus_message_open_container(m, 'a', "{sv}"); }
static int append_dict_end(sd_bus_message *m) { return sd_bus_message_close_container(m); }

static int append_kv_u(sd_bus_message *m, const char *k, uint32_t v) {
    int r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", k);
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "u");
    if (r >= 0) r = sd_bus_message_append(m, "u", v);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
}
static int append_kv_b(sd_bus_message *m, const char *k, int v) {
    int r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", k);
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "b");
    if (r >= 0) r = sd_bus_message_append(m, "b", v);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
}
static int append_kv_s(sd_bus_message *m, const char *k, const char *v) {
    int r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", k);
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "s");
    if (r >= 0) r = sd_bus_message_append(m, "s", v);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    return r;
}

/* Read an a{sv} and pull out "mime-types" (as) joined with '\n'. */
static void read_mime_types_dict(sd_bus_message *m, char *out, size_t cap, bool *is_owner) {
    if (cap) out[0] = '\0';
    if (is_owner) *is_owner = false;
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        const char *key = NULL;
        if (sd_bus_message_read(m, "s", &key) < 0) break;
        if (key && strcmp(key, "mime-types") == 0 &&
            sd_bus_message_enter_container(m, 'v', "(as)") > 0) {
            /* Mutter wraps the list in a struct: v -> (as). */
            if (sd_bus_message_enter_container(m, 'r', "as") > 0 &&
                sd_bus_message_enter_container(m, 'a', "s") > 0) {
                const char *mt;
                size_t used = 0;
                while (sd_bus_message_read(m, "s", &mt) > 0) {
                    int n = snprintf(out + used, cap > used ? cap - used : 0, "%s%s",
                                     used ? "\n" : "", mt);
                    if (n > 0 && used + (size_t)n < cap) used += (size_t)n;
                }
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
        } else if (key && strcmp(key, "session-is-owner") == 0) {
            int b = 0;
            if (sd_bus_message_read(m, "v", "b", &b) >= 0 && is_owner) *is_owner = b != 0;
        } else {
            sd_bus_message_skip(m, "v");
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
}

/* ---------------- signal handlers (dispatch thread, mu held) ---------------- */

static int on_stream_added(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    tr_mutter_session_t *s = (tr_mutter_session_t *)ud;
    uint32_t node = 0;
    if (sd_bus_message_read(m, "u", &node) >= 0) {
        s->node_id = node;
        s->has_node = true;
        pthread_cond_broadcast(&s->cv);
    }
    return 0;
}

static int on_closed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)m; (void)err;
    tr_mutter_session_t *s = (tr_mutter_session_t *)ud;
    atomic_store(&s->closed, true);
    pthread_cond_broadcast(&s->cv);
    return 0;
}

static int on_selection_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    tr_mutter_session_t *s = (tr_mutter_session_t *)ud;
    bool is_owner = false;
    read_mime_types_dict(m, s->clip_owner_mimes, sizeof(s->clip_owner_mimes), &is_owner);
    s->clip_we_own = is_owner;
    s->clip_gen++;
    return 0;
}

static void write_all_close(int fd, const uint8_t *d, size_t n) {
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
    while (n > 0) {
        ssize_t w = write(fd, d, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        d += w;
        n -= (size_t)w;
    }
    close(fd);
}

static int on_selection_transfer(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    tr_mutter_session_t *s = (tr_mutter_session_t *)ud;
    const char *mime = NULL;
    uint32_t serial = 0;
    if (sd_bus_message_read(m, "su", &mime, &serial) < 0) return 0;

    bool ok = false;
    sd_bus_message *reply = NULL;
    if (s->clip_offer && sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE,
                                            "SelectionWrite", NULL, &reply, "u", serial) >= 0) {
        int fd = -1;
        if (sd_bus_message_read(reply, "h", &fd) >= 0 && fd >= 0) {
            int own = fcntl(fd, F_DUPFD_CLOEXEC, 3);
            if (own >= 0) {
                write_all_close(own, s->clip_offer, s->clip_offer_len);
                ok = true;
            }
        }
        sd_bus_message_unref(reply);
    }
    sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "SelectionWriteDone",
                       NULL, NULL, "ub", serial, ok ? 1 : 0);
    return 0;
}

static void *dispatch_main(void *arg) {
    tr_mutter_session_t *s = (tr_mutter_session_t *)arg;
    for (;;) {
        struct pollfd fds[2];
        fds[0].fd = sd_bus_get_fd(s->bus);
        fds[0].events = POLLIN;
        fds[1].fd = s->stop_fd;
        fds[1].events = POLLIN;
        int pr = poll(fds, 2, 250);
        if (pr < 0 && errno != EINTR) break;
        if (fds[1].revents & POLLIN) break;
        pthread_mutex_lock(&s->mu);
        int r;
        do {
            r = sd_bus_process(s->bus, NULL);
        } while (r > 0);
        if (r < 0) {
            atomic_store(&s->closed, true);
            pthread_cond_broadcast(&s->cv);
        }
        pthread_mutex_unlock(&s->mu);
        if (r < 0) break;
    }
    return NULL;
}

/* ---------------- session lifecycle ---------------- */

static void session_free(tr_mutter_session_t *s) {
    if (s->thread_started) {
        uint64_t one = 1;
        ssize_t ign = write(s->stop_fd, &one, sizeof(one));
        (void)ign;
        pthread_join(s->thread, NULL);
    }
    if (s->bus) {
        if (s->rd_path[0] && !atomic_load(&s->closed)) {
            sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "Stop", NULL, NULL, "");
        }
        sd_bus_slot_unref(s->slot_stream_added);
        sd_bus_slot_unref(s->slot_closed);
        sd_bus_slot_unref(s->slot_sel_transfer);
        sd_bus_slot_unref(s->slot_sel_owner);
        sd_bus_flush_close_unref(s->bus);
    }
    if (s->stop_fd >= 0) close(s->stop_fd);
    free(s->clip_offer);
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
    free(s);
}

void tr_mutter_session_ref(tr_mutter_session_t *s) {
    if (s) atomic_fetch_add(&s->refs, 1);
}

/* Ends the Mutter session now, whoever still holds a reference. A virtual
 * monitor lives exactly as long as its session; input and clipboard code
 * keep references until they are pointed elsewhere, which would leave the
 * old monitor listed while its replacement is created. */
void tr_mutter_session_stop(tr_mutter_session_t *s) {
    if (!s) return;
    pthread_mutex_lock(&s->mu);
    if (s->bus && s->rd_path[0] && !atomic_load(&s->closed)) {
        sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "Stop", NULL, NULL, "");
        atomic_store(&s->closed, true);
    }
    pthread_mutex_unlock(&s->mu);
}

void tr_mutter_session_unref(tr_mutter_session_t *s) {
    if (s && atomic_fetch_sub(&s->refs, 1) == 1) session_free(s);
}

static int read_stream_params(tr_mutter_session_t *s) {
    sd_bus_message *reply = NULL;
    int r = sd_bus_get_property(s->bus, SC_BUS, s->stream_path, SCST_IFACE,
                                "Parameters", NULL, &reply, "a{sv}");
    if (r < 0) return r;
    if (sd_bus_message_enter_container(reply, 'a', "{sv}") >= 0) {
        while (sd_bus_message_enter_container(reply, 'e', "sv") > 0) {
            const char *key = NULL;
            sd_bus_message_read(reply, "s", &key);
            if (key && strcmp(key, "size") == 0 &&
                sd_bus_message_enter_container(reply, 'v', "(ii)") > 0) {
                int w = 0, h = 0;
                if (sd_bus_message_read(reply, "(ii)", &w, &h) >= 0) {
                    s->stream_w = w;
                    s->stream_h = h;
                }
                sd_bus_message_exit_container(reply);
            } else {
                sd_bus_message_skip(reply, "v");
            }
            sd_bus_message_exit_container(reply);
        }
        sd_bus_message_exit_container(reply);
    }
    sd_bus_message_unref(reply);
    return 0;
}

static tr_mutter_session_t *session_open_impl(const char *connector, int cursor_mode, bool screencast) {
    tr_mutter_session_t *s = (tr_mutter_session_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    atomic_init(&s->refs, 1);
    atomic_init(&s->pointer_primed, false);
    atomic_init(&s->closed, false);
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    s->stop_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

    sd_bus_error err = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = NULL, *msg = NULL;
    const char *path = NULL, *sid = NULL;
    int r = sd_bus_open_user(&s->bus);
    if (r < 0 || s->stop_fd < 0) goto fail;
    sd_bus_set_description(s->bus, "tailremote-mutter");

    r = sd_bus_call_method(s->bus, RD_BUS, RD_PATH, RD_IFACE, "CreateSession", &err, &reply, "");
    if (r < 0) goto fail;
    if (sd_bus_message_read(reply, "o", &path) < 0) goto fail;
    snprintf(s->rd_path, sizeof(s->rd_path), "%s", path);
    reply = sd_bus_message_unref(reply);

    sd_bus_match_signal(s->bus, &s->slot_closed, RD_BUS, s->rd_path, RDS_IFACE, "Closed", on_closed, s);
    sd_bus_match_signal(s->bus, &s->slot_sel_transfer, RD_BUS, s->rd_path, RDS_IFACE,
                        "SelectionTransfer", on_selection_transfer, s);
    sd_bus_match_signal(s->bus, &s->slot_sel_owner, RD_BUS, s->rd_path, RDS_IFACE,
                        "SelectionOwnerChanged", on_selection_owner_changed, s);

    if (screencast) {
        r = sd_bus_get_property_string(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "SessionId", &err, (char **)&sid);
        if (r < 0) goto fail;

        r = sd_bus_message_new_method_call(s->bus, &msg, SC_BUS, SC_PATH, SC_IFACE, "CreateSession");
        if (r >= 0) r = append_dict_begin(msg);
        if (r >= 0) r = append_kv_s(msg, "remote-desktop-session-id", sid);
        if (r >= 0) r = append_kv_b(msg, "disable-animations", 1);
        if (r >= 0) r = append_dict_end(msg);
        free((char *)sid);
        sid = NULL;
        if (r < 0) goto fail;
        r = sd_bus_call(s->bus, msg, 0, &err, &reply);
        msg = sd_bus_message_unref(msg);
        if (r < 0) goto fail;
        if (sd_bus_message_read(reply, "o", &path) < 0) goto fail;
        snprintf(s->sc_path, sizeof(s->sc_path), "%s", path);
        reply = sd_bus_message_unref(reply);

        int ax = 0, ay = 0, aw = 0, ah = 0;
        if (connector && sscanf(connector, "@area:%d,%d,%d,%d", &ax, &ay, &aw, &ah) == 4) {
            r = sd_bus_message_new_method_call(s->bus, &msg, SC_BUS, s->sc_path, SCS_IFACE, "RecordArea");
            if (r >= 0) r = sd_bus_message_append(msg, "iiii", ax, ay, aw, ah);
        } else if (connector && connector[0]) {
            r = sd_bus_message_new_method_call(s->bus, &msg, SC_BUS, s->sc_path, SCS_IFACE, "RecordMonitor");
            if (r >= 0) r = sd_bus_message_append(msg, "s", connector);
            snprintf(s->connector, sizeof(s->connector), "%s", connector);
        } else {
            r = sd_bus_message_new_method_call(s->bus, &msg, SC_BUS, s->sc_path, SCS_IFACE, "RecordVirtual");
        }
        if (r >= 0) r = append_dict_begin(msg);
        if (r >= 0) r = append_kv_u(msg, "cursor-mode", (uint32_t)cursor_mode);
        if (r >= 0) r = append_kv_b(msg, "is-recording", 0);
        if (r >= 0) r = append_dict_end(msg);
        if (r < 0) goto fail;
        r = sd_bus_call(s->bus, msg, 0, &err, &reply);
        msg = sd_bus_message_unref(msg);
        if (r < 0) goto fail;
        if (sd_bus_message_read(reply, "o", &path) < 0) goto fail;
        snprintf(s->stream_path, sizeof(s->stream_path), "%s", path);
        reply = sd_bus_message_unref(reply);

        r = sd_bus_match_signal(s->bus, &s->slot_stream_added, SC_BUS, s->stream_path, SCST_IFACE,
                                "PipeWireStreamAdded", on_stream_added, s);
        if (r < 0) goto fail;
    }

    r = sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "Start", &err, NULL, "");
    if (r < 0) goto fail;

    /* Mutter creates the session's virtual keyboard on first use and the
     * focused client re-enters the keyboard then: the very first key event of
     * a session is lost (verified against a GTK client). Warm it up with
     * VoidSymbol, which maps to no key and reaches no client. */
    sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "NotifyKeyboardKeysym", NULL, NULL,
                       "ub", 0xffffffu, 1);
    sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "NotifyKeyboardKeysym", NULL, NULL,
                       "ub", 0xffffffu, 0);

    if (pthread_create(&s->thread, NULL, dispatch_main, s) != 0) goto fail;
    s->thread_started = true;

    if (screencast) {
        pthread_mutex_lock(&s->mu);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 5;
        while (!s->has_node && !atomic_load(&s->closed)) {
            if (pthread_cond_timedwait(&s->cv, &s->mu, &ts) == ETIMEDOUT) break;
        }
        bool ok = s->has_node;
        if (ok) read_stream_params(s);
        pthread_mutex_unlock(&s->mu);
        if (!ok) {
            fprintf(stderr, "[tailremote] mutter: no PipeWire stream for %s\n",
                    connector && connector[0] ? connector : "virtual monitor");
            goto fail_nolog;
        }
    }
    return s;

fail:
    fprintf(stderr, "[tailremote] mutter: session setup failed: %s\n",
            err.message ? err.message : strerror(-r));
fail_nolog:
    sd_bus_error_free(&err);
    sd_bus_message_unref(reply);
    sd_bus_message_unref(msg);
    free((char *)sid);
    session_free(s);
    return NULL;
}

tr_mutter_session_t *tr_mutter_session_open(const char *connector, int cursor_mode) {
    return session_open_impl(connector, cursor_mode, true);
}

tr_mutter_session_t *tr_mutter_session_open_area(int x, int y, int w, int h, int cursor_mode) {
    char area[64];
    snprintf(area, sizeof(area), "@area:%d,%d,%d,%d", x, y, w, h);
    return session_open_impl(area, cursor_mode, true);
}

tr_mutter_session_t *tr_mutter_session_open_input_only(void) {
    return session_open_impl(NULL, TR_MUTTER_CURSOR_HIDDEN, false);
}

uint32_t tr_mutter_session_node_id(tr_mutter_session_t *s) { return s ? s->node_id : 0; }
bool tr_mutter_session_closed(tr_mutter_session_t *s) { return !s || atomic_load(&s->closed); }

void tr_mutter_session_set_stream_size(tr_mutter_session_t *s, int w, int h) {
    if (!s || w <= 0 || h <= 0) return;
    pthread_mutex_lock(&s->mu);
    s->stream_w = w;
    s->stream_h = h;
    pthread_mutex_unlock(&s->mu);
}

void tr_mutter_session_set_origin(tr_mutter_session_t *s, int x, int y) {
    if (!s) return;
    atomic_store(&s->origin_x, x);
    atomic_store(&s->origin_y, y);
}

void tr_mutter_session_stream_size(tr_mutter_session_t *s, int *w, int *h) {
    int ww = 0, hh = 0;
    if (s) {
        pthread_mutex_lock(&s->mu);
        if (s->stream_w <= 0 && s->stream_path[0]) read_stream_params(s);
        ww = s->stream_w;
        hh = s->stream_h;
        pthread_mutex_unlock(&s->mu);
    }
    if (w) *w = ww;
    if (h) *h = hh;
}

bool tr_mutter_session_connector(tr_mutter_session_t *s, char *out, size_t cap) {
    if (!s || !s->connector[0]) return false;
    snprintf(out, cap, "%s", s->connector);
    return true;
}

/* ---------------- input ---------------- */

static int send_noreply(tr_mutter_session_t *s, const char *member, const char *sig, ...) {
    if (!s || atomic_load(&s->closed)) return -1;
    va_list ap;
    sd_bus_message *m = NULL;
    pthread_mutex_lock(&s->mu);
    int r = sd_bus_message_new_method_call(s->bus, &m, RD_BUS, s->rd_path, RDS_IFACE, member);
    if (r >= 0) {
        va_start(ap, sig);
        r = sd_bus_message_appendv(m, sig, ap);
        va_end(ap);
    }
    if (r >= 0) r = sd_bus_message_set_expect_reply(m, 0);
    if (r >= 0) r = sd_bus_send(s->bus, m, NULL);
    if (r >= 0) sd_bus_flush(s->bus);
    pthread_mutex_unlock(&s->mu);
    sd_bus_message_unref(m);
    return r < 0 ? -1 : 0;
}

int tr_mutter_pointer_abs(tr_mutter_session_t *s, double x, double y) {
    if (!s || !s->stream_path[0]) return -1;
    x += atomic_load(&s->origin_x);
    y += atomic_load(&s->origin_y);
    int rc = send_noreply(s, "NotifyPointerMotionAbsolute", "sdd", s->stream_path, x, y);
    if (rc == 0 && !atomic_exchange(&s->pointer_primed, true)) {
        /* Mutter creates the session's virtual pointer on first use; clients
         * bind wl_pointer only then and get pointer focus from the *next*
         * motion. Without a second, different position (repeats of the same
         * point are coalesced) a following click is delivered to no client
         * (seen on GNOME 50). Nudge 1 px and come back. */
        double nx = x >= 1.0 ? x - 1.0 : x + 1.0;
        send_noreply(s, "NotifyPointerMotionAbsolute", "sdd", s->stream_path, nx, y);
        rc = send_noreply(s, "NotifyPointerMotionAbsolute", "sdd", s->stream_path, x, y);
    }
    return rc;
}
int tr_mutter_pointer_rel(tr_mutter_session_t *s, double dx, double dy) {
    if (!s) return -1;
    return send_noreply(s, "NotifyPointerMotionRelative", "dd", dx, dy);
}
int tr_mutter_pointer_button(tr_mutter_session_t *s, int32_t btn, bool pressed) {
    return send_noreply(s, "NotifyPointerButton", "ib", btn, pressed ? 1 : 0);
}
int tr_mutter_pointer_axis(tr_mutter_session_t *s, double dx, double dy, uint32_t flags) {
    return send_noreply(s, "NotifyPointerAxis", "ddu", dx, dy, flags);
}
int tr_mutter_pointer_axis_discrete(tr_mutter_session_t *s, uint32_t axis, int32_t steps) {
    return send_noreply(s, "NotifyPointerAxisDiscrete", "ui", axis, steps);
}
int tr_mutter_key_keycode(tr_mutter_session_t *s, uint32_t keycode, bool pressed) {
    return send_noreply(s, "NotifyKeyboardKeycode", "ub", keycode, pressed ? 1 : 0);
}
int tr_mutter_key_keysym(tr_mutter_session_t *s, uint32_t keysym, bool pressed) {
    return send_noreply(s, "NotifyKeyboardKeysym", "ub", keysym, pressed ? 1 : 0);
}

/* ---------------- clipboard ---------------- */

int tr_mutter_clipboard_enable(tr_mutter_session_t *s) {
    if (!s || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->mu);
    int r = 0;
    if (!s->clip_enabled) {
        sd_bus_message *m = NULL;
        r = sd_bus_message_new_method_call(s->bus, &m, RD_BUS, s->rd_path, RDS_IFACE, "EnableClipboard");
        if (r >= 0) r = append_dict_begin(m);
        if (r >= 0) r = append_dict_end(m);
        if (r >= 0) r = sd_bus_call(s->bus, m, 0, NULL, NULL);
        sd_bus_message_unref(m);
        if (r >= 0) s->clip_enabled = true;
    }
    pthread_mutex_unlock(&s->mu);
    return r < 0 ? -1 : 0;
}

int tr_mutter_clipboard_read(tr_mutter_session_t *s, const char *mime, uint8_t **data, size_t *len) {
    if (!s || !mime || !data || !len) return -1;
    *data = NULL;
    *len = 0;
    if (tr_mutter_clipboard_enable(s) != 0) return -1;
    int fd = -1;
    pthread_mutex_lock(&s->mu);
    if (s->clip_we_own && s->clip_offer) {
        /* Mutter refuses SelectionRead while this session owns the selection. */
        uint8_t *copy = (uint8_t *)malloc(s->clip_offer_len ? s->clip_offer_len : 1);
        if (copy) memcpy(copy, s->clip_offer, s->clip_offer_len);
        *data = copy;
        *len = copy ? s->clip_offer_len : 0;
        pthread_mutex_unlock(&s->mu);
        return copy ? 0 : -1;
    }
    sd_bus_message *reply = NULL;
    int r = sd_bus_call_method(s->bus, RD_BUS, s->rd_path, RDS_IFACE, "SelectionRead",
                               NULL, &reply, "s", mime);
    if (r >= 0) {
        int bfd = -1;
        if (sd_bus_message_read(reply, "h", &bfd) >= 0 && bfd >= 0) {
            fd = fcntl(bfd, F_DUPFD_CLOEXEC, 3);
        }
        sd_bus_message_unref(reply);
    }
    pthread_mutex_unlock(&s->mu);
    if (fd < 0) return -1;

    /* Mutter fills the pipe from its main loop; read with a deadline. */
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    size_t cap = 4096, used = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    int64_t deadline = mono_ms() + 3000;
    int rc = -1;
    while (buf) {
        int64_t left = deadline - mono_ms();
        if (left <= 0) break;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int pr = poll(&p, 1, (int)left);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) break;
        if (used == cap) {
            if (cap >= TR_CLIP_MAX) break;
            uint8_t *nb = (uint8_t *)realloc(buf, cap * 2);
            if (!nb) break;
            buf = nb;
            cap *= 2;
        }
        ssize_t n = read(fd, buf + used, cap - used);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) {
            rc = 0;
            break;
        }
        used += (size_t)n;
    }
    close(fd);
    if (rc != 0) {
        free(buf);
        return -1;
    }
    *data = buf;
    *len = used;
    return 0;
}

int tr_mutter_clipboard_write(tr_mutter_session_t *s, const char *mime, const uint8_t *data, size_t len) {
    if (!s || !mime || (!data && len)) return -1;
    if (len > TR_CLIP_MAX) return -1;
    if (tr_mutter_clipboard_enable(s) != 0) return -1;
    uint8_t *copy = (uint8_t *)malloc(len ? len : 1);
    if (!copy) return -1;
    if (len) memcpy(copy, data, len);

    pthread_mutex_lock(&s->mu);
    free(s->clip_offer);
    s->clip_offer = copy;
    s->clip_offer_len = len;
    snprintf(s->clip_offer_mime, sizeof(s->clip_offer_mime), "%s", mime);

    sd_bus_message *m = NULL;
    int r = sd_bus_message_new_method_call(s->bus, &m, RD_BUS, s->rd_path, RDS_IFACE, "SetSelection");
    if (r >= 0) r = append_dict_begin(m);
    if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) r = sd_bus_message_append(m, "s", "mime-types");
    if (r >= 0) r = sd_bus_message_open_container(m, 'v', "as");
    if (r >= 0) {
        /* Offer common text aliases so every toolkit finds a match. */
        if (strncmp(mime, "text/plain", 10) == 0) {
            r = sd_bus_message_append(m, "as", 4, "text/plain;charset=utf-8", "text/plain",
                                      "UTF8_STRING", "STRING");
        } else {
            r = sd_bus_message_append(m, "as", 1, mime);
        }
    }
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = append_dict_end(m);
    if (r >= 0) r = sd_bus_call(s->bus, m, 0, NULL, NULL);
    if (r >= 0) {
        s->clip_we_own = true;
        snprintf(s->clip_owner_mimes, sizeof(s->clip_owner_mimes), "%s", mime);
    }
    sd_bus_message_unref(m);
    pthread_mutex_unlock(&s->mu);
    return r < 0 ? -1 : 0;
}

bool tr_mutter_clipboard_owned(tr_mutter_session_t *s) {
    if (!s || atomic_load(&s->closed)) return false;
    pthread_mutex_lock(&s->mu);
    bool own = s->clip_we_own;
    pthread_mutex_unlock(&s->mu);
    return own;
}

uint64_t tr_mutter_clipboard_generation(tr_mutter_session_t *s) {
    if (!s || atomic_load(&s->closed)) return 0;
    pthread_mutex_lock(&s->mu);
    uint64_t g = s->clip_gen;
    pthread_mutex_unlock(&s->mu);
    return g;
}

int tr_mutter_clipboard_mimes(tr_mutter_session_t *s, char *out, size_t cap) {
    if (!s || !out || cap == 0) return -1;
    if (tr_mutter_clipboard_enable(s) != 0) return -1;
    /* Let the dispatch thread process a pending SelectionOwnerChanged. */
    for (int i = 0; i < 10; i++) {
        pthread_mutex_lock(&s->mu);
        bool have = s->clip_owner_mimes[0] != '\0';
        if (have) snprintf(out, cap, "%s", s->clip_owner_mimes);
        pthread_mutex_unlock(&s->mu);
        if (have) return 0;
        usleep(20000);
    }
    out[0] = '\0';
    return -1;
}

/* ---------------- registry ---------------- */

#define TR_REG_MAX 32
typedef struct {
    char id[64];
    tr_mutter_session_t *s;
} reg_entry_t;
static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER;
static reg_entry_t g_reg[TR_REG_MAX];

void tr_mutter_registry_put(const char *id, tr_mutter_session_t *s) {
    if (!id || !s) return;
    pthread_mutex_lock(&g_reg_mu);
    for (int i = 0; i < TR_REG_MAX; i++) {
        if (!g_reg[i].s) {
            snprintf(g_reg[i].id, sizeof(g_reg[i].id), "%s", id);
            tr_mutter_session_ref(s);
            g_reg[i].s = s;
            break;
        }
    }
    pthread_mutex_unlock(&g_reg_mu);
}

void tr_mutter_registry_drop(const char *id, tr_mutter_session_t *s) {
    tr_mutter_session_t *victim = NULL;
    pthread_mutex_lock(&g_reg_mu);
    for (int i = 0; i < TR_REG_MAX; i++) {
        if (g_reg[i].s == s && (!id || strcmp(g_reg[i].id, id) == 0)) {
            victim = g_reg[i].s;
            g_reg[i].s = NULL;
            g_reg[i].id[0] = '\0';
            break;
        }
    }
    pthread_mutex_unlock(&g_reg_mu);
    tr_mutter_session_unref(victim);
}

static tr_mutter_session_t *registry_find(const char *id) {
    tr_mutter_session_t *found = NULL;
    pthread_mutex_lock(&g_reg_mu);
    for (int i = TR_REG_MAX - 1; i >= 0; i--) { /* newest first */
        if (!g_reg[i].s || atomic_load(&g_reg[i].s->closed)) continue;
        if (!id || strcmp(g_reg[i].id, id) == 0) {
            found = g_reg[i].s;
            tr_mutter_session_ref(found);
            break;
        }
    }
    pthread_mutex_unlock(&g_reg_mu);
    return found;
}

tr_mutter_session_t *tr_mutter_registry_get(const char *id) {
    return id ? registry_find(id) : NULL;
}

tr_mutter_session_t *tr_mutter_registry_any(void) {
    return registry_find(NULL);
}

/* ---------------- virtual monitors ---------------- */

#define TR_VIRT_MAX 4
typedef struct {
    char                 name[64];
    char                 connector[64];
    int                  width, height, fps;
    tr_mutter_session_t *sess;
    tr_pw_video_t       *video;
    tr_frame_cb          sink;      /* survives resize (recreate) */
    void                *sink_ud;
} virt_t;
static pthread_mutex_t g_virt_mu = PTHREAD_MUTEX_INITIALIZER;
static virt_t g_virt[TR_VIRT_MAX];

static int list_connectors(char conns[][64], int max);

static void virt_destroy_locked(virt_t *v) {
    if (v->video) tr_pw_video_destroy(v->video);
    if (v->sess) {
        tr_mutter_registry_drop(v->name, v->sess);
        tr_mutter_session_stop(v->sess);
        tr_mutter_session_unref(v->sess);
    }
    memset(v, 0, sizeof(*v));
}

static virt_t *virt_find_locked(const char *name) {
    for (int i = 0; i < TR_VIRT_MAX; i++) {
        if (g_virt[i].sess && strcmp(g_virt[i].name, name) == 0) {
            if (tr_mutter_session_closed(g_virt[i].sess) || tr_pw_video_failed(g_virt[i].video)) {
                virt_destroy_locked(&g_virt[i]);
                return NULL;
            }
            return &g_virt[i];
        }
    }
    return NULL;
}

int tr_mutter_virtual_ensure(const char *name, int width, int height, int fps) {
    if (!name || !name[0] || width < 64 || height < 64) return -1;
    pthread_mutex_lock(&g_virt_mu);
    virt_t *v = virt_find_locked(name);
    if (v && v->width == width && v->height == height) {
        pthread_mutex_unlock(&g_virt_mu);
        return 0;
    }
    tr_frame_cb keep_sink = NULL;
    void *keep_ud = NULL;
    char old_connector[64] = "";
    if (v) {
        keep_sink = v->sink;
        keep_ud = v->sink_ud;
        str_copy(old_connector, sizeof(old_connector), v->connector);
        virt_destroy_locked(v); /* resize = recreate: Mutter sizes from negotiation */
    }
    /* Mutter drops the old monitor asynchronously and reuses its connector
     * name for the next one. Snapshotting while the old connector is still
     * listed would hide the new monitor, so wait for it to go first. */
    bool still_listed = false;
    for (int tries = 0; old_connector[0] && tries < 40; tries++) {
        char cur[16][64];
        int ncur = list_connectors(cur, 16);
        bool present = false;
        for (int i = 0; i < ncur; i++) {
            if (strcmp(cur[i], old_connector) == 0) { present = true; break; }
        }
        if (!present) break;
        usleep(50000);
        if (tries == 39) still_listed = true;
    }
    if (still_listed) {
        /* Two TailRemote monitors at once make gnome-shell 50 crash, which
         * ends the whole desktop session. Fail the resize instead. */
        fprintf(stderr, "[tailremote] mutter: previous virtual monitor %s is still listed; not creating another\n",
                old_connector);
        pthread_mutex_unlock(&g_virt_mu);
        return -1;
    }
    v = NULL;
    for (int i = 0; i < TR_VIRT_MAX; i++) {
        if (!g_virt[i].sess) { v = &g_virt[i]; break; }
    }
    if (!v) {
        pthread_mutex_unlock(&g_virt_mu);
        return -1;
    }

    char before[16][64];
    int nbefore = list_connectors(before, 16);

    tr_mutter_session_t *s = tr_mutter_session_open(NULL, TR_MUTTER_CURSOR_EMBEDDED);
    if (!s) {
        pthread_mutex_unlock(&g_virt_mu);
        return -1;
    }
    tr_pw_video_cfg_t cfg = {
        .node_id = tr_mutter_session_node_id(s),
        .pw_fd = -1,
        .target_fps = fps > 0 ? fps : 60,
        .fixed_width = width,
        .fixed_height = height,
    };
    tr_pw_video_t *video = tr_pw_video_create(&cfg);
    if (!video) {
        tr_mutter_session_unref(s);
        pthread_mutex_unlock(&g_virt_mu);
        return -1;
    }
    snprintf(v->name, sizeof(v->name), "%s", name);
    v->width = width;
    v->height = height;
    v->fps = cfg.target_fps;
    v->sess = s;
    v->video = video;
    v->sink = keep_sink;
    v->sink_ud = keep_ud;
    if (keep_sink) tr_pw_video_set_sink(video, keep_sink, keep_ud);

    /* The monitor appears once the stream negotiated; find its connector. */
    for (int tries = 0; tries < 40 && !v->connector[0]; tries++) {
        usleep(50000);
        char after[16][64];
        int nafter = list_connectors(after, 16);
        for (int a = 0; a < nafter && !v->connector[0]; a++) {
            bool seen = false;
            for (int b = 0; b < nbefore; b++) {
                if (strcmp(after[a], before[b]) == 0) { seen = true; break; }
            }
            if (!seen) str_copy(v->connector, sizeof(v->connector), after[a]);
        }
    }
    snprintf(s->connector, sizeof(s->connector), "%s", v->connector);
    pthread_mutex_lock(&s->mu);
    if (s->stream_w <= 0 || s->stream_h <= 0) { s->stream_w = width; s->stream_h = height; }
    pthread_mutex_unlock(&s->mu);
    tr_mutter_registry_put(name, s);
    pthread_mutex_unlock(&g_virt_mu);
    if (!v->connector[0]) {
        /* Mutter on X11 accepts RecordVirtual but adds no monitor: report
         * failure instead of a display nobody can see. */
        fprintf(stderr, "[tailremote] mutter: virtual monitor %s did not appear in DisplayConfig\n", name);
        tr_mutter_virtual_remove(name);
        return -1;
    }
    return 0;
}

int tr_mutter_virtual_remove(const char *name) {
    if (!name) return -1;
    pthread_mutex_lock(&g_virt_mu);
    virt_t *v = virt_find_locked(name);
    int rc = -1;
    if (v) {
        virt_destroy_locked(v);
        rc = 0;
    }
    pthread_mutex_unlock(&g_virt_mu);
    return rc;
}

int tr_mutter_virtual_set_sink(const char *name, tr_frame_cb cb, void *ud) {
    pthread_mutex_lock(&g_virt_mu);
    virt_t *v = name ? virt_find_locked(name) : NULL;
    if (v) {
        v->sink = cb;
        v->sink_ud = ud;
        tr_pw_video_set_sink(v->video, cb, ud);
    }
    pthread_mutex_unlock(&g_virt_mu);
    return v ? 0 : -1;
}

void tr_mutter_virtual_request_settle(const char *name) {
    pthread_mutex_lock(&g_virt_mu);
    virt_t *v = name ? virt_find_locked(name) : NULL;
    if (v) tr_pw_video_request_settle(v->video);
    pthread_mutex_unlock(&g_virt_mu);
}

bool tr_mutter_virtual_exists(const char *name) {
    pthread_mutex_lock(&g_virt_mu);
    bool ok = name && virt_find_locked(name) != NULL;
    pthread_mutex_unlock(&g_virt_mu);
    return ok;
}

bool tr_mutter_virtual_name_for_connector(const char *connector, char *out, size_t cap) {
    if (!connector || !connector[0]) return false;
    bool ok = false;
    pthread_mutex_lock(&g_virt_mu);
    for (int i = 0; i < TR_VIRT_MAX; i++) {
        if (g_virt[i].sess && strcmp(g_virt[i].connector, connector) == 0) {
            str_copy(out, cap, g_virt[i].name);
            ok = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_virt_mu);
    return ok;
}

/* ---------------- DisplayConfig ---------------- */

typedef struct {
    char   connector[64];
    char   display_name[128];
    int    width, height;
    double refresh;
} mon_info_t;

/* GetCurrentState -> (u a((ssss)a(siiddada{sv})a{sv}) a(iiduba(ssss)a{sv}) a{sv}) */
static int get_state(mon_info_t *mons, int max_mons, tr_display_t *out, int max_out, int *n_out) {
    sd_bus *bus = NULL;
    sd_bus_message *rep = NULL;
    int nm = 0, nl = 0;
    int r = sd_bus_open_user(&bus);
    if (r < 0) return r;
    r = sd_bus_call_method(bus, DC_BUS, DC_PATH, DC_IFACE, "GetCurrentState", NULL, &rep, "");
    if (r < 0) goto out;

    uint32_t serial;
    sd_bus_message_read(rep, "u", &serial);
    r = sd_bus_message_enter_container(rep, 'a', "((ssss)a(siiddada{sv})a{sv})");
    if (r < 0) goto out;
    while (sd_bus_message_enter_container(rep, 'r', "(ssss)a(siiddada{sv})a{sv}") > 0) {
        const char *conn, *vendor, *product, *ser;
        sd_bus_message_read(rep, "(ssss)", &conn, &vendor, &product, &ser);
        mon_info_t mi;
        memset(&mi, 0, sizeof(mi));
        snprintf(mi.connector, sizeof(mi.connector), "%s", conn);
        snprintf(mi.display_name, sizeof(mi.display_name), "%s", product);
        sd_bus_message_enter_container(rep, 'a', "(siiddada{sv})");
        while (sd_bus_message_enter_container(rep, 'r', "siiddada{sv}") > 0) {
            const char *mode_id;
            int32_t w, h;
            double refresh, pscale;
            sd_bus_message_read(rep, "siidd", &mode_id, &w, &h, &refresh, &pscale);
            sd_bus_message_skip(rep, "ad");
            bool current = false;
            sd_bus_message_enter_container(rep, 'a', "{sv}");
            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                const char *k;
                sd_bus_message_read(rep, "s", &k);
                if (strcmp(k, "is-current") == 0) {
                    int b = 0;
                    sd_bus_message_read(rep, "v", "b", &b);
                    current = b != 0;
                } else {
                    sd_bus_message_skip(rep, "v");
                }
                sd_bus_message_exit_container(rep);
            }
            sd_bus_message_exit_container(rep);
            if (current) {
                mi.width = w;
                mi.height = h;
                mi.refresh = refresh;
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
        sd_bus_message_enter_container(rep, 'a', "{sv}");
        while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
            const char *k;
            sd_bus_message_read(rep, "s", &k);
            if (strcmp(k, "display-name") == 0) {
                const char *dn;
                if (sd_bus_message_read(rep, "v", "s", &dn) >= 0 && dn && dn[0]) {
                    snprintf(mi.display_name, sizeof(mi.display_name), "%s", dn);
                }
            } else {
                sd_bus_message_skip(rep, "v");
            }
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
        sd_bus_message_exit_container(rep);
        if (nm < max_mons) mons[nm++] = mi;
    }
    sd_bus_message_exit_container(rep);

    if (out) {
        r = sd_bus_message_enter_container(rep, 'a', "(iiduba(ssss)a{sv})");
        if (r < 0) goto out;
        while (sd_bus_message_enter_container(rep, 'r', "iiduba(ssss)a{sv}") > 0) {
            int32_t x, y;
            double scale;
            uint32_t transform;
            int primary;
            sd_bus_message_read(rep, "iidub", &x, &y, &scale, &transform, &primary);
            sd_bus_message_enter_container(rep, 'a', "(ssss)");
            const char *conn, *v2, *p2, *s2;
            while (sd_bus_message_read(rep, "(ssss)", &conn, &v2, &p2, &s2) > 0) {
                if (nl >= max_out) continue;
                const mon_info_t *mi = NULL;
                for (int i = 0; i < nm; i++) {
                    if (strcmp(mons[i].connector, conn) == 0) { mi = &mons[i]; break; }
                }
                if (!mi || mi->width <= 0) continue;
                tr_display_t *d = &out[nl];
                memset(d, 0, sizeof(*d));
                char vname[64];
                if (tr_mutter_virtual_name_for_connector(conn, vname, sizeof(vname))) {
                    snprintf(d->id, sizeof(d->id), "%s", vname);
                    snprintf(d->name, sizeof(d->name), "TailRemote Virtual Display");
                    d->headless = true;
                } else {
                    snprintf(d->id, sizeof(d->id), "%s", conn);
                    snprintf(d->name, sizeof(d->name), "%s", mi->display_name[0] ? mi->display_name : conn);
                    d->headless = false;
                }
                d->x = x;
                d->y = y;
                bool rotated = (transform & 1u) != 0;
                d->width  = rotated ? mi->height : mi->width;
                d->height = rotated ? mi->width : mi->height;
                d->refresh_hz = (int32_t)(mi->refresh + 0.5);
                d->scale = scale > 0 ? (float)scale : 1.0f;
                d->primary = primary != 0;
                nl++;
            }
            sd_bus_message_exit_container(rep);
            sd_bus_message_skip(rep, "a{sv}");
            sd_bus_message_exit_container(rep);
        }
        sd_bus_message_exit_container(rep);
    }
    r = 0;

out:
    sd_bus_message_unref(rep);
    sd_bus_flush_close_unref(bus);
    if (r < 0) return r;
    if (n_out) *n_out = out ? nl : nm;
    return 0;
}

static int list_connectors(char conns[][64], int max) {
    mon_info_t mons[16];
    int n = 0;
    if (get_state(mons, 16, NULL, 0, &n) < 0) return 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) str_copy(conns[i], 64, mons[i].connector);
    return n;
}

int tr_mutter_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return -1;
    mon_info_t mons[16];
    int n = 0;
    if (get_state(mons, 16, out, max_out, &n) < 0) return -1;
    return n;
}

/* ---------------- Real monitors off / exact restore ---------------- */

#define LAY_MAX_MON    16
#define LAY_MAX_MODES  96
#define LAY_MAX_SCALES 16

typedef struct {
    char   connector[64];
    char   cur_mode[64];
    double scales[LAY_MAX_SCALES]; /* supported scales of the current mode */
    int    n_scales;
    char   modes[LAY_MAX_MODES][64];
    int    n_modes;
} lay_mon_t;

typedef struct {
    uint32_t    serial;
    tr_layout_t layout;            /* every logical monitor, virtual ones included */
    lay_mon_t   mons[LAY_MAX_MON];
    int         n_mons;
    bool        supports_layout_mode;
} lay_state_t;

static pthread_mutex_t g_disp_mu = PTHREAD_MUTEX_INITIALIZER;
static bool            g_disp_saved;
static tr_layout_t     g_disp_layout;

static int read_layout(sd_bus *bus, lay_state_t *st) {
    memset(st, 0, sizeof(*st));
    sd_bus_message *rep = NULL;
    int r = sd_bus_call_method(bus, DC_BUS, DC_PATH, DC_IFACE, "GetCurrentState", NULL, &rep, "");
    if (r < 0) return r;
    r = sd_bus_message_read(rep, "u", &st->serial);
    if (r < 0) goto out;
    r = sd_bus_message_enter_container(rep, 'a', "((ssss)a(siiddada{sv})a{sv})");
    if (r < 0) goto out;
    while (sd_bus_message_enter_container(rep, 'r', "(ssss)a(siiddada{sv})a{sv}") > 0) {
        const char *conn, *vendor, *product, *ser;
        sd_bus_message_read(rep, "(ssss)", &conn, &vendor, &product, &ser);
        lay_mon_t *m = st->n_mons < LAY_MAX_MON ? &st->mons[st->n_mons] : NULL;
        if (m) str_copy(m->connector, sizeof(m->connector), conn);
        sd_bus_message_enter_container(rep, 'a', "(siiddada{sv})");
        while (sd_bus_message_enter_container(rep, 'r', "siiddada{sv}") > 0) {
            const char *mode_id;
            int32_t w, h;
            double refresh, pscale;
            sd_bus_message_read(rep, "siidd", &mode_id, &w, &h, &refresh, &pscale);
            double scales[LAY_MAX_SCALES];
            int ns = 0;
            sd_bus_message_enter_container(rep, 'a', "d");
            double sc;
            while (sd_bus_message_read(rep, "d", &sc) > 0) {
                if (ns < LAY_MAX_SCALES) scales[ns++] = sc;
            }
            sd_bus_message_exit_container(rep);
            bool current = false;
            sd_bus_message_enter_container(rep, 'a', "{sv}");
            while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
                const char *k;
                sd_bus_message_read(rep, "s", &k);
                if (strcmp(k, "is-current") == 0) {
                    int b = 0;
                    sd_bus_message_read(rep, "v", "b", &b);
                    current = b != 0;
                } else {
                    sd_bus_message_skip(rep, "v");
                }
                sd_bus_message_exit_container(rep);
            }
            sd_bus_message_exit_container(rep);
            sd_bus_message_exit_container(rep);
            if (m) {
                if (m->n_modes < LAY_MAX_MODES) str_copy(m->modes[m->n_modes++], 64, mode_id);
                if (current) {
                    str_copy(m->cur_mode, sizeof(m->cur_mode), mode_id);
                    memcpy(m->scales, scales, sizeof(double) * (size_t)ns);
                    m->n_scales = ns;
                }
            }
        }
        sd_bus_message_exit_container(rep);
        sd_bus_message_skip(rep, "a{sv}");
        sd_bus_message_exit_container(rep);
        if (m) st->n_mons++;
    }
    sd_bus_message_exit_container(rep);

    r = sd_bus_message_enter_container(rep, 'a', "(iiduba(ssss)a{sv})");
    if (r < 0) goto out;
    while (sd_bus_message_enter_container(rep, 'r', "iiduba(ssss)a{sv}") > 0) {
        int32_t x, y;
        double scale;
        uint32_t transform;
        int primary;
        sd_bus_message_read(rep, "iidub", &x, &y, &scale, &transform, &primary);
        tr_layout_lm_t *lm = st->layout.n_lm < TR_LAYOUT_MAX_LM ? &st->layout.lm[st->layout.n_lm] : NULL;
        if (lm) {
            memset(lm, 0, sizeof(*lm));
            lm->x = x;
            lm->y = y;
            lm->scale = scale;
            lm->transform = transform;
            lm->primary = primary != 0;
        }
        sd_bus_message_enter_container(rep, 'a', "(ssss)");
        const char *conn, *v2, *p2, *s2;
        while (sd_bus_message_read(rep, "(ssss)", &conn, &v2, &p2, &s2) > 0) {
            if (!lm || lm->n_mon >= TR_LAYOUT_MAX_MON) continue;
            const char *mode = "";
            for (int i = 0; i < st->n_mons; i++) {
                if (strcmp(st->mons[i].connector, conn) == 0) { mode = st->mons[i].cur_mode; break; }
            }
            str_copy(lm->mon[lm->n_mon].connector, 64, conn);
            str_copy(lm->mon[lm->n_mon].mode_id, 64, mode);
            lm->n_mon++;
        }
        sd_bus_message_exit_container(rep);
        sd_bus_message_skip(rep, "a{sv}");
        sd_bus_message_exit_container(rep);
        if (lm && lm->n_mon > 0) st->layout.n_lm++;
    }
    sd_bus_message_exit_container(rep);

    r = sd_bus_message_enter_container(rep, 'a', "{sv}");
    if (r < 0) goto out;
    while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
        const char *k;
        sd_bus_message_read(rep, "s", &k);
        if (strcmp(k, "layout-mode") == 0) {
            uint32_t u = 0;
            if (sd_bus_message_read(rep, "v", "u", &u) >= 0) {
                st->layout.has_layout_mode = true;
                st->layout.layout_mode = u;
            }
        } else if (strcmp(k, "supports-changing-layout-mode") == 0) {
            int b = 0;
            if (sd_bus_message_read(rep, "v", "b", &b) >= 0) st->supports_layout_mode = b != 0;
        } else {
            sd_bus_message_skip(rep, "v");
        }
        sd_bus_message_exit_container(rep);
    }
    sd_bus_message_exit_container(rep);
    r = 0;
out:
    sd_bus_message_unref(rep);
    return r;
}

/* ApplyMonitorsConfig(u serial, u method, a(iiduba(ssa{sv})) lms, a{sv} props); method 1 = temporary. */
static int apply_layout(sd_bus *bus, uint32_t serial, const tr_layout_t *l, bool supports_layout_mode) {
    sd_bus_message *m = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_message_new_method_call(bus, &m, DC_BUS, DC_PATH, DC_IFACE, "ApplyMonitorsConfig");
    if (r < 0) return r;
    r = sd_bus_message_append(m, "uu", serial, (uint32_t)1);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(iiduba(ssa{sv}))");
    for (int i = 0; r >= 0 && i < l->n_lm; i++) {
        const tr_layout_lm_t *lm = &l->lm[i];
        r = sd_bus_message_open_container(m, 'r', "iiduba(ssa{sv})");
        if (r >= 0) r = sd_bus_message_append(m, "iidub", lm->x, lm->y, lm->scale, lm->transform, (int)lm->primary);
        if (r >= 0) r = sd_bus_message_open_container(m, 'a', "(ssa{sv})");
        for (int j = 0; r >= 0 && j < lm->n_mon; j++) {
            r = sd_bus_message_open_container(m, 'r', "ssa{sv}");
            if (r >= 0) r = sd_bus_message_append(m, "ss", lm->mon[j].connector, lm->mon[j].mode_id);
            if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
            if (r >= 0) r = sd_bus_message_close_container(m);
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_close_container(m);
    }
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0 && supports_layout_mode && l->has_layout_mode) r = append_kv_u(m, "layout-mode", l->layout_mode);
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_call(bus, m, 5 * 1000000ULL, &err, NULL);
    if (r < 0) {
        fprintf(stderr, "[tailremote] mutter: ApplyMonitorsConfig failed: %s\n",
                err.message ? err.message : strerror(-r));
    }
    sd_bus_error_free(&err);
    sd_bus_message_unref(m);
    return r;
}

static bool layout_state_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    int n;
    if (xdg && xdg[0] == '/') n = snprintf(out, cap, "%s/tailremote/display-layout", xdg);
    else if (home && home[0] == '/') n = snprintf(out, cap, "%s/.local/state/tailremote/display-layout", home);
    else return false;
    return n > 0 && (size_t)n < cap;
}

static void layout_file_write(const tr_layout_t *l) {
    char path[512], text[4096];
    if (!layout_state_path(path, sizeof(path)) || !tr_layout_to_text(l, text, sizeof(text))) return;
    char dir[512];
    str_copy(dir, sizeof(dir), path);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    *slash = '\0';
    char parent[512];
    str_copy(parent, sizeof(parent), dir);
    char *ps = strrchr(parent, '/');
    if (ps) { *ps = '\0'; (void)mkdir(parent, 0700); }
    (void)mkdir(dir, 0700);
    (void)tr_settings_write_atomic_0600(path, text, strlen(text));
}

static void layout_file_remove(void) {
    char path[512];
    if (layout_state_path(path, sizeof(path))) (void)unlink(path);
}

static bool is_tailremote_connector(const char *conn) {
    char name[64];
    return tr_mutter_virtual_name_for_connector(conn, name, sizeof(name));
}

int tr_mutter_display_save(void) {
    pthread_mutex_lock(&g_disp_mu);
    if (g_disp_saved) {
        pthread_mutex_unlock(&g_disp_mu);
        return 0;
    }
    sd_bus *bus = NULL;
    int r = sd_bus_open_user(&bus);
    lay_state_t *st = calloc(1, sizeof(*st));
    if (r >= 0 && st) r = read_layout(bus, st);
    else if (r >= 0) r = -ENOMEM;
    if (r >= 0) {
        /* Keep real monitors only; an existing TailRemote virtual display is
         * not part of the layout to come back to. */
        tr_layout_t keep = st->layout;
        keep.n_lm = 0;
        for (int i = 0; i < st->layout.n_lm; i++) {
            tr_layout_lm_t lm = st->layout.lm[i];
            int n = 0;
            for (int j = 0; j < lm.n_mon; j++) {
                if (!is_tailremote_connector(lm.mon[j].connector) && lm.mon[j].mode_id[0]) lm.mon[n++] = lm.mon[j];
            }
            lm.n_mon = n;
            if (n > 0) keep.lm[keep.n_lm++] = lm;
        }
        if (keep.n_lm > 0) {
            g_disp_layout = keep;
            g_disp_saved = true;
            layout_file_write(&keep);
            fprintf(stderr, "[tailremote] mutter: saved the monitor layout (%d logical monitor(s))\n", keep.n_lm);
        } else {
            r = -ENOENT;
        }
    }
    free(st);
    sd_bus_flush_close_unref(bus);
    pthread_mutex_unlock(&g_disp_mu);
    return r < 0 ? r : 0;
}

int tr_mutter_display_solo(const char *virtual_name, double want_scale) {
    int64_t t_start = mono_ms();
    char conn[64] = "";
    pthread_mutex_lock(&g_virt_mu);
    virt_t *v = virtual_name ? virt_find_locked(virtual_name) : NULL;
    if (v) str_copy(conn, sizeof(conn), v->connector);
    pthread_mutex_unlock(&g_virt_mu);
    if (!conn[0]) return -1;

    sd_bus *bus = NULL;
    int r = sd_bus_open_user(&bus);
    if (r < 0) return r;
    lay_state_t *st = calloc(1, sizeof(*st));
    if (!st) {
        sd_bus_flush_close_unref(bus);
        return -ENOMEM;
    }
    r = -1;
    /* The new monitor's mode shows up once its stream is negotiated. */
    for (int tries = 0; tries < 30; tries++) {
        if (read_layout(bus, st) >= 0) {
            const lay_mon_t *vm = NULL;
            for (int i = 0; i < st->n_mons; i++) {
                if (strcmp(st->mons[i].connector, conn) == 0) { vm = &st->mons[i]; break; }
            }
            if (vm && vm->cur_mode[0]) {
                tr_layout_t solo;
                memset(&solo, 0, sizeof(solo));
                solo.n_lm = 1;
                solo.lm[0].scale = tr_layout_pick_scale(want_scale > 0 ? want_scale : 1.0, vm->scales, vm->n_scales);
                solo.lm[0].primary = true;
                solo.lm[0].n_mon = 1;
                str_copy(solo.lm[0].mon[0].connector, 64, conn);
                str_copy(solo.lm[0].mon[0].mode_id, 64, vm->cur_mode);
                solo.has_layout_mode = st->layout.has_layout_mode;
                solo.layout_mode = st->layout.layout_mode;
                r = apply_layout(bus, st->serial, &solo, st->supports_layout_mode);
                if (r >= 0) break;
            }
        }
        usleep(100000);
    }
    if (r >= 0) {
        sd_bus_set_property(bus, DC_BUS, DC_PATH, DC_IFACE, "PowerSaveMode", NULL, "i", 3);
        usleep(300000);
        sd_bus_set_property(bus, DC_BUS, DC_PATH, DC_IFACE, "PowerSaveMode", NULL, "i", 0);
    }
    free(st);
    sd_bus_flush_close_unref(bus);
    fprintf(stderr, "[tailremote] mutter: real monitors off, %s alone: %s (%lld ms)\n", conn,
            r < 0 ? "FAILED" : "ok", (long long)(mono_ms() - t_start));
    return r < 0 ? r : 0;
}

/* Drop monitors that are gone or whose saved mode no longer exists; keep one primary. */
static void layout_fit_to_state(tr_layout_t *l, const lay_state_t *st) {
    int nl = 0;
    bool have_primary = false;
    for (int i = 0; i < l->n_lm; i++) {
        tr_layout_lm_t lm = l->lm[i];
        int n = 0;
        for (int j = 0; j < lm.n_mon; j++) {
            const lay_mon_t *m = NULL;
            for (int k = 0; k < st->n_mons; k++) {
                if (strcmp(st->mons[k].connector, lm.mon[j].connector) == 0) { m = &st->mons[k]; break; }
            }
            if (!m) continue;
            bool mode_ok = false;
            for (int k = 0; k < m->n_modes; k++) {
                if (strcmp(m->modes[k], lm.mon[j].mode_id) == 0) { mode_ok = true; break; }
            }
            if (!mode_ok) {
                if (!m->cur_mode[0]) continue;
                str_copy(lm.mon[j].mode_id, 64, m->cur_mode);
            }
            lm.mon[n++] = lm.mon[j];
        }
        lm.n_mon = n;
        if (n == 0) continue;
        if (lm.primary) {
            if (have_primary) lm.primary = false;
            have_primary = true;
        }
        l->lm[nl++] = lm;
    }
    l->n_lm = nl;
    if (nl > 0 && !have_primary) l->lm[0].primary = true;
}

/* Is the real output for a Mutter connector lit? DRM calls it HDMI-A-1 where
 * Mutter says HDMI-1. 1 lit, 0 dark, -1 unknown (not found or unplugged). */
static int drm_output_lit(const char *conn) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return -1;
    int res = -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "card", 4) != 0) continue;
        const char *dash = strchr(e->d_name, '-');
        if (!dash) continue;
        const char *k = dash + 1;
        char norm[80];
        if (strncmp(k, "HDMI-A-", 7) == 0) snprintf(norm, sizeof(norm), "HDMI-%s", k + 7);
        else snprintf(norm, sizeof(norm), "%s", k);
        if (strcmp(norm, conn) != 0) continue;
        char path[512], st[32] = {0}, en[32] = {0}, dp[32] = {0};
        FILE *f;
        snprintf(path, sizeof(path), "/sys/class/drm/%s/status", e->d_name);
        if ((f = fopen(path, "r"))) { if (!fgets(st, sizeof(st), f)) st[0] = 0; fclose(f); }
        if (strncmp(st, "connected", 9) != 0) continue;
        snprintf(path, sizeof(path), "/sys/class/drm/%s/enabled", e->d_name);
        if ((f = fopen(path, "r"))) { if (!fgets(en, sizeof(en), f)) en[0] = 0; fclose(f); }
        snprintf(path, sizeof(path), "/sys/class/drm/%s/dpms", e->d_name);
        if ((f = fopen(path, "r"))) { if (!fgets(dp, sizeof(dp), f)) dp[0] = 0; fclose(f); }
        res = strncmp(en, "enabled", 7) == 0 && (dp[0] == 0 || strncmp(dp, "On", 2) == 0);
        break;
    }
    closedir(d);
    return res;
}

/* Connectors of l whose output is still dark; names go into out. */
static int layout_dark(const tr_layout_t *l, char *out, size_t cap) {
    int n = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < l->n_lm; i++) {
        for (int j = 0; j < l->lm[i].n_mon; j++) {
            if (drm_output_lit(l->lm[i].mon[j].connector) != 0) continue;
            size_t len = strlen(out);
            snprintf(out + len, cap - len, "%s%s", n ? " " : "", l->lm[i].mon[j].connector);
            n++;
        }
    }
    return n;
}

/* After a restore Mutter can believe the monitors are on while the kernel
 * left them dark (seen as "Failed to lock front buffer"). Check the real
 * outputs and apply the layout again, at most 3 times; the last try first
 * shows the primary monitor alone so Mutter has to rebuild every output. */
static void relight_check(sd_bus *bus, lay_state_t *st, const tr_layout_t *saved) {
    char dark[256];
    for (int attempt = 0; attempt <= 3; attempt++) {
        usleep(attempt ? 2000000 : 1500000);
        tr_layout_t want = *saved;
        int nd = layout_dark(&want, dark, sizeof(dark));
        if (nd == 0) {
            fprintf(stderr, "[tailremote] mutter: monitors lit after restore%s\n",
                    attempt ? " (re-applied)" : "");
            return;
        }
        if (attempt == 3) break;
        fprintf(stderr, "[tailremote] mutter: still dark after restore: %s; re-applying layout (try %d)\n", dark,
                attempt + 1);
        if (read_layout(bus, st) < 0) continue;
        layout_fit_to_state(&want, st);
        if (want.n_lm == 0) return;
        if (attempt == 2 && want.n_lm > 1) {
            tr_layout_t one = want;
            int pi = 0;
            for (int i = 0; i < one.n_lm; i++) if (one.lm[i].primary) pi = i;
            one.lm[0] = one.lm[pi];
            one.lm[0].x = one.lm[0].y = 0;
            one.lm[0].primary = true;
            one.n_lm = 1;
            if (apply_layout(bus, st->serial, &one, st->supports_layout_mode) >= 0) {
                usleep(1500000);
                if (read_layout(bus, st) < 0) continue;
            }
        }
        int r = apply_layout(bus, st->serial, &want, st->supports_layout_mode);
        fprintf(stderr, "[tailremote] mutter: re-apply layout: %s\n", r >= 0 ? "ok" : "FAILED");
    }
    fprintf(stderr, "[tailremote] mutter: monitors still dark after 3 re-applies: %s\n", dark);
}

static int restore_locked(void) {
    if (!g_disp_saved) return 0;
    int64_t t_start = mono_ms();
    sd_bus *bus = NULL;
    int r = sd_bus_open_user(&bus);
    if (r < 0) return r;
    lay_state_t *st = calloc(1, sizeof(*st));
    if (!st) {
        sd_bus_flush_close_unref(bus);
        return -ENOMEM;
    }
    r = -1;
    for (int tries = 0; tries < 40; tries++) {
        if (read_layout(bus, st) < 0) {
            usleep(100000);
            continue;
        }
        /* Wait until no TailRemote virtual monitor is left. */
        bool virt_left = false;
        for (int i = 0; i < st->n_mons; i++) {
            if (is_tailremote_connector(st->mons[i].connector)) { virt_left = true; break; }
        }
        if (virt_left) {
            usleep(100000);
            continue;
        }
        tr_layout_t want = g_disp_layout;
        layout_fit_to_state(&want, st);
        if (want.n_lm == 0) {
            r = 0; /* the saved monitors are gone: leave Mutter's choice */
            break;
        }
        r = apply_layout(bus, st->serial, &want, st->supports_layout_mode);
        if (r >= 0) break;
        usleep(200000); /* serial raced a hotplug: read again */
    }
    tr_layout_t restored = g_disp_layout;
    if (r >= 0) {
        g_disp_saved = false;
        layout_file_remove();
    }
    fprintf(stderr, "[tailremote] mutter: monitor layout restore: %s (%lld ms)\n", r >= 0 ? "ok" : "FAILED",
            (long long)(mono_ms() - t_start));
    if (r >= 0) relight_check(bus, st, &restored);
    free(st);
    sd_bus_flush_close_unref(bus);
    return r < 0 ? r : 0;
}

int tr_mutter_display_restore(void) {
    pthread_mutex_lock(&g_disp_mu);
    int r = restore_locked();
    pthread_mutex_unlock(&g_disp_mu);
    return r;
}

bool tr_mutter_display_saved(void) {
    pthread_mutex_lock(&g_disp_mu);
    bool s = g_disp_saved;
    pthread_mutex_unlock(&g_disp_mu);
    return s;
}

void tr_mutter_display_restore_stale(void) {
    char path[512];
    if (!layout_state_path(path, sizeof(path))) return;
    FILE *f = fopen(path, "re");
    if (!f) return;
    char text[4096];
    size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = '\0';
    pthread_mutex_lock(&g_disp_mu);
    if (!g_disp_saved && tr_layout_from_text(text, &g_disp_layout)) {
        g_disp_saved = true;
        fprintf(stderr, "[tailremote] mutter: restoring the monitor layout saved before an unclean exit\n");
        (void)restore_locked();
    } else if (!g_disp_saved) {
        layout_file_remove();
    }
    pthread_mutex_unlock(&g_disp_mu);
}

#endif /* TAILREMOTE_HAS_GNOME */
