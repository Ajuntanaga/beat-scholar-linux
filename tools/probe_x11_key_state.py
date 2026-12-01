#!/usr/bin/env python3
"""Read isolated Xvfb key state from a separate Xlib connection after a failure."""
import ctypes
import json
import os
from pathlib import Path
import re

match = re.fullmatch(r":(\d+)(?:\.\d+)?", os.environ.get("DISPLAY", ""))
if match is None:
    raise RuntimeError("Key-state probe requires isolated Xvfb")
pid = Path(f"/tmp/.X{match[1]}-lock").read_text().strip()
if Path(f"/proc/{pid}/comm").read_text().strip() != "Xvfb":
    raise RuntimeError("Refusing key-state probe outside Xvfb")

xlib = ctypes.CDLL("libX11.so.6")
xlib.XOpenDisplay.argtypes = [ctypes.c_char_p]
xlib.XOpenDisplay.restype = ctypes.c_void_p
xlib.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
xlib.XKeysymToKeycode.restype = ctypes.c_ubyte
xlib.XQueryKeymap.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_char)]
xlib.XGetInputFocus.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong),
                               ctypes.POINTER(ctypes.c_int)]
xlib.XCloseDisplay.argtypes = [ctypes.c_void_p]
display = xlib.XOpenDisplay(None)
if not display:
    raise RuntimeError("Cannot open isolated Xvfb display")
try:
    bitmap = ctypes.create_string_buffer(32)
    xlib.XQueryKeymap(display, bitmap)
    focus, revert = ctypes.c_ulong(), ctypes.c_int()
    xlib.XGetInputFocus(display, ctypes.byref(focus), ctypes.byref(revert))
    keys = {}
    for name, symbol in (("Left", 0xff51), ("Right", 0xff53), ("Down", 0xff54)):
        code = xlib.XKeysymToKeycode(display, symbol)
        keys[name] = {"keycode": code,
                      "down": bool(bitmap.raw[code // 8] & (1 << (code % 8)))}
    print("X11 server state: " + json.dumps({"focus_window": focus.value,
                                           "bitmap": bitmap.raw.hex(), "keys": keys}))
finally:
    xlib.XCloseDisplay(display)
