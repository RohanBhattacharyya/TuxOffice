#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Check that Office can move between outputs after closing the File tab.

Usage: isolated-run.py SESSION python3 tests/office-file-tab-display.py DOCUMENT...
Use English Project (.mpp) or Visio (.vsdx) test documents and two KWin
outputs, with Virtual-1 to the right of Virtual-0 at a different scale.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time

from office_windows import classes, prefix_pids


root = Path(__file__).resolve().parent.parent
tux = root / "tuxoffice"
winctl = [tux, "wine", "C:/tuxoffice/winctl.exe"]


def inspect_window(app, title, action=""):
    with tempfile.NamedTemporaryFile(mode="w", suffix=".js") as script:
        script.write(f'''
const pids = {json.dumps(prefix_pids(app))};
const w = workspace.windowList().find(w => w.normalWindow && pids.includes(w.pid)
                                     && w.caption.includes({json.dumps(title)}));
if (w) {{
    {action}
    const r = w.frameGeometry;
    const output = w.output.geometry;
    print('TUXOUTPUT', w.output.name, r.x, r.y,
          Math.abs(r.width - output.width) < 2 && Math.abs(r.height - output.height) < 2);
}}
''')
        script.flush()
        return sp.check_output([root / "tests/kwin-run.sh", script.name], text=True, timeout=8).split()


def wait_for_output(app, title, output, maximized=False):
    deadline = time.monotonic() + 6
    while time.monotonic() < deadline:
        state = inspect_window(app, title)
        if state[:2] == ["TUXOUTPUT", output] and state[-1] == str(maximized).lower():
            return state
    raise AssertionError(f"{app} did not reach {output}")


def check_document(source, work, input_tool):
    app = {".mpp": "project", ".vsdx": "visio"}[source.suffix.lower()]
    document = work / f"TuxOffice display test {app}{source.suffix}"
    shutil.copyfile(source, document)
    title = document.stem
    sp.run([tux, "kill"], check=True, timeout=10)
    with (work / f"{app}.log").open("w") as log:
        process = sp.Popen([tux, "run", app, document], stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 20
            while not inspect_window(app, title):
                assert process.poll() is None and time.monotonic() < deadline, f"{app} did not open the document"

            inspect_window(app, title, '''
w.setMaximize(false, false);
const target = workspace.screens.find(o => o.name === "Virtual-1");
w.frameGeometry = {x: target.geometry.x + 80, y: target.geometry.y + 80, width: 1180, height: 740};
workspace.raiseWindow(w);
workspace.activeWindow = w;
''')
            wait_for_output(app, title, "Virtual-1")
            inspect_window(app, title, "w.setMaximize(true, true);")
            _, _, x, y, _ = wait_for_output(app, title, "Virtual-1", maximized=True)
            commands = f"move {float(x) + 31} {float(y) + 65}\nsleep 200\nbutton 272 1\nsleep 70\nbutton 272 0\nsleep 390\n"
            sp.run([input_tool], input=commands, text=True, check=True, timeout=8)
            controls = sp.check_output([*winctl, "acc", classes[app], "5"], text=True, timeout=12)
            assert "File = NAVBAR" in controls and "Save As" in controls, f"{app} did not open the File tab"
            sp.run([input_tool], input="key 1 1\nkey 1 0\nsleep 500\n", text=True, check=True, timeout=8)

            inspect_window(app, title, 'workspace.sendClientToScreen(w, workspace.screens.find(o => o.name === "Virtual-0"));')
            wait_for_output(app, title, "Virtual-0", maximized=True)
            controls = sp.check_output([*winctl, "acc", classes[app], "5"], text=True, timeout=12)
            assert "File = NAVBAR" not in controls, f"{app} did not close the File tab"
            print(f"PASS {app} moved back to the primary display after closing File", flush=True)
        finally:
            sp.run([tux, "kill"], check=True, timeout=10)
            process.wait(timeout=8)


if __name__ == "__main__":
    prefix = Path(os.environ.get("TUXOFFICE_PREFIX", "")).resolve()
    if not str(prefix).endswith("/home/prefix") or not os.environ.get("WAYLAND_DISPLAY", "").startswith("tuxoffice-test-"):
        sys.exit("Use an isolated prefix and display")
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory(prefix="tuxoffice-display-") as tmp:
        work = Path(tmp)
        input_tool = work / "eis-input"
        flags = sp.check_output(["pkg-config", "--cflags", "--libs", "libei-1.0", "libsystemd"], text=True).split()
        sp.run(["cc", "-O2", "-o", input_tool, root / "tests/eis-input.c", *flags], check=True)
        for path in sys.argv[1:]:
            check_document(Path(path).resolve(), work, input_tool)
