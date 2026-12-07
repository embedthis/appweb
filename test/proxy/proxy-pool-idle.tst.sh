#!/bin/bash
#   A pooled backend connection that the backend has closed must not be reused. The backend closes a keep-alive
#   connection that stays idle for 200 msec, and requests are spaced further apart than that. A slow request keeps the
#   proxy app busy throughout, so the pool is never released to idle and each request must detect the closed
#   connection itself.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4622
BACKPORT=4623
WORK="${TESTDIR}/tmp/proxy-pool-idle"

fail() { echo "FAIL: $*"; exit 1; }

if [ ! -x "${BIN}" ]; then
    echo "SKIP: appweb is not built"
    exit 0
fi
if [ "$(uname -s)" = "Windows_NT" ] || [ -n "${WINDIR:-}" ]; then
    echo "SKIP: the proxy handler is not built on Windows"
    exit 0
fi
command -v python3 >/dev/null || { echo "SKIP: python3 is required"; exit 0; }

rm -rf "${WORK}"
mkdir -p "${WORK}/web"
echo front > "${WORK}/web/index.html"

server=""
backend=""
slow=""
cleanup() {
    {
        [ -n "${slow}" ] && kill -KILL "${slow}"
        [ -n "${server}" ] && kill -KILL "${server}"
        [ -n "${backend}" ] && kill -KILL "${backend}"
        wait
    } 2>/dev/null
    rm -rf "${WORK}"
    return 0
}
trap cleanup EXIT

#   /slow answers after a delay. A connection idle for 200 msec after a response is closed.
cat > "${WORK}/backend.py" <<'PY'
import socket, sys, threading, time
def serve(c):
    try:
        while True:
            data = b''
            while b'\r\n\r\n' not in data:
                d = c.recv(4096)
                if not d:
                    return
                data += d
            path = data.split(b' ')[1]
            if path.startswith(b'/slow'):
                time.sleep(15)
            body = path + b'\n'
            c.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: %d\r\nConnection: keep-alive\r\n\r\n' % len(body) + body)
            c.settimeout(0.2)
    except OSError:
        pass
    finally:
        c.close()
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', int(sys.argv[1])))
s.listen(64)
while True:
    c, _ = s.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
PY

cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=1
Listen 127.0.0.1:${PORT}
Documents ${WORK}/web
AddHandler fileHandler
LimitWorkers 8
<Route ^/pool/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /pool
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=16 timeout=20secs min=0 max=1
</Route>
CONF

python3 -I "${WORK}/backend.py" "${BACKPORT}" >/dev/null 2>&1 &
backend=$!
"${BIN}" --config "${WORK}/appweb.conf" >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 40); do
    curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null && break
    sleep 0.25
done
curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null || fail "server did not start"

curl -s -m 20 -o /dev/null "http://127.0.0.1:${PORT}/pool/slow" &
slow=$!
sleep 0.3

for i in 1 2 3 4 5; do
    body=$(curl -s -m 3 -w " %{http_code}" "http://127.0.0.1:${PORT}/pool/seq${i}")
    [ "${body}" = "/seq${i}
 200" ] || fail "sequential request ${i} after the backend closed the pooled connection answered \"${body}\""
    sleep 0.6
done

for round in 1 2 3; do
    codes=""
    pids=""
    for i in 1 2 3 4 5 6; do
        curl -s -m 3 -o /dev/null -w "%{http_code}\n" "http://127.0.0.1:${PORT}/pool/c${round}${i}" \
            > "${WORK}/code.${round}.${i}" &
        pids="${pids} $!"
    done
    wait ${pids}
    codes=$(cat "${WORK}"/code.${round}.* | tr '\n' ' ')
    [ "${codes}" = "200 200 200 200 200 200 " ] || fail "concurrent round ${round} answered ${codes}"
    sleep 0.6
done

kill -0 "${server}" 2>/dev/null || fail "server crashed"
code=$(curl -s -m 3 -o /dev/null -w "%{http_code}" "http://127.0.0.1:${PORT}/index.html")
[ "${code}" = "200" ] || fail "server not answering, got ${code}"

echo "PASS: pooled backend connections closed by the backend are not reused"
exit 0
