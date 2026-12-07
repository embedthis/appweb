#!/bin/bash
#   LimitProcesses bounds CGI processes across the whole server, not per client address. With LimitProcesses 1
#   and a slow CGI, concurrent requests from 127.0.0.1 and [::1] must give one 200 and one 503.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4644
WORK="${TESTDIR}/tmp/limit-processes-global"

fail() { echo "FAIL: $*"; exit 1; }

if [ ! -x "${BIN}" ]; then
    echo "SKIP: appweb is not built at ${BIN}"
    exit 0
fi
if [ "$(uname -s)" = "Windows_NT" ] || [ -n "${WINDIR:-}" ]; then
    echo "SKIP: the slow CGI is a POSIX shell script"
    exit 0
fi

rm -rf "${WORK}"
mkdir -p "${WORK}/web" "${WORK}/cgi-bin"
echo front > "${WORK}/web/index.html"
printf '#!/bin/sh\nsleep 3\nprintf "Content-Type: text/plain\\r\\n\\r\\nok\\n"\n' > "${WORK}/cgi-bin/slow.cgi"
printf '#!/bin/sh\nprintf "Content-Type: text/plain\\r\\n\\r\\nok\\n"\n' > "${WORK}/cgi-bin/quick.cgi"
chmod 755 "${WORK}/cgi-bin/slow.cgi" "${WORK}/cgi-bin/quick.cgi"

server=""
cleanup() {
    trap '' INT TERM QUIT
    if [ -n "${server}" ]; then
        kill -TERM "${server}" 2>/dev/null
        for _ in 1 2 3 4 5 6 7 8 9 10; do
            kill -0 "${server}" 2>/dev/null || break
            sleep 0.5
        done
        kill -KILL "${server}" 2>/dev/null
    fi
    rm -rf "${WORK}"
    return 0
}
trap cleanup EXIT

cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=2
Listen 127.0.0.1:${PORT}
Listen [::1]:${PORT}
Documents ${WORK}/web
AddHandler fileHandler

<if CGI_MODULE>
    <Route ^/cgi-bin/(.*)\$>
        Prefix /cgi-bin
        Documents ${WORK}/cgi-bin
        SetHandler cgiHandler
        LimitProcesses 1
        Target run \$1
    </Route>
</if>
CONF

"${BIN}" --config "${WORK}/appweb.conf" >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 40); do
    curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null && break
    sleep 0.25
done
curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null || fail "server did not start"

if ! curl -fsS -g -o /dev/null "http://[::1]:${PORT}/index.html" 2>/dev/null; then
    echo "SKIP: no IPv6 loopback for a second client address"
    exit 0
fi
code=$(curl -s -o /dev/null -w "%{http_code}" "http://127.0.0.1:${PORT}/cgi-bin/quick.cgi")
if [ "${code}" = "404" ]; then
    echo "SKIP: CGI is not compiled in"
    exit 0
fi
[ "${code}" = "200" ] || fail "a single CGI request answered ${code}"

curl -s -m 20 -o /dev/null -w "%{http_code}" "http://127.0.0.1:${PORT}/cgi-bin/slow.cgi" > "${WORK}/v4" &
v4=$!
curl -s -m 20 -g -o /dev/null -w "%{http_code}" "http://[::1]:${PORT}/cgi-bin/slow.cgi" > "${WORK}/v6" &
v6=$!
wait "${v4}" "${v6}"
codes=$(printf '%s\n%s\n' "$(cat "${WORK}/v4")" "$(cat "${WORK}/v6")" | sort | tr '\n' ' ')
[ "${codes}" = "200 503 " ] || fail "LimitProcesses 1 across two client addresses answered ${codes}, expected 200 503"

#   The refused request must release its reservation, and so must the completed one
code=$(curl -s -o /dev/null -w "%{http_code}" "http://127.0.0.1:${PORT}/cgi-bin/quick.cgi")
[ "${code}" = "200" ] || fail "a CGI request after the limit was reached answered ${code}"

echo "PASS: LimitProcesses is a server-wide CGI process limit"
exit 0
