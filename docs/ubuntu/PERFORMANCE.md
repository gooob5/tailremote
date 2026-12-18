# Ubuntu port: measured performance

All numbers on this page were measured. Nothing is estimated or simulated.
Where something was not measured, the page says so.

## Environment

| | Ubuntu 24.04 VM | Ubuntu 26.04 VM |
|---|---|---|
| Host machine | Apple M5 (arm64), Lima `vz` | same |
| Guest | Ubuntu 24.04.5, kernel 6.8, 6 vCPU, 8 GB | Ubuntu 26.04.1, kernel 7.0, 4 vCPU, 6 GB |
| Desktop | GNOME 46, KDE Plasma 5.27.11, X11 (openbox) | GNOME 50.1, KDE Plasma 6.6.7 |
| PipeWire / OpenH264 | 1.0.5 / 2.4.1 | 1.6.2 / 2.6.0 |
| GPU | none (software rendering; no hardware encoder) | none |

The VMs have no GPU, so every VM number below uses the OpenH264 software
encoder.

Hardware encoding (NVENC) was tested once, by the user, on a real Ubuntu PC:
GNOME Wayland, NVIDIA RTX 3070, viewer on a Mac over Tailscale. It worked,
but no metrics were collected in that session, so this page has none for
hardware encoding.

## Streaming runs (VM, software H.264)

Method (`tests/ubuntu/perf/run-perf.sh`):

1. Start the release build in a real desktop session.
2. Measure startup time and idle CPU/RSS over 10 s.
3. Open a full-screen animated window (`animate.py`).
4. Stream it for 30 s to Chrome, after a 3 s settle.
5. Sample host CPU and RSS from `/proc` and client stats from WebRTC
   `getStats()`.

A screenshot taken during each run confirmed the content was really moving.

Host CPU is a percentage of one core.

| Release | Session | Startup | Idle RSS | Stream CPU | Peak RSS |
|---|---|---|---|---|---|
| 24.04 | GNOME Wayland | 10 ms | 6.7 MB | 20.8 % | 64 MB |
| 24.04 | X11 (openbox) | 12 ms | 7.1 MB | 20.8 % | 45 MB |
| 24.04 | KDE Plasma Wayland | 120 ms | 6.7 MB | 22.0 % | 60 MB |
| 26.04 | GNOME Wayland | 14 ms | 11 MB | 15.3 % | 112 MB |
| 26.04 | KDE Plasma Wayland | 43 ms | 15 MB | 19.5 % | 91 MB |

The same runs, from the viewer's side:

| Release | Session | Stream size | Avg fps (min 1 s) | Bitrate | Connect |
|---|---|---|---|---|---|
| 24.04 | GNOME Wayland | 896x504 | 52.4 (51) | 6.3 Mbps | 679 ms |
| 24.04 | X11 (openbox) | 896x504 | 55.7 (46) | 5.9 Mbps | 364 ms |
| 24.04 | KDE Plasma Wayland | 768x576 | 56.9 (55) | 7.3 Mbps | 360 ms |
| 26.04 | GNOME Wayland | 896x504 | 39.5 (36) | 4.6 Mbps | 754 ms |
| 26.04 | KDE Plasma Wayland | 768x576 | 51.3 (50) | 6.6 Mbps | 392 ms |

- Every run had 0 dropped frames and 0 freezes, and idle CPU was about 0 %.
- Client decode was 0.58–0.66 ms per frame where reported.
- The stream sizes are small because the browser's H.264 level (4d001f)
  limits what OpenH264 may send. Hardware encoders are not limited this way.

### Runs excluded from the table

A second round of runs on the final code showed about 2–3× higher CPU. The
deterministic encoder benchmark below was also 2× slower than earlier on
identical work (1080p60 encode p50 8.58 ms vs 4.03 ms). The Mac's battery
was at 3 % and the machine was most likely throttled, so those absolute
numbers are excluded.

One relative result from those conditions is kept: host clipboard sync on
vs off made no measurable difference to host CPU (24.04 GNOME: 44.6 % and
45.4 % on, 46.5 % off).

## Encoder benchmark (VM, synthetic)

`bench_openh264` encodes 300 synthetic frames per case. Times are per frame,
and include BGRx→I420 conversion. "Emitted" counts frames OpenH264 produced
rather than skipped for rate control.

| Case | Release | BGRx→I420 p50 | Encode p50 / p95 | Emitted | Output |
|---|---|---|---|---|---|
| 720p60 @ 8 Mbps | 24.04 | 0.74 ms | 2.32 / 2.50 ms | 208/300 | 8.0 Mbps |
| 1080p60 @ 12 Mbps | 24.04 | 1.80 ms | 4.03 / 4.60 ms | 175/300 | — |
| 1080p30 @ 8 Mbps | 24.04 | — | 3.64 / 3.94 ms | 300/300 | 1.8 Mbps |
| 1440p30 @ 12 Mbps | 24.04 | 3.19 ms | 7.12 / 7.85 ms | 193/300 | — |
| 720p60 @ 8 Mbps | 26.04 | — | 2.45 ms | — | — |
| 1080p60 @ 12 Mbps | 26.04 | — | 4.85 / 5.57 ms | — | — |
| 1080p30 @ 8 Mbps | 26.04 | — | 4.37 ms | — | — |
| 1440p30 @ 12 Mbps | 26.04 | — | 8.30 / 9.66 ms | — | — |

## Package size

The arm64 `.deb` for 24.04 is 333 KB, 875 KB installed.

## Not measured

- Hardware encoder (VA-API, NVENC) latency and CPU.
- Glass-to-glass latency.
- Performance on amd64.
- Performance over Wi-Fi or a WAN.
