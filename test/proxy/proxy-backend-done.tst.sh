#!/bin/bash
#   Client bytes that arrive after the proxy backend has finished must not crash the server: the rest of a request
#   body the backend answered early, and tunnel bytes after the backend closed an upgraded connection.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4620
BACKPORT=4621
WORK="${TESTDIR}/tmp/proxy-backend-done"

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
cleanup() {
    {
        [ -n "${server}" ] && kill -KILL "${server}"
        [ -n "${backend}" ] && kill -KILL "${backend}"
        wait
    } 2>/dev/null
    rm -rf "${WORK}"
    return 0
}
trap cleanup EXIT

#   Answers 403 and closes before reading any body, or accepts a WebSocket upgrade and then closes the tunnel
cat > "${WORK}/backend.py" <<'PY'
import base64, hashlib, socket, sys, threading, time
def serve(c):
    data = b''
    while b'\r\n\r\n' not in data:
        d = c.recv(4096)
        if not d:
            return
        data += d
    if b'upgrade: websocket' in data.lower():
        lines = data.split(b'\r\n')
        key = [l.split(b':', 1)[1].strip() for l in lines if l.lower().startswith(b'sec-websocket-key:')][0]
        accept = base64.b64encode(hashlib.sha1(key + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest())
        c.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                  b'Sec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
    else:
        c.sendall(b'HTTP/1.1 403 Forbidden\r\nContent-Length: 2\r\nConnection: close\r\n\r\nno')
    time.sleep(0.3)
    c.close()
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', int(sys.argv[1])))
s.listen(16)
while True:
    c, _ = s.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
PY

cat > "${WORK}/client.py" <<'PY'
import socket, sys, time
port, mode = int(sys.argv[1]), sys.argv[2]
s = socket.create_connection(('127.0.0.1', port), timeout=5)
if mode == 'body':
    s.sendall(b'POST /proxy/x HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 100000\r\n\r\n' + b'A' * 10)
else:
    s.sendall(b'GET /proxy/ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
              b'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n')
try:
    print(s.recv(4096).decode('latin1').split('\r\n')[0])
except OSError:
    print('')
time.sleep(1.0)
try:
    s.sendall(b'B' * 5000)
    time.sleep(0.3)
    s.sendall(b'B' * 5000)
except OSError:
    pass
time.sleep(0.5)
PY

cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=1
Listen 127.0.0.1:${PORT}
Documents ${WORK}/web
AddHandler fileHandler
#   Below the declared body, so the body is streamed to the backend rather than held until complete
LimitRequestForm 32K
<Route ^/proxy/>
    SetHandler proxyHandler
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=1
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

for mode in body tunnel; do
    first=$(python3 -I "${WORK}/client.py" "${PORT}" "${mode}")
    case "${mode}:${first}" in
    body:*" 403 "*|tunnel:*" 101 "*) ;;
    *) fail "${mode}: unexpected response \"${first}\"" ;;
    esac
    kill -0 "${server}" 2>/dev/null || fail "${mode}: server crashed on client bytes after the backend finished"
    code=$(curl -s -m 3 -o /dev/null -w "%{http_code}" "http://127.0.0.1:${PORT}/index.html")
    [ "${code}" = "200" ] || fail "${mode}: server not answering after the backend finished, got ${code}"
done

echo "PASS: client bytes after the proxy backend finished are discarded"
exit 0
