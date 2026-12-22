#pragma once

/*
 * Steam Deck controller passthrough (experimental).
 *
 * The viewer (Chrome on a Steam Deck, WebHID) forwards the controller's raw
 * 64-byte input reports. The host replays them on a virtual Steam Deck
 * controller made with /dev/uhid (VID 28de, PID 1205), so Steam on the host
 * reads them natively: back buttons, trackpads, gyro and pressure included,
 * and Steam Input layouts apply. Feature-report commands from Steam are
 * answered locally: attribute and serial queries with the values the viewer
 * read from the real controller, everything else acknowledged. Nothing is
 * sent back to the real controller.
 *
 * Needs the vhci_hcd module and a writable attach file (root sets that up once).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "input/tr_gamepad.h"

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

typedef struct tr_steamdeck tr_steamdeck_t;
/* attrs / serial: the controller's replies to 0x83 and 0xAE (64 bytes each,
 * may be NULL: generic values are used). */
tr_steamdeck_t *tr_steamdeck_create(const uint8_t *attrs, size_t attrs_len,
                                    const uint8_t *serial, size_t serial_len);
void tr_steamdeck_input(tr_steamdeck_t *d, const uint8_t *report, size_t len);
void tr_steamdeck_destroy(tr_steamdeck_t *d);
/* The controller on an already connected USB/IP socket (tests). */
tr_steamdeck_t *tr_steamdeck_serve(int fd, const uint8_t *attrs, size_t attrs_len,
                                   const uint8_t *serial, size_t serial_len);
/* Pure: the standard-pad controls of a Deck report, for the Xbox fallback. */
void tr_steamdeck_to_gamepad(const uint8_t *report, tr_gamepad_state_t *st);
/* The real controller's replies, sent after the virtual one already exists:
 * used from now on and remembered for the next one. */
void tr_steamdeck_set_ids(tr_steamdeck_t *d, const uint8_t *attrs, size_t attrs_len,
                          const uint8_t *serial, size_t serial_len);
/* A viewer without raw reports: its standard gamepad state as a Deck report.
 * Which of the two drives it when there are both: tr_padmix. */
void tr_steamdeck_gamepad(tr_steamdeck_t *d, const tr_gamepad_state_t *st);
/* Haptic and rumble commands Steam sends to the virtual controller, to be
 * replayed on the real one. fn runs on the controller's thread; NULL stops. */
typedef void (*tr_deck_haptic_fn)(void *ctx, const uint8_t report[TR_DECK_REPORT]);
void tr_steamdeck_set_haptics(tr_steamdeck_t *d, tr_deck_haptic_fn fn, void *ctx);
/* Pure: is this written report one of those commands? out gets it without a report ID. */
bool tr_steamdeck_haptic(const uint8_t *d, size_t len, uint8_t out[TR_DECK_REPORT]);
/* Pure: motor strengths 0..65535 of a rumble command (0xEB); false for the other haptics. */
bool tr_steamdeck_rumble(const uint8_t report[TR_DECK_REPORT], uint16_t *strong, uint16_t *weak);
/* Pure: the rumble command for a Deck. */
void tr_steamdeck_make_rumble(uint16_t strong, uint16_t weak, uint8_t out[TR_DECK_REPORT]);
/* Pure: the Deck state report (without packet counter) for a standard gamepad. */
void tr_steamdeck_from_gamepad(const tr_gamepad_state_t *st, uint8_t out[TR_DECK_REPORT]);
