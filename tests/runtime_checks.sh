#!/usr/bin/env bash
# runtime_checks.sh — checks the Python runtime installer (src/Runtime.cpp)
# against a local web server and fake runtimes, with no network and no real
# Python download.
#
#   bash tests/runtime_checks.sh [path/to/runtime_driver]
#
# Without an argument it builds bin/runtime_driver (make bin/runtime_driver).
# Prints "  ok: ..." / "  FAILED: ..." and ends with "runtime checks: N failure(s)".
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DRIVER="${1:-}"
if [ -z "$DRIVER" ]; then
    make -s -C "$ROOT" bin/runtime_driver >/dev/null || { echo "runtime checks: could not build bin/runtime_driver"; exit 1; }
    DRIVER="$ROOT/bin/runtime_driver"
fi
case "$DRIVER" in /*) ;; *) DRIVER="$PWD/$DRIVER" ;; esac
[ -x "$DRIVER" ] || { echo "runtime checks: no driver at $DRIVER"; exit 1; }

echo "runtime checks"
FAILS=0
ok()   { echo "  ok: $*"; }
bad()  { echo "  FAILED: $*"; FAILS=$((FAILS + 1)); }
check() { local what="$1"; shift; if "$@"; then ok "$what"; else bad "$what"; fi; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/ai-console-runtime.XXXXXX")"
SERVER_PID=""
cleanup() {
    [ -n "$SERVER_PID" ] && { kill "$SERVER_PID"; wait "$SERVER_PID"; } 2>/dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT
SRV="$WORK/srv"
mkdir -p "$SRV"

# ---- fake runtimes ---------------------------------------------------------------
# bin/python3 checks that it is asked what the installer asks (-I -c "import ..."),
# can be told to hang (RUNTIME_TEST_SLEEP) or to fail (the "broken" one).
make_runtime() {   # name, exit code of python3
    local dir="$WORK/rt-$1"
    mkdir -p "$dir/bin" "$dir/lib/python3.12/site-packages/mcp"
    cat > "$dir/bin/python3" <<EOF
#!/bin/sh
[ "\$1" = -I ] && [ "\$2" = -c ] && [ "\$3" = "import mcp, httpx" ] || { echo "unexpected arguments: \$*" >&2; exit 9; }
[ -n "\${RUNTIME_TEST_SLEEP:-}" ] && exec sleep "\$RUNTIME_TEST_SLEEP"
[ $2 = 0 ] || echo "ModuleNotFoundError: No module named 'mcp'" >&2
exit $2
EOF
    chmod +x "$dir/bin/python3"
    echo "$1" > "$dir/lib/python3.12/site-packages/mcp/__init__.py"
    COPYFILE_DISABLE=1 tar -cJf "$SRV/$1.tar.xz" -C "$dir" .
}
make_runtime good 0
make_runtime good2 0
make_runtime broken 1
mkdir -p "$WORK/rt-empty/lib"; echo x > "$WORK/rt-empty/lib/readme"
COPYFILE_DISABLE=1 tar -cJf "$SRV/empty.tar.xz" -C "$WORK/rt-empty" .
# Large enough that the download is still going when the first bytes arrive.
head -c 33554432 /dev/urandom > "$SRV/big.tar.xz"
sha() { shasum -a 256 "$SRV/$1" | cut -d' ' -f1; }

# ---- a web server, with /redirect/<file> answering 302 like GitHub's releases do ----
PORT="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')"
python3 - "$SRV" "$PORT" >"$WORK/server.log" 2>&1 <<'PY' &
import functools, http.server, socketserver, sys
root, port = sys.argv[1], int(sys.argv[2])
class QuickServer(http.server.ThreadingHTTPServer):   # no name lookup when binding: see quick_server.py
    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]
class Handler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/redirect/"):
            self.send_response(302)
            self.send_header("Location", "/" + self.path[len("/redirect/"):])
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        super().do_GET()
QuickServer(("127.0.0.1", port), functools.partial(Handler, directory=root)).serve_forever()
PY
SERVER_PID=$!
for _ in $(seq 50); do
    curl -s -o /dev/null --noproxy '*' "http://127.0.0.1:$PORT/good.tar.xz" && break
    sleep 0.1
done
BASE="http://127.0.0.1:$PORT"

# ---- running the driver ---------------------------------------------------------------
# run <data dir> <file on the server or full URL> <sha256> <driver args...>; output in $OUT, exit code in $RC.
run() {
    local data="$1" file="$2" sum="$3"; shift 3
    local url="$file"; case "$url" in http*) ;; *) url="$BASE/$file" ;; esac
    mkdir -p "$data"
    OUT="$(env -u http_proxy -u HTTP_PROXY -u https_proxy -u HTTPS_PROXY -u all_proxy -u ALL_PROXY \
           QT_QPA_PLATFORM=offscreen AI_CONSOLE_DATA_DIR="$data" \
           AI_CONSOLE_RUNTIME_URL="$url" AI_CONSOLE_RUNTIME_SHA256="$sum" \
           "$DRIVER" "$@" 2>&1)"
    RC=$?
}
has()        { [[ "$OUT" == *"$1"* ]]; }
python_bin() { printf '%s\n' "$OUT" | sed -n 's/^pythonBin //p' | tail -1; }
installed()  { [ "$(python_bin)" = "$1/runtime/bin" ] && [ -x "$1/runtime/bin/python3" ] && [ -f "$1/runtime/.installed" ]; }
no_runtime() { [ -z "$(python_bin)" ] && [ ! -e "$1/runtime" ]; }
no_temp()    { [ -z "$(ls -A "$1" | grep '^\.runtime-')" ]; }
one_finish() { has "finishedCount 1" && has "running 0"; }
show()       { printf '%s\n' "$OUT" | sed 's/^/      | /'; }

# 1. Nothing to download from: a clear error, nothing installed.
D="$WORK/data-none"
OUT="$(env -u AI_CONSOLE_RUNTIME_URL -u AI_CONSOLE_RUNTIME_SHA256 AI_CONSOLE_DATA_DIR="$D" "$DRIVER" info 2>&1)"
if has "downloadable 0" || [ -n "$(sed -n 's/^url //p' <<<"$OUT")" ]; then ok "info reports whether there is a download address"
else bad "info"; show; fi
run "$D" "good.tar.xz" "" install
check "no checksum: refused with a clear error" eval '[ $RC = 1 ] && has "no download address" && no_runtime "$D" && no_temp "$D" && one_finish'
[ $RC = 1 ] || show

# 2. A good download installs.
D="$WORK/data"
run "$D" "good.tar.xz" "$(sha good.tar.xz)" install
check "good download installs; pythonBin() is set" eval '[ $RC = 0 ] && has "finished ok" && installed "$D" && one_finish'
check "good download leaves no temp files" no_temp "$D"
check "status steps reported" eval 'has "status Downloading" && has "status Unpacking" && has "status Checking Python"'
check "progress reported" has "progress "
[ $RC = 0 ] || show

# 2b. 0.2.2: an install knows what it was checked against; a build that expects another one finds it stale.
run "$D" "good.tar.xz" "$(sha good.tar.xz)" info
check "an installed runtime names its checksum and isn't stale for the same build" \
    eval 'has "installedSha256 $(sha good.tar.xz)" && has "stale 0"'
run "$D" "good2.tar.xz" "$(sha good2.tar.xz)" info
check "a build that expects another runtime finds it stale" has "stale 1"
OUT="$(env -u AI_CONSOLE_RUNTIME_URL -u AI_CONSOLE_RUNTIME_SHA256 AI_CONSOLE_DATA_DIR="$D" "$DRIVER" info 2>&1)"
check "a build with nothing to download from never calls it stale" has "stale 0"

# 3. Reinstalling over it (through a redirect) replaces it.
touch "$D/runtime/left-from-before"
run "$D" "redirect/good2.tar.xz" "$(sha good2.tar.xz)" install
check "reinstall over an existing install (via a redirect) works" eval '[ $RC = 0 ] && installed "$D" && [ ! -e "$D/runtime/left-from-before" ] && grep -q good2 "$D/runtime/lib/python3.12/site-packages/mcp/__init__.py"'
check "reinstall leaves no temp files" no_temp "$D"
[ $RC = 0 ] || show

# 4. Wrong checksum: refused, nothing changes.
F="$WORK/data-fresh"
run "$F" "good.tar.xz" "$(sha good2.tar.xz)" install
check "wrong SHA-256 fails with a clear error" eval '[ $RC = 1 ] && has "checksum does not match" && one_finish'
check "wrong SHA-256 leaves no runtime and no temp files" eval 'no_runtime "$F" && no_temp "$F"'
[ $RC = 1 ] || show
run "$D" "good.tar.xz" "$(sha good2.tar.xz)" install
check "wrong SHA-256 keeps the install already there" eval '[ $RC = 1 ] && installed "$D" && grep -q good2 "$D/runtime/lib/python3.12/site-packages/mcp/__init__.py" && no_temp "$D"'

# 5. Not found: a clean failure.
run "$F" "missing.tar.xz" "$(sha good.tar.xz)" install
check "404 fails cleanly" eval '[ $RC = 1 ] && has "404" && no_runtime "$F" && no_temp "$F" && one_finish'
[ $RC = 1 ] || show
run "$D" "missing.tar.xz" "$(sha good.tar.xz)" install
check "404 keeps the install already there" eval '[ $RC = 1 ] && installed "$D" && no_temp "$D"'

# 6. Nobody listening: a clean failure.
DEAD="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')"
run "$F" "http://127.0.0.1:$DEAD/good.tar.xz" "$(sha good.tar.xz)" install
check "connection refused fails cleanly" eval '[ $RC = 1 ] && has "download failed" && no_runtime "$F" && no_temp "$F"'

# 7. A Python that cannot import the packages, and an archive with no Python.
run "$F" "broken.tar.xz" "$(sha broken.tar.xz)" install
check "a Python without the packages is not installed" eval '[ $RC = 1 ] && has "cannot load the packages" && has "ModuleNotFoundError" && no_runtime "$F" && no_temp "$F"'
[ $RC = 1 ] || show
run "$F" "empty.tar.xz" "$(sha empty.tar.xz)" install
check "an archive without bin/python3 is not installed" eval '[ $RC = 1 ] && has "does not contain a Python runtime" && no_runtime "$F" && no_temp "$F"'
printf 'not an archive' > "$SRV/junk.tar.xz"
run "$F" "junk.tar.xz" "$(sha junk.tar.xz)" install
check "an archive tar cannot read fails cleanly" eval '[ $RC = 1 ] && has "Could not unpack" && no_runtime "$F" && no_temp "$F"'

# 8. Cancel during the download, and while the new Python is being checked.
run "$D" "big.tar.xz" "$(sha big.tar.xz)" cancel-on-progress
check "cancel during the download" eval '[ $RC = 1 ] && has "cancelling" && has "finished error Cancelled." && one_finish'
check "cancel during the download leaves no temp files and keeps the install" eval 'no_temp "$D" && installed "$D"'
[ $RC = 1 ] || show
start=$SECONDS
export RUNTIME_TEST_SLEEP=60
run "$F" "good.tar.xz" "$(sha good.tar.xz)" cancel-on-status "Checking Python"
unset RUNTIME_TEST_SLEEP
check "cancel while checking the new Python stops it at once" eval '[ $RC = 1 ] && has "finished error Cancelled." && one_finish && [ $((SECONDS - start)) -lt 20 ]'
check "cancel while checking leaves no runtime and no temp files" eval 'no_runtime "$F" && no_temp "$F"'
[ $RC = 1 ] || show

# 9. Leftovers of an interrupted install are cleared (old ones only).
mkdir -p "$F/.runtime-unpack-OLD1/bin" "$F/.runtime-unpack-NEW1"
touch -t 202001010000 "$F/.runtime-unpack-OLD1"
run "$F" "good.tar.xz" "$(sha good.tar.xz)" install
check "old leftovers removed, recent ones (another install) kept" eval '[ $RC = 0 ] && [ ! -e "$F/.runtime-unpack-OLD1" ] && [ -d "$F/.runtime-unpack-NEW1" ]'
rmdir "$F/.runtime-unpack-NEW1" 2>/dev/null

echo "runtime checks: $FAILS failure(s)"
[ "$FAILS" = 0 ]
