#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_inhibit.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef TAILREMOTE_HAS_GNOME
#include <systemd/sd-bus.h>

struct tr_inhibit {
    sd_bus     *bus;
    uint32_t    cookie;
    const char *method;
};

enum { GSM_INHIBIT_SUSPEND = 4, GSM_INHIBIT_IDLE = 8 };

tr_inhibit_t *tr_inhibit_create(const char *reason) {
    tr_inhibit_t *h = (tr_inhibit_t *)calloc(1, sizeof(*h));
    if (!h) return NULL;
    h->method = "none";
    if (sd_bus_open_user(&h->bus) < 0) {
        free(h);
        return NULL;
    }
    const char *why = reason ? reason : "TailRemote session";
    sd_bus_message *rep = NULL;
    if (sd_bus_call_method(h->bus, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                           "org.gnome.SessionManager", "Inhibit", NULL, &rep, "susu",
                           "tailremote", 0u, why, (uint32_t)(GSM_INHIBIT_SUSPEND | GSM_INHIBIT_IDLE)) >= 0 &&
        sd_bus_message_read(rep, "u", &h->cookie) >= 0) {
        h->method = "gnome-session";
    } else {
        rep = sd_bus_message_unref(rep);
        if (sd_bus_call_method(h->bus, "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                               "org.freedesktop.ScreenSaver", "Inhibit", NULL, &rep, "ss",
                               "tailremote", why) >= 0 &&
            sd_bus_message_read(rep, "u", &h->cookie) >= 0) {
            h->method = "screensaver";
        }
    }
    sd_bus_message_unref(rep);
    return h;
}

const char *tr_inhibit_method(const tr_inhibit_t *h) {
    return h ? h->method : "none";
}

void tr_inhibit_destroy(tr_inhibit_t *h) {
    if (!h) return;
    /* Explicit release; closing the connection would also release it. */
    if (h->cookie && h->method[0] == 'g') {
        sd_bus_call_method(h->bus, "org.gnome.SessionManager", "/org/gnome/SessionManager",
                           "org.gnome.SessionManager", "Uninhibit", NULL, NULL, "u", h->cookie);
    } else if (h->cookie && h->method[0] == 's') {
        sd_bus_call_method(h->bus, "org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver",
                           "org.freedesktop.ScreenSaver", "UnInhibit", NULL, NULL, "u", h->cookie);
    }
    sd_bus_flush_close_unref(h->bus);
    free(h);
}

#else

tr_inhibit_t *tr_inhibit_create(const char *reason) { (void)reason; return NULL; }
const char *tr_inhibit_method(const tr_inhibit_t *h) { (void)h; return "none"; }
void tr_inhibit_destroy(tr_inhibit_t *h) { (void)h; }

#endif
