#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Run through isolated-run.py on a compositor that advertises ext-data-control.
set -euo pipefail

if [[ ${WAYLAND_DISPLAY:-} != tuxoffice-test-* || ${TUXOFFICE_PREFIX:-} != */home/prefix ]]; then
    echo "Run this test in an isolated Office session" >&2
    exit 1
fi

root=$(cd "$(dirname "$0")/.." && pwd)
protocol="$root/wine/dlls/winewayland.drv/ext-data-control-v1.xml"
work=$(mktemp -d)
windows_owner=
native_owner=
tux="$root/tuxoffice"

cleanup()
{
    if [[ -n $windows_owner ]]; then kill "$windows_owner" 2>/dev/null || true; fi
    if [[ -n $native_owner ]]; then kill "$native_owner" 2>/dev/null || true; fi
    timeout 8 "$tux" kill || true
    rm -rf -- "$work"
}
trap cleanup EXIT

wayland-scanner client-header "$protocol" "$work/ext-data-control-v1-client-protocol.h"
wayland-scanner private-code "$protocol" "$work/ext-data-control-v1-protocol.c"
cc -O2 -I"$work" "$root/tests/clipboard-wayland.c" "$work/ext-data-control-v1-protocol.c" \
    -o "$work/clipboard-wayland" -lwayland-client
winegcc -b x86_64-windows -mconsole -municode -o "$work/clipboard-win32.exe" \
    "$root/tests/clipboard-win32.c" -luser32

wait_ready()
{
    local signal=$1 log=$2 pid=$3
    for _ in {1..120}; do
        if rg -q "$signal" "$log"; then return; fi
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        sleep .05
    done
    cat "$log" >&2
    return 1
}

export WINEDEBUG=${WINEDEBUG:--all}
timeout 8 "$tux" kill
timeout 12 "$tux" wine cmd /c exit

timeout 20 "$tux" wine "Z:$work/clipboard-win32.exe" TuxOffice-background-copy >"$work/windows.log" 2>&1 &
windows_owner=$!
wait_ready '^Windows clipboard ready' "$work/windows.log" "$windows_owner"
status=1
for _ in {1..12}; do
    if [[ $(timeout 2 "$work/clipboard-wayland") == TuxOffice-background-copy ]]; then
        echo "PASS Win32 clipboard reaches Wayland without focus"
        status=0
        break
    fi
    sleep .05
done
if ((status)); then
    echo "FAIL Win32 clipboard did not reach Wayland without focus" >&2
fi

timeout 15 "$work/clipboard-wayland" TuxOffice-native-copy >"$work/native.log" 2>&1 &
native_owner=$!
wait_ready '^native clipboard ready' "$work/native.log" "$native_owner"
for _ in {1..12}; do
    timeout 5 "$tux" wine "Z:$work/clipboard-win32.exe" >"$work/read.log" 2>&1 || true
    if tr -d '\r' <"$work/read.log" | rg -qx TuxOffice-native-copy; then
        echo "PASS Wayland clipboard reaches unfocused Win32 caller"
        exit "$status"
    fi
    sleep .1
done
echo "FAIL Wayland clipboard did not reach unfocused Win32 caller" >&2
cat "$work/read.log" >&2
exit 1
