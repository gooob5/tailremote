#!/usr/bin/env python3
"""Full-screen GTK3 window that repaints moving content at ~60 fps, so the
host's capture + encoder run continuously during performance runs."""
import math
import time

import gi

gi.require_version("Gtk", "3.0")
from gi.repository import GLib, Gtk  # noqa: E402

t0 = time.monotonic()


def draw(_w, cr):
    t = time.monotonic() - t0
    alloc = _w.get_allocation()
    w, h = alloc.width, alloc.height
    cr.set_source_rgb(0.1 + 0.1 * math.sin(t), 0.15, 0.2)
    cr.paint()
    # Moving bars and text: realistic mix of flat areas and edges.
    for i in range(12):
        x = (t * 240 + i * w / 12) % w
        cr.set_source_rgb((i * 37 % 255) / 255, (i * 91 % 255) / 255, (i * 53 % 255) / 255)
        cr.rectangle(x, (i * h / 12), w / 10, h / 14)
        cr.fill()
    cr.set_source_rgb(1, 1, 1)
    cr.select_font_face("Sans")
    cr.set_font_size(28)
    for row in range(10):
        cr.move_to(20 + (t * 60) % 200, 60 + row * h / 10)
        cr.show_text(f"TailRemote perf {t:8.2f}s row {row}")
    return False


win = Gtk.Window(title="tr-perf-animate")
area = Gtk.DrawingArea()
area.connect("draw", draw)
win.add(area)
win.fullscreen()
win.show_all()
GLib.timeout_add(16, lambda: (area.queue_draw(), True)[1])
win.connect("destroy", Gtk.main_quit)
Gtk.main()
