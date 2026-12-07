#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check that the window the compositor activates is on top in Win32.

Wayland does not tell a client where its windows are, so Wine's top-level
windows of different programs overlap in Win32 coordinates (Word and Excel
side by side were both at 0,0). OLE drag and drop picks its target with
WindowFromPoint, which walks the Win32 stacking order: cells dragged in Excel
were dropped into Word when Word was above Excel there.

Run with tests/isolated-run.py SESSION python3 tests/wayland-stacking.py OUTDIR.
"""
import os
from pathlib import Path
import subprocess as sp
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
TUXOFFICE = ROOT / "tuxoffice"
ACTIVATE = """
for (const w of workspace.windowList()) {
    if (w.caption === "%s") {
        workspace.activeWindow = w;
        print("TUXACTIVE", w.caption);
    }
}
"""


def start(out, exe, title):
    log_path = out / f"{title}.log"
    with log_path.open("w") as log:
        proc = sp.Popen([TUXOFFICE, "wine", f"Z:{exe}", "window", title], stdout=log, stderr=sp.STDOUT)
    for _ in range(200):
        if f"ready {title}" in log_path.read_text(errors="replace"):
            return proc
        if proc.poll() is not None:
            raise RuntimeError(log_path.read_text(errors="replace"))
        time.sleep(.1)
    raise RuntimeError(f"{title} did not start")


def activate(out, title):
    script = out / f"activate-{title}.js"
    script.write_text(ACTIVATE % title)
    result = sp.check_output([ROOT / "tests/kwin-run.sh", script], text=True, timeout=8)
    if "TUXACTIVE" not in result:
        raise RuntimeError(f"KWin did not find {title}: {result!r}")


def query(exe, title):
    for _ in range(30):
        result = sp.run([TUXOFFICE, "wine", f"Z:{exe}", "query", title], capture_output=True,
                        text=True, timeout=30).stdout
        line = next((l for l in result.splitlines() if l.startswith("rect ")), "")
        if f"foreground '{title}'" in line:
            return line
        time.sleep(.2)
    return line


def main():
    if not os.environ.get("WAYLAND_DISPLAY", "").startswith("tuxoffice-test-") or not os.environ.get(
        "TUXOFFICE_PREFIX", ""
    ).endswith("/home/prefix"):
        sys.exit("Run this test in an isolated Office session")
    if len(sys.argv) != 2:
        sys.exit("Usage: wayland-stacking.py OUTDIR")
    out = Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    exe = out / "wayland-stacking.exe"
    sp.run(["winegcc", "-b", "x86_64-windows", "-mconsole", "-o", exe,
            ROOT / "tests/wayland-stacking.c", "-luser32", "-lgdi32"], check=True)
    sp.run([TUXOFFICE, "kill"], check=True, timeout=12)
    procs = []
    passed = True
    try:
        procs.append(start(out, exe, "TuxStackLower"))
        procs.append(start(out, exe, "TuxStackUpper"))
        for title in ("TuxStackLower", "TuxStackUpper", "TuxStackLower"):
            activate(out, title)
            line = query(exe, title)
            ok = f"hit '{title}'" in line and f"foreground '{title}'" in line
            passed &= ok
            print(f"{'PASS' if ok else 'FAIL'} activate {title}: {line}", flush=True)
    finally:
        sp.run([TUXOFFICE, "kill"], timeout=12)
        for proc in procs:
            proc.wait(timeout=8)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
