#include "input/tr_vusb_deck.h"

#include "input/tr_steamdeck.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* ---- descriptors ------------------------------------------------------ */

#define EP_KBD 1
#define EP_MOUSE 2
#define EP_PAD 3

static const uint8_t k_kbd_report[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05, 0x75, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06,
    0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,
};
static const uint8_t k_mouse_report[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
    0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x02, 0x81, 0x06,
    0xC0, 0xC0,
};

size_t tr_vusb_device_descriptor(uint8_t *out, size_t cap) {
    static const uint8_t d[18] = {
        18, 1,            /* bLength, DEVICE */
        0x00, 0x02,       /* USB 2.00 */
        0, 0, 0,          /* class, subclass, protocol: per interface */
        64,               /* ep0 max packet */
        TR_DECK_VID & 0xff, TR_DECK_VID >> 8,
        TR_DECK_PID & 0xff, TR_DECK_PID >> 8,
        0x00, 0x02,       /* bcdDevice */
        1, 2, 3,          /* manufacturer, product, serial */
        1,                /* one configuration */
    };
    if (cap < sizeof(d)) return 0;
    memcpy(out, d, sizeof(d));
    return sizeof(d);
}

static size_t hid_iface(uint8_t *p, uint8_t num, uint8_t sub, uint8_t proto, uint8_t ep,
                        uint16_t rlen, uint8_t maxpkt, uint8_t interval) {
    const uint8_t b[] = {
        9, 4, num, 0, 1, 3, sub, proto, 0,                                   /* interface (HID) */
        9, 0x21, 0x11, 0x01, 0, 1, 0x22, (uint8_t)(rlen & 0xff), (uint8_t)(rlen >> 8), /* HID */
        7, 5, (uint8_t)(0x80 | ep), 3, maxpkt, 0, interval,                  /* interrupt IN */
    };
    memcpy(p, b, sizeof(b));
    return sizeof(b);
}

size_t tr_vusb_config_descriptor(uint8_t *out, size_t cap) {
    size_t dl = 0;
    (void)tr_steamdeck_descriptor(&dl);
    uint8_t buf[128];
    size_t n = 9;
    n += hid_iface(buf + n, 0, 1, 1, EP_KBD, sizeof(k_kbd_report), 8, 10);
    n += hid_iface(buf + n, 1, 1, 2, EP_MOUSE, sizeof(k_mouse_report), 8, 10);
    n += hid_iface(buf + n, 2, 0, 0, EP_PAD, (uint16_t)dl, 64, 1);
    const uint8_t hdr[9] = { 9, 2, (uint8_t)(n & 0xff), (uint8_t)(n >> 8), 3, 1, 0, 0xA0, 250 };
    memcpy(buf, hdr, sizeof(hdr));
    if (cap < n) return 0;
    memcpy(out, buf, n);
    return n;
}

size_t tr_vusb_string_descriptor(unsigned index, uint8_t *out, size_t cap) {
    static const char *const k_str[] = { NULL, "Valve Software", "Steam Deck Controller", "TRDECK0001" };
    if (index == 0) {
        if (cap < 4) return 0;
        out[0] = 4; out[1] = 3; out[2] = 0x09; out[3] = 0x04;
        return 4;
    }
    if (index >= sizeof(k_str) / sizeof(k_str[0])) return 0;
    size_t l = strlen(k_str[index]);
    size_t total = 2 + 2 * l;
    if (cap < total) return 0;
    out[0] = (uint8_t)total;
    out[1] = 3;
    for (size_t i = 0; i < l; i++) { out[2 + 2 * i] = (uint8_t)k_str[index][i]; out[3 + 2 * i] = 0; }
    return total;
}

/* ---- USB/IP wire format (all big endian) ------------------------------ */

#define USBIP_CMD_SUBMIT 1
#define USBIP_CMD_UNLINK 2
#define USBIP_RET_SUBMIT 3
#define USBIP_RET_UNLINK 4
#define HDR 48
#define MAX_PENDING 16
#define MAX_DATA 4096

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

struct pending {
    uint32_t seq;
    uint32_t ep;
    int32_t len;
};

struct tr_vusb_deck {
    int fd;
    int port; /* vhci port, -1 for a test socket */
    pthread_t thread;
    bool thread_started;
    atomic_bool stop;
    pthread_mutex_t mu; /* writes to fd, everything below */
    uint8_t last_set[TR_DECK_REPORT + 1];
    size_t last_len;
    uint8_t attrs[TR_DECK_REPORT], serial[TR_DECK_REPORT];
    size_t attrs_len, serial_len;
    struct pending pend[MAX_PENDING];
    int npend;
    uint8_t latest[TR_DECK_REPORT];
    bool have_latest;
    tr_vusb_stats_t st;
};

static bool send_all(int fd, const uint8_t *p, size_t n) {
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return true;
}

/* d->mu held. */
static void ret_submit_n(struct tr_vusb_deck *d, uint32_t seq, int32_t status, uint32_t actual,
                         const uint8_t *data, size_t len) {
    uint8_t buf[HDR + 512];
    if (len > 512) len = 512;
    memset(buf, 0, HDR);
    put32(buf, USBIP_RET_SUBMIT);
    put32(buf + 4, seq);
    put32(buf + 20, (uint32_t)status);
    put32(buf + 24, actual);
    if (len) memcpy(buf + HDR, data, len);
    (void)send_all(d->fd, buf, HDR + len);
}

static void ret_submit(struct tr_vusb_deck *d, uint32_t seq, int32_t status, const uint8_t *data, size_t len) {
    ret_submit_n(d, seq, status, (uint32_t)len, data, len);
}

static void ret_unlink(struct tr_vusb_deck *d, uint32_t seq, int32_t status) {
    uint8_t buf[HDR];
    memset(buf, 0, HDR);
    put32(buf, USBIP_RET_UNLINK);
    put32(buf + 4, seq);
    put32(buf + 20, (uint32_t)status);
    (void)send_all(d->fd, buf, HDR);
}

/* ---- control requests ------------------------------------------------- */

static const uint8_t *report_desc(unsigned iface, size_t *len) {
    switch (iface) {
    case 0: *len = sizeof(k_kbd_report); return k_kbd_report;
    case 1: *len = sizeof(k_mouse_report); return k_mouse_report;
    default: return tr_steamdeck_descriptor(len);
    }
}

/* Returns 0 and fills out/outlen, or -32 (EPIPE, a stall) for what the device
 * does not do. d->mu held. */
static int control(struct tr_vusb_deck *d, const uint8_t *setup, const uint8_t *data, size_t dlen,
                   uint8_t *out, size_t *outlen) {
    const uint8_t bm = setup[0], req = setup[1];
    const uint16_t wvalue = le16(setup + 2), windex = le16(setup + 4), wlen = le16(setup + 6);
    uint8_t tmp[256];
    size_t n = 0;
    d->st.control++;

    if (bm == 0x80 && req == 0x06) { /* GET_DESCRIPTOR */
        switch (wvalue >> 8) {
        case 1: n = tr_vusb_device_descriptor(tmp, sizeof(tmp)); break;
        case 2: n = tr_vusb_config_descriptor(tmp, sizeof(tmp)); break;
        case 3: n = tr_vusb_string_descriptor(wvalue & 0xff, tmp, sizeof(tmp)); break;
        default: return -32;
        }
        if (!n) return -32;
    } else if (bm == 0x81 && req == 0x06) { /* HID class descriptors, per interface */
        if (windex > 2) return -32;
        size_t rl = 0;
        const uint8_t *rd = report_desc(windex, &rl);
        if ((wvalue >> 8) == 0x22) {
            n = rl > sizeof(tmp) ? sizeof(tmp) : rl;
            memcpy(tmp, rd, n);
        } else if ((wvalue >> 8) == 0x21) {
            const uint8_t h[9] = { 9, 0x21, 0x11, 0x01, 0, 1, 0x22, (uint8_t)(rl & 0xff), (uint8_t)(rl >> 8) };
            memcpy(tmp, h, sizeof(h));
            n = sizeof(h);
        } else {
            return -32;
        }
    } else if (bm == 0x00 && req == 0x09) { /* SET_CONFIGURATION */
        d->st.configured++;
    } else if (bm == 0x80 && req == 0x08) { /* GET_CONFIGURATION */
        tmp[0] = 1; n = 1;
    } else if (bm == 0x01 && req == 0x0B) { /* SET_INTERFACE */
    } else if (bm == 0x81 && req == 0x0A) { /* GET_INTERFACE */
        tmp[0] = 0; n = 1;
    } else if ((bm == 0x80 || bm == 0x81 || bm == 0x82) && req == 0x00) { /* GET_STATUS */
        tmp[0] = tmp[1] = 0; n = 2;
    } else if ((bm == 0x00 || bm == 0x01 || bm == 0x02) && (req == 0x01 || req == 0x03)) {
        /* CLEAR_FEATURE / SET_FEATURE (halt, remote wakeup): accept */
    } else if (bm == 0x00 && req == 0x05) { /* SET_ADDRESS */
    } else if (bm == 0x21 && (req == 0x0A || req == 0x0B)) { /* SET_IDLE / SET_PROTOCOL */
    } else if (bm == 0x21 && req == 0x09) { /* SET_REPORT */
        if ((wvalue >> 8) == 3 && windex == 2) { /* feature: a command for the controller */
            size_t l = dlen > sizeof(d->last_set) ? sizeof(d->last_set) : dlen;
            memcpy(d->last_set, data, l);
            d->last_len = l;
            d->st.feature_sets++;
        } /* output reports (LEDs, haptics) are accepted and dropped */
    } else if (bm == 0xA1 && req == 0x01) { /* GET_REPORT */
        if ((wvalue >> 8) == 3 && windex == 2) {
            uint8_t rep[TR_DECK_REPORT];
            tr_steamdeck_feature_reply(d->last_set, d->last_len, d->attrs, d->attrs_len, d->serial,
                                       d->serial_len, rep);
            memcpy(tmp, rep, TR_DECK_REPORT);
            n = TR_DECK_REPORT;
            d->st.feature_gets++;
        } else {
            n = wlen < 8 ? wlen : 8; /* idle keyboard / mouse state: all zero */
            memset(tmp, 0, n);
        }
    } else if (bm == 0xA1 && req == 0x02) { /* GET_IDLE */
        tmp[0] = 0; n = 1;
    } else if (bm == 0xA1 && req == 0x03) { /* GET_PROTOCOL: report protocol */
        tmp[0] = 1; n = 1;
    } else {
        return -32;
    }
    if (bm & 0x80) {
        if (n > wlen) n = wlen;
        memcpy(out, tmp, n);
        *outlen = n;
    } else {
        *outlen = 0;
    }
    return 0;
}

/* ---- the server thread ------------------------------------------------ */

static bool read_full(struct tr_vusb_deck *d, uint8_t *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        if (atomic_load(&d->stop)) return false;
        struct pollfd p = { .fd = d->fd, .events = POLLIN };
        int r = poll(&p, 1, 200);
        if (r == 0) continue;
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        ssize_t k = recv(d->fd, buf + got, n - got, 0);
        if (k == 0) return false;
        if (k < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return false;
        }
        got += (size_t)k;
    }
    return true;
}

static void add_pending(struct tr_vusb_deck *d, uint32_t seq, uint32_t ep, int32_t len) {
    if (d->npend == MAX_PENDING) {
        /* The kernel keeps one in flight per endpoint; this is a runaway. Drop the oldest. */
        memmove(d->pend, d->pend + 1, sizeof(d->pend[0]) * (MAX_PENDING - 1));
        d->npend--;
    }
    d->pend[d->npend++] = (struct pending){ seq, ep, len };
}

static void handle_submit(struct tr_vusb_deck *d, const uint8_t *h, const uint8_t *data, size_t dlen) {
    const uint32_t seq = be32(h + 4), dir = be32(h + 12), ep = be32(h + 16);
    const int32_t tlen = (int32_t)be32(h + 24);
    const uint8_t *setup = h + 40;
    pthread_mutex_lock(&d->mu);
    if (ep == 0) {
        uint8_t out[512];
        size_t outlen = 0;
        int st = control(d, setup, data, dlen, out, &outlen);
        if (st != 0) {
            ret_submit(d, seq, st, NULL, 0);
        } else if (setup[0] & 0x80) {
            ret_submit(d, seq, 0, out, outlen);
        } else {
            /* An OUT transfer reports the bytes taken, with no data back. */
            ret_submit_n(d, seq, 0, (uint32_t)dlen, NULL, 0);
        }
    } else if (dir == 1) { /* interrupt IN */
        if (ep == EP_PAD && d->have_latest) {
            size_t n = tlen < 0 ? 0 : ((size_t)tlen < TR_DECK_REPORT ? (size_t)tlen : TR_DECK_REPORT);
            ret_submit(d, seq, 0, d->latest, n);
            d->have_latest = false;
            d->st.reports_out++;
        } else {
            add_pending(d, seq, ep, tlen);
        }
    } else { /* OUT on a non-control endpoint: nothing listens */
        ret_submit_n(d, seq, 0, (uint32_t)dlen, NULL, 0);
    }
    pthread_mutex_unlock(&d->mu);
}

static void handle_unlink(struct tr_vusb_deck *d, const uint8_t *h) {
    const uint32_t seq = be32(h + 4), victim = be32(h + 20);
    int32_t status = 0;
    pthread_mutex_lock(&d->mu);
    for (int i = 0; i < d->npend; i++) {
        if (d->pend[i].seq == victim) {
            memmove(d->pend + i, d->pend + i + 1, sizeof(d->pend[0]) * (size_t)(d->npend - i - 1));
            d->npend--;
            status = -104; /* ECONNRESET: the transfer was cancelled */
            break;
        }
    }
    ret_unlink(d, seq, status);
    pthread_mutex_unlock(&d->mu);
}

static void *server_thread(void *arg) {
    struct tr_vusb_deck *d = arg;
    uint8_t h[HDR];
    static uint8_t data[MAX_DATA];
    while (read_full(d, h, HDR)) {
        const uint32_t cmd = be32(h);
        if (cmd == USBIP_CMD_SUBMIT) {
            const uint32_t dir = be32(h + 12);
            const int32_t tlen = (int32_t)be32(h + 24);
            size_t dlen = 0;
            if (dir == 0 && tlen > 0) {
                dlen = (size_t)tlen;
                size_t keep = dlen > MAX_DATA ? MAX_DATA : dlen;
                if (!read_full(d, data, keep)) break;
                for (size_t left = dlen - keep; left;) { /* oversized: discard the rest */
                    uint8_t skip[256];
                    size_t k = left > sizeof(skip) ? sizeof(skip) : left;
                    if (!read_full(d, skip, k)) return NULL;
                    left -= k;
                }
                dlen = keep;
            }
            handle_submit(d, h, data, dlen);
        } else if (cmd == USBIP_CMD_UNLINK) {
            handle_unlink(d, h);
        } else {
            fprintf(stderr, "[tailremote] steamdeck: usbip: unknown command %u, closing\n", cmd);
            break;
        }
    }
    return NULL;
}

/* ---- public API ------------------------------------------------------- */

void tr_vusb_input(tr_vusb_deck_t *d, const uint8_t *report, size_t len) {
    if (!d || !tr_steamdeck_valid_input(report, len)) return;
    pthread_mutex_lock(&d->mu);
    d->st.reports_in++;
    int idx = -1;
    for (int i = 0; i < d->npend; i++) {
        if (d->pend[i].ep == EP_PAD) { idx = i; break; }
    }
    if (idx >= 0) {
        struct pending p = d->pend[idx];
        memmove(d->pend + idx, d->pend + idx + 1, sizeof(d->pend[0]) * (size_t)(d->npend - idx - 1));
        d->npend--;
        size_t n = p.len < 0 ? 0 : ((size_t)p.len < TR_DECK_REPORT ? (size_t)p.len : TR_DECK_REPORT);
        ret_submit(d, p.seq, 0, report, n);
        d->st.reports_out++;
    } else {
        memcpy(d->latest, report, TR_DECK_REPORT); /* newest state wins until the kernel asks */
        d->have_latest = true;
    }
    pthread_mutex_unlock(&d->mu);
}

void tr_vusb_stats(tr_vusb_deck_t *d, tr_vusb_stats_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!d) return;
    pthread_mutex_lock(&d->mu);
    *out = d->st;
    pthread_mutex_unlock(&d->mu);
}

int tr_vusb_port(const tr_vusb_deck_t *d) { return d ? d->port : -1; }

static struct tr_vusb_deck *deck_new(int fd, const uint8_t *attrs, size_t attrs_len,
                                     const uint8_t *serial, size_t serial_len) {
    struct tr_vusb_deck *d = calloc(1, sizeof(*d));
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
    return d;
}

tr_vusb_deck_t *tr_vusb_create_on_fd(int fd, const uint8_t *attrs, size_t attrs_len,
                                     const uint8_t *serial, size_t serial_len) {
    struct tr_vusb_deck *d = deck_new(fd, attrs, attrs_len, serial, serial_len);
    if (!d) { close(fd); return NULL; }
    if (pthread_create(&d->thread, NULL, server_thread, d) != 0) {
        close(fd);
        pthread_mutex_destroy(&d->mu);
        free(d);
        return NULL;
    }
    d->thread_started = true;
    return d;
}

#ifdef __linux__

#define VHCI_DIR "/sys/devices/platform/vhci_hcd.0"

bool tr_vusb_available(void) {
    return access(VHCI_DIR "/attach", W_OK) == 0 && access(VHCI_DIR "/detach", W_OK) == 0;
}

/* First free high-speed port, from the status table
 * ("hub port sta spd dev sockfd local_busid"; sta 4 = unused). */
static int free_port(void) {
    FILE *f = fopen(VHCI_DIR "/status", "r");
    if (!f) return -1;
    char line[256];
    int port = -1;
    if (!fgets(line, sizeof(line), f)) { fclose(f); return -1; } /* header */
    while (fgets(line, sizeof(line), f)) {
        char hub[8];
        int p, sta;
        if (sscanf(line, "%7s %d %d", hub, &p, &sta) == 3 && strcmp(hub, "hs") == 0 && sta == 4) {
            port = p;
            break;
        }
    }
    fclose(f);
    return port;
}

static bool write_file(const char *path, const char *s) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t w = write(fd, s, strlen(s));
    int e = errno;
    close(fd);
    errno = e;
    return w == (ssize_t)strlen(s);
}

tr_vusb_deck_t *tr_vusb_create(const uint8_t *attrs, size_t attrs_len,
                               const uint8_t *serial, size_t serial_len) {
    if (!tr_vusb_available()) return NULL;
    int port = free_port();
    if (port < 0) {
        fprintf(stderr, "[tailremote] steamdeck: vhci-hcd has no free port\n");
        return NULL;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return NULL;
    struct tr_vusb_deck *d = deck_new(sv[1], attrs, attrs_len, serial, serial_len);
    if (!d) { close(sv[0]); close(sv[1]); return NULL; }
    d->port = port;
    /* The server must be reading before the kernel's first request. */
    if (pthread_create(&d->thread, NULL, server_thread, d) != 0) {
        close(sv[0]); close(sv[1]);
        pthread_mutex_destroy(&d->mu);
        free(d);
        return NULL;
    }
    d->thread_started = true;
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "%d %d %d %d", port, sv[0], 0x00010002, 2 /* USB_SPEED_FULL */);
    bool ok = write_file(VHCI_DIR "/attach", cmd);
    int e = errno;
    close(sv[0]); /* the kernel holds its own reference to its end */
    if (!ok) {
        fprintf(stderr, "[tailremote] steamdeck: vhci-hcd attach on port %d failed: %s\n", port, strerror(e));
        tr_vusb_destroy(d);
        return NULL;
    }
    return d;
}

void tr_vusb_destroy(tr_vusb_deck_t *d) {
    if (!d) return;
    atomic_store(&d->stop, true);
    if (d->thread_started) pthread_join(d->thread, NULL);
    if (d->port >= 0) {
        char p[16];
        snprintf(p, sizeof(p), "%d", d->port);
        (void)write_file(VHCI_DIR "/detach", p);
    }
    close(d->fd); /* closing our end also makes the kernel drop the device */
    pthread_mutex_destroy(&d->mu);
    free(d);
}

#else

bool tr_vusb_available(void) { return false; }
tr_vusb_deck_t *tr_vusb_create(const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)a; (void)al; (void)s; (void)sl;
    return NULL;
}
void tr_vusb_destroy(tr_vusb_deck_t *d) {
    if (!d) return;
    atomic_store(&d->stop, true);
    if (d->thread_started) pthread_join(d->thread, NULL);
    close(d->fd);
    pthread_mutex_destroy(&d->mu);
    free(d);
}

#endif
