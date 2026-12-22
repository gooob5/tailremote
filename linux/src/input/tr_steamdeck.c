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
#include <sys/socket.h>
#include <sys/timerfd.h>
#define TR_HAVE_VHCI 1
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

bool tr_steamdeck_rumble(const uint8_t r[TR_DECK_REPORT], uint16_t *strong, uint16_t *weak) {
    /* [2]=type [3..4]=intensity [5..6]=left (strong) motor [7..8]=right motor [9..10]=gains */
    if (r[0] != 0xEB) return false;
    *strong = (uint16_t)(r[5] | r[6] << 8);
    *weak = (uint16_t)(r[7] | r[8] << 8);
    return true;
}

void tr_steamdeck_make_rumble(uint16_t strong, uint16_t weak, uint8_t out[TR_DECK_REPORT]) {
    memset(out, 0, TR_DECK_REPORT);
    out[0] = 0xEB;
    out[1] = 9;
    out[5] = (uint8_t)strong;
    out[6] = (uint8_t)(strong >> 8);
    out[7] = (uint8_t)weak;
    out[8] = (uint8_t)(weak >> 8);
    out[9] = 2; /* SDL's left motor gain */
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



/* The controls an Xbox pad has, from a Deck report (fallback only). */
void tr_steamdeck_to_gamepad(const uint8_t *r, tr_gamepad_state_t *st) {
    static const struct { uint8_t gp, byte, bit; } map[] = {
        {TR_GP_RB, 8, 2}, {TR_GP_LB, 8, 3}, {TR_GP_Y, 8, 4}, {TR_GP_B, 8, 5}, {TR_GP_X, 8, 6}, {TR_GP_A, 8, 7},
        {TR_GP_UP, 9, 0}, {TR_GP_RIGHT, 9, 1}, {TR_GP_LEFT, 9, 2}, {TR_GP_DOWN, 9, 3},
        {TR_GP_BACK, 9, 4}, {TR_GP_GUIDE, 9, 5}, {TR_GP_START, 9, 6}, {TR_GP_LS, 10, 6}, {TR_GP_RS, 11, 2},
    };
    memset(st, 0, sizeof(*st));
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (r[map[i].byte] & (1u << map[i].bit)) st->buttons |= 1u << map[i].gp;
    int lt = (int16_t)(r[44] | r[45] << 8), rt = (int16_t)(r[46] | r[47] << 8);
    st->lt = (uint8_t)((lt < 0 ? 0 : lt) * 255 / 32767);
    st->rt = (uint8_t)((rt < 0 ? 0 : rt) * 255 / 32767);
    if (st->lt > 30) st->buttons |= 1u << TR_GP_LT;
    if (st->rt > 30) st->buttons |= 1u << TR_GP_RT;
    for (int i = 0; i < 4; i++) {
        int v = (int16_t)(r[48 + 2 * i] | r[49 + 2 * i] << 8);
        if (i & 1) v = v == -32768 ? 32767 : -v;
        st->axes[i] = (int16_t)v;
    }
}

#ifdef TR_HAVE_VHCI
/*
 * A USB Steam Deck controller made of software, attached to the kernel's
 * virtual host controller (vhci_hcd) with the USB/IP protocol over a socket
 * pair. Steam only accepts the Deck as a real USB device whose controller is
 * interface 2, which /dev/uhid cannot provide.
 */
#define VHCI "/sys/devices/platform/vhci_hcd.0/"
#define EP_CONTROLLER 3

bool tr_steamdeck_available(void) { return access(VHCI "attach", W_OK) == 0 && access(VHCI "detach", W_OK) == 0; }

struct tr_steamdeck {
    int fd;   /* our end of the socket */
    int port; /* vhci port, -1 when the caller owns the other end (tests) */
    int timer;
    pthread_t thread;
    atomic_bool stop;
    pthread_mutex_t mu; /* socket writes and everything below */
    uint8_t last_set[TR_DECK_REPORT + 1];
    size_t last_len;
    uint8_t attrs[TR_DECK_REPORT], serial[TR_DECK_REPORT];
    size_t attrs_len, serial_len;
    uint8_t state[TR_DECK_REPORT];
    uint32_t counter;
    uint64_t raw_ms;
    tr_deck_haptic_fn haptic_fn;
    void *haptic_ctx;
    struct { uint32_t seq, ep; } pending[64]; /* interrupt reads waiting for data */
    int n_pending;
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

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static bool io_all(int fd, void *buf, size_t n, bool wr) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = wr ? send(fd, p, n, MSG_NOSIGNAL) : read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= (size_t)r;
    }
    return true;
}

/* USB/IP reply: cmd 3 = submit done, 4 = unlink done. Call with d->mu held. */
static void reply(tr_steamdeck_t *d, uint32_t cmd, uint32_t seq, int32_t status, const uint8_t *data,
                  uint32_t len, uint32_t actual) {
    uint8_t h[48 + 512] = {0};
    if (len > 512) len = 512;
    put_be32(h, cmd);
    put_be32(h + 4, seq);
    put_be32(h + 20, (uint32_t)status);
    if (cmd == 3) put_be32(h + 24, actual);
    if (len) memcpy(h + 48, data, len);
    (void)io_all(d->fd, h, 48 + len, true);
}

static const uint8_t k_mouse[] = {0x05,0x01,0x09,0x02,0xA1,0x01,0x09,0x01,0xA1,0x00,0x05,0x09,0x19,0x01,0x29,0x03,
    0x15,0x00,0x25,0x01,0x95,0x03,0x75,0x01,0x81,0x02,0x95,0x01,0x75,0x05,0x81,0x03,0x05,0x01,0x09,0x30,0x09,0x31,
    0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x02,0x81,0x06,0xC0,0xC0};
static const uint8_t k_keyboard[] = {0x05,0x01,0x09,0x06,0xA1,0x01,0x05,0x07,0x19,0xE0,0x29,0xE7,0x15,0x00,0x25,0x01,
    0x75,0x01,0x95,0x08,0x81,0x02,0x95,0x01,0x75,0x08,0x81,0x03,0x95,0x06,0x75,0x08,0x15,0x00,0x25,0x65,0x19,0x00,
    0x29,0x65,0x81,0x00,0xC0};

static const uint8_t *report_descriptor(unsigned iface, size_t *len) {
    if (iface == 0) { *len = sizeof(k_mouse); return k_mouse; }
    if (iface == 1) { *len = sizeof(k_keyboard); return k_keyboard; }
    *len = sizeof(k_descriptor);
    return k_descriptor;
}

static size_t config_descriptor(uint8_t *out) {
    size_t n = 9;
    for (unsigned i = 0; i < 3; i++) {
        size_t rl;
        (void)report_descriptor(i, &rl);
        const uint8_t sub = i < 2 ? 1 : 0, proto = i == 0 ? 2 : i == 1 ? 1 : 0;
        const uint8_t d[] = {9, 4, (uint8_t)i, 0, 1, 3, sub, proto, 0,
                             9, 0x21, 0x11, 0x01, 0, 1, 0x22, (uint8_t)rl, (uint8_t)(rl >> 8),
                             7, 5, (uint8_t)(0x81 + i), 3, 64, 0, 6 /* 4 ms */};
        memcpy(out + n, d, sizeof(d));
        n += sizeof(d);
    }
    const uint8_t c[] = {9, 2, (uint8_t)n, (uint8_t)(n >> 8), 3, 1, 0, 0x80, 250};
    memcpy(out, c, sizeof(c));
    return n;
}

static size_t string_descriptor(uint8_t *out, const char *s) {
    size_t n = strlen(s);
    if (n > 60) n = 60;
    out[0] = (uint8_t)(2 + 2 * n);
    out[1] = 3;
    for (size_t i = 0; i < n; i++) { out[2 + 2 * i] = (uint8_t)s[i]; out[3 + 2 * i] = 0; }
    return 2 + 2 * n;
}

/* A request on the control endpoint. Call with d->mu held. */
static void control(tr_steamdeck_t *d, uint32_t seq, const uint8_t *setup, const uint8_t *out, uint32_t out_len) {
    const uint8_t type = setup[0], req = setup[1], value_hi = setup[3], value_lo = setup[2];
    const unsigned iface = setup[4];
    const uint32_t want = (uint32_t)(setup[6] | setup[7] << 8);
    uint8_t buf[512] = {0};
    size_t n = 0;
    int32_t status = 0;
    if (type == 0x80 && req == 6) {
        if (value_hi == 1) {
            const uint8_t dev[] = {18, 1, 0x00, 0x02, 0, 0, 0, 64, 0xde, 0x28, 0x05, 0x12, 0x00, 0x02, 1, 2, 3, 1};
            memcpy(buf, dev, n = sizeof(dev));
        } else if (value_hi == 2) {
            n = config_descriptor(buf);
        } else if (value_hi == 3) {
            char serial[32] = "TAILREMOTE";
            if (value_lo == 0) { const uint8_t lang[] = {4, 3, 0x09, 0x04}; memcpy(buf, lang, n = 4); }
            else {
                if (value_lo == 3 && d->serial_len > 3) snprintf(serial, sizeof(serial), "%.20s", (const char *)d->serial + 3);
                n = string_descriptor(buf, value_lo == 1 ? "Valve Software" : value_lo == 2 ? "Steam Deck Controller" : serial);
            }
        } else {
            status = -EPIPE;
        }
    } else if (type == 0x81 && req == 6 && value_hi == 0x22 && iface < 3) {
        const uint8_t *rd = report_descriptor(iface, &n);
        memcpy(buf, rd, n);
    } else if (type == 0x80 && req == 0) {
        n = 2;
    } else if (type == 0x21 && req == 9) { /* SET_REPORT */
        if (iface == 2 && out_len) {
            d->last_len = out_len > sizeof(d->last_set) ? sizeof(d->last_set) : out_len;
            memcpy(d->last_set, out, d->last_len);
            uint8_t h[TR_DECK_REPORT];
            if (d->haptic_fn && tr_steamdeck_haptic(out, out_len, h)) d->haptic_fn(d->haptic_ctx, h);
        }
        reply(d, 3, seq, 0, NULL, 0, out_len);
        return;
    } else if (type == 0xA1 && req == 1) { /* GET_REPORT */
        if (iface == 2) {
            tr_steamdeck_feature_reply(d->last_set, d->last_len, d->attrs, d->attrs_len, d->serial, d->serial_len, buf);
            n = TR_DECK_REPORT;
        } else {
            status = -EPIPE;
        }
    } else if (!((type == 0x00 && req == 9) || (type == 0x01 && req == 11) || (type == 0x02 && req == 1) ||
                 (type == 0x21 && (req == 10 || req == 11)))) {
        status = -EPIPE;
    }
    if (n > want) n = want;
    reply(d, 3, seq, status, buf, (uint32_t)n, (uint32_t)n);
}

static bool serve_one(tr_steamdeck_t *d) {
    uint8_t h[48], out[512];
    if (!io_all(d->fd, h, sizeof(h), false)) return false;
    const uint32_t cmd = be32(h), seq = be32(h + 4), dir = be32(h + 12), ep = be32(h + 16);
    const uint32_t len = cmd == 1 ? be32(h + 24) : 0;
    const uint32_t out_len = dir == 0 ? len : 0;
    if (out_len > sizeof(out) || (out_len && !io_all(d->fd, out, out_len, false))) return false;
    pthread_mutex_lock(&d->mu);
    if (cmd == 2) { /* unlink */
        const uint32_t victim = be32(h + 20);
        int32_t status = 0;
        for (int i = 0; i < d->n_pending; i++)
            if (d->pending[i].seq == victim) {
                d->pending[i] = d->pending[--d->n_pending];
                status = -ECONNRESET;
                break;
            }
        reply(d, 4, seq, status, NULL, 0, 0);
    } else if (ep == 0) {
        control(d, seq, h + 40, out, out_len);
    } else if (dir == 1 && d->n_pending < 64) {
        d->pending[d->n_pending].seq = seq;
        d->pending[d->n_pending++].ep = ep;
    } else {
        reply(d, 3, seq, 0, NULL, 0, out_len);
    }
    pthread_mutex_unlock(&d->mu);
    return true;
}

/* Complete one waiting controller read. Call with d->mu held. */
static void send_report(tr_steamdeck_t *d, const uint8_t *report) {
    for (int i = 0; i < d->n_pending; i++)
        if (d->pending[i].ep == EP_CONTROLLER) {
            reply(d, 3, d->pending[i].seq, 0, report, TR_DECK_REPORT, TR_DECK_REPORT);
            d->pending[i] = d->pending[--d->n_pending];
            return;
        }
}

/* 250 reports a second whenever the viewer's raw reports are not arriving;
 * raw input that stops also releases everything. */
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
            uint64_t n;
            if (read(d->timer, &n, sizeof(n)) > 0) tick(d);
        }
        if ((p[0].revents & (POLLIN | POLLHUP | POLLERR)) && !serve_one(d)) break;
    }
    return NULL;
}

tr_steamdeck_t *tr_steamdeck_serve(int fd, const uint8_t *attrs, size_t attrs_len,
                                   const uint8_t *serial, size_t serial_len) {
    tr_steamdeck_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->fd = fd;
    d->port = -1;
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
    if (pthread_create(&d->thread, NULL, deck_thread, d) != 0) {
        if (d->timer >= 0) close(d->timer);
        pthread_mutex_destroy(&d->mu);
        free(d);
        return NULL;
    }
    return d;
}

/* A free high-speed port of the virtual host controller, -1 if none. */
static int free_port(void) {
    FILE *f = fopen(VHCI "status", "r");
    if (!f) return -1;
    char line[256], hub[8];
    int port, sta, found = -1;
    while (found < 0 && fgets(line, sizeof(line), f))
        if (sscanf(line, "%7s %d %d", hub, &port, &sta) == 3 && strcmp(hub, "hs") == 0 && sta == 4) found = port;
    fclose(f);
    return found;
}

static bool write_sysfs(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    close(fd);
    return ok;
}

tr_steamdeck_t *tr_steamdeck_create(const uint8_t *attrs, size_t attrs_len,
                                    const uint8_t *serial, size_t serial_len) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return NULL;
    int port = free_port();
    tr_steamdeck_t *d = port >= 0 ? tr_steamdeck_serve(sv[0], attrs, attrs_len, serial, serial_len) : NULL;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "%d %d %d %d", port, sv[1], (1 << 16) | 2, 3 /* high speed */);
    bool ok = d && write_sysfs(VHCI "attach", cmd);
    if (!ok) fprintf(stderr, "[tailremote] steamdeck: virtual USB attach failed (port %d): %s\n", port, strerror(errno));
    close(sv[1]); /* the kernel holds its own reference */
    if (ok) { d->port = port; return d; }
    if (d) tr_steamdeck_destroy(d);
    else close(sv[0]);
    return NULL;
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
    tr_steamdeck_from_gamepad(st, d->state);
    send_report(d, d->state);
    d->raw_ms = 0; /* the timer repeats it from here */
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
    if (!attrs || !serial || attrs_len != TR_DECK_REPORT || serial_len != TR_DECK_REPORT) return;
    if (d) {
        pthread_mutex_lock(&d->mu);
        memcpy(d->attrs, attrs, attrs_len);
        memcpy(d->serial, serial, serial_len);
        d->attrs_len = d->serial_len = TR_DECK_REPORT;
        pthread_mutex_unlock(&d->mu);
    }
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
    if (d->port >= 0) {
        char cmd[16];
        snprintf(cmd, sizeof(cmd), "%d", d->port);
        (void)write_sysfs(VHCI "detach", cmd);
    }
    atomic_store(&d->stop, true);
    shutdown(d->fd, SHUT_RDWR);
    pthread_join(d->thread, NULL);
    close(d->fd);
    if (d->timer >= 0) close(d->timer);
    pthread_mutex_destroy(&d->mu);
    free(d);
}
#else
bool tr_steamdeck_available(void) { return false; }
tr_steamdeck_t *tr_steamdeck_serve(int fd, const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)fd; (void)a; (void)al; (void)s; (void)sl; return NULL;
}
tr_steamdeck_t *tr_steamdeck_create(const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)a; (void)al; (void)s; (void)sl; return NULL;
}
void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *r, size_t l) { (void)d; (void)r; (void)l; }
void tr_steamdeck_gamepad(tr_steamdeck_t *d, const tr_gamepad_state_t *st) { (void)d; (void)st; }
void tr_steamdeck_set_haptics(tr_steamdeck_t *d, tr_deck_haptic_fn fn, void *ctx) { (void)d; (void)fn; (void)ctx; }
void tr_steamdeck_set_ids(tr_steamdeck_t *d, const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)d; (void)a; (void)al; (void)s; (void)sl;
}
void tr_steamdeck_destroy(tr_steamdeck_t *d) { (void)d; }
#endif
