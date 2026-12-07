#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check Linux file drops into OLE and legacy Win32 targets on KWin.

Run with tests/isolated-run.py SESSION python3 tests/wayland-drag-drop.py OUTDIR.
For --above-primary, start the isolated session with TUXOFFICE_TEST_OUTPUT_COUNT=2
and the default resolution.
Requires PySide6, libei, winegcc and the Wine and Wayland test environments.
"""
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import time

ROOT = Path(__file__).resolve().parent.parent
TUXOFFICE = ROOT / "tuxoffice"
POSITION = """
for (const w of workspace.windowList()) {
    if (w.caption === "TuxOffice drop target") {
        w.frameGeometry = {x: place.target[0], y: place.target[1],
                           width: w.frameGeometry.width, height: w.frameGeometry.height};
        print("TUXTARGET", w.frameGeometry.x, w.frameGeometry.y, w.frameGeometry.width, w.frameGeometry.height);
    }
    if (w.caption === "TuxOffice drag source") {
        w.keepAbove = true;
        w.frameGeometry = {x: place.source[0], y: place.source[1],
                           width: w.frameGeometry.width, height: w.frameGeometry.height};
        workspace.raiseWindow(w);
        workspace.activeWindow = w;
        print("TUXSOURCE", w.frameGeometry.x, w.frameGeometry.y, w.frameGeometry.width, w.frameGeometry.height);
    }
}
"""


def drag_source(file):
    from PySide6.QtCore import QMimeData, Qt, QUrl
    from PySide6.QtGui import QDrag
    from PySide6.QtWidgets import QApplication, QLabel

    class Source(QLabel):
        def mouseMoveEvent(self, event):
            if event.buttons() != Qt.MouseButton.LeftButton:
                return
            data = QMimeData()
            data.setUrls([QUrl.fromLocalFile(str(file))])
            drag = QDrag(self)
            drag.setMimeData(data)
            effect = drag.exec(Qt.DropAction.CopyAction)
            print(effect.name, flush=True)
            QApplication.instance().quit()

    app = QApplication(sys.argv[:1])
    label = Source("Drag the test file")
    label.setWindowTitle("TuxOffice drag source")
    label.resize(280, 120)
    label.show()
    return app.exec()


def window_center(position, name):
    match = re.search(rf"TUX{name} (-?[\d.]+) (-?[\d.]+) ([\d.]+) ([\d.]+)", position)
    if not match:
        raise RuntimeError(f"Missing {name} window geometry in {position!r}")
    x, y, width, height = map(float, match.groups())
    return x + width / 2, y + height / 2


def kill_wine():
    sp.run([TUXOFFICE, "kill"], check=True, timeout=12)


def exercise(out, case, above_primary):
    target_log = out / f"{case}-target.log"
    source_log = out / f"{case}-source.log"
    source_env = dict(os.environ, QT_QPA_PLATFORM="wayland")
    target = source = None
    kill_wine()
    try:
        with target_log.open("w") as log:
            target = sp.Popen([TUXOFFICE, "wine", f"Z:{out / 'drop-target.exe'}",
                               "legacy" if case == "legacy" else "ole",
                               "above-primary" if above_primary else "primary"], stdout=log, stderr=sp.STDOUT)
        for _ in range(160):
            if "Drop target ready" in target_log.read_text(errors="replace"):
                break
            if target.poll() is not None:
                raise RuntimeError(target_log.read_text(errors="replace"))
            time.sleep(.1)
        else:
            raise RuntimeError("Win32 drop target did not start")

        basename = "drag fixture 100%.txt"
        with source_log.open("w") as log:
            source = sp.Popen([sys.executable, __file__, "--source", out / basename],
                              stdout=log, stderr=sp.STDOUT, env=source_env)
        for _ in range(10):
            geometry = sp.check_output([ROOT / "tests/kwin-run.sh", out / "position.js"], text=True, timeout=8)
            if "TUXSOURCE" in geometry:
                break
            time.sleep(.1)
        sx, sy = window_center(geometry, "SOURCE")
        dx, dy = window_center(geometry, "TARGET")
        events = [f"move {sx} {sy}", "sleep 150", "button 272 1", "sleep 150",
                  f"move {sx + 24} {sy}", "sleep 240", f"move {dx} {dy}", "sleep 450"]
        if case == "leave":
            events.extend([f"move {sx} {sy}", "sleep 250"])
        events.extend(["button 272 0", "sleep 250"])
        sp.run([out / "eis-input"], input="\n".join(events) + "\n", text=True, check=True, timeout=8)
        source.wait(timeout=6)
        receiver = target_log.read_text(errors="replace")
        result = source_log.read_text()
        if case == "legacy":
            return ("CopyAction" in result and "legacy child count=1" in receiver
                    and f"in_client=1 basename={basename}" in receiver and "legacy parent" not in receiver)
        if case == "ole":
            correct_monitor = not above_primary or re.search(r"OLE enter effect=1 x=-?\d+ y=-\d+", receiver)
            return ("CopyAction" in result and "OLE enter effect=1" in receiver
                    and "OLE over" not in receiver and "OLE drop count=1" in receiver
                    and f"basename={basename}" in receiver and "OLE leave" not in receiver
                    and bool(correct_monitor))
        return ("IgnoreAction" in result and "OLE enter effect=1" in receiver
                and receiver.count("OLE leave") == 1 and "OLE drop" not in receiver)
    finally:
        if source and source.poll() is None:
            source.terminate()
            source.wait(timeout=5)
        kill_wine()
        if target:
            target.wait(timeout=8)


def main():
    if not os.environ.get("WAYLAND_DISPLAY", "").startswith("tuxoffice-test-") or not os.environ.get(
        "TUXOFFICE_PREFIX", ""
    ).endswith("/home/prefix"):
        sys.exit("Run this test in an isolated Office session")
    if len(sys.argv) == 3 and sys.argv[1] == "--source":
        return drag_source(Path(sys.argv[2]))
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "--above-primary"):
        sys.exit("Usage: wayland-drag-drop.py OUTDIR [--above-primary]")
    above_primary = len(sys.argv) == 3
    out = Path(sys.argv[1]).resolve()
    out.mkdir(parents=True, exist_ok=True)
    if above_primary:
        sp.run(["kscreen-doctor", "output.Virtual-0.scale.1.25", "output.Virtual-0.position.0,650",
                "output.Virtual-1.scale.1.25", "output.Virtual-1.position.2048,0"],
               env=dict(os.environ, KSCREEN_BACKEND_INPROCESS="1"), check=True, timeout=10)
        positions = {"target": [2350, 20], "source": [1650, 760]}
    else:
        positions = {"target": [520, 250], "source": [85, 310]}
    (out / "position.js").write_text(f"const place = {json.dumps(positions)};\n" + POSITION)
    (out / "drag fixture 100%.txt").write_text("TuxOffice drag test\n")
    flags = sp.check_output(["pkg-config", "--cflags", "--libs", "libei-1.0", "libsystemd"], text=True).split()
    sp.run(["cc", "-O2", "-o", out / "eis-input", ROOT / "tests/eis-input.c", *flags], check=True)
    sp.run(["winegcc", "-b", "x86_64-windows", "-mconsole", "-o", out / "drop-target.exe",
            ROOT / "tests/wayland-drop-target.c", "-luser32", "-lshell32", "-lole32", "-luuid"], check=True)
    cases = [("legacy", "Deliver a file drop to the accepting child"),
             ("ole", "Honor DragEnter and drop without another mouse move"),
             ("leave", "Notify the OLE target when the drag leaves")]
    passed = True
    for case, description in cases:
        result = exercise(out, case, above_primary)
        passed &= result
        print(f"{'PASS' if result else 'FAIL'} {description}", flush=True)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
