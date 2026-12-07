#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Run through isolated-run.py after tests/functional/run.py has tested Outlook.
set -euo pipefail

if [[ ${WAYLAND_DISPLAY:-} != tuxoffice-test-* || ${TUXOFFICE_PREFIX:-} != */home/prefix ]]; then
    echo "Run this test in an isolated Office session" >&2
    exit 1
fi

root=$(cd "$(dirname "$0")/.." && pwd)
fixture="$TUXOFFICE_PREFIX/drive_c/tuxoffice/functional/outlook-mail.msg"
if [[ ! -s $fixture ]]; then
    echo "Run the Outlook functional test to create the saved message" >&2
    exit 1
fi

work=$(mktemp -d)
tux="$root/tuxoffice"
export XDG_DATA_HOME="$work/data" XDG_CONFIG_HOME="$work/config"
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME"
message="$work/Saved message café 100%.MSG"
cp "$fixture" "$message"
mime=application/vnd.ms-outlook
entry="$XDG_DATA_HOME/applications/tuxoffice-outlook.desktop"

offline()
{
    unshare --user --map-current-user --net -- timeout "$@"
}

cleanup()
{
    offline 8s "$tux" kill || true
    rm -rf -- "$work"
}
trap cleanup EXIT

wait_for_message()
{
    local deadline=$((SECONDS + 25))
    while ((SECONDS < deadline)); do
        offline 8s "$tux" wine C:/tuxoffice/winctl.exe text OUTLOOK.EXE >"$work/windows.log" 2>&1 || true
        if rg -q 'class=rctrl_renwnd32 title=Bulk message 7' "$work/windows.log"; then return; fi
        if rg -q "Safe mode could help you troubleshoot" "$work/windows.log"; then
            offline 8s "$tux" wine C:/tuxoffice/winctl.exe button No >/dev/null
        fi
        if rg -q 'The command line argument is not valid|Cannot open file' "$work/windows.log"; then break; fi
        sleep .25
    done
    cat "$work/windows.log" >&2
    return 1
}

offline 8s "$tux" kill
offline 12s "$tux" wine reg add 'HKCU\Software\Microsoft\Office\16.0\Outlook' /v DefaultProfile /d TuxTest /f
original_type=$(xdg-mime query filetype "$message")
offline 45s "$tux" integrate
offline 12s "$tux" set-default
test "$(xdg-mime query filetype "$message")" = "$mime"
test "$(xdg-mime query default "$mime")" = tuxoffice-outlook.desktop
rg -q ' run outlook %f$' "$entry"

offline 10s gio launch "$entry" "$message"
wait_for_message
echo "PASS Outlook desktop entry opens a saved message"
offline 8s "$tux" wine C:/tuxoffice/winctl.exe close 'Bulk message 7' >/dev/null
offline 8s "$tux" kill

uri=$(python3 -c 'from pathlib import Path; import sys; print(Path(sys.argv[1]).as_uri())' "$message")
offline 35s "$tux" run outlook "$uri" >"$work/launcher.log" 2>&1 &
launch=$!
wait_for_message || { cat "$work/launcher.log" >&2; exit 1; }
echo "PASS Outlook launcher opens a saved message from a file URI"
offline 8s "$tux" wine C:/tuxoffice/winctl.exe close 'Bulk message 7' >/dev/null
offline 8s "$tux" kill
wait "$launch" || true

offline 12s "$tux" unintegrate
test ! -f "$XDG_DATA_HOME/mime/packages/tuxoffice-outlook.xml"
test "$(xdg-mime query filetype "$message")" = "$original_type"
echo "PASS Removing desktop integration refreshes the MIME database"
