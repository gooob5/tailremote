# Ubuntu port: feature matrix

Each cell says how the feature was verified:

- **E2E**: covered by the automated browser end-to-end test
  (`tests/ubuntu/e2e/viewer_e2e.mjs`). That test drives Chrome against the
  host running in a real desktop session inside a VM, and checks the results
  on the desktop side: an input-oracle window, the host's clipboard tools,
  the files written, and `pw-play` audio.
- **HW**: tried by the user on a real Ubuntu PC (GNOME Wayland, NVIDIA RTX
  3070, viewer on a Mac). This was a manual "it works" check with no
  per-feature results recorded.
- **Unit**: covered by unit tests only.
- **No**: not supported on this desktop.
- **Not verified**: expected to work, but never tested.

VM testing ran on arm64.

GitHub Actions ran on amd64 and arm64 (run 50217500465):

- Build, unit tests, ASan unit tests, `.deb`, lintian and package lifecycle
  on 24.04 and 26.04, both architectures.
- The live 24.04 job on the amd64 runner: GNOME `test_gnome_live`, GNOME
  e2e 44/44, KWin X11 e2e 41/41 and GNOME-on-Xorg e2e 41/41.

## Desktops and backends

| Desktop / session | 24.04 | 26.04 | Backend |
|---|---|---|---|
| GNOME Wayland | E2E 44/44 (arm64 VM, amd64 CI); HW (GNOME, NVENC) | E2E 44/44 | `gnome` |
| GNOME on Xorg | E2E 39/39 (arm64 VM), 41/41 (amd64 CI) | No (GNOME 50 has no Xorg session) | `gnome` |
| KDE Plasma Wayland, pre-authorized | E2E 41/41 (Plasma 5.27) | E2E 41/41, two runs (Plasma 6.6) | `portal` |
| KDE Plasma Wayland, without pre-authorization | E2E 39/39 (5.27 shows a notification only) | Not automated (Plasma 6 shows a consent dialog) | `portal` |
| KDE Plasma X11 (KWin) | E2E 41/41 (arm64 VM, amd64 CI) | Not verified (26.04 ships no `kwin_x11`) | `x11` |
| openbox (X11) | E2E 39/39 | Not available in 26.04 | `x11` |
| Xfce xfwm4 (X11) | Not verified | E2E 41/41 | `x11` |
| Hyprland / wlroots | Upstream path, unchanged; not tested on Ubuntu | same | `hyprland` |

E2E counts differ between rows because the checks are conditional:
- Virtual-display checks run only where virtual displays are supported.
- The echo checks were added after the openbox, GNOME-on-Xorg and
  no-pre-authorization runs.

## Features

| Feature | GNOME Wayland | GNOME Xorg | Plasma Wayland | X11 backend |
|---|---|---|---|---|
| Screen capture + H.264 stream | E2E, HW | E2E | E2E | E2E |
| Pointer mapping, left/right click | E2E | E2E | E2E | E2E |
| Wheel scroll, both axes and direction | E2E | E2E | E2E (KDE vertical axis compensated) | E2E |
| Keyboard text, Enter, Shift/Ctrl, no stuck keys | E2E | E2E | E2E | E2E |
| Clipboard, viewer → host | E2E | E2E | E2E | E2E |
| Clipboard, host → viewer (inline, and 100 KB fetch) | E2E | E2E | E2E | E2E |
| Host file copy offered for download | E2E | E2E | E2E | E2E |
| No echo of the viewer's own paste or upload | E2E | Not verified | E2E | E2E (KWin) |
| Upload to Downloads (localized XDG dir), path traversal blocked | E2E | E2E | E2E | E2E |
| Audio (Opus; host tone reaches the viewer) | E2E | E2E | E2E | E2E |
| Virtual displays (create, stream, delete) | E2E | No | No | No |
| Automatic virtual display (opt-in): real monitors off, exact layout restore, recovery after a crash, two viewers and a resize while streaming | E2E (two monitors, one rotated); not tried on real multi-monitor hardware | No | No | No |
| Game input: raw relative mouse, position-free buttons | E2E (host side, WebRTC frames) | E2E in CI (same Mutter path) | Not run (portal NotifyPointerMotion; manual job) | E2E (KWin X11, XTest) |
| Gamepads as Xbox 360 pads (uinput) | E2E (evdev device, A button, left stick, removal) | E2E in CI | Same code, not run | E2E (device appears and is removed) |
| Launcher URLs (`mode=game`, `steam=1`, `res=`, `return=`), Steam Big Picture launch, Exit button and Select + Start chord | E2E with a stand-in `steam` (arguments, first viewer only, host option), fake controller; real Steam not run | E2E (24.04, same checks) | Same code | E2E (24.04 KWin X11, same checks) |
| Steam Deck controller passthrough, virtual USB device (28de:1205 on vhci-hcd, interface 2) and uhid fallback | E2E host side: hidraw client sees the device on USB interface 2, attribute/serial/settings replies, raw reports (also a report with every byte distinct) byte for byte, removal; unit tests of the USB/IP device against a fake kernel; the real kernel enumerates it and `hid-steam` binds (hidapi lists interfaces 0, 1, 2) | Same code | Same code | E2E (24.04, same checks, where the kernel has vhci-hcd) |
| Steam Deck passthrough, viewer (WebHID): start on load, lizard-mode commands | Unit tests with a fake device only; not run on a Deck | | | |
| Deck viewer: own 1280x800 solo virtual display, direct touch, Big Picture and the virtual display closed when the viewer leaves | E2E (a stand-in `steam` receives `steam://close/bigpicture`; the virtual display is gone within seconds); unit tests with real child processes (a game with SteamGameId is signalled, another process is not); touch mapping unit-tested. The tap position on the host and the monitors turning back on were not checked on a real screen | E2E (24.04 headless GNOME, same checks) | Not applicable (virtual displays: GNOME Wayland only) | Not applicable |
| Steam on the host listing the virtual controller as a Steam Deck, Steam Input layouts | Not tested: no x86 Steam, no NVIDIA/HCPC here | | | |
| Stream statistics (`__trStats`, `?hud=1`), host stream log, encoder watchdog | E2E: the numbers and HUD in a real stream, host log lines; unit tests of the stall decision. Encoder recreation and the 5-frame stall were not reproduced | Same code | Same code | E2E (24.04) |
| Viewer game mode (Game button, pointer lock, keyboard lock) | Button offered (E2E); lock path unit-tested only: headless Chromium does not grant pointer lock | Same | Same | Same |
| Reconnect after browser reload | E2E | E2E | E2E | E2E |
| Recover after host restart | E2E | E2E | E2E | E2E |
| Multiple monitors | Layout save and restore with two headless monitors (E2E); real hardware not verified | Not verified | Not verified | Not verified |
| Panel UI | Starts (process check) | No (Wayland only) | Starts (process check) | No; CLI hint shown |
| Hardware encode (VA-API) | Not verified | Not verified | Not verified | Not verified |
| Hardware encode (NVENC) | HW | Not verified | Not verified | Not verified |
| OpenH264 software encode | E2E, Unit (encode/decode PSNR round trip) | E2E | E2E | E2E |
| Sleep inhibit, display wake | Not verified end to end | Not verified | Not verified | Not verified |
| Tailscale mode | HW (viewer on a Mac over Tailscale) | Not verified | Not verified | Not verified |
| Direct (LAN) mode, token auth | E2E (all runs use Direct mode) | E2E | E2E | E2E |
| Autostart at graphical login | Not verified (no GPU for GDM in the VM) | Not verified | Not verified | Not verified |

## Packaging and install

| Item | 24.04 | 26.04 |
|---|---|---|
| `.deb` builds; unit tests run in the build (12 tests) | Yes (arm64) | Yes (arm64) |
| lintian (errors and warnings fail) | Clean | Clean |
| Lifecycle: install, enable, upgrade, reinstall, remove, purge | 29 passed, 1 skipped (desktop-file-validate missing) | 30/30 |
| `install-ubuntu.sh` | Fresh install, reinstall, `--version`, tampered package rejected, root refused | Not run |
| Tailscale operator step in the installer | Not verified in a VM; HCPC has real Tailscale | Not verified |
| Release workflow (`ubuntu-packages.yml`) | Not run yet (GitHub Actions) | Not run yet |
| amd64 packages | GitHub Actions: build, ctest, lintian, lifecycle 25 passed + 1 skipped (as root in the runner; no user manager) | GitHub Actions: same, in an ubuntu:26.04 container |

## Known limitations

- Virtual displays are only available on GNOME Wayland (and on Hyprland
  upstream).
- On KDE Plasma 6, the first session needs consent, or pre-authorization
  through the `kde-authorized` permission (see UBUNTU.md).
- The panel is Wayland-only.
- The in-app updater trusts packages only from the upstream release URLs.
- On KDE Wayland, the clipboard watcher polls `wl-paste` once a second while
  a viewer is connected. GNOME and X11 use owner-change signals instead.
