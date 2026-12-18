#pragma once

/*
 * Steam Deck controller passthrough (experimental).
 *
 * The viewer (Chrome on a Steam Deck, WebHID) forwards the controller's raw
 * 64-byte input reports. The host replays them on a virtual Steam Deck
 * controller (VID 28de, PID 1205), so Steam on the host
 * reads them natively: back buttons, trackpads, gyro and pressure included,
 * and Steam Input layouts apply. Feature-report commands from Steam are
 * answered locally: attribute and serial queries with the values the viewer
 * read from the real controller, everything else acknowledged. Nothing is
 * sent back to the real controller.
 *
 * Two ways to make the virtual controller, best first:
 *   usb:  a real USB device through the kernel's vhci-hcd (input/tr_vusb_deck.h),
 *         with the Deck's interface numbers; what Steam expects.
 *   uhid: /dev/uhid, a HID device without a USB parent (interface number -1).
 * Both need a one-time root setup: `sudo tailremote setup-controller`.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TR_DECK_VID 0x28de
#define TR_DECK_PID 0x1205
#define TR_DECK_REPORT 64

/* Pure: reply to a GET_REPORT, given the last SET_REPORT command and the
 * cached replies from the real controller. out gets TR_DECK_REPORT bytes. */
void tr_steamdeck_feature_reply(const uint8_t *last_set, size_t last_len,
                                const uint8_t *attrs, size_t attrs_len,
                                const uint8_t *serial, size_t serial_len,
                                uint8_t out[TR_DECK_REPORT]);

/* Pure: a raw report from the viewer is a Deck state report (header 01 00 09). */
bool tr_steamdeck_valid_input(const uint8_t *d, size_t len);

/* Report descriptor of the virtual controller (vendor page, 64-byte reports). */
const uint8_t *tr_steamdeck_descriptor(size_t *len);

bool tr_steamdeck_available(void);
/* "usb" (virtual USB device through vhci-hcd), "uhid" (a HID device with no
 * USB interface number), or "" when neither can be used. */
const char *tr_steamdeck_backend(void);

typedef struct tr_steamdeck tr_steamdeck_t;
/* attrs / serial: the controller's replies to 0x83 and 0xAE (64 bytes each,
 * may be NULL: generic values are used). */
tr_steamdeck_t *tr_steamdeck_create(const uint8_t *attrs, size_t attrs_len,
                                    const uint8_t *serial, size_t serial_len);
void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *report, size_t len);
void tr_steamdeck_destroy(tr_steamdeck_t *d);
