#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Select files in the real KDE picker and verify 32/64-bit dialog results.

Usage: isolated-run.py SESSION python3 tests/native-dialog-results.py OUTDIR
Requires the two file-dialog-probe executables, KWin and libei. Checks multiple
selection, paths with spaces, starting folders, and automatic extensions when
saving to new and existing destinations.
"""
import getpass
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

root = Path(__file__).resolve().parent.parent
prefix = Path(os.environ.get("TUXOFFICE_PREFIX", ""))
assert str(prefix).endswith("/home/prefix"), "Use an isolated prefix"
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
drive = prefix.resolve() / "drive_c"
work = drive / "tuxoffice/native-dialog-results"
work.mkdir(parents=True, exist_ok=True)
profile_documents = drive / "users" / getpass.getuser() / "Documents"
assert profile_documents.is_dir() and profile_documents.resolve().is_relative_to(drive)
nested_documents = profile_documents / "TuxOffice picker fixtures"
nested_documents.mkdir(exist_ok=True)
desktop_documents = work / "Desktop documents"
desktop_documents.mkdir(exist_ok=True)
config = out / "picker-config"
config.mkdir(exist_ok=True)
(config / "user-dirs.dirs").write_text(f'XDG_DOCUMENTS_DIR="{desktop_documents}"\n')
inputs = [work / "first document.docx", work / "second document.docx"]
for path in inputs:
    path.write_text("native chooser fixture\n")
eis = out / "eis-input"
flags = sp.check_output(["pkg-config", "--cflags", "--libs", "libei-1.0", "libsystemd"], text=True).split()
sp.run(["cc", "-O2", "-o", str(eis), str(root / "tests/eis-input.c"), *flags], check=True)
results = []


def windows_path(path):
    return "C:\\" + "\\".join(path.relative_to(drive).parts)


def windows():
    with tempfile.NamedTemporaryFile(mode="w", suffix=".js") as script:
        script.write("for(const w of workspace.windowList()) if(w.resourceClass==="
                     "'org.freedesktop.impl.portal.desktop.kde') "
                     "print('TUXPICKER',String(w.internalId),w===workspace.activeWindow);")
        script.flush()
        return sp.check_output([str(root / "tests/kwin-run.sh"), script.name], text=True, timeout=15)


def wait_for_picker(process):
    deadline = time.monotonic() + 45
    while "true" not in windows():
        assert process.poll() is None, "Probe exited before native picker appeared"
        assert time.monotonic() < deadline, "Native picker did not activate"
        time.sleep(.2)


def submit_name(name):
    commands = sp.check_output([sys.executable, str(root / "tests/eis-type.py"), "{ctrl+a}", name, "{enter}"])
    sp.run([str(eis)], input=commands, check=True, timeout=20, stdout=sp.DEVNULL)


def decline_overwrite(process, probe):
    wine = [str(root / "tuxoffice"), "wine", "C:/tuxoffice/winctl.exe"]
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        assert process.poll() is None, "Save returned an existing file without confirming replacement"
        with tempfile.TemporaryFile(mode="w+") as log:
            sp.run([*wine, "text", probe], stdout=log, stderr=log, timeout=8, check=True)
            log.seek(0)
            if "Do you want to replace it?" in log.read():
                sp.run([*wine, "button", "No"], timeout=8, check=True)
                return
        time.sleep(.2)
    raise AssertionError("Save did not show the overwrite prompt")


try:
    sp.run([str(root / "tuxoffice"), "kill"], check=True)
    for architecture in ("64", "32"):
        probe = "file-dialog-probe32.exe" if architecture == "32" else "file-dialog-probe.exe"
        for mode in ("open", "save", "save-in-subfolder", "save-default-extension"):
            args = [mode]
            overwrite = mode == "save-default-extension"
            existing = profile_documents / f"TuxOffice existing document {architecture}.docx"
            sentinel = "Existing document contents\n"
            if mode == "open":
                text = " ".join(f'"{path}"' for path in inputs)
                expected = [windows_path(path) for path in inputs]
            else:
                directory = desktop_documents
                if mode == "save-in-subfolder":
                    directory = nested_documents
                    args = ["save", "probe", windows_path(directory)]
                elif overwrite:
                    directory = profile_documents
                    existing.write_text(sentinel)
                text = f"TuxOffice new document {architecture}"
                destination = directory / f"{text}.docx"
                destination.unlink(missing_ok=True)
                expected = [windows_path(destination)]
            with (out / f"{architecture}-{mode}.log").open("w+") as log:
                process = sp.Popen([str(root / "tuxoffice"), "wine", "C:/tuxoffice/" + probe, *args],
                                   stdout=log, stderr=log, env=dict(os.environ,
                                   XDG_CONFIG_HOME=str(config),
                                   WINEDEBUG=os.environ.get("DIALOG_RESULTS_WINEDEBUG", "-all")))
                try:
                    wait_for_picker(process)
                    if overwrite:
                        submit_name(str(existing.with_suffix("")))
                        decline_overwrite(process, probe)
                        wait_for_picker(process)
                        assert existing.read_text() == sentinel
                    submit_name(text)
                    process.wait(timeout=20)
                    log.seek(0)
                    output = log.read()
                    actual = [line.removeprefix("result ") for line in output.splitlines() if line.startswith("result ")]
                    expected_type = "type 3" if overwrite else "type 1"
                    assert process.returncode == 0 and sorted(actual) == sorted(expected) and expected_type in output, output
                    results.append({"architecture": architecture, "mode": mode, "paths": actual, "passed": True})
                    print(json.dumps(results[-1]), flush=True)
                    deadline = time.monotonic() + 10
                    while windows():
                        assert time.monotonic() < deadline, "Previous picker did not close"
                        time.sleep(.1)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait()
finally:
    sp.run([str(root / "tuxoffice"), "kill"], check=False)
    (out / "summary.json").write_text(json.dumps(results, indent=2) + "\n")
