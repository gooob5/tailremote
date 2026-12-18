#!/usr/bin/env python3
"""Talk to TailRemote's virtual Steam Deck controller the way Steam does.

  hidraw_deck_probe.py SECONDS

Finds the hidraw node for VID 28de / PID 1205, sends the attribute and
serial feature commands and reads the replies, then collects input reports
for SECONDS. Prints one JSON object. Needs read/write access to the node
(run with sudo in tests).
"""
import fcntl
import glob
import json
import os
import select
import sys
import time


def ioc(nr, size):
    return (3 << 30) | (size << 16) | (ord("H") << 8) | nr


def iface_of(d):
    """USB interface number of a hidraw node, or -1 (uhid: no USB parent)."""
    try:
        return int(open(os.path.join(d, "device", "..", "bInterfaceNumber")).read().strip(), 16)
    except (OSError, ValueError):
        return -1


def find_node():
    """The controller node: interface 2 of the USB device, or the only uhid node."""
    best = None
    for d in sorted(glob.glob("/sys/class/hidraw/hidraw*")):
        try:
            uevent = open(os.path.join(d, "device", "uevent")).read()
        except OSError:
            continue
        if "HID_ID=0003:000028DE:00001205" in uevent:
            n = iface_of(d)
            if n in (2, -1):
                best = ("/dev/" + os.path.basename(d), uevent, n)
    return best if best else (None, None, -1)


def feature(fd, cmd):
    buf = bytearray(65)
    buf[1:1 + len(cmd)] = cmd
    fcntl.ioctl(fd, ioc(0x06, 65), bytes(buf))  # HIDIOCSFEATURE
    out = bytearray(65)
    fcntl.ioctl(fd, ioc(0x07, 65), out, True)   # HIDIOCGFEATURE
    return bytes(out[1:]).hex()


node, uevent, iface = find_node()
res = {"node": node, "iface": iface}
if node:
    res["name"] = next((l.split("=", 1)[1] for l in uevent.splitlines() if l.startswith("HID_NAME=")), "")
    fd = os.open(node, os.O_RDWR | os.O_NONBLOCK)
    res["attrs"] = feature(fd, b"\x83\x00")
    res["serial"] = feature(fd, b"\xae\x15\x01")
    res["settings"] = feature(fd, b"\x87\x03\x09\x00\x00")
    reports = []
    end = time.monotonic() + float(sys.argv[1])
    while (left := end - time.monotonic()) > 0:
        if select.select([fd], [], [], left)[0]:
            reports.append(os.read(fd, 64).hex())
    res["reports"] = reports
print(json.dumps(res), flush=True)
