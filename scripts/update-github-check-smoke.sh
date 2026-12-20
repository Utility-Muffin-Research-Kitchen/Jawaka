#!/bin/bash
# End-to-end updater smoke against a local GitHub-shaped HTTPS server and fake
# xylem-update script:
#   - both release lists fetched concurrently on one fetcher
#   - LATEST reads manifests five at a time per feed and stops once a batch has
#     a release for this board; ALL reads every one
#   - board missing from the newest release (and across a full first batch)
#   - drafts skipped on both feeds; Leaf prereleases skipped; OS prereleases
#     kept as beta and offered on Beta but not Stable
#   - Beta merges Leaf-beta and Leaf sorted newest first (Leaf-beta older than
#     Leaf, duplicates counted once)
#   - paired Leaf + xylem update; OS feed down with and without a Leaf to offer
#   - picking an older Leaf, downloading both files, arming at the top of a
#     scratch card with receipt and install request file
#   - wrong SHA-256 leaves nothing; second download skips the complete file
#   - stalled transfer fails instead of hanging; async check job scenario
set -euo pipefail

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
JAWAKA_DIR="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
BUILD_DIR="${BUILD:-build/update-github-check-smoke}"
TMP_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/jawaka-update-github.XXXXXX")"
SERVER_PID=""
cleanup() {
    if [ -n "$SERVER_PID" ]; then
        kill "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
    fi
    rm -rf "$TMP_ROOT"
}
trap cleanup EXIT

make_unit() {
    local root="$1"
    local leaf_ver="${2:-1.0.0}"
    local leaf_build="${3:-100}"
    mkdir -p "$root/card/.umrk/mlp1" \
             "$root/card/.system/leaf/platforms/mlp1/launcher"
    cat >"$root/card/.umrk/mlp1/release.json" <<JSON
{
  "schema": 1,
  "product": "leaf",
  "platform": "mlp1",
  "version": "v$leaf_ver",
  "release_id": "v$leaf_ver"
}
JSON
    cat >"$root/card/.system/leaf/platforms/mlp1/launcher/xylem-release" <<EOF
version=$leaf_ver
build=$leaf_build
EOF
}

FAKE_XYLEM="$TMP_ROOT/xylem-update"
cat >"$FAKE_XYLEM" <<'SH'
#!/bin/sh
cat <<'EOF'
slot=a
chain=mainline
version=0.2.1
build=c62822e
state=none
EOF
SH
chmod 755 "$FAKE_XYLEM"

HISTORY_FILE="$TMP_ROOT/xylem-history"
: >"$HISTORY_FILE"

export LEAF_XYLEM_UPDATE="$FAKE_XYLEM"
export LEAF_XYLEM_UPDATE_HISTORY="$HISTORY_FILE"

openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj "/CN=127.0.0.1" \
    -keyout "$TMP_ROOT/key.pem" -out "$TMP_ROOT/cert.pem" >/dev/null 2>&1

cat >"$TMP_ROOT/server.py" <<'PY'
import hashlib
import http.server
import json
import ssl
import sys
import threading
import time

root = sys.argv[1]
log_path = root + "/requests.jsonl"
lock = threading.RLock()
list_in_flight = 0
manifest_in_flight = 0


def payload_for(name):
    return ("payload:" + name + "\n").encode("utf-8") * 128


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def leaf_manifest(spec):
    boards = {}
    if spec.get("other_board"):
        boards["rgdsplus"] = {
            "kind": "leaf_xylem_zip",
            "name": "leaf-rgdsplus-xylem-%s.zip" % spec["tag"],
            "size": 128,
            "installed_size": 256,
            "sha256": "1" * 64,
        }
    else:
        name = spec["file"]
        data = payload_for(name)
        sha = spec.get("override_sha") or sha256_bytes(data)
        entry = {
            "kind": "leaf_xylem_zip",
            "name": name,
            "size": len(data),
            "installed_size": len(data) * 2,
            "sha256": sha,
        }
        boards["mlp1"] = entry
    doc = {
        "schema": 1,
        "product": "leaf",
        "release_id": spec["tag"],
        "version": spec["version"],
        "build": spec["build"],
        "platforms": boards,
    }
    if spec.get("min_xylem"):
        doc["min_xylem_version"] = spec["min_xylem"]
    return doc


def os_manifest(spec):
    name = spec["file"]
    data = payload_for(name)
    msha = sha256_bytes(("manifest:" + spec["tag"]).encode("utf-8"))
    doc = {
        "schema": 1,
        "product": "xylem",
        "version": spec["version"],
        "build": spec["build"],
        "channel": spec.get("channel", "stable"),
        "updates": [
            {
                "board": "mlp1",
                "chain": "mainline",
                "kind": "xylem_update",
                "name": name,
                "size": len(data),
                "sha256": sha256_bytes(data),
                "manifest_sha256": msha,
            }
        ],
    }
    if spec.get("name"):
        doc["name"] = spec["name"]
    if spec.get("min_leaf"):
        doc["min_leaf_version"] = spec["min_leaf"]
    return doc


LEAF_MAIN = [
    {"tag": "v1.6.0-draft", "version": "1.6.0", "build": 160, "draft": True,
     "file": "leaf-mlp1-xylem-v1.6.0-draft.zip"},
    {"tag": "v1.5.1-rc", "version": "1.5.1-rc.1", "build": 151, "prerelease": True,
     "file": "leaf-mlp1-xylem-v1.5.1-rc.zip"},
    {"tag": "v1.5.0", "version": "1.5.0", "build": 150, "other_board": True,
     "file": "leaf-rgdsplus-xylem-v1.5.0.zip"},
    {"tag": "v1.4.1-no-meta", "version": "1.4.1", "build": 141, "no_manifest": True,
     "file": "leaf-mlp1-xylem-v1.4.1.zip"},
    {"tag": "v1.4.0", "version": "1.4.0", "build": 140, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.4.0.zip"},
    {"tag": "v1.3.0", "version": "1.3.0", "build": 130, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.3.0.zip"},
    {"tag": "v1.2.0", "version": "1.2.0", "build": 120, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.2.0.zip"},
    {"tag": "v1.1.0", "version": "1.1.0", "build": 110, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.1.0.zip"},
    {"tag": "v1.0.0", "version": "1.0.0", "build": 100, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.0.0.zip"},
    {"tag": "v0.9.0", "version": "0.9.0", "build": 90, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v0.9.0.zip"},
]

LEAF_BATCH2 = [
    {"tag": "v1.9.%d" % i, "version": "1.9.%d" % i, "build": 190 + i, "other_board": True,
     "file": "leaf-rgdsplus-xylem-v1.9.%d.zip" % i}
    for i in range(5, 0, -1)
] + [
    {"tag": "v1.1.0", "version": "1.1.0", "build": 110, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.1.0.zip"},
]

LEAF_BETA_OLDER = [
    {"tag": "v1.4.0", "version": "1.4.0", "build": 140, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.4.0.zip"},
    {"tag": "v1.2.0-beta.1", "version": "1.2.0-beta.1", "build": 125, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v1.2.0-beta.1.zip"},
]

LEAF_NEEDS_OS = [
    {"tag": "v2.0.0", "version": "2.0.0", "build": 200, "min_xylem": "0.3",
     "file": "leaf-mlp1-xylem-v2.0.0.zip"},
]

LEAF_BAD_HASH = [
    {"tag": "v2.1.0", "version": "2.1.0", "build": 210, "min_xylem": "0.2.0",
     "file": "leaf-mlp1-xylem-v2.1.0.zip", "override_sha": "f" * 64},
]

OS_MAIN = [
    {"tag": "os-0.5-draft", "version": "0.5", "build": "draft5", "draft": True,
     "file": "xylem-mlp1-mainline-0.5.xup"},
    {"tag": "os-0.4-beta1", "version": "0.4", "build": "b0401", "prerelease": True,
     "channel": "beta", "name": "beta 1", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.4-beta1.xup"},
    {"tag": "os-0.3", "version": "0.3", "build": "r0300", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.3.xup"},
    {"tag": "os-0.2.5", "version": "0.2.5", "build": "r0205", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.2.5.xup"},
    {"tag": "os-0.2.4", "version": "0.2.4", "build": "r0204", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.2.4.xup"},
    {"tag": "os-0.2.3", "version": "0.2.3", "build": "r0203", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.2.3.xup"},
    {"tag": "os-0.2.2", "version": "0.2.2", "build": "r0202", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.2.2.xup"},
    {"tag": "os-0.2.1", "version": "0.2.1", "build": "c62822e", "min_leaf": "1.0.0",
     "file": "xylem-mlp1-mainline-0.2.1.xup"},
]

FEEDS = {
    "/leaf/main": ("leaf", LEAF_MAIN),
    "/leaf/batch2": ("leaf", LEAF_BATCH2),
    "/leaf/beta-older": ("leaf", LEAF_BETA_OLDER),
    "/leaf/needs-os": ("leaf", LEAF_NEEDS_OS),
    "/leaf/bad-hash": ("leaf", LEAF_BAD_HASH),
    "/os/main": ("os", OS_MAIN),
}

BY_KEY = {}
for feed_path, (kind, specs) in FEEDS.items():
    slug = feed_path.strip("/").replace("/", "_")
    for s in specs:
        BY_KEY[(slug, s["tag"])] = (kind, s)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def record(self, **fields):
        fields.update(path=self.path, port=self.client_address[1])
        with lock:
            with open(log_path, "a", encoding="utf-8") as fp:
                fp.write(json.dumps(fields) + "\n")

    def send_bytes(self, status, data, content_type="application/octet-stream"):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def send_json(self, status, obj):
        self.send_bytes(status, json.dumps(obj).encode("utf-8"), "application/json")

    def do_GET(self):
        global list_in_flight, manifest_in_flight
        base = "https://127.0.0.1:%d" % self.server.server_address[1]

        if self.path in FEEDS:
            kind, specs = FEEDS[self.path]
            slug = self.path.strip("/").replace("/", "_")
            with lock:
                list_in_flight += 1
                self.record(kind="list", feed=self.path, in_flight=list_in_flight)
            time.sleep(0.15)
            with lock:
                list_in_flight -= 1
            manifest_name = "xylem-update.json" if kind == "os" else "leaf-xylem-update.json"
            items = []
            for s in specs:
                assets = [{
                    "name": s["file"],
                    "browser_download_url": "%s/dl/%s/%s/%s" % (base, slug, s["tag"], s["file"]),
                }]
                if not s.get("no_manifest"):
                    assets.append({
                        "name": manifest_name,
                        "browser_download_url": "%s/dl/%s/%s/%s" % (base, slug, s["tag"], manifest_name),
                    })
                items.append({
                    "tag_name": s["tag"],
                    "draft": s.get("draft", False),
                    "prerelease": s.get("prerelease", False),
                    "published_at": "2026-12-01T00:00:00Z",
                    "html_url": "%s/notes/%s" % (base, s["tag"]),
                    "assets": assets,
                })
            self.send_json(200, items)
        elif self.path.startswith("/dl/"):
            self.record(kind="redirect")
            self.send_response(302)
            self.send_header("Location", "/cdn/" + self.path[len("/dl/"):])
            self.send_header("Content-Length", "0")
            self.end_headers()
        elif self.path.startswith("/cdn/"):
            parts = self.path[len("/cdn/"):].split("/", 2)
            if len(parts) != 3:
                self.send_json(404, {})
                return
            slug, tag, asset = parts
            entry = BY_KEY.get((slug, tag))
            if not entry:
                self.send_json(404, {})
                return
            kind, spec = entry
            if asset in ("leaf-xylem-update.json", "xylem-update.json"):
                with lock:
                    manifest_in_flight += 1
                    self.record(kind="manifest", feed=slug, tag=tag,
                                in_flight=manifest_in_flight)
                time.sleep(0.15)
                with lock:
                    manifest_in_flight -= 1
                doc = os_manifest(spec) if kind == "os" else leaf_manifest(spec)
                self.send_json(200, doc)
            else:
                self.record(kind="file", feed=slug, tag=tag, file=asset)
                self.send_bytes(200, payload_for(asset))
        elif self.path == "/fail":
            self.record(kind="fail")
            self.send_json(500, {"error": "down"})
        elif self.path == "/stall":
            self.record(kind="stall")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", "1000")
            self.end_headers()
            self.wfile.write(b"[")
            self.wfile.flush()
            time.sleep(30)
        else:
            self.send_json(404, {})


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(root + "/cert.pem", root + "/key.pem")
server.socket = context.wrap_socket(server.socket, server_side=True)
with open(root + "/port", "w", encoding="utf-8") as fp:
    fp.write(str(server.server_address[1]))
server.serve_forever()
PY

python3 "$TMP_ROOT/server.py" "$TMP_ROOT" &
SERVER_PID=$!
for _ in $(seq 1 50); do
    [ -s "$TMP_ROOT/port" ] && break
    sleep 0.1
done
PORT="$(cat "$TMP_ROOT/port")"
BASE="https://127.0.0.1:$PORT"

make -C "$JAWAKA_DIR" BUILD="$BUILD_DIR" jawaka-update-smoke >/dev/null
BIN="$JAWAKA_DIR/$BUILD_DIR/bin/jawaka-update-smoke"
export JAWAKA_UPDATE_INSECURE_TLS=1

make_unit "$TMP_ROOT/u1" "1.0.0" "100"
CARD="$TMP_ROOT/u1/card"
STATE_DIR="$CARD/.umrk/mlp1"

# 1. Routine check on Stable: both lists fetched concurrently; LATEST reads 5
#    per feed and stops; drafts and Leaf prerelease skipped; OS beta ignored on
#    Stable; v1.5.0 missing mlp1 skipped.
: >"$TMP_ROOT/requests.jsonl"
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/os/main" >"$TMP_ROOT/latest.out"
python3 - "$TMP_ROOT/latest.out" "$TMP_ROOT/requests.jsonl" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
reqs = [json.loads(line) for line in open(sys.argv[2], encoding="utf-8")]
assert status["state"] == "available", status
assert status["has_update"] is True, status
assert status["candidate"]["what"] == "both", status
assert status["candidate"]["leaf_version"] == "1.4.0", status
assert status["candidate"]["os_version"] == "0.3", status
assert status["candidate"]["os_name"] is None, status
assert status["options_complete"] is False, status
lists = [r for r in reqs if r["kind"] == "list"]
assert {r["feed"] for r in lists} == {"/leaf/main", "/os/main"}, lists
assert max(r["in_flight"] for r in lists) >= 2, "lists were not fetched concurrently"
leaf_manifests = [r["tag"] for r in reqs if r["kind"] == "manifest" and r["feed"] == "leaf_main"]
os_manifests = [r["tag"] for r in reqs if r["kind"] == "manifest" and r["feed"] == "os_main"]
assert sorted(leaf_manifests) == ["v1.1.0", "v1.2.0", "v1.3.0", "v1.4.0", "v1.5.0"], leaf_manifests
assert sorted(os_manifests) == ["os-0.2.3", "os-0.2.4", "os-0.2.5", "os-0.3", "os-0.4-beta1"], os_manifests
assert max(r["in_flight"] for r in reqs if r["kind"] == "manifest") >= 2
PY

# 2. First batch of 5 misses this board: LATEST continues to batch 2.
: >"$TMP_ROOT/requests.jsonl"
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/leaf/batch2" --os-url "$BASE/os/main" >"$TMP_ROOT/batch2.out"
python3 - "$TMP_ROOT/batch2.out" "$TMP_ROOT/requests.jsonl" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
reqs = [json.loads(line) for line in open(sys.argv[2], encoding="utf-8")]
assert status["state"] == "available", status
assert status["candidate"]["leaf_version"] == "1.1.0", status
leaf_manifests = [r["tag"] for r in reqs if r["kind"] == "manifest" and r["feed"] == "leaf_batch2"]
assert len(leaf_manifests) == 6 and "v1.1.0" in leaf_manifests, leaf_manifests
PY

# 3. OS beta offered on Beta channel.
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 --beta \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/os/main" >"$TMP_ROOT/os_beta.out"
python3 - "$TMP_ROOT/os_beta.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "available", status
assert status["candidate"]["what"] == "both", status
assert status["candidate"]["os_version"] == "0.4", status
assert status["candidate"]["os_name"] == "beta 1", status
PY

# 4. Beta with Leaf-beta older than Leaf + dedup across both feeds + ALL.
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 --beta --all \
    --leaf-url "$BASE/leaf/beta-older" --leaf-url "$BASE/leaf/main" \
    --os-url "$BASE/os/main" >"$TMP_ROOT/beta_merge.out"
python3 - "$TMP_ROOT/beta_merge.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "available", status
assert status["options_complete"] is True, status
versions = [o["version"] for o in status["options"]]
assert versions == ["1.4.0", "1.3.0", "1.2.0", "1.2.0-beta.1", "1.1.0", "1.0.0", "0.9.0"], versions
assert status["candidate"]["leaf_version"] == "1.4.0", status
PY

# 5. Pair that needs both: Leaf 2.0.0 requires xylem >= 0.3 while 0.2.1 runs.
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/leaf/needs-os" --os-url "$BASE/os/main" >"$TMP_ROOT/pair.out"
python3 - "$TMP_ROOT/pair.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "available", status
assert status["candidate"]["what"] == "both", status
assert status["candidate"]["leaf_version"] == "2.0.0", status
assert status["candidate"]["os_version"] == "0.3", status
assert status["message"] == "Leaf 2.0.0 and xylem 0.3 are available", status
PY

# 6. OS feed down WITH a Leaf to offer: continues with Leaf alone.
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/fail" >"$TMP_ROOT/os_down_leaf.out"
python3 - "$TMP_ROOT/os_down_leaf.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "available", status
assert status["candidate"]["what"] == "leaf", status
assert status["candidate"]["leaf_version"] == "1.4.0", status
assert status["candidate"]["os_version"] is None, status
PY

# 7. OS feed down WITHOUT a Leaf to offer: fails with the OS feed's error.
if "$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/leaf/needs-os" --os-url "$BASE/fail" >"$TMP_ROOT/os_down_none.out"; then
    echo "OS feed down without a compatible Leaf unexpectedly succeeded" >&2
    exit 1
fi
python3 - "$TMP_ROOT/os_down_none.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "error", status
assert "libcurl download failed" in status["message"], status
PY

# 8. Pick an older Leaf (0.9.0 is index 5 in LEAF_MAIN with --all).
"$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --request "$TMP_ROOT/u1/req" \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/os/main" \
    --all --pick 5 >"$TMP_ROOT/pick_old.out"
python3 - "$TMP_ROOT/pick_old.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "available", status
assert status["candidate"]["what"] == "leaf", status
assert status["candidate"]["leaf_version"] == "0.9.0", status
assert status["candidate"]["relation"] == "older", status
assert status["selected_option"] == 5, status
assert status["message"] == "Leaf 0.9.0 selected", status
PY

# 9. Download both files and arm: both renamed at the top of the card, receipt armed.
make_unit "$TMP_ROOT/u_both" "1.0.0" "100"
CARD_BOTH="$TMP_ROOT/u_both/card"
STATE_BOTH="$CARD_BOTH/.umrk/mlp1"
"$BIN" --state-dir "$STATE_BOTH" --card "$CARD_BOTH" --platform mlp1 \
    --boot-id "boot-both" \
    --leaf-url "$BASE/leaf/needs-os" --os-url "$BASE/os/main" \
    --download --install >"$TMP_ROOT/both_install.out"
python3 - "$TMP_ROOT/both_install.out" "$CARD_BOTH" "$STATE_BOTH" <<'PY'
import json
import os
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
card, state_dir = sys.argv[2], sys.argv[3]
assert status["state"] == "armed", status
assert status["install"]["armed"] is True, status
assert status["last"]["state"] == "armed", status
leaf_path = os.path.join(card, "leaf-mlp1-xylem-v2.0.0.zip")
os_path = os.path.join(card, "xylem-mlp1-mainline-0.3.xup")
assert os.path.isfile(leaf_path) and os.path.getsize(leaf_path) > 0, leaf_path
assert os.path.isfile(os_path) and os.path.getsize(os_path) > 0, os_path
receipt = json.load(open(os.path.join(state_dir, "update", "install-result.json"), encoding="utf-8"))
assert receipt["state"] == "armed", receipt
PY

# 10. Download and arm an older Leaf: request file written alongside receipt.
make_unit "$TMP_ROOT/u_old" "1.0.0" "100"
CARD_OLD="$TMP_ROOT/u_old/card"
STATE_OLD="$CARD_OLD/.umrk/mlp1"
REQ_OLD="$TMP_ROOT/u_old/install-request"
"$BIN" --state-dir "$STATE_OLD" --card "$CARD_OLD" --platform mlp1 \
    --request "$REQ_OLD" --boot-id "boot-old" \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/os/main" \
    --all --pick 5 --download --install >"$TMP_ROOT/old_install.out"
python3 - "$TMP_ROOT/old_install.out" "$CARD_OLD" "$STATE_OLD" "$REQ_OLD" <<'PY'
import json
import os
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
card, state_dir, req_path = sys.argv[2], sys.argv[3], sys.argv[4]
assert status["state"] == "armed", status
assert os.path.isfile(os.path.join(card, "leaf-mlp1-xylem-v0.9.0.zip"))
receipt = json.load(open(os.path.join(state_dir, "update", "install-result.json"), encoding="utf-8"))
assert receipt["state"] == "armed", receipt
assert os.path.isfile(req_path), "expected request file for older Leaf"
assert "leaf-mlp1-xylem-v0.9.0.zip" in open(req_path, encoding="utf-8").read()
PY

# 11. Wrong hash fails and leaves nothing in downloads.
make_unit "$TMP_ROOT/u_bad" "1.0.0" "100"
CARD_BAD="$TMP_ROOT/u_bad/card"
STATE_BAD="$CARD_BAD/.umrk/mlp1"
if "$BIN" --state-dir "$STATE_BAD" --card "$CARD_BAD" --platform mlp1 \
    --leaf-url "$BASE/leaf/bad-hash" --os-url "$BASE/fail" \
    --download >"$TMP_ROOT/bad_hash.out"; then
    echo "wrong hash unexpectedly succeeded" >&2
    exit 1
fi
python3 - "$TMP_ROOT/bad_hash.out" "$STATE_BAD" <<'PY'
import json
import os
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
dl_dir = os.path.join(sys.argv[2], "update", "downloads")
assert status["state"] == "error", status
assert status["message"] == "Downloaded update SHA-256 does not match metadata", status
assert os.listdir(dl_dir) == [], os.listdir(dl_dir)
PY

# 12. Second download skips a file that is already complete in downloads.
make_unit "$TMP_ROOT/u_skip" "1.0.0" "100"
CARD_SKIP="$TMP_ROOT/u_skip/card"
STATE_SKIP="$CARD_SKIP/.umrk/mlp1"
"$BIN" --state-dir "$STATE_SKIP" --card "$CARD_SKIP" --platform mlp1 \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/fail" \
    --download >"$TMP_ROOT/skip_first.out"
: >"$TMP_ROOT/requests.jsonl"
"$BIN" --state-dir "$STATE_SKIP" --card "$CARD_SKIP" --platform mlp1 \
    --leaf-url "$BASE/leaf/main" --os-url "$BASE/os/main" \
    --download >"$TMP_ROOT/skip_second.out"
python3 - "$TMP_ROOT/skip_second.out" "$TMP_ROOT/requests.jsonl" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
reqs = [json.loads(line) for line in open(sys.argv[2], encoding="utf-8")]
assert status["state"] == "downloaded", status
assert status["download"]["done"] is True, status
files = [r["file"] for r in reqs if r["kind"] == "file"]
assert files == ["xylem-mlp1-mainline-0.3.xup"], files
PY

# 13. The daemon's async job: a list load asked for mid-check queues behind it,
#     and a reload keeps the chosen release and its download.
JAWAKA_UPDATE_RELEASES_URL="$BASE/leaf/main" \
JAWAKA_UPDATE_OS_RELEASES_URL="$BASE/os/main" \
    "$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --request "$TMP_ROOT/u1/req" --job-scenario >"$TMP_ROOT/job.out"
python3 - "$TMP_ROOT/job.out" <<'PY'
import json
import sys
out = json.load(open(sys.argv[1], encoding="utf-8"))
assert out["state_while_checking"] == "checking", out
assert out["loading_after_queue"] is True, out
first = out["after_queue"]
assert first["state"] == "available", first
assert first["candidate"]["leaf_version"] == "1.4.0", first
assert len(first["options"]) == 6 and first["options_complete"] is True, first
assert first["selected_option"] == 0 and first["options_loading"] is False, first
assert out["state_while_loading"] == "available", out
again = out["after_reload"]
assert again["candidate"]["leaf_version"] == "0.9.0", again
assert again["download"]["done"] is True, again
assert again["selected_option"] == out["picked"] == 5, again
assert again["options_complete"] is True and again["options_loading"] is False, again
assert out["complete_while_rechecking"] is False, out
assert out["loading_after_second_queue"] is True, out
last = out["after_recheck"]
assert last["candidate"]["leaf_version"] == "1.4.0", last
assert len(last["options"]) == 6 and last["options_complete"] is True, last
assert last["options_loading"] is False, last
PY

# 14. A response that stops arriving fails once the stall window passes.
export JAWAKA_UPDATE_STALL_SECONDS=2
started=$(date +%s)
if "$BIN" --state-dir "$STATE_DIR" --card "$CARD" --platform mlp1 \
    --leaf-url "$BASE/stall" --os-url "$BASE/os/main" >"$TMP_ROOT/stall.out"; then
    echo "stalled release list unexpectedly succeeded" >&2
    exit 1
fi
elapsed=$(( $(date +%s) - started ))
if [ "$elapsed" -gt 10 ]; then
    echo "stalled transfer took ${elapsed}s to fail" >&2
    exit 1
fi
python3 - "$TMP_ROOT/stall.out" <<'PY'
import json
import sys
status = json.load(open(sys.argv[1], encoding="utf-8"))
assert status["state"] == "error", status
assert "libcurl download failed" in status["message"], status
PY

echo "update-github-check-smoke: ok"
