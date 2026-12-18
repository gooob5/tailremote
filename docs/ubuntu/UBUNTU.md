# TailRemote on Ubuntu

This guide covers the Ubuntu port of the TailRemote Linux host: installing,
building, desktop support, codecs, networking, the systemd service,
uninstalling, and troubleshooting.

The original Linux host targets Omarchy (Arch Linux with Hyprland), and that
path is unchanged. On Ubuntu the host picks a desktop backend for the session
it runs in:

| Session | Backend | Capture / input / clipboard |
|---|---|---|
| GNOME on Wayland (default Ubuntu desktop) | `gnome` | Mutter RemoteDesktop + ScreenCast D-Bus APIs, PipeWire video |
| GNOME on Xorg (24.04 only) | `gnome` | Same APIs; no virtual displays |
| KDE Plasma on Wayland (Kubuntu) | `portal` | xdg-desktop-portal RemoteDesktop + ScreenCast, PipeWire video, wl-clipboard |
| KDE Plasma on X11, Xfce, MATE, LXQt, other Xorg sessions | `x11` | MIT-SHM + XDamage capture, XTEST input, ICCCM clipboard |
| Hyprland / wlroots compositors | `hyprland` (original) | wlr-screencopy, wlr virtual input, wl-clipboard |

Supported releases are Ubuntu 24.04 LTS and 26.04 LTS, on amd64 and arm64.
[UBUNTU_FEATURE_MATRIX.md](UBUNTU_FEATURE_MATRIX.md) lists what was verified
on each release and desktop, and what was not.

## Install

Run this as your normal user (not root):

```sh
curl -fsSL https://github.com/LewisOrton/tailremote/releases/latest/download/install-ubuntu.sh | bash
```

The installer does the following:

- Picks the package for your Ubuntu release (24.04 or 26.04, including
  derivatives based on them) and architecture (amd64 or arm64).
- Verifies the package against the release's `SHA256SUMS.txt`.
- Installs it with apt, so dependencies resolve. This is the only step that
  uses sudo.
- If Tailscale is installed, runs `sudo tailscale set --operator=$USER`, so
  the host may run `tailscale serve`.
- Starts the user service.

Options: `--version X.Y.Z` installs a specific release; `--no-start` and
`--no-tailscale` skip those steps.

**Manual install.** Download
`tailremote-<version>-ubuntu<release>-<arch>.deb` and `SHA256SUMS.txt` from
the [latest release](https://github.com/LewisOrton/tailremote/releases/latest),
then run:

```sh
sha256sum -c --ignore-missing SHA256SUMS.txt
sudo apt install ./tailremote-*-ubuntu*.deb
systemctl --user enable --now tailremote-host.service
```

To build the package yourself, see "Build from source".

**Updating.** Run `tailremote update`, or click Update in the panel when it
offers one; the host also shows a notification when a release is out.
`tailremote update` reads the project's update manifest, downloads the
package for your Ubuntu release from the project's GitHub releases, checks
its SHA-256 against the manifest, installs it with apt and restarts the
host. `tailremote update --check` only checks.

The package installs:

| Path | Purpose |
|---|---|
| `/usr/bin/tailremote` | Host, CLI and panel (one binary) |
| `/usr/share/tailremote/web/` | Browser viewer served to clients |
| `/usr/lib/systemd/user/tailremote-host.service` | User service, started with the graphical session |
| `/usr/share/applications/tailremote.desktop` | Launcher for the panel |
| `/usr/share/man/man1/tailremote.1.gz` | Manual page |
| `/usr/share/doc/tailremote/` | This guide, licences, security policy |

Nothing runs as root and the package installs no setuid binaries, udev rules
or system services.

### Dependencies

apt installs the hard dependencies automatically: glibc, OpenSSL 3, PipeWire
client library, libsystemd, libwayland-client and the X11 client libraries.

The package also recommends the following, which apt installs by default:

| Package | Needed for |
|---|---|
| `libopenh264-7` (24.04) / `libopenh264-8` (26.04) | Software H.264 when no hardware encoder works (loaded at run time) |
| `libva2`, `libva-drm2`, `libgbm1` | VA-API hardware encoding (Intel/AMD) |
| `pipewire` | Screen capture streams and audio |
| `wl-clipboard` | Clipboard on KDE Plasma Wayland and other non-GNOME Wayland sessions |
| `xdg-desktop-portal` | KDE Plasma Wayland backend |
| `libxkbcommon0`, `libcairo2`, `libpango*` | Panel UI |
| `libcurl4t64` | Update checks |
| `libnotify-bin` | Desktop notifications |

These are suggested, not installed by default:

- `tailscale`, for Tailscale mode.
- A VA driver: `intel-media-va-driver-non-free`, `intel-media-va-driver` or
  `mesa-va-drivers`.

## Build from source

On a supported Ubuntu release, install the build dependencies:

```sh
sudo apt install build-essential cmake ninja-build pkgconf \
  libwayland-dev wayland-protocols libpipewire-0.3-dev libssl-dev \
  libsystemd-dev libopenh264-dev libx11-dev libxext-dev libxtst-dev \
  libxrandr-dev libxfixes-dev libxdamage-dev python3
```

Then build and run the tests:

```sh
cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
(cd build && ctest --output-on-failure)
./build/tailremote up --web-dir web
```

To build the package instead (it needs `debhelper`, `dpkg-dev` and the build
dependencies above):

```sh
linux/packaging/ubuntu/build-deb.sh --out dist
lintian dist/*.deb
```

`build-deb.sh` copies the tracked files to a scratch directory and never
modifies the checkout. The package version is
`<upstream>+ubuntu<release>`, for example `2.2.0+ubuntu24.04`.

These CMake options leave out a backend. All of them default to `ON`:

| Option | Effect when `OFF` |
|---|---|
| `TAILREMOTE_ENABLE_GNOME` | No GNOME or portal backend, and no libsystemd dependency |
| `TAILREMOTE_ENABLE_X11` | No X11 backend, and no libX11 dependency |
| `TAILREMOTE_ENABLE_OPENH264` | No software H.264 fallback |

## Using it

```sh
tailremote status      # URL, desktop backend, encoder, Tailscale state
tailremote panel       # Panel UI (Wayland sessions only)
tailremote up          # Run the host in the foreground (the service does this)
echo hi | tailremote copy   # Put text on the desktop clipboard
```

Open the URL that `tailremote status` prints in any modern browser.

## GNOME

GNOME needs no extra setup.

The host uses the same Mutter D-Bus services as GNOME Remote Desktop, and no
consent dialog appears. Like GNOME Remote Desktop, any program running in
your session could use these services. While those services are in use,
GNOME Shell's top bar shows a sharing indicator.

- **Virtual displays** work on GNOME Wayland. Mutter creates them through
  `RecordVirtual`, and they appear in GNOME Settings > Displays while in use.
  GNOME on Xorg cannot create them, and the host reports
  `virtualDisplays: false` there.
- **Automatic virtual display** (GNOME Wayland, **off by default**; turn it on
  with `tailremote set auto-virtual-display on`). When a viewer
  connects, the host makes a virtual display at the viewer's screen size and
  refresh rate and streams that. The real monitors turn off meanwhile, so
  windows open where you can see them and nothing is left on show at the
  desk. About 10 seconds after the last viewer leaves (closing the tab, not a
  reload), the virtual display goes away and the real monitors come back with
  their previous layout: positions, scale, rotation, modes and primary. If
  the host stops while the monitors are off, it restores them at its next
  start. `tailremote set auto-virtual-display off` turns it off again; the
  display menu always offers a virtual display by hand.
  - **Status: not yet proven on real multi-monitor hardware.** One user
    found it glitchy on a desktop with an RTX 3070 and two monitors (one
    rotated). That setup is not available for testing here; it was modelled
    in a real GNOME Shell session (two monitors, one rotated, 180 Hz and
    75 Hz). That found and fixed a crash when a second viewer resized the
    display (below), but real graphics drivers can behave differently, so it
    stays opt-in. If you try it, `journalctl --user -u tailremote` has
    timing lines for every layout change, and
    `tests/ubuntu/auto-display/layout_watch.py` prints each change with a
    timestamp. Switching real monitors off and on again is a real modeset on
    your GPU and can blank them for a moment.
  - Resizing the display while the real monitors are off makes GNOME switch
    them back on for about half a second before the new virtual monitor
    takes over; the viewer does not resize it by itself.
  - The refresh rate follows the viewer on GNOME 50 (Ubuntu 26.04), for
    example 120 Hz for a ProMotion Mac. GNOME 46 (Ubuntu 24.04) makes virtual
    monitors at 60 Hz only.
  - With several viewers at once, they share the one virtual display, sized
    for the viewer that connected first. A viewer that joins takes it as it
    is (letterboxed) instead of resizing it under the others.
  - The layout change is temporary: GNOME's `monitors.xml` is not touched,
    and no "Keep changes?" dialog appears.
- **GNOME 50 (Ubuntu 26.04)** has no Xorg session. The host uses the Wayland
  path.
- Input goes through the host's RemoteDesktop session's virtual pointer and
  keyboard.

## KDE Plasma

### Plasma on Wayland

The host asks xdg-desktop-portal for a RemoteDesktop session that includes
screen sharing, which needs consent:

- **Plasma 6 (Ubuntu 26.04)** shows a dialog asking whether to allow remote
  control. After you allow it once, the portal hands the host a restore token
  (stored in `~/.config/tailremote/portal-restore-token`, mode 0600) and
  later sessions start without asking.
- **Plasma 5.27 (Ubuntu 24.04)** shows only a notification that a remote
  control session started, and returns no restore token.

On an unattended machine, pre-authorize remote control the way KDE's own
KRdp documents it. Run this inside the Plasma session:

```sh
flatpak permission-set kde-authorized remote-desktop tailremote yes
# without flatpak installed:
gdbus call --session --dest org.freedesktop.impl.portal.PermissionStore \
  --object-path /org/freedesktop/impl/portal/PermissionStore \
  --method org.freedesktop.impl.portal.PermissionStore.SetPermission \
  kde-authorized true remote-desktop tailremote "['yes']"
```

The host registers itself with the portal under the app ID `tailremote`. The
installed `tailremote.desktop` is what makes that ID known to the portal.
xdg-desktop-portal 1.18 (24.04) lacks the registry, so the registration step
is skipped there, which does no harm.

Limitations on KDE Plasma Wayland:

- No virtual displays. The portal cannot create monitors.
- Clipboard goes through `wl-copy`/`wl-paste` (package `wl-clipboard`).

### Plasma on X11, and other Xorg desktops

The `x11` backend works with any Xorg session: Plasma X11, Xfce, MATE, LXQt,
Cinnamon and others.

- No virtual displays.
- The panel is a Wayland application and cannot open on X11. Use the CLI
  (`tailremote status` shows the URL) and the systemd service.
- With several monitors, each RandR monitor is a separate display in the
  viewer.

## Games

The viewer has a **Game** button (toolbar, on Linux hosts with GNOME, KDE
Plasma Wayland or X11). Game mode goes full screen, locks the pointer and
sends raw, unaccelerated mouse motion, so games that turn the camera with
the mouse work. In full screen every key reaches the host, Esc included;
hold Esc to leave game mode. While it is on, the host draws its own cursor
into the stream, so launchers and menus still show one.

**Gamepads** connected to the viewing device (an Xbox or PlayStation pad, or
a Steam Deck's own controls) reach the host as Xbox 360 controllers, which
Steam and most games map without setup. The host needs write access to
`/dev/uinput`. Installing Steam (or the `steam-devices` package) grants this
to the logged-in user, without root. Check it with:

```bash
test -w /dev/uinput && echo "gamepads: ok"
```

The host's `/api/status` reports `gamepads: true` when it can create them.

**Steam Deck (or any SteamOS/Bazzite handheld) as the viewer:** nothing is
installed on the Deck. Open the host's TailRemote URL in Chrome (Desktop
Mode, or add Chrome to Steam as a non-Steam game for Game Mode). With the
automatic virtual display (above) the host renders at the Deck's own
1280x800 and, on GNOME 50, its refresh rate (90 Hz on the OLED model).
For Chrome (Flatpak) to see the Deck's controls, run this once in a Deck
terminal:

```bash
flatpak override --user --filesystem=/run/udev:ro com.google.Chrome
```

In Game Mode, set the controller layout for Chrome to a gamepad layout;
the trackpads then still work as a mouse (use the Game button for camera
control).

### Launcher URLs, Steam Big Picture and Exit

A launcher (for example a Steam Deck device picker that lists hosts) can open
the viewer in game streaming mode with query parameters on the viewer URL,
for example
`http://host:7442/t/<token>?mode=game&steam=1&res=deck&return=<url-encoded URL>`
(the Tailscale URL works the same way):

| Parameter | Effect |
| --- | --- |
| `mode=game` (or `game=1`) | Game streaming: audio on, no data saver, highest frame rate, the browser's jitter buffer held at 0-30 ms, encoder start rate 12 Mbit/s (it adapts from there), and the first click captures mouse and keyboard as if Game was pressed. The stream is limited to the device's screen size. |
| `res=deck`, `res=WxH`, `res=native` | Largest stream size: 1280x800, an explicit size, or this device's screen (the default in game mode). With the automatic virtual display on, the host renders at that size natively; otherwise the host monitor is scaled down to fit. |
| `steam=1` | Open Steam Big Picture on the host (`steam steam://open/bigpicture`; native, Snap or Flatpak Steam). Only for the first viewer to connect, and at most once a minute, so a reload never pulls a running game back to the menu. |
| `return=<URL>` | Where the Exit button goes. Only `http` and `https` URLs are followed. |

Game mode, `res` and `return` survive a reload of the tab; `steam` is asked
for once per page load. `tailremote set steam-on-connect on` makes the host
open Big Picture for every first viewer without a parameter
(`tailremote status` shows whether Steam was found). The host's
`/api/status` reports `steam` and `steamOnConnect`.

**Exit** (the last button of the top bar) ends the stream, then follows
`return=` if the launcher gave one, otherwise closes the window (a tab the
browser will not close shows "Stream ended"). For kiosk mode, where there is
no pointer to reach the bar: hold **Select + Start** (View + Menu on a Steam
Deck) on the controller for about 1.2 seconds. That works from the
browser's gamepad list and from the Steam Deck passthrough; it is only
active when the page was opened with `mode=game` or `return=`.

**A Steam Deck viewer** (`steam=1`, `res=deck`, or a 1280x800 touchscreen)
gets its own screen without any setting: the host makes a virtual display of
exactly 1280x800 (no scaling, no bars), turns its real monitors off
(GNOME on Wayland; the layout is saved and restored exactly), and the
Deck's touchscreen acts where it touches rather than as a trackpad. Other
viewers do not get this unless the automatic virtual display is on. The
Deck's own trackpads work as pointer and scroll while Steam is not running
on the host (the controller stays in its normal mode and Chrome sees a
mouse); once Steam runs there, the passthrough starts and Steam Input takes
the trackpads (`/api/status` reports `steamRunning`).

**When the Deck leaves** (Exit, the chord, or a dropped connection of about
two seconds) and no one else is connected, the host asks every game process
Steam started to end, closes Big Picture (`steam steam://close/bigpicture`),
removes the virtual display and puts the monitors back at once, as
Moonlight does. This is only done for a viewer that opened Big Picture, never
while the host itself shuts down (an update does not kill a game), and a
game that ignores the polite request is left running.

What is not covered: Steam, Chrome's behaviour in a Steam kiosk shortcut and
the Deck's own controller are untested here (no Deck, no x86 Steam). The
exit chord for the passthrough reads View and Menu from bits 4 and 6 of byte
9 of the Deck's report, as the Linux `hid-steam` driver does; that is
unverified on a Deck. The encoders were already tuned for low latency
(NVENC ultra-low-latency, VAAPI low-delay, one reference frame); no
end-to-end latency was measured.

**Steam Deck controller passthrough (experimental).** The browser's gamepad
interface only sees an Xbox-style pad: no back buttons, no trackpads, no
gyro. With passthrough, Chrome on the Deck reads the controller's raw
reports (WebHID) and the host replays them on a virtual Steam Deck
controller (Valve 28de:1205), so Steam on the host sees a Deck controller
and applies its own Steam Input layouts. Every byte of the 64-byte state
report crosses unchanged, so the four back buttons (L4, L5, R4, R5), both
trackpads (touch and click), gyro, pressure, and the Steam and "..." buttons
are all carried; what Steam on the host does with them is its layout.

The virtual controller is a real USB device, made through the kernel's
virtual USB host controller (`vhci-hcd`, with USB/IP framing over a socket
pair inside the process): three HID interfaces like the hardware (keyboard,
mouse, and the controller on interface 2), so `hid-steam`, hidraw, udev and
Steam see what a Deck presents. An earlier version made a bare HID device
with `/dev/uhid`; Steam never opened it (a uhid device has no USB parent,
so its interface number is -1). That is still the fallback when `vhci-hcd`
is not set up.

- **On the host, once** (needs root; sets up the virtual USB host controller
  for your user and loads it at every boot; `/dev/uhid` access for the
  fallback too):

  ```bash
  sudo tailremote setup-controller
  ```

  Then `systemctl --user restart tailremote-host.service`. No log-out is
  needed. `tailremote status` shows `Controller: Steam Deck passthrough
  ready, via a virtual USB device`; `/api/status` has `steamDeck: true` and
  `steamDeckBackend: "usb"` (or `"uhid"`). If the kernel has no `vhci-hcd`
  module (on Ubuntu it is in `linux-modules-extra-$(uname -r)` for some
  kernels), the command says so and passthrough falls back to uhid.
- On the Deck, Chrome needs the controller's hidraw device:

  ```bash
  flatpak override --user --device=all --filesystem=/run/udev:ro com.google.Chrome
  ```

- In the viewer, press **Deck** and pick the Steam Deck controller in
  Chrome's list. Chrome remembers it. Once it has been picked, the button
  appears on its own at the next load and passthrough starts without asking
  (also when the controller was already connected before the page opened).
  With a launcher URL (`mode=game`) the button is always shown. While
  passthrough is on, the Xbox-style copy of the Deck's controls is not
  sent, so games do not see two controllers. Press **Deck** again to stop.
- **Lizard mode.** A Deck whose own Steam is not running has its trackpads
  and buttons emulating a mouse and keys, and may send no state reports at
  all. If no report arrives within 1.5 seconds of starting, the viewer sends
  the commands Steam and `hid-steam` use to turn that off (`0x81` clear
  mappings, `0x87` trackpad modes to none) and sends `0x85` and `0x8e` to
  turn it back on when passthrough stops. This is the only thing the viewer
  ever writes to the real controller. It is based on the SDL and Linux
  sources and has not been tried on a Deck.
- On the host, what Steam does with the controller is visible with
  `journalctl --user -u tailremote-host.service | grep steamdeck`: which
  backend was used, and when the controller stops, how many control
  requests and Steam commands it saw. A Steam that never talks to it shows
  `0 command(s)`.

### Stream statistics and stall diagnosis

- In the viewer, `window.__trStats()` resolves to the current numbers
  (resolution, codec, frame rate, bitrate, jitter, jitter-buffer and decode
  time, round trip, loss, and what the host reports: capture and encode
  frame rate, bitrate against target, encoder errors and resets, how long an
  encoder or send call has been blocked, how long since the last capture
  frame). `?hud=1` on the viewer URL draws the same on screen once a second.
- The host writes `stream <encoder> WxH: captured N fps, encoded N fps, N
  kbit/s ...` to its journal every ten seconds while a viewer is connected,
  and a line of its own when an encoder or network-send call has not
  returned for three seconds, when the capture has sent nothing for fifteen
  seconds (with the PipeWire stream state), and on every PipeWire stream
  state change.
- Frame rate falling after half a minute: the sender drops a packet that
  waited too long and then needs a whole new keyframe, which is bigger and
  causes the next drops. The host now starts at 12 Mbit/s (a higher start
  overran slow paths), waits at least one second between keyframes it is
  asked for, and counts the dropped packets (`senderDrops` in the stats,
  "sender dropped N packets" in the journal line). This is a fix from
  reading the code, not from reproducing the drop here.
- If the capture keeps offering frames and the encoder gives none for six
  seconds, the host recreates the encoder. A stream that sat at a handful of
  encoded frames while the screen changed has not been reproduced here
  (no NVIDIA machine); these lines say which stage stops: capture, encoder
  or network.

## Wayland vs X11 at a glance

| | GNOME Wayland | GNOME Xorg | Plasma Wayland | Plasma X11 / other Xorg |
|---|---|---|---|---|
| Consent prompt | No | No | Plasma 6: once (or pre-authorize) | No |
| Virtual displays | Yes | No | No | No |
| Panel UI | Yes | No (Wayland only) | Yes | No |
| Clipboard both ways, file copy offers | Yes | Yes | Yes (needs wl-clipboard) | Yes |
| Audio | Yes | Yes | Yes | Yes |

## GPU and codecs

The host tries hardware encoders first and falls back to software:

1. **VA-API** (Intel, AMD): needs a VA driver package and read/write access
   to `/dev/dri/renderD128`. Your user gets it through the `render` group or
   the active-seat ACL.
2. **NVENC** (NVIDIA): needs the proprietary driver (`libnvidia-encode`).
3. **OpenH264**: Cisco's software H.264, loaded at run time from the Ubuntu
   package (`libopenh264.so.7` on 24.04, `.so.8` on 26.04).

`tailremote status` shows which encoder a session uses. To check VA-API, run
`vainfo` (package `vainfo`).

Environment overrides for the service: run
`systemctl --user edit tailremote-host.service`, then add:

```ini
[Service]
Environment=TAILREMOTE_FORCE_SOFTWARE_ENCODER=1
# or Environment=TAILREMOTE_DISABLE_SOFTWARE_ENCODER=1
```

The software encoder negotiates a size the browser's H.264 level accepts, so
a 1080p desktop may stream at a lower resolution. Hardware encoders do not
have this limit.

## Networking

There are two ways to connect.

- **Tailscale mode** (default). The host runs `tailscale serve --bg` to
  publish its local HTTP port (7442) as HTTPS on port 7443 of your tailnet
  name. `tailscale serve` must be allowed for your user:

  ```sh
  sudo tailscale set --operator=$USER
  ```

  Without that, start with `--no-serve` and expose the port yourself.
- **Direct Network mode**. The host listens on TCP 7444, on all interfaces,
  with a random access token. Turn it on in the panel or with
  `tailremote up --direct`. Use it only on networks you trust, such as a LAN
  or VPN. The token is the only credential.

Video and audio go over WebRTC on UDP, using a port the system picks for each
session.

Ubuntu ships with ufw disabled. If you enable it, allow the Direct mode port:

```sh
sudo ufw allow 7444/tcp
```

ICE connectivity checks normally open the UDP path through a stateful
firewall. This port was not tested with ufw enabled.

## Service management

```sh
systemctl --user enable --now tailremote-host.service   # start now and at login
systemctl --user status tailremote-host.service
journalctl --user -u tailremote-host.service -f          # logs
systemctl --user restart tailremote-host.service         # after an upgrade
systemctl --user disable --now tailremote-host.service
```

The unit is `WantedBy=graphical-session.target` and `PartOf` it. It starts
when your desktop session starts and stops when you log out. It needs the
session's display and D-Bus environment, which GNOME and KDE import into the
user manager. On a minimal X11 session that does not import them, run
`systemctl --user import-environment DISPLAY XAUTHORITY` first.

The panel's "Launch at login" switch enables or disables this unit. It does
not create a separate autostart entry, so only one host runs.

Upgrades replace the binary in place. Running hosts keep the old version
until you restart them. The package's postinst says so.

## Uninstall

```sh
systemctl --user disable --now tailremote-host.service
sudo apt remove tailremote      # or: sudo apt purge tailremote
```

Per-user data is never removed by the package:

- `~/.config/tailremote/`: settings, Direct mode token, portal restore token.
- `~/.cache/tailremote/`.

Delete them by hand if you want them gone.

On KDE, also remove any pre-authorization:

```sh
gdbus call --session --dest org.freedesktop.impl.portal.PermissionStore \
  --object-path /org/freedesktop/impl/portal/PermissionStore \
  --method org.freedesktop.impl.portal.PermissionStore.DeletePermission \
  kde-authorized remote-desktop tailremote
```

If you used `tailscale serve`, run `tailscale serve --https=7443 off`.

## Troubleshooting

**`tailremote status` says the host is not running.** Check
`systemctl --user status tailremote-host.service` and its journal. If the
unit is inactive with `Requisite=graphical-session.target` unmet, your
session did not start `graphical-session.target`, which happens with some
minimal window managers. Run `tailremote up` from a terminal in the session
instead.

**Wrong desktop backend.** The `Desktop:` line of `tailremote status` shows
the backend in use. To force one, set `TAILREMOTE_BACKEND` to `gnome`, `x11`,
`portal`, `hyprland` or `wlroots` in the service environment, as shown in
"GPU and codecs".

**Black screen or no video on KDE Plasma Wayland.** The portal is waiting for
consent: look for the dialog or notification, or pre-authorize as shown
above. If a stale restore token is refused, the host deletes it and asks
again. Make sure `xdg-desktop-portal-kde` is installed. Kubuntu installs it.

**Clipboard does not sync on KDE Plasma Wayland.** Install `wl-clipboard`.

**No audio.** The host captures the default output device's monitor through
PipeWire. Check with `wpctl status` that a sink exists. Ubuntu desktops run
`pipewire-pulse`, which provides one.

**Low frame rate on a machine without a GPU encoder.** The software encoder
is CPU-bound. See [PERFORMANCE.md](PERFORMANCE.md) for measured costs.
The viewer's Data Saver mode lowers the bitrate.

**`tailscale serve failed`.** Run `sudo tailscale set --operator=$USER`, or
start with `--no-serve`.

**An admin password prompt appears on the remote desktop.** Older systemd
versions ask polkit when the host inhibits sleep. The host passes
`--no-ask-password` where systemd supports it (version 256 and later, which
means Ubuntu 26.04). On 24.04, if your policy requires authorization to
inhibit sleep, the prompt can appear. Dismissing it only means the machine
may sleep.

## Licence

TailRemote is licensed under AGPL-3.0; see `LICENSE` and
`THIRD_PARTY_LICENSES.md` (installed in `/usr/share/doc/tailremote/`).
OpenH264 is not bundled. Ubuntu's `libopenh264` package is used when
installed.
