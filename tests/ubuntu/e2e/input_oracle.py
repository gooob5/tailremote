#!/usr/bin/env python3
"""Fullscreen GTK3 window that logs every input event it receives as JSON lines.

Used as the ground truth for end-to-end input tests: the browser viewer sends
input over WebRTC, the host injects it into the compositor, and this window
records what the compositor actually delivered.

    input_oracle.py <logfile>
"""
import json
import sys
import time

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GLib, Gtk  # noqa: E402

LOG = open(sys.argv[1], "a", buffering=1)


def emit(kind, **kw):
    kw["t"] = round(time.monotonic(), 4)
    kw["ev"] = kind
    LOG.write(json.dumps(kw) + "\n")


win = Gtk.Window(title="tailremote-input-oracle")
win.set_default_size(800, 600)
win.add_events(
    Gdk.EventMask.POINTER_MOTION_MASK
    | Gdk.EventMask.BUTTON_PRESS_MASK
    | Gdk.EventMask.BUTTON_RELEASE_MASK
    | Gdk.EventMask.SCROLL_MASK
    | Gdk.EventMask.SMOOTH_SCROLL_MASK
    | Gdk.EventMask.KEY_PRESS_MASK
    | Gdk.EventMask.KEY_RELEASE_MASK
    | Gdk.EventMask.ENTER_NOTIFY_MASK
    | Gdk.EventMask.LEAVE_NOTIFY_MASK
    | Gdk.EventMask.FOCUS_CHANGE_MASK
)


def on_motion(_w, e):
    emit("motion", x=round(e.x_root), y=round(e.y_root))


def on_button(_w, e):
    emit("press" if e.type == Gdk.EventType.BUTTON_PRESS else "release",
         button=e.button, x=round(e.x_root), y=round(e.y_root))


def on_scroll(_w, e):
    ok, dx, dy = e.get_scroll_deltas()
    emit("scroll", direction=int(e.direction), dx=dx if ok else 0, dy=dy if ok else 0)


def on_key(_w, e):
    uni = Gdk.keyval_to_unicode(e.keyval)
    emit("keydown" if e.type == Gdk.EventType.KEY_PRESS else "keyup",
         keyval=Gdk.keyval_name(e.keyval), char=chr(uni) if uni else "",
         state=int(e.state & (Gdk.ModifierType.SHIFT_MASK | Gdk.ModifierType.CONTROL_MASK
                              | Gdk.ModifierType.MOD1_MASK | Gdk.ModifierType.SUPER_MASK)),
         hw=e.hardware_keycode)


win.connect("motion-notify-event", on_motion)
win.connect("button-press-event", on_button)
win.connect("button-release-event", on_button)
win.connect("scroll-event", on_scroll)
win.connect("key-press-event", on_key)
win.connect("key-release-event", on_key)
win.connect("focus-in-event", lambda *_a: emit("focus-in"))
win.connect("focus-out-event", lambda *_a: emit("focus-out"))
win.connect("enter-notify-event", lambda _w, e: emit("enter", x=round(e.x_root), y=round(e.y_root)))
win.connect("leave-notify-event", lambda _w, e: emit("leave", x=round(e.x_root), y=round(e.y_root)))
win.connect("configure-event", lambda _w, e: emit("configure", x=e.x, y=e.y, w=e.width, h=e.height) and False)
win.connect("window-state-event", lambda _w, e: emit("state", state=int(e.new_window_state)) and False)
win.connect("destroy", Gtk.main_quit)


def on_map(*_a):
    emit("ready")
    return False


win.connect("map-event", on_map)
win.fullscreen()
win.show_all()
win.present()
GLib.timeout_add_seconds(600, Gtk.main_quit)
Gtk.main()
