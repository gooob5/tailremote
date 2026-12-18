#include "input/tr_steamdeck.h"

#include "input/tr_vusb_deck.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/uhid.h>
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

bool tr_steamdeck_available(void) {
    return tr_steamdeck_backend()[0] != '\0';
}

const char *tr_steamdeck_backend(void) {
    /* TAILREMOTE_DECK_BACKEND=uhid: skip the virtual USB device (for troubleshooting and tests). */
    const char *force = getenv("TAILREMOTE_DECK_BACKEND");
    bool want_uhid = force && strcmp(force, "uhid") == 0;
    if (!want_uhid && tr_vusb_available()) return "usb";
    if (access("/dev/uhid", R_OK | W_OK) == 0) return "uhid";
    return "";
}

struct tr_steamdeck {
    tr_vusb_deck_t *vusb; /* the USB device, when vhci-hcd is set up; else the uhid fd below */
    int fd;
    pthread_t thread;
    atomic_bool stop;
    pthread_mutex_t mu; /* writes to fd, last_set */
    uint8_t last_set[TR_DECK_REPORT + 1];
    size_t last_len;
    uint8_t attrs[TR_DECK_REPORT], serial[TR_DECK_REPORT];
    size_t attrs_len, serial_len;
};

static void uhid_write(tr_steamdeck_t *d, const struct uhid_event *ev) {
    ssize_t w = write(d->fd, ev, sizeof(*ev));
    (void)w;
}

static void *deck_thread(void *arg) {
    tr_steamdeck_t *d = arg;
    while (!atomic_load(&d->stop)) {
        struct pollfd p = { .fd = d->fd, .events = POLLIN };
        if (poll(&p, 1, 200) <= 0) continue;
        struct uhid_event ev;
        ssize_t n = read(d->fd, &ev, sizeof(ev));
        if (n <= 0) continue;
        struct uhid_event reply;
        memset(&reply, 0, sizeof(reply));
        pthread_mutex_lock(&d->mu);
        if (ev.type == UHID_START || ev.type == UHID_OPEN || ev.type == UHID_CLOSE || ev.type == UHID_STOP) {
            static const char *const names[] = { [UHID_START] = "start", [UHID_STOP] = "stop",
                                                 [UHID_OPEN] = "open", [UHID_CLOSE] = "close" };
            fprintf(stderr, "[tailremote] steamdeck: uhid %s (%s)\n", names[ev.type],
                    ev.type == UHID_OPEN ? "a program opened the controller" : "kernel event");
        } else if (ev.type == UHID_SET_REPORT) {
            size_t len = ev.u.set_report.size;
            if (len > sizeof(d->last_set)) len = sizeof(d->last_set);
            memcpy(d->last_set, ev.u.set_report.data, len);
            d->last_len = len;
            reply.type = UHID_SET_REPORT_REPLY;
            reply.u.set_report_reply.id = ev.u.set_report.id;
            reply.u.set_report_reply.err = 0;
            uhid_write(d, &reply);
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
    tr_vusb_deck_t *v = strcmp(tr_steamdeck_backend(), "usb") == 0 ? tr_vusb_create(attrs, attrs_len, serial, serial_len) : NULL;
    if (v) {
        tr_steamdeck_t *vd = calloc(1, sizeof(*vd));
        if (!vd) { tr_vusb_destroy(v); return NULL; }
        vd->vusb = v;
        vd->fd = -1;
        fprintf(stderr, "[tailremote] steamdeck: virtual USB Steam Deck on vhci-hcd port %d\n", tr_vusb_port(v));
        return vd;
    }
    fprintf(stderr, "[tailremote] steamdeck: no vhci-hcd access, using uhid (no USB interface number)\n");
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
    if (d->vusb) { tr_vusb_input(d->vusb, report, len); return; }
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_INPUT2;
    ev.u.input2.size = TR_DECK_REPORT;
    memcpy(ev.u.input2.data, report, TR_DECK_REPORT);
    pthread_mutex_lock(&d->mu);
    uhid_write(d, &ev);
    pthread_mutex_unlock(&d->mu);
}

void tr_steamdeck_destroy(tr_steamdeck_t *d) {
    if (!d) return;
    if (d->vusb) {
        tr_vusb_stats_t st;
        tr_vusb_stats(d->vusb, &st);
        fprintf(stderr, "[tailremote] steamdeck: stopped; kernel configured it %llu time(s), %llu control request(s), "
                "%llu command(s) and %llu reply(ies) over feature reports, %llu/%llu reports in/out\n",
                (unsigned long long)st.configured, (unsigned long long)st.control,
                (unsigned long long)st.feature_sets, (unsigned long long)st.feature_gets,
                (unsigned long long)st.reports_in, (unsigned long long)st.reports_out);
        tr_vusb_destroy(d->vusb);
        free(d);
        return;
    }
    atomic_store(&d->stop, true);
    pthread_join(d->thread, NULL);
    struct uhid_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_DESTROY;
    uhid_write(d, &ev);
    close(d->fd);
    pthread_mutex_destroy(&d->mu);
    free(d);
}

#else

bool tr_steamdeck_available(void) { return false; }
const char *tr_steamdeck_backend(void) { return ""; }
tr_steamdeck_t *tr_steamdeck_create(const uint8_t *a, size_t al, const uint8_t *s, size_t sl) {
    (void)a; (void)al; (void)s; (void)sl;
    return NULL;
}
void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *r, size_t l) { (void)d; (void)r; (void)l; }
void tr_steamdeck_destroy(tr_steamdeck_t *d) { (void)d; }

#endif
