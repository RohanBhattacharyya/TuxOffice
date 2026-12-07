#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later
# Usage: isolated-run.py SESSION tests/office-theme-launch.sh APP [ARGS...]
set -euo pipefail

if [[ ${WAYLAND_DISPLAY:-} != tuxoffice-test-* || ${TUXOFFICE_PREFIX:-} != */home/prefix ]]; then
    echo "Run this test in an isolated Office session" >&2
    exit 1
fi
app=${1:?Office app name is required}
shift
case $app in
    onenote) title=OneNote ;;
    powerpoint) title=PowerPoint ;;
    word|excel|outlook|access|publisher|project|visio) title=${app^} ;;
    *) echo "Unknown Office app: $app" >&2; exit 1 ;;
esac

root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
export TUX_THEME_QUERY_LOG="$work/query.log"
cat >"$work/busctl" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$*" >>"$TUX_THEME_QUERY_LOG"
echo "Call failed: Access denied" >&2
exit 1
EOF
chmod +x "$work/busctl"
: >"$TUX_THEME_QUERY_LOG"
cat >"$work/windows.js" <<'EOF'
for (const window of workspace.windowList()) {
    if (!window.desktopWindow && !window.dialog && window.caption && !/^(Opening|Starting)\b/.test(window.caption)) {
        print("TUXWINDOW " + window.caption);
    }
}
EOF

offline() { unshare --user --map-current-user --net -- timeout "$@"; }
cleanup() {
    offline 8s "$root/tuxoffice" kill || true
    rm -rf -- "$work"
}
trap cleanup EXIT
offline 8s "$root/tuxoffice" kill
offline 40s env PATH="$work:$PATH" TUXOFFICE_THEME=system TUXOFFICE_SPLASH=0 \
    "$root/tuxoffice" run "$app" "$@" >"$work/launch.log" 2>&1 &
launch=$!
deadline=$((SECONDS + 30))
while ((SECONDS < deadline)); do
    windows=$(timeout 5s "$root/tests/kwin-run.sh" "$work/windows.js")
    if [[ $windows == *"$title"* ]] && rg -q 'org.freedesktop.appearance color-scheme' "$work/query.log"; then
        echo "PASS $title starts when the appearance portal denies the request"
        printf '%s\n' "$windows"
        if offline 5s "$root/tuxoffice" wine C:/tuxoffice/winctl.exe close "$title" >/dev/null 2>&1; then
            for _ in {1..15}; do
                kill -0 "$launch" 2>/dev/null || break
                sleep .2
            done
        fi
        exit 0
    fi
    if ! kill -0 "$launch" 2>/dev/null; then wait "$launch" || break; fi
done
cat "$work/query.log" "$work/launch.log" >&2
echo "FAIL $title did not start after the appearance portal request" >&2
exit 1
