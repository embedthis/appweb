#!/usr/bin/env bash
#
#   lib.sh - Helpers for the startup tests that check a configuration is refused, or served, per build
#
#   PORT    Free loopback port, set by each test before sourcing this file
#
#   Each test states the build it needs. A test that cannot tell which build it has skips rather than failing.
#
set -u
TESTDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "${TESTDIR}/utils/testenv.sh"

rc=0
fail() { echo "FAIL: $*" ; rc=1 ; }
skip() { echo "SKIP: $*" ; exit 0 ; }

BIN="${TESTDIR}/../build/bin"
[ -x "$(tmAppweb "$BIN")" ] || skip "appweb is not built at $BIN"
#   The configurations use POSIX paths and the helpers signal the server directly
[ "${TESTME_OS:-}" = "windows" ] && skip "startup configuration tests run on POSIX"

WORK=$(mktemp -d "${TMPDIR:-/tmp}/feature.XXXXXX")
PID=""
STATUS=""
trap 'stop; rm -rf "$WORK"' EXIT
mkdir -p "$WORK/web/admin" "$WORK/cgi-bin"
echo public > "$WORK/web/index.html"
echo secret > "$WORK/web/admin/s.html"
printf 'text/html html\ntext/plain txt\n' > "$WORK/mime.types"

listening() {
    (exec 3<>"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null
}

#   start CONFIGFILE -> sets STATUS to "running", "refused" or "crashed:N"; leaves PID set when running
start() {
    local conf=$1 i code
    for i in $(seq 1 50); do listening || break; sleep 0.1; done
    (cd "$WORK" && DYLD_LIBRARY_PATH="$BIN" LD_LIBRARY_PATH="$BIN" exec "$BIN/appweb" --config "$conf" \
        --log "$WORK/run.log:2" > "$WORK/run.out" 2>&1) &
    PID=$!
    STATUS=refused
    for i in $(seq 1 50); do
        sleep 0.1
        if listening ; then STATUS=running ; return ; fi
        if ! kill -0 "$PID" 2>/dev/null ; then
            wait "$PID" ; code=$?
            [ $code -gt 128 ] && [ $code -lt 160 ] && STATUS="crashed:$code"
            PID=""
            return
        fi
    done
}

stop() {
    if [ -n "${PID:-}" ] ; then
        kill "$PID" 2>/dev/null
        wait "$PID" 2>/dev/null
    fi
    PID=""
    STATUS=""
}

#   has_feature NAME -> 0 if the build defines the <if NAME> configuration key
has_feature() {
    local name=$1 r=1
    printf '<if %s>\nListen 127.0.0.1:%s\n</if>\nDocuments web\nAddHandler fileHandler\n' "$name" "$PORT" \
        > "$WORK/probe.conf"
    start probe.conf
    [ "$STATUS" = running ] && r=0
    stop
    return $r
}
