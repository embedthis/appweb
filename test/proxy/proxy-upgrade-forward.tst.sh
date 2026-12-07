#!/bin/bash
#   Proxy upgrade and forwarding header rules:
#   upgrade-pool  A backend 101 to a non-WebSocket upgrade is refused with 502 and that connection is never reused.
#   upgrade-case  Upgrade: WebSocket in any case is tunneled like Upgrade: websocket.
#   fwd-extra     Client copies of forwarding fields the proxy owns never reach the backend.
#   underscore    A client header whose name contains an underscore never reaches the backend.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4626
BACKPORT=4627
WORK="${TESTDIR}/tmp/proxy-upgrade-forward"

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

#   Logs each request and its headers. A path starting with /ws is switched with 101 for any Upgrade and then echoes
#   tunnel bytes, logging them.
cat > "${WORK}/backend.py" <<'PY'
import json, socket, sys, threading
LOG = sys.argv[2]
lock = threading.Lock()
def log(entry):
    with lock, open(LOG, 'a') as f:
        f.write(json.dumps(entry) + '\n')
def serve(c):
    buf = b''
    try:
        while True:
            while b'\r\n\r\n' not in buf:
                d = c.recv(65536)
                if not d:
                    return
                buf += d
            head, buf = buf.split(b'\r\n\r\n', 1)
            lines = head.decode('latin1').split('\r\n')
            headers = {}
            for line in lines[1:]:
                name, _, value = line.partition(':')
                headers.setdefault(name.strip().lower(), []).append(value.strip())
            length = int(headers.get('content-length', ['0'])[0])
            while len(buf) < length:
                buf += c.recv(65536)
            buf = buf[length:]
            log({'line': lines[0], 'headers': headers})
            path = lines[0].split(' ')[1]
            if path.startswith('/ws') and 'upgrade' in headers:
                c.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n\r\n')
                if buf:
                    log({'tunnel': buf.decode('latin1')})
                    c.sendall(b'ECHO:' + buf)
                while True:
                    d = c.recv(65536)
                    if not d:
                        return
                    log({'tunnel': d.decode('latin1')})
                    c.sendall(b'ECHO:' + d)
            body = path.encode()
            c.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n' % len(body) + body)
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

cat > "${WORK}/client.py" <<'PY'
import json, socket, sys, time
port, log = int(sys.argv[1]), sys.argv[2]
failed = []

def raw(data, hold=1.5, later=None):
    s = socket.create_connection(('127.0.0.1', port), timeout=hold)
    s.sendall(data)
    if later:
        time.sleep(0.4)
        s.sendall(later)
    out = b''
    try:
        while True:
            d = s.recv(65536)
            if not d:
                break
            out += d
    except OSError:
        pass
    s.close()
    time.sleep(0.2)
    return out.decode('latin1')

def entries():
    try:
        with open(log) as f:
            return [json.loads(line) for line in f if line.strip()]
    except OSError:
        return []

def headersFor(line):
    seen = [e['headers'] for e in entries() if e.get('line', '').startswith(line)]
    return seen[-1] if seen else None

def check(name, ok, detail):
    print('%s %s%s' % ('ok' if ok else 'FAIL', name, '' if ok else ': ' + detail))
    if not ok:
        failed.append(name)

r = raw(b'GET /pub/ws HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: x-tunnel\r\nConnection: Upgrade\r\n\r\n', 1.0)
status = r.split('\r\n')[0]
r = raw(b'GET /pub/account HTTP/1.1\r\nHost: 127.0.0.1\r\nCookie: victim=s3cr3t\r\nConnection: close\r\n\r\n', 2.0)
leaked = [e for e in entries() if 'victim=s3cr3t' in e.get('tunnel', '')]
check('upgrade-pool', ' 502 ' in status and not leaked and r.endswith('/account'),
      'upgrade answered "%s", next request leaked into the tunnel: %s, next response %r' %
      (status, bool(leaked), r[-40:]))

r = raw(b'GET /case/ws2 HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: WebSocket\r\nConnection: Upgrade\r\n'
        b'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\nEARLY', 2.0, b'LATER')
check('upgrade-case', ' 101 ' in r and 'ECHO:' in r and 'LATER' in r, 'tunnel did not carry client bytes: %r' % r[-60:])

names = ['Forwarded', 'Front-End-Https', 'X-Canonical', 'X-Forwarded-Host', 'X-Forwarded-Port', 'X-Forwarded-Prefix',
         'X-Forwarded-Scheme', 'X-Forwarded-Server', 'X-Forwarded-Ssl', 'X-Hostname', 'X-Original-URL',
         'X-Rewrite-URL', 'X-Url-Scheme']
raw(('GET /fwd/headers HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Plain: kept\r\n' + ''.join('%s: spoof\r\n' % n for n in names) +
     'Connection: close\r\n\r\n').encode())
seen = headersFor('GET /headers ')
passed = [n for n in names if seen is not None and 'spoof' in ' '.join(seen.get(n.lower(), []))]
check('fwd-extra', seen is not None and seen.get('x-plain') == ['kept'] and not passed,
      'backend received %s' % (passed if seen is not None else 'no request'))

raw(b'GET /fwd/under HTTP/1.1\r\nHost: 127.0.0.1\r\nX_Forwarded_For: 6.6.6.6\r\nX_Real_IP: 6.6.6.6\r\n'
    b'Some_Name: x\r\nX-Plain: kept\r\nConnection: close\r\n\r\n')
seen = headersFor('GET /under ')
names = sorted(n for n in (seen or {}) if '_' in n)
check('underscore', seen is not None and not names and seen.get('x-plain') == ['kept'] and
      seen.get('x-forwarded-for') == ['127.0.0.1'] and '6.6.6.6' not in json.dumps(seen),
      'backend received %s' % (json.dumps(seen) if seen is not None else 'no request'))

sys.exit(1 if failed else 0)
PY

#   Each case has its own route, so its own backend connection pool
cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=1
Listen 127.0.0.1:${PORT}
Documents ${WORK}/web
AddHandler fileHandler
<Route ^/pub/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /pub
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=1
</Route>
<Route ^/case/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /case
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=1
</Route>
<Route ^/fwd/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /fwd
    ProxyConnect 127.0.0.1:${BACKPORT} multiplex=1 timeout=20secs min=0 max=1
</Route>
CONF

python3 -I "${WORK}/backend.py" "${BACKPORT}" "${WORK}/backend.log" >/dev/null 2>&1 &
backend=$!
"${BIN}" --config "${WORK}/appweb.conf" >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 40); do
    curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null && break
    sleep 0.25
done
curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null || fail "server did not start"

python3 -I "${WORK}/client.py" "${PORT}" "${WORK}/backend.log" || fail "proxy upgrade or forwarding rule broken"
kill -0 "${server}" 2>/dev/null || fail "server crashed"

echo "PASS: proxy upgrade and forwarding header rules hold"
exit 0
