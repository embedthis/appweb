#!/bin/bash
#
#   memory-policy-shipped.tst.sh - The shipped memory policy must shed load, not exit the server
#
#   Runs src/server/appweb.conf as shipped (LimitMemory 20MB) with only the listening port and directories
#   supplied by install.conf. Three concurrent 128K form POSTs push the heap past the limit. The server must
#   keep running and serve the next request. No shipped configuration may select the exiting policy.
#

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
. "${TESTDIR}/utils/testenv.sh"

TOP="$(cd "${TESTDIR}/.." && pwd)"
BIN="$(tmAppweb "${TOP}/build/bin")"
PORT=4655
WORK="${TESTDIR}/tmp/memory-policy-shipped"
NATIVE_WORK="$(tmNative "${WORK}")"

fail() { echo "FAIL: $*"; exit 1; }

if [ ! -x "${BIN}" ]; then
    echo "SKIP: appweb is not built at ${BIN}"
    exit 0
fi
if ! command -v perl >/dev/null || ! command -v curl >/dev/null; then
    echo "SKIP: needs perl and curl"
    exit 0
fi

for conf in "${TOP}"/src/server/*.conf; do
    if grep -qE '^[[:space:]]*MemoryPolicy[[:space:]]+restart' "${conf}"; then
        fail "$(basename "${conf}") ships MemoryPolicy restart, which exits the server at the memory limit"
    fi
done

rm -rf "${WORK}"
mkdir -p "${WORK}/apps" "${WORK}/cache"
cp -R "${TOP}/src/server/appweb.conf" "${TOP}/src/server/mime.types" "${TOP}/src/server/web" "${WORK}/"
printf 'Listen 127.0.0.1:%s\nDocuments web\nSet LOG_DIR .\nSet CACHE_DIR cache\n' "${PORT}" > "${WORK}/install.conf"
perl -e 'print substr("a&" x 65536, 0, 131071)' > "${WORK}/form.txt"

PID=""
cleanup() {
    [ -n "${PID}" ] && tmStopServer "${PID}"
    rm -rf "${WORK}"
}
trap cleanup EXIT

probe() {
    curl -s -o /dev/null -m 5 -w '%{http_code}' "http://127.0.0.1:${PORT}/index.html" 2>/dev/null
}

"${BIN}" --config "${NATIVE_WORK}/appweb.conf" --home "${NATIVE_WORK}" >/dev/null 2>&1 &
PID=$!
for _ in $(seq 1 40); do
    [ "$(probe)" = "200" ] && break
    kill -0 "${PID}" 2>/dev/null || fail "the shipped configuration did not start"
    sleep 0.25
done
[ "$(probe)" = "200" ] || fail "the shipped configuration did not answer"

posts=""
for _ in 1 2 3; do
    curl -s -o /dev/null -m 30 -H 'Expect:' -H 'Content-Type: application/x-www-form-urlencoded' \
        --data-binary "@${WORK}/form.txt" "http://127.0.0.1:${PORT}/index.html" &
    posts="${posts} $!"
done
for pid in ${posts}; do
    wait "${pid}"
done
sleep 1

if ! kill -0 "${PID}" 2>/dev/null; then
    PID=""
    fail "the server exited after three concurrent form POSTs under the shipped memory policy"
fi
code=""
for _ in $(seq 1 20); do
    code="$(probe)"
    [ "${code}" = "200" ] && break
    sleep 0.25
done
[ "${code}" = "200" ] || fail "the server did not recover after the burst, GET answered ${code}"

echo "PASS: the shipped memory limit sheds load and the server keeps serving"
exit 0
