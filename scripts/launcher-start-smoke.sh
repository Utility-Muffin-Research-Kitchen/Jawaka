#!/usr/bin/env bash
# jawakad and a compositor that is gone: no launcher is started until something
# accepts on the display's socket, one that keeps failing is started less and
# less often, and a normal start waits for nothing. A real jawakad, with a
# script for the launcher and a listener for the compositor.
#   launcher-start-smoke.sh JAWAKAD    one built with JW_OSD_WAYLAND
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DAEMON="${1:?a jawakad built with JW_OSD_WAYLAND}"
. "$ROOT_DIR/scripts/lib/smoke-daemon.sh"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/jw-launcher-start.XXXXXX")"
BIN="$TMP_DIR/bin"
PRIMARY="$TMP_DIR/primary"
RUNTIME="$TMP_DIR/runtime"
USERDATA="$PRIMARY/.userdata/mac"
LOG="$TMP_DIR/jawakad.log"
STARTS="$TMP_DIR/starts"
DISPLAY_PID=

cleanup() {
    status=$?
    set +e
    smoke_daemon_stop
    [ -n "$DISPLAY_PID" ] && kill -KILL "$DISPLAY_PID" 2>/dev/null
    [ -f "$TMP_DIR/launcher.pid" ] && kill -KILL "$(cat "$TMP_DIR/launcher.pid")" 2>/dev/null
    if [ "$status" -ne 0 ] && [ -f "$LOG" ]; then tail -40 "$LOG" >&2; fi
    rm -rf "$TMP_DIR"
    exit "$status"
}
trap cleanup EXIT

fail() { echo "FAIL launcher-start-smoke: $1" >&2; exit 1; }
starts() { wc -l <"$STARTS" | tr -d ' '; }
# wait_starts N TENTHS: until the launcher was started N times
wait_starts() {
    for _ in $(seq 1 "$2"); do
        [ "$(starts)" -ge "$1" ] && return 0
        sleep 0.1
    done
    return 1
}
display_up() {
    python3 - "$RUNTIME/wayland-9" <<'PY' &
import os, socket, sys
path = sys.argv[1]
if os.path.exists(path):
    os.unlink(path)
s = socket.socket(socket.AF_UNIX)
s.bind(path)
s.listen(8)
while True:
    s.accept()[0].close()
PY
    DISPLAY_PID=$!
    disown   # its end is no news for the shell
}
# As a crash leaves it: nobody listens, and the socket's file is still there.
display_crash() {
    kill -KILL "$DISPLAY_PID"
    while smoke_daemon_alive "$DISPLAY_PID"; do sleep 0.05; done
    DISPLAY_PID=
    [ -S "$RUNTIME/wayland-9" ] || fail "the stand-in compositor left no socket"
}
end_launcher() { kill -"$1" "$(cat "$TMP_DIR/launcher.pid")"; }

mkdir -p "$BIN" "$RUNTIME" "$TMP_DIR/state" "$USERDATA/logs" "$PRIMARY/Apps"
cp "$DAEMON" "$BIN/jawakad"
cat >"$BIN/jawaka-launcher" <<'SCRIPT'
#!/bin/sh
echo "$$" >"$SMOKE_DIR/launcher.pid"
echo start >>"$SMOKE_DIR/starts"
[ ! -e "$SMOKE_DIR/fails" ] || exit 1
trap 'exit 0' TERM
while :; do sleep 0.1; done
SCRIPT
chmod 755 "$BIN/jawaka-launcher"
: >"$STARTS"

smoke_daemon_start "$TMP_DIR" "$LOG" \
    PLATFORM=mac SDCARD_PATH="$PRIMARY" APPS_PATH="$PRIMARY/Apps" \
    USERDATA_PATH="$USERDATA" LOGS_PATH="$USERDATA/logs" UMRK_RUNTIME_PATH="$RUNTIME" \
    UMRK_DAEMON_SOCKET="$RUNTIME/jawakad.sock" UMRK_INTERNAL_DATA_PATH="$TMP_DIR/state" \
    JAWAKA_SDCARD_ROOT="$PRIMARY" SMOKE_DIR="$TMP_DIR" \
    XDG_RUNTIME_DIR="$RUNTIME" WAYLAND_DISPLAY=wayland-9 \
    "$BIN/jawakad"

# No compositor at the start
for _ in $(seq 1 100); do [ -S "$RUNTIME/jawakad.sock" ] && break; sleep 0.1; done
sleep 2
smoke_daemon_alive "$DAEMON_PID" || fail "jawakad ended without a compositor"
[ "$(starts)" -eq 0 ] || fail "$(starts) launchers started without a compositor"
grep -q "launcher: no compositor to start it on" "$LOG" || fail "the wait isn't in the log"
display_up
wait_starts 1 10 || fail "no launcher 1 s after the compositor came"

# The compositor crashes, and the launcher ends with it
display_crash
end_launcher KILL
sleep 2
[ "$(starts)" -eq 1 ] || fail "$(($(starts) - 1)) launchers started after the crash"
display_up
wait_starts 2 10 || fail "no launcher 1 s after the compositor came back"

# An end as it should be, with the compositor there
end_launcher TERM
wait_starts 3 5 || fail "no launcher 0.5 s after one that ended by itself"

# One that fails at once although the compositor is there: 0.25, 0.5, 1, 2, ...
sleep 5
touch "$TMP_DIR/fails"
end_launcher TERM
sleep 5
n=$(($(starts) - 3))
[ "$n" -ge 3 ] && [ "$n" -le 6 ] || fail "$n starts in 5 s of a launcher that fails"
rm "$TMP_DIR/fails"
wait_starts $((n + 4)) 60 || fail "the launcher wasn't tried again"

smoke_daemon_stop || fail "jawakad didn't stop"
echo "PASS launcher-start-smoke"
