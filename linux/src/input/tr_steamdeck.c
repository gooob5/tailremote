#include "input/tr_steamdeck.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/uhid.h>
#include <sys/timerfd.h>
#define TR_HAVE_UHID 1
#endif

/* Valve controller feature commands (see SDL's steam/controller_constants.h). */
#define DECK_GET_ATTRIBUTES 0x83
#define DECK_GET_STRING_ATTRIBUTE 0xAE

static const uint8_t k_descriptor[] = {
    0x06, 0xFF, 0xFF, /* Usage Page (Vendor 0xFFFF) */
    0x09, 0x01,       /* Usage (1) */
    0xA1, 0x01,       /* Collection (Application) */
    0x09, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x81, 0x02, /* Input: 64 bytes */
    0x09, 0x03, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x91, 0x02, /* Output: 64 bytes */
    0x09, 0x04, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0xB1, 0x02, /* Feature: 64 bytes */
    0xC0,
};

const uint8_t *tr_steamdeck_descriptor(size_t *len) {
    if (len) *len = sizeof(k_descriptor);
    return k_descriptor;
}

bool tr_steamdeck_valid_input(const uint8_t *d, size_t len) {
    /* ValveInReport_t: u16 version (1), u8 type (0x09 = Deck state), u8 length. */
    return d && len == TR_DECK_REPORT && d[0] == 0x01 && d[1] == 0x00 && d[2] == 0x09;
}

static void put_le16(uint8_t *p, int v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

/* Bit positions as hid-steam reads them (byte 8 onwards). */
void tr_steamdeck_from_gamepad(const tr_gamepad_state_t *st, uint8_t out[TR_DECK_REPORT]) {
    static const struct { uint8_t gp, byte, bit; } map[] = {
        {TR_GP_RB, 8, 2}, {TR_GP_LB, 8, 3}, {TR_GP_Y, 8, 4}, {TR_GP_B, 8, 5}, {TR_GP_X, 8, 6}, {TR_GP_A, 8, 7},
        {TR_GP_UP, 9, 0}, {TR_GP_RIGHT, 9, 1}, {TR_GP_LEFT, 9, 2}, {TR_GP_DOWN, 9, 3},
        {TR_GP_BACK, 9, 4}, {TR_GP_GUIDE, 9, 5}, {TR_GP_START, 9, 6}, {TR_GP_LS, 10, 6}, {TR_GP_RS, 11, 2},
    };
    memset(out, 0, TR_DECK_REPORT);
    out[0] = 0x01; out[2] = 0x09; out[3] = 0x40;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (st->buttons & (1u << map[i].gp)) out[map[i].byte] |= (uint8_t)(1u << map[i].bit);
    if (st->rt > 250) out[8] |= 0x01;
    if (st->lt > 250) out[8] |= 0x02;
    put_le16(out + 44, st->lt * 32767 / 255);
    put_le16(out + 46, st->rt * 32767 / 255);
    /* Sticks: the Deck reports up as positive, the browser as negative. */
    put_le16(out + 48, st->axes[0]);
    put_le16(out + 50, st->axes[1] == -32768 ? 32767 : -st->axes[1]);
    put_le16(out + 52, st->axes[2]);
    put_le16(out + 54, st->axes[3] == -32768 ? 32767 : -st->axes[3]);
}

static const uint8_t *strip_id(const uint8_t *d, size_t *len);

bool tr_steamdeck_haptic(const uint8_t *d, size_t len, uint8_t out[TR_DECK_REPORT]) {
    d = strip_id(d, &len);
    /* Trackpad pulse, haptic command, rumble (SDL's controller_constants.h). */
    if (!d || len < 2 || (d[0] != 0x8F && d[0] != 0xEA && d[0] != 0xEB)) return false;
    memset(out, 0, TR_DECK_REPORT);
    memcpy(out, d, len < TR_DECK_REPORT ? len : TR_DECK_REPORT);
    return true;
}

/* Skip a leading report-ID byte (0) that hidraw clients may include. */
static const uint8_t *strip_id(const uint8_t *d, size_t *len) {
    if (d && *len == TR_DECK_REPORT + 1 && d[0] == 0) {
        (*len)--;
        return d + 1;
    }
    return d;
}

void tr_steamdeck_feature_reply(const uint8_t *last_set, size_t last_len,
                                const uint8_t *attrs, size_t attrs_len,
                                const uint8_t *serial, size_t serial_len,
                                uint8_t out[TR_DECK_REPORT]) {
    memset(out, 0, TR_DECK_REPORT);
    last_set = strip_id(last_set, &last_len);
    attrs = strip_id(attrs, &attrs_len);
    serial = strip_id(serial, &serial_len);
    uint8_t cmd = (last_set && last_len > 0) ? last_set[0] : 0;
    if (cmd == DECK_GET_ATTRIBUTES) {
        if (attrs && attrs_len >= 2 && attrs[0] == DECK_GET_ATTRIBUTES) {
            memcpy(out, attrs, attrs_len < TR_DECK_REPORT ? attrs_len : TR_DECK_REPORT);
            return;
        }
        /* Generic: tag/value pairs {u8 tag, u32 le}: unique id, product id. */
        static const uint8_t generic[] = {
            DECK_GET_ATTRIBUTES, 10,
            0x00, 0x01, 0x00, 0x00, 0x00, /* ATTRIB_UNIQUE_ID */
            0x01, TR_DECK_PID & 0xff, TR_DECK_PID >> 8, 0x00, 0x00, /* ATTRIB_PRODUCT_ID */
        };
        memcpy(out, generic, sizeof(generic));
        return;
    }
    if (cmd == DECK_GET_STRING_ATTRIBUTE) {
        if (serial && serial_len >= 3 && serial[0] == DECK_GET_STRING_ATTRIBUTE &&
            (last_len < 3 || serial[2] == last_set[2])) {
            memcpy(out, serial, serial_len < TR_DECK_REPORT ? serial_len : TR_DECK_REPORT);
            return;
        }
        static const char sn[] = "TRDECK0001";
        out[0] = DECK_GET_STRING_ATTRIBUTE;
        out[1] = (uint8_t)(sizeof(sn) - 1 + 1);
        out[2] = last_len >= 3 ? last_set[2] : 1;
        memcpy(out + 3, sn, sizeof(sn) - 1);
        return;
    }
    /* Anything else (settings, lizard mode, haptics): echo the command, as
     * the firmware does, so the host's Steam sees it accepted. */
    if (last_set && last_len) memcpy(out, last_set, last_len < TR_DECK_REPORT ? last_len : TR_DECK_REPORT);
}

#ifdef TR_HAVE_UHID

bool tr_steamdeck_available(void) { return access("/dev/uhid", R_OK | W_OK) == 0; }

struct tr_steamdeck {
    int fd;
    pthread_t thread;
    atomic_bool stop;
    pthread_mutex_t mu; /* writes to fd, last_set */
    uint8_t last_set[TR_DECK_REPORT + 1];
    size_t last_len;
    uint8_t attrs[TR_DECK_REPORT], serial[TR_DECK_REPORT];
    size_t attrs_len, serial_len;
    int timer;
    uint8_t state[TR_DECK_REPORT]; /* what is repeated while no raw reports arrive */
    uint32_t counter;
    uint64_t raw_ms; /* last raw report from the viewer */
    tr_deck_haptic_fn haptic_fn;
    void *haptic_ctx;
};

static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static bool ids_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    return home && snprintf(out, cap, "%s/.config/tailremote/deck-ids", home) < (int)cap;
}

static void uhid_write(tr_steamdeck_t *d, const struct uhid_event *ev) {
    ssize_t w = write(d->fd, ev, sizeof(*ev));
    (void)w;
}

/* Call with d->mu held. */
static void send_report(tr_steamdeck_t *d, const uint8_t *report) {
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_INPUT2;
    ev.u.input2.size = TR_DECK_REPORT;
    memcpy(ev.u.input2.data, report, TR_DECK_REPORT);
    uhid_write(d, &ev);
}

/* 250 reports a second, like the real controller, whenever the viewer's raw
 * reports are not arriving. Raw input that stops also releases everything. */
static void tick(tr_steamdeck_t *d) {
    pthread_mutex_lock(&d->mu);
    if (!d->raw_ms || now_ms() - d->raw_ms > 300) {
        d->counter++;
        for (int i = 0; i < 4; i++) d->state[4 + i] = (uint8_t)(d->counter >> (8 * i));
        send_report(d, d->state);
    }
    pthread_mutex_unlock(&d->mu);
}

static void *deck_thread(void *arg) {
    tr_steamdeck_t *d = arg;
    while (!atomic_load(&d->stop)) {
        struct pollfd p[2] = { { .fd = d->fd, .events = POLLIN }, { .fd = d->timer, .events = POLLIN } };
        if (poll(p, 2, 200) <= 0) continue;
        if (p[1].revents & POLLIN) {
            uint64_t n_exp;
            if (read(d->timer, &n_exp, sizeof(n_exp)) > 0) tick(d);
        }
        if (!(p[0].revents & POLLIN)) continue;
        struct uhid_event ev;
        ssize_t n = read(d->fd, &ev, sizeof(ev));
        if (n <= 0) continue;
        struct uhid_event reply;
        memset(&reply, 0, sizeof(reply));
        pthread_mutex_lock(&d->mu);
        if (ev.type == UHID_SET_REPORT) {
            size_t len = ev.u.set_report.size;
            if (len > sizeof(d->last_set)) len = sizeof(d->last_set);
            memcpy(d->last_set, ev.u.set_report.data, len);
            d->last_len = len;
            reply.type = UHID_SET_REPORT_REPLY;
            reply.u.set_report_reply.id = ev.u.set_report.id;
            reply.u.set_report_reply.err = 0;
            uhid_write(d, &reply);
            uint8_t h[TR_DECK_REPORT];
            if (d->haptic_fn && tr_steamdeck_haptic(ev.u.set_report.data, len, h)) d->haptic_fn(d->haptic_ctx, h);
        } else if (ev.type == UHID_OUTPUT) {
            uint8_t h[TR_DECK_REPORT];
            size_t len = ev.u.output.size > sizeof(ev.u.output.data) ? sizeof(ev.u.output.data) : ev.u.output.size;
            if (d->haptic_fn && tr_steamdeck_haptic(ev.u.output.data, len, h)) d->haptic_fn(d->haptic_ctx, h);
        } else if (ev.type == UHID_GET_REPORT) {
            reply.type = UHID_GET_REPORT_REPLY;
            reply.u.get_report_reply.id = ev.u.get_report.id;
            reply.u.get_report_reply.err = 0;
            /* hidraw callers with report ID 0 expect the ID byte first. */
            reply.u.get_report_reply.data[0] = 0;
            tr_steamdeck_feature_reply(d->last_set, d->last_len, d->attrs, d->attrs_len, d->serial,
                                       d->serial_len, reply.u.get_report_reply.data + 1);
            reply.u.get_report_reply.size = TR_DECK_REPORT + 1;
            uhid_write(d, &reply);
        }
        pthread_mutex_unlock(&d->mu);
    }
    return NULL;
}

tr_steamdeck_t *tr_steamdeck_create(const uint8_t *attrs, size_t attrs_len,
                                    const uint8_t *serial, size_t serial_len) {
    tr_steamdeck_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    pthread_mutex_init(&d->mu, NULL);
    if (attrs && attrs_len) {
        d->attrs_len = attrs_len > TR_DECK_REPORT ? TR_DECK_REPORT : attrs_len;
        memcpy(d->attrs, attrs, d->attrs_len);
    }
    if (serial && serial_len) {
        d->serial_len = serial_len > TR_DECK_REPORT ? TR_DECK_REPORT : serial_len;
        memcpy(d->serial, serial, d->serial_len);
    }
    char path[512];
    FILE *f;
    if (!d->attrs_len && !d->serial_len && ids_path(path, sizeof(path)) && (f = fopen(path, "rb"))) {
        if (fread(d->attrs, 1, TR_DECK_REPORT, f) == TR_DECK_REPORT && fread(d->serial, 1, TR_DECK_REPORT, f) == TR_DECK_REPORT)
            d->attrs_len = d->serial_len = TR_DECK_REPORT;
        fclose(f);
    }
    const tr_gamepad_state_t idle = {0};
    tr_steamdeck_from_gamepad(&idle, d->state);
    d->timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (d->timer >= 0) {
        struct itimerspec its = { .it_interval = { 0, 4000000 }, .it_value = { 0, 4000000 } };
        timerfd_settime(d->timer, 0, &its, NULL);
    }
    d->fd = open("/dev/uhid", O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (d->fd < 0) {
        fprintf(stderr, "[tailremote] steamdeck: /dev/uhid: %s\n", strerror(errno));
        pthread_mutex_destroy(&d->mu);
        free(d);
        return NULL;
    }
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_CREATE2;
    snprintf((char *)ev.u.create2.name, sizeof(ev.u.create2.name), "Valve Software Steam Deck Controller");
    snprintf((char *)ev.u.create2.phys, sizeof(ev.u.create2.phys), "tailremote");
    snprintf((char *)ev.u.create2.uniq, sizeof(ev.u.create2.uniq), "tailremote-deck");
    ev.u.create2.rd_size = sizeof(k_descriptor);
    memcpy(ev.u.create2.rd_data, k_descriptor, sizeof(k_descriptor));
    ev.u.create2.bus = 0x03; /* BUS_USB */
    ev.u.create2.vendor = TR_DECK_VID;
    ev.u.create2.product = TR_DECK_PID;
    ev.u.create2.version = 0x0200;
    if (write(d->fd, &ev, sizeof(ev)) != (ssize_t)sizeof(ev) ||
        pthread_create(&d->thread, NULL, deck_thread, d) != 0) {
        fprintf(stderr, "[tailremote] steamdeck: UHID_CREATE2 failed: %s\n", strerror(errno));
        close(d->fd);
        pthread_mutex_destroy(&d->mu);
        free(d);
        return NULL;
    }
    return d;
}

void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *report, size_t len) {
    if (!d || !tr_steamdeck_valid_input(report, len)) return;
    pthread_mutex_lock(&d->mu);
    d->raw_ms = now_ms();
    send_report(d, report);
    pthread_mutex_unlock(&d->mu);
}

void tr_steamdeck_gamepad(tr_steamdeck_t *d, const tr_gamepad_state_t *st) {
    if (!d || !st) return;
    pthread_mutex_lock(&d->mu);
    if (!d->raw_ms || now_ms() - d->raw_ms > 1000) {
        tr_steamdeck_from_gamepad(st, d->state);
        send_report(d, d->state);
    }
    pthread_mutex_unlock(&d->mu);
}

void tr_steamdeck_set_haptics(tr_steamdeck_t *d, tr_deck_haptic_fn fn, void *ctx) {
    if (!d) return;
    pthread_mutex_lock(&d->mu);
    d->haptic_fn = fn;
    d->haptic_ctx = ctx;
    pthread_mutex_unlock(&d->mu);
}

void tr_steamdeck_set_ids(tr_steamdeck_t *d, const uint8_t *attrs, size_t attrs_len,
                          const uint8_t *serial, size_t serial_len) {
    if (!d || !attrs || !serial || attrs_len != TR_DECK_REPORT || serial_len != TR_DECK_REPORT) return;
    pthread_mutex_lock(&d->mu);
    memcpy(d->attrs, attrs, attrs_len);
    memcpy(d->serial, serial, serial_len);
    d->attrs_len = d->serial_len = TR_DECK_REPORT;
    pthread_mutex_unlock(&d->mu);
    char path[512];
    FILE *f;
    if (ids_path(path, sizeof(path)) && (f = fopen(path, "wb"))) {
        fwrite(attrs, 1, attrs_len, f);
        fwrite(serial, 1, serial_len, f);
        fclose(f);
    }
}

void tr_steamdeck_destroy(tr_steamdeck_t *d) {
    if (!d) return;
    atomic_store(&d->stop, true);
    pthread_join(d->thread, NULL);
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_DESTROY;
    uhid_write(d, &ev);
    close(d->fd);
    if (d->timer >= 0) close(d->timer);
    pthread_mutex_destroy(&d->mu);
    free(d);
}

#else

bool tr_steamdeck_available(void) { return false; }
tr_steamdeck_t *tr_steamdeck_create(const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)a; (void)al; (void)s; (void)sl;
    return NULL;
}
void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *r, size_t l) { (void)d; (void)r; (void)l; }
void tr_steamdeck_gamepad(tr_steamdeck_t *d, const tr_gamepad_state_t *st) { (void)d; (void)st; }
void tr_steamdeck_set_haptics(tr_steamdeck_t *d, tr_deck_haptic_fn fn, void *ctx) { (void)d; (void)fn; (void)ctx; }
void tr_steamdeck_set_ids(tr_steamdeck_t *d, const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)d; (void)a; (void)al; (void)s; (void)sl;
}
void tr_steamdeck_destroy(tr_steamdeck_t *d) { (void)d; }

#endif
