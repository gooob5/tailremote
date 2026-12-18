# Ubuntu port: audit

This document covers what the port changes and why, how it affects the
existing Arch, macOS and Windows builds, its security posture, and known
issues.

## Starting point

The upstream Linux host is pure C11 and targets Omarchy (Arch Linux with
Hyprland) only:

- Capture: `wlr-screencopy`.
- Input: wlr virtual pointer and keyboard.
- Displays: `hyprctl`.
- Clipboard: `wl-clipboard`.
- Encoders: VA-API and NVENC, loaded at run time.
- Media: PipeWire audio, TailRTC on OpenSSL 3, served by `tailhttp`.
- Updates: pacman.

None of the capture, input or display code works on GNOME, KDE Plasma or
X11. Ubuntu's default desktop is GNOME, and GNOME implements none of the
wlr protocols.

The Arch package was not adapted for Ubuntu. The port adds desktop backends
and native Debian packaging alongside the existing code.

## What was added

| Area | Implementation |
|---|---|
| Backend selection | `tr_desktop_decide`, in this order: Hyprland → Mutter (GNOME, Wayland or Xorg) → X11 session → portal RemoteDesktop ≥ 2 (other Wayland) → original path. Override with `TAILREMOTE_BACKEND`. |
| GNOME | Mutter `RemoteDesktop`, `ScreenCast` and `DisplayConfig` over sd-bus; PipeWire video consumer; virtual monitors via `RecordVirtual` (Wayland only); clipboard through the RemoteDesktop session. |
| KDE Plasma Wayland | xdg-desktop-portal RemoteDesktop + ScreenCast. See the details below. |
| X11 (Plasma X11, Xfce, MATE, …) | MIT-SHM + XDamage capture with an XFixes cursor; XTEST input; RandR 1.5 monitors; DPMS wake; ICCCM clipboard owner thread with INCR. |
| Software encoder | OpenH264, loaded with `dlopen` (Ubuntu's `libopenh264` package; soname per release). |
| Clipboard sync | Host → viewer push using the macOS/Windows message format; copied-file offers via `/api/files/download`; the host's own writes are not echoed back. |
| Uploads | Honour xdg-user-dirs, so localized Downloads and Desktop folders work. |
| Packaging | debhelper 13 package, a `graphical-session.target` user unit, a man page, lintian-clean, a lifecycle test. |
| Install | `install-ubuntu.sh`: release asset, checksum-verified, apt-installed. |
| Release | `ubuntu-packages.yml`: four packages, wired into `release.yml`. `release-ubuntu.yml` publishes Ubuntu-only releases. |
| Updates | `tailremote update`: manifest package for this Ubuntu release, SHA-256 verified, installed with apt. Per-release manifest keys. A build can follow a fork's releases instead (`TAILREMOTE_UPDATE_REPO`). |

KDE Plasma Wayland backend details:
- The handshake runs off the request path, so the display list never waits
  on the consent dialog.
- Restore token is stored with mode 0600 and `O_NOFOLLOW`.
- The host registers the app ID `tailremote` with the portal.
- Input is serialized, so events reach the compositor in order.
- KDE's inverted vertical axis is compensated.

## Effect on existing platforms

Shared Linux files were changed carefully. The rules followed:

- **Hyprland behaviour is unchanged.** All new paths run only when
  `tr_desktop_backend()` is not `hyprland`. On Hyprland the clipboard
  watcher never starts, and the download route returns 404 as before.
- **Shared fixes that also help Arch:**
  - `tailscale status` reads stdout only and reports the real error.
  - `tr_host_generate_random_hex` uses `getrandom(2)`, which fixes a
    fortify-3/LTO build error.
  - A bounded string copy in `tr_mutter`.
  - xdg-user-dirs support for uploads.
- **Arch packaging is untouched:** `linux/packaging/arch/` and the Arch unit
  have no changes. The Arch release job is unchanged; `release.yml` gains
  only the Ubuntu job and assets.
- **macOS and Windows** sources are not modified.
- **The web viewer is not modified.** The Linux host now sends the messages
  the viewer already handles for macOS and Windows.
- **No new frameworks.** The port uses libsystemd (sd-bus), the X11 client
  libraries and OpenH264 (run-time). It adds no Qt, GTK, Electron or bundled
  runtime.

The upstream test suites still pass unchanged.

## Security review

| Topic | Assessment |
|---|---|
| Privileges | The host runs as the desktop user, as a systemd user unit with `NoNewPrivileges`, `RestrictSUIDSGID`, `LockPersonality`, `RestrictRealtime` and `UMask=0077`. The package has no setuid files, system services, udev rules or polkit actions. The installer refuses root and uses sudo only for `apt-get install` and `tailscale set --operator`. |
| GNOME consent | Mutter's RemoteDesktop API asks no consent, which is the same trust model as GNOME Remote Desktop: any process in the session can use it. Documented in UBUNTU.md. |
| KDE consent | The portal consent is respected. Pre-authorization is optional and uses KDE's documented `kde-authorized` permission. The restore token is stored with mode 0600, `O_NOFOLLOW`, written atomically, and deleted when it goes stale. |
| Sleep inhibit | `systemd-inhibit` is passed `--no-ask-password` where supported, so no polkit password dialog appears on the shared screen. |
| Clipboard push | Only while a viewer is connected. The first sample after connecting is only a baseline, so connecting never overwrites the viewer's clipboard. Text is limited to 2 MiB and must be valid UTF-8 (no NUL). |
| File download | Covered by existing API authentication (Tailscale identity, or the Direct-mode token/cookie). 128-bit `getrandom` tokens, compared in constant time; only the 8 most recent offers are valid; the path must still be a regular file; `Content-Disposition` per RFC 6266/5987; `X-Frame-Options: DENY`; `no-store`. Only files the desktop user copied are offered. |
| Uploads | The existing traversal protection is kept (verified by e2e). xdg-user-dirs entries are rejected if they are relative, `$HOME` alone, or contain `..`. |
| Updates | A `.deb` must come from the release downloads of the build's update repository: upstream's GitHub releases or `dl.tailremote.com` by default, or only the fork's GitHub releases in a fork build. Its SHA-256 must match the manifest, or nothing is installed; a manifest without a SHA-256 is refused. There are no guessed asset names, and URLs with shell metacharacters are rejected. Downloads are HTTPS only, redirects included. |
| Installer | HTTPS only (unless explicitly overridden for testing); SHA256 checked against the release's `SHA256SUMS.txt`; aborts on mismatch. |

## Known issues

- **Upstream static-analysis findings,** pre-existing and left unchanged:
  - `tr_host_http.c:374` and `tr_host_media.c:150`: NonNull.
  - `main.c:202`: `strcpy`.
  - `tailhttp.c:189`: garbage value.
  - `tr_json.c:659` and `:665`: uninitialized argument.
  - `tr_proc.c:377` (`dup2` < 0) and `:748` (`errno`).
  - `TailOpus.c`: 1105, 1205, 1225, 468.
  - `tailrtc/src/sdp.c:228`.
- **Unit-test flake:** `test_tailhttp_contract` has a rare RSS-threshold
  failure (once in 21 runs on 26.04). One unidentified ctest failure also
  happened once on 26.04 and did not recur in the 20 runs after it.
- **Unverified:**
  - Login autostart through GDM; the VM has no GPU for GDM.
  - VA-API on real hardware.
  - Multiple monitors.
  - KDE Plasma Wayland on amd64. amd64 is otherwise covered by GitHub
    Actions: package tests on both releases, and 24.04 GNOME / X11 e2e.
- **Original install report:** an early run of `tailremote status` on the
  real PC said "tailscale is not running" while Tailscale was up. The root
  cause was not confirmed. The status query now reads stdout only and
  reports the real exit status, and a stuck `sudo … | tee` install session
  could also explain it.
- **Plasma 5.27:** returns no restore token. It needs no dialog either, only
  a notification.
