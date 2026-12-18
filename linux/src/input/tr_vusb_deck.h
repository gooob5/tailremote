#pragma once

/*
 * Virtual USB Steam Deck controller (28de:1205) through the kernel's USB/IP
 * virtual host controller (vhci-hcd).
 *
 * A uhid device is a HID device with no USB parent, so Steam sees interface
 * number -1 and no USB device behind it. This backend presents the real
 * thing instead: a USB device with the Deck's three HID interfaces (keyboard,
 * mouse and the vendor controller on interface 2, endpoint 0x83), served from
 * this process over a socket pair that the kernel's vhci-hcd driver talks to
 * as if it were a USB/IP server. The kernel enumerates it like hardware and
 * hid-steam, hidraw and udev behave as they do for a real Deck.
 *
 * Needs the vhci_hcd module loaded and its sysfs "attach" and "detach" files
 * writable by the user (a one-time root setup; see docs/ubuntu/UBUNTU.md).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct tr_vusb_deck tr_vusb_deck_t;

/* vhci_hcd is loaded and "attach" is writable by this user. */
bool tr_vusb_available(void);

/* Attach a new virtual Deck to vhci-hcd. attrs and serial are the real
 * controller's replies to 0x83 and 0xAE (64 bytes each, may be NULL).
 * Returns NULL if vhci-hcd refuses (the caller falls back to uhid). */
tr_vusb_deck_t *tr_vusb_create(const uint8_t *attrs, size_t attrs_len,
                               const uint8_t *serial, size_t serial_len);

/* Same device on an existing stream socket (the other end plays the kernel).
 * Takes ownership of fd. For tests. */
tr_vusb_deck_t *tr_vusb_create_on_fd(int fd, const uint8_t *attrs, size_t attrs_len,
                                     const uint8_t *serial, size_t serial_len);

/* One 64-byte state report from the viewer. */
void tr_vusb_input(tr_vusb_deck_t *d, const uint8_t *report, size_t len);

/* Counters for diagnostics. */
typedef struct {
    uint64_t control;      /* control transfers answered */
    uint64_t feature_sets; /* HID SET_REPORT (feature) requests */
    uint64_t feature_gets; /* HID GET_REPORT (feature) requests */
    uint64_t reports_in;   /* state reports received from the viewer */
    uint64_t reports_out;  /* state reports delivered to the kernel */
    uint64_t configured;   /* SET_CONFIGURATION seen: the kernel enumerated it */
} tr_vusb_stats_t;
void tr_vusb_stats(tr_vusb_deck_t *d, tr_vusb_stats_t *out);

/* Which vhci port, or -1. */
int tr_vusb_port(const tr_vusb_deck_t *d);

void tr_vusb_destroy(tr_vusb_deck_t *d);

/* Pure helpers (unit tests): the device and configuration descriptors, and a
 * string descriptor (index 0 = language ids). Return the length, or 0. */
size_t tr_vusb_device_descriptor(uint8_t *out, size_t cap);
size_t tr_vusb_config_descriptor(uint8_t *out, size_t cap);
size_t tr_vusb_string_descriptor(unsigned index, uint8_t *out, size_t cap);
