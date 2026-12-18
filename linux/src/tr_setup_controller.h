#pragma once

/*
 * `sudo tailremote setup-controller`: the one-time root setup for controller
 * passthrough (Steam Deck, and gamepads through uinput's sibling /dev/uhid).
 *
 *  - loads vhci-hcd and uhid now and at every boot (modules-load.d);
 *  - a udev rule that gives the logged-in user the vhci-hcd attach and detach
 *    files (so the virtual USB Deck needs no root at run time) and /dev/uhid.
 */

#include <stdbool.h>
#include <stddef.h>

/* A user name safe to put in a udev rule: [A-Za-z0-9._-], not starting with '-'. */
bool tr_setup_user_ok(const char *user);

/* The udev rules text for this user. Returns the length, or 0 if the user is
 * not acceptable or cap is too small. */
size_t tr_setup_udev_rules(const char *user, char *out, size_t cap);

int tr_setup_controller_cli(int argc, char **argv);
