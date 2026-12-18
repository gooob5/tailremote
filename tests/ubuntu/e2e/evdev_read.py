#!/usr/bin/env python3
"""Print evdev events from a device for a few seconds as JSON lines.

  evdev_read.py /dev/input/eventN SECONDS
"""
import json
import os
import select
import struct
import sys
import time

FMT = "llHHi"  # struct input_event on 64-bit Linux
SIZE = struct.calcsize(FMT)
fd = os.open(sys.argv[1], os.O_RDONLY | os.O_NONBLOCK)
end = time.monotonic() + float(sys.argv[2])
while (left := end - time.monotonic()) > 0:
    r, _, _ = select.select([fd], [], [], left)
    if not r:
        continue
    data = os.read(fd, SIZE * 64)
    for off in range(0, len(data) - SIZE + 1, SIZE):
        _s, _us, t, c, v = struct.unpack_from(FMT, data, off)
        if t:  # skip EV_SYN
            print(json.dumps({"type": t, "code": c, "value": v}), flush=True)
