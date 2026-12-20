#!/usr/bin/env bash
# A real jawakad started on a library from before Leaf 1.0: it must come up every
# time, with the old file set aside whole or left alone, never upgraded or lost.
# A daemon that exits here is started again by its session, forever.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT_DIR/scripts/lib/smoke-daemon.sh"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/jw-old-library.XXXXXX")"
LOG="$TMP_DIR/jawakad.log"

cleanup() {
    status=$?
    set +e
    smoke_daemon_stop || status=1
    if [ "$status" -ne 0 ] && [ -f "$LOG" ]; then
        cat "$LOG" >&2
    fi
    chmod -R u+w "$TMP_DIR" 2>/dev/null
    rm -rf "$TMP_DIR"
    exit "$status"
}
trap cleanup EXIT

fail() { echo "FAIL old library: $*" >&2; exit 1; }
same() { cmp -s "$TMP_DIR/old.db" "$1" || fail "$1 is not the old library any more"; }
version() { python3 -c 'import sqlite3, sys; print(sqlite3.connect(sys.argv[1]).execute("PRAGMA user_version").fetchone()[0])' "$1"; }

make -C "$ROOT_DIR" jawakad mockgen >/dev/null
cp -R "$ROOT_DIR/mock-sdcard" "$TMP_DIR/primary"
python3 - "$TMP_DIR/old.db" <<'PY'
import sqlite3
import sys

db = sqlite3.connect(sys.argv[1])
db.executescript("""
CREATE TABLE games (id INTEGER PRIMARY KEY, system TEXT NOT NULL, name TEXT NOT NULL,
                    rom_path TEXT NOT NULL UNIQUE, image_path TEXT);
INSERT INTO games(system, name, rom_path) VALUES ('FC', 'Kept', 'Roms/FC/Kept.nes');
PRAGMA user_version = 5;
""")
db.close()
PY

# start NAME: jawakad with $TMP_DIR/NAME as its control state, up to its socket
start() {
    STATE="$TMP_DIR/$1"
    local runtime="$TMP_DIR/run-$1"
    mkdir -p "$runtime" "$TMP_DIR/platform/defaults"
    : >"$LOG"
    smoke_daemon_start "$ROOT_DIR" "$LOG" \
        UMRK_RUNTIME_PATH="$runtime" \
        UMRK_DAEMON_SOCKET="$runtime/jawakad.sock" \
        UMRK_INTERNAL_DATA_PATH="$STATE" \
        UMRK_PLATFORM_PATH="$TMP_DIR/platform" \
        JAWAKA_SDCARD_ROOT="$TMP_DIR/primary" \
        SDCARD_PATHS="$TMP_DIR/primary" \
        build/bin/jawakad --daemon-only
    for _ in $(seq 1 500); do
        [ -S "$runtime/jawakad.sock" ] && return 0
        smoke_daemon_alive "$DAEMON_PID" || fail "jawakad exited ($1)"
        sleep 0.02
    done
    fail "jawakad's socket did not appear ($1)"
}

# Set aside whole, and a fresh library in its place
mkdir "$TMP_DIR/aside"
cp "$TMP_DIR/old.db" "$TMP_DIR/aside/library.db"
start aside
same "$STATE/library.db.pre-1.0"
[ "$(version "$STATE/library.db")" = 6 ] || fail "no fresh library"
grep -q 'old library database moved to' "$LOG" || fail "the move isn't in the log"
smoke_daemon_stop

# The next start finds nothing to do
start aside
[ ! -e "$STATE/library.db.pre-1.0.2" ] || fail "a fresh library was set aside"
same "$STATE/library.db.pre-1.0"
smoke_daemon_stop

# No name left: up all the same, and the old file stays where it is
mkdir "$TMP_DIR/full"
cp "$TMP_DIR/old.db" "$TMP_DIR/full/library.db"
: >"$TMP_DIR/full/library.db.pre-1.0"
for n in $(seq 2 99); do : >"$TMP_DIR/full/library.db.pre-1.0.$n"; done
start full
same "$STATE/library.db"
grep -q 'could not be moved aside' "$LOG" || fail "the failed move isn't in the log"
smoke_daemon_stop

# A folder that can't be written: the same. Root ignores file modes.
if [ "$(id -u)" -ne 0 ]; then
    mkdir "$TMP_DIR/locked"
    cp "$TMP_DIR/old.db" "$TMP_DIR/locked/library.db"
    chmod 555 "$TMP_DIR/locked"
    start locked
    same "$STATE/library.db"
    grep -q 'could not be moved aside' "$LOG" || fail "the failed move isn't in the log"
    smoke_daemon_stop
fi

echo "PASS old library: set aside once, and jawakad starts when it can't be"
