#!/bin/bash
#   A proxied WebSocket upgrade must apply the route WebSocket Origin policy: same origin by default, or the
#   WebSocketsOrigin list when one is configured. The backend accepts every upgrade, so the proxy is the only check.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4624
BACKPORT=4625
WORK="${TESTDIR}/tmp/proxy-ws-origin"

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

cat > "${WORK}/backend.py" <<'PY'
import base64, hashlib, socket, sys, threading
def serve(c):
    try:
        data = b''
        while b'\r\n\r\n' not in data:
            d = c.recv(4096)
            if not d:
                return
            data += d
        key = b''
        for line in data.split(b'\r\n'):
            if line.lower().startswith(b'sec-websocket-key:'):
                key = line.split(b':', 1)[1].strip()
        accept = base64.b64encode(hashlib.sha1(key + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest())
        c.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                  b'Sec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
        while c.recv(4096):
            pass
    except OSError:
        pass
    finally:
        c.close()
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', int(sys.argv[1])))
s.listen(16)
while True:
    c, _ = s.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
PY

#   Print the response status code to a WebSocket handshake, with an Origin header when one is given
cat > "${WORK}/client.py" <<'PY'
import socket, sys
port, path = int(sys.argv[1]), sys.argv[2]
origin = sys.argv[3] if len(sys.argv) > 3 else None
req = ('GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
       'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n' % (path, port))
if origin is not None:
    req += 'Origin: %s\r\n' % origin
s = socket.create_connection(('127.0.0.1', port), timeout=3)
s.sendall((req + '\r\n').encode())
response = b''
try:
    while b'\r\n' not in response:
        d = s.recv(4096)
        if not d:
            break
        response += d
except OSError:
    pass
s.close()
parts = response.decode('latin1').split(' ')
print(parts[1] if len(parts) > 1 else '000')
PY

cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=1
Listen 127.0.0.1:${PORT}
Documents ${WORK}/web
AddHandler fileHandler
<Route ^/wsdefault/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /wsdefault
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=4
</Route>
<Route ^/wslisted/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /wslisted
    WebSocketsOrigin https://a.example
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=4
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

expect() {
    local want="$1"; shift
    local got
    got=$(python3 -I "${WORK}/client.py" "${PORT}" "$@")
    [ "${got}" = "${want}" ] || fail "handshake $* answered ${got}, expected ${want}"
}

expect 403 /wsdefault/chat https://evil.example
expect 101 /wsdefault/chat "http://127.0.0.1:${PORT}"
expect 101 /wsdefault/chat
expect 101 /wslisted/chat https://a.example
expect 403 /wslisted/chat https://evil.example
expect 403 /wslisted/chat null

kill -0 "${server}" 2>/dev/null || fail "server crashed"

echo "PASS: proxied WebSocket upgrades apply the route Origin policy"
exit 0
