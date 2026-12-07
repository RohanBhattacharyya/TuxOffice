#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check a per-monitor-aware window when KWin moves it between outputs.

Run in a two-output isolated session with the secondary output to the right
of the primary at a different scale. Build the fixture with
winegcc -b x86_64-windows -mconsole tests/wayland-dpi-window.c -luser32 -o PROBE.exe
Usage: isolated-run.py SESSION python3 tests/wayland-monitor-move.py PROBE.exe
"""
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import time

root = Path(__file__).resolve().parent.parent
tux = root / "tuxoffice"
title = "Wayland DPI regression"
assert os.environ.get("TUXOFFICE_PREFIX", "").endswith("/home/prefix"), "Use an isolated prefix"
assert os.environ.get("WAYLAND_DISPLAY", "").startswith("tuxoffice-test-"), "Use an isolated display"


def windows_path(path):
    return "Z:" + str(path).replace("/", "\\")


def kwin(script):
    with tempfile.NamedTemporaryFile(mode="w", suffix=".js") as source:
        source.write(script)
        source.flush()
        return sp.check_output([root / "tests/kwin-run.sh", source.name], text=True, timeout=8)


def compositor_window(action=""):
    return kwin(f'''
const w = workspace.windowList().find(w => w.caption === {json.dumps(title)});
if (w) {{
    {action}
    print('TUXWINDOW', w.output.name);
}}
''')


def move_to(output):
    compositor_window(f"workspace.sendClientToScreen(w, workspace.screens.find(o => o.name === {json.dumps(output)}));")


def place_restored(output):
    x, y = output["pos"]["x"] + 80, output["pos"]["y"] + 80
    compositor_window(f"w.setMaximize(false, false); w.frameGeometry = "
                      f"{{x:{x}, y:{y}, width:w.frameGeometry.width, height:w.frameGeometry.height}};")


def check_window(output, maximized, is_on_monitor, expected_dpi=None):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        host = compositor_window()
        win32 = sp.check_output([tux, "wine", "C:/tuxoffice/winctl.exe", "list", title], text=True, timeout=6)
        match = re.search(r"style=([\da-f]+).*?dpi=(\d+) rect=(-?\d+),-?\d+,(\d+)x\d+", win32)
        if f"TUXWINDOW {output}" in host and match:
            style, dpi, left, width = match.groups()
            if (bool(int(style, 16) & 0x01000000) == maximized and is_on_monitor(int(left) + int(width) // 2)
                    and (expected_dpi is None or expected_dpi == int(dpi))):
                print(f"PASS {output} has the Win32 window {match[0]}", flush=True)
                return int(dpi), int(width)
        time.sleep(.1)
    raise AssertionError(f"Expected the window on {output}. KWin: {host!r}. Wine: {win32!r}")


config = json.loads(sp.check_output(["kscreen-doctor", "-j"], timeout=8))
outputs = sorted((o for o in config["outputs"] if o["enabled"]), key=lambda o: o["priority"])
primary, secondary = outputs
primary_width = next(mode["size"]["width"] for mode in primary["modes"] if mode["id"] == primary["currentModeId"])
assert secondary["pos"]["x"] > primary["pos"]["x"], "Place the secondary output to the right"
assert primary["scale"] != secondary["scale"], "Set different scales for the outputs"

with tempfile.TemporaryDirectory() as tmp:
    stop = Path(tmp) / "stop"
    probe = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryFile(mode="w+") as log:
        process = sp.Popen([tux, "wine", windows_path(probe), windows_path(stop)], stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 6
            while not compositor_window():
                assert time.monotonic() < deadline, "The Win32 test window did not start"
            place_restored(primary)
            primary_dpi, primary_window_width = check_window(primary["name"], False, lambda x: 0 <= x < primary_width)
            secondary_dpi = round(primary_dpi * secondary["scale"] / primary["scale"])
            place_restored(secondary)
            _, secondary_window_width = check_window(secondary["name"], False, lambda x: x >= primary_width, secondary_dpi)
            assert secondary_window_width == round(primary_window_width * secondary_dpi / primary_dpi) + 12
            compositor_window("w.setMaximize(true, true);")
            check_window(secondary["name"], True, lambda x: x >= primary_width, secondary_dpi)
            move_to(primary["name"])
            check_window(primary["name"], True, lambda x: 0 <= x < primary_width, primary_dpi)
            move_to(secondary["name"])
            check_window(secondary["name"], True, lambda x: x >= primary_width, secondary_dpi)
        finally:
            stop.touch()
            assert process.wait(timeout=8) == 0
            log.seek(0)
            events = log.read()
            print(events, end="")
        for dpi in (secondary_dpi, primary_dpi):
            assert f"child before {dpi}\nparent {dpi} {dpi}\nchild after {dpi}\n" in events, events
