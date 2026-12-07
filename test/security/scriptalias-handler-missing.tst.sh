#!/bin/bash
#
#   scriptalias-handler-missing.tst.sh - A ScriptAlias naming an absent handler must stop startup
#
#   If the handler cannot be set, the alias route keeps the inherited fileHandler and serves every script
#   under the alias as source. The server must refuse the configuration instead. The control run without
#   the ScriptAlias must start.
#

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
. "${TESTDIR}/utils/testenv.sh"

BIN="$(tmAppweb "${TESTDIR}/../build/bin")"
PORT=4660
WORK="${TESTDIR}/tmp/scriptalias-handler-missing"
NATIVE_WORK="$(tmNative "${WORK}")"
MARKER="SCRIPTALIAS-SOURCE-MARKER"

fail() { echo "FAIL: $*"; exit 1; }

if [ ! -x "${BIN}" ]; then
    echo "SKIP: appweb is not built at ${BIN}"
    exit 0
fi

rm -rf "${WORK}"
mkdir -p "${WORK}/web" "${WORK}/cgi-bin"
echo public > "${WORK}/web/index.html"
printf '#!/bin/sh\n# %s\necho Content-Type: text/plain\necho\necho ran\n' "${MARKER}" > "${WORK}/cgi-bin/printenv"
chmod 755 "${WORK}/cgi-bin/printenv"

PID=""
trap '[ -n "${PID}" ] && tmStopServer ${PID}; rm -rf "${WORK}"' EXIT

writeConf() {
    cat > "${WORK}/$1.conf" <<CONF
ErrorLog ${NATIVE_WORK}/$1.log level=2
Listen 127.0.0.1:${PORT}
Documents ${NATIVE_WORK}/web
AddHandler fileHandler
$2
CONF
}

probe() {
    curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:${PORT}/index.html" 2>/dev/null
}

#   Control: the same configuration without the ScriptAlias starts
writeConf control ""
"${BIN}" --config "${NATIVE_WORK}/control.conf" >/dev/null 2>&1 &
PID=$!
for _ in $(seq 1 50); do
    [ "$(probe)" = "200" ] && break
    kill -0 "${PID}" 2>/dev/null || fail "the control configuration did not start"
    sleep 0.2
done
[ "$(probe)" = "200" ] || fail "the control configuration did not answer"
tmStopServer "${PID}"
PID=""

for handler in noSuchHandler fastHandlr; do
    writeConf "${handler}" "ScriptAlias /cgi-bin/ ${NATIVE_WORK}/cgi-bin ${handler}"
    "${BIN}" --config "${NATIVE_WORK}/${handler}.conf" >/dev/null 2>&1 &
    PID=$!
    refused=""
    for _ in $(seq 1 50); do
        if ! kill -0 "${PID}" 2>/dev/null; then
            wait "${PID}"
            status=$?
            PID=""
            [ "${status}" -ne 0 ] || fail "ScriptAlias with handler ${handler}: the server exited with status 0"
            if [ "${status}" -gt 128 ] && [ "${status}" -lt 160 ]; then
                fail "ScriptAlias with handler ${handler}: the server died on signal $((status - 128))"
            fi
            refused=1
            break
        fi
        if [ "$(probe)" != "000" ]; then
            body="$(curl -s "http://127.0.0.1:${PORT}/cgi-bin/printenv")"
            case "${body}" in
                *"${MARKER}"*) fail "ScriptAlias with absent handler ${handler} started and served script source" ;;
                *) fail "ScriptAlias with absent handler ${handler} started" ;;
            esac
        fi
        sleep 0.2
    done
    [ -n "${refused}" ] || fail "ScriptAlias with handler ${handler}: the server neither exited nor started"
done

echo "PASS: a ScriptAlias naming an absent handler stops startup"
exit 0
