#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check a GDI repaint after moving a maximized window to the work-area origin.

Build with winegcc -b x86_64-windows -mconsole tests/maximized-repaint.c
    -luser32 -lgdi32 -o maximized-repaint.exe, then run inside
    tests/isolated-run.py: python3 tests/maximized-repaint.py maximized-repaint.exe
"""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

from screen_area import ScreenArea


def windows_path(path):
    return "Z:" + str(path).replace("/", "\\")


def wait_for_color(process, expected):
    area = ScreenArea(500, 250, 10, 10)
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline and process.poll() is None:
        image = area.image(*area.capture()).convert("RGB")
        if image.getpixel((5, 5)) == expected:
            return
        time.sleep(0.1)
    raise AssertionError(f"Expected color {expected} in the maximized window")


if not os.environ.get("TUXOFFICE_PREFIX", "").endswith("/home/prefix"):
    sys.exit("Rendering tests require an isolated prefix")
root = Path(__file__).resolve().parent.parent
exe = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    move = Path(tmp) / "move"
    stop = Path(tmp) / "stop"
    process = sp.Popen([str(root / "tuxoffice"), "wine", windows_path(exe),
                        windows_path(move), windows_path(stop)])
    try:
        wait_for_color(process, (190, 35, 70))
        move.touch()
        wait_for_color(process, (30, 180, 90))
    finally:
        stop.touch()
        assert process.wait(timeout=10) == 0
print("Maximized window repainted after moving to the work-area origin")
