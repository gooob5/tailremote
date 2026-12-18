# Ubuntu port: test plan

The test layers below run from fastest to slowest. Every layer exercises the
real code paths: none of the tests only checks that a function exists.
Results recorded so far are in
[UBUNTU_FEATURE_MATRIX.md](UBUNTU_FEATURE_MATRIX.md).

## 1. Build matrix

| Build | Command | Purpose |
|---|---|---|
| Release | `cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release` | Shipping configuration |
| Debug + ASan/UBSan | `-DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"` | Memory and undefined-behaviour errors in unit tests and in the e2e runs |
| Minimal | `-DTAILREMOTE_ENABLE_GNOME=OFF -DTAILREMOTE_ENABLE_X11=OFF -DTAILREMOTE_ENABLE_OPENH264=OFF` | Optional backends really are optional |
| Package | `linux/packaging/ubuntu/build-deb.sh` | Distro hardening flags (fortify 3, LTO), runs ctest |

CI (`.github/workflows/ubuntu.yml`) runs the release build, ctest, the ASan
unit tests, the package build, lintian and the lifecycle test. It runs on
24.04 amd64 and arm64 and on 26.04 amd64 and arm64.

## 2. Unit and contract tests (ctest)

`ctest --test-dir build -LE live`

The suite has 12 tests, plus `test_gnome_live`, which is skipped outside a
GNOME session. Ubuntu-specific tests:

- **`test_ubuntu_units`** (206 checks):
  - Backend decision, including the portal case.
  - Portal request paths and tokens.
  - Keysym mapping and UTF-8 handling.
  - X11 helpers.
  - xdg-user-dirs parsing (`$HOME` handling, `..` rejected, escapes).
  - Clipboard classifier (UTF-8 validation, size limits).
  - URI-list parsing.
  - Download token table: eviction, constant-time compare, file gone.
  - Host-write echo ring.
  - Autostart.
- **`test_openh264_roundtrip`**: encodes with OpenH264, decodes, and checks
  PSNR, rate control and IDR delivery.
- **`test_update_check`**: manifest parsing, per-format keys, the trusted
  `.deb` URL rule, and the update command.

The upstream suites (`test_tailhttp_contract`, `test_tailhttp_guards`,
`test_wol`, panel and others) run unchanged.

## 3. Live desktop integration

These harnesses each start a real, isolated desktop session, with its own
D-Bus and its own `XDG_RUNTIME_DIR`:

| Harness | Session |
|---|---|
| `tests/ubuntu/run-in-gnome-headless.sh` | `gnome-shell --headless` with a virtual monitor |
| `tests/ubuntu/run-in-x11.sh --wm kwin_x11\|gnome-shell\|xfwm4\|openbox` | Xvfb plus a real window manager; waits for `_NET_SUPPORTING_WM_CHECK` |
| `tests/ubuntu/run-in-kde-wayland.sh` | `kwin_wayland` |
| `tests/ubuntu/kde/run-kde-seat-session.sh` | `kwin_wayland --drm` on `vkms` inside a logind seat0 PAM session |

KWin needs the seat0 session to get DRM master, and its screencast plugin
needs GL compositing.

All harnesses start `pipewire`, `wireplumber` and `pipewire-pulse`.
`tests/ubuntu/x11/test-x11-clipboard.sh` covers X11 clipboard interop in 5
checks: small UTF-8 text, 1.2 MB text through INCR, empty text, replacement,
and the previous owner exiting.

## 4. Browser end-to-end

```sh
TR_SESSION=gnome|x11|kde [TR_X11_WM=kwin_x11|openbox|xfwm4|gnome-shell] \
  TR_EXPECT_BACKEND=gnome|x11|portal tests/ubuntu/e2e/run-e2e.sh <tailremote binary>
```

Chrome, driven by Playwright, connects to the host in Direct mode. The checks
use desktop-side observers rather than mocks:

- An input-oracle GTK window records the events it receives.
- `tailremote copy` and `wl-copy` set the clipboard on the host.
- `pw-play` plays a tone.
- The test reads back the files the host writes.

What the test checks:

- **Video:** it decodes; decoded size equals the encode size; aspect ratio;
  H.264 is negotiated; the encoder is reported in status.
- **Input:** pointer mapping; left and right click; wheel scroll down and
  right, with no scroll in the opposite direction; typed text, Enter,
  Shift+A and Ctrl+B; no stuck keys.
- **Audio:** Opus is flowing, and the tone raises audio energy above idle.
- **Clipboard:** POST and GET round trip; a host copy is pushed to the
  viewer; a large copy is announced and then fetched; a host file copy is
  offered and downloads with the right name and content; an unknown token
  is refused; the viewer's own paste and upload are not echoed back.
- **Upload:** lands in the localized XDG Downloads folder; path traversal is
  neutralized.
- **Virtual displays,** where supported: create, list, stream at the right
  mode, delete.
- **Resilience:** reconnects after a browser reload and after a host restart.
  No viewer console errors and no failing HTTP requests.

The echo checks were confirmed to fail without their fix. Two other
regressions were caught by this test first:

- The KDE key reordering, seen once as 8 key-downs against 7 key-ups. It
  is intermittent, so it was not reproduced on demand, and two runs after
  the fix were clean.
- The KDE app-ID harness bug.

## 5. Package lifecycle

`tests/ubuntu/package/test-deb-lifecycle.sh old.deb new.deb` checks the
following (it needs sudo, so run it in a VM or CI):

- Install, hardening flags, and file ownership.
- The unit passes `systemd-analyze verify` and can be enabled.
- Upgrade and reinstall.
- Remove and purge, with user data kept.

The installer (`linux/packaging/ubuntu/install.sh`) was tested against a
locally served release directory, via `TAILREMOTE_BASE_URL` and
`curl | bash`:

- Fresh install.
- Reinstall, including through `| tee`.
- `--version`.
- A tampered package is rejected.
- Running as root is refused.
- shellcheck is clean.

## 6. Performance

`tests/ubuntu/perf/run-perf.sh` measures a stream session, and
`bench_openh264` measures the encoder. Method and results are in
[PERFORMANCE.md](PERFORMANCE.md).

## 7. Static analysis

| Tool | Scope | Result |
|---|---|---|
| cppcheck 2.19 (warning, performance, portability) | New files | Clean |
| scan-build | Whole tree | New code clean; 14 upstream findings recorded, left unchanged |
| lintian | Package | Clean |
| shellcheck | Installer | Clean |

The upstream scan-build findings are listed in UBUNTU_PORT_AUDIT.md.

## 8. Real hardware (Ubuntu PC ↔ Mac)

Status: the host was installed on a real Ubuntu PC (GNOME Wayland, RTX 3070,
NVENC). The user connected from a Mac over Tailscale, and reported that it
works. The checklist below has not been run item by item yet.

1. **Reachability:** the Tailscale HTTPS URL, and the Direct URL with its
   token. `/api/status` shows the backend, displays and encoder. A wrong
   token gets 401, then rate limiting.
2. **Video:** Chrome and Safari on the Mac. Record resolution, codec, and
   the hardware encoder in use. 60 s of `perf_stream.mjs` (fps, bitrate,
   RTT, drops, freezes), with host CPU and RSS sampled from `/proc`.
3. **Input:** `input_oracle.py` on the PC: mapping, clicks, scroll on both
   axes, modifiers, no stuck keys.
4. **Clipboard and files** in both directions: large text, a copied file
   offered for download, uploads to Downloads and to the clipboard.
5. **Audio:** a tone on the PC is heard in the viewer.
6. **Displays:** multiple monitors; a virtual display on GNOME Wayland.
7. **Resilience:** browser reload, host restart, network drop, wake from a
   blanked screen, and sleep inhibit while connected.
8. **Login autostart:** reboot, log in normally, and confirm the service
   starts by itself.
9. **Installer:** `install-ubuntu.sh` from a real release, including the
   Tailscale operator step.
10. **Security:** download token refused after eviction; no root processes.
