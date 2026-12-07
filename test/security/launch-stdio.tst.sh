#!/bin/bash
#   A launched proxy or FastCGI program starts with descriptors 0-2 open, so its first socket is above stdio.
#   Otherwise the program's own diagnostics on stdout or stderr would be written into a client connection.

set -u

TESTDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${TESTDIR}/../build/bin/appweb"
PORT=4642
BACKPORT=4643
WORK="${TESTDIR}/tmp/launch-stdio"

fail() { echo "FAIL: $*"; exit 1; }

if [ ! -x "${BIN}" ]; then
    echo "SKIP: appweb is not built at ${BIN}"
    exit 0
fi
if [ "$(uname -s)" = "Windows_NT" ] || [ -n "${WINDIR:-}" ]; then
    echo "SKIP: proxy and FastCGI launch are ME_UNIX_LIKE only"
    exit 0
fi
if ! command -v cc >/dev/null 2>&1; then
    echo "SKIP: no C compiler for the backend programs"
    exit 0
fi

rm -rf "${WORK}"
mkdir -p "${WORK}/web" "${WORK}/fast-bin"
echo front > "${WORK}/web/index.html"
echo x > "${WORK}/fast-bin/x.fcgi"

server=""
#   The server runs in its own session so a kill(0, ...) cannot reach the harness. Launched backends are killed by
#   the path of this test's directory.
cleanup() {
    trap '' INT TERM QUIT
    if [ -n "${server}" ]; then
        kill -TERM "${server}" 2>/dev/null
        for _ in 1 2 3 4 5 6 7 8 9 10; do
            kill -0 "${server}" 2>/dev/null || break
            sleep 0.5
        done
    fi
    for pid in $(pgrep -f "${WORK}/" 2>/dev/null); do
        kill -KILL "${pid}" 2>/dev/null
    done
    rm -rf "${WORK}"
    return 0
}
trap cleanup EXIT

#   HTTP backend: reply with the descriptor of the accepted connection and log the request to stderr
cat > "${WORK}/backend.c" <<'CEOF'
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct sockaddr_in sa;
    char               buf[4096], body[64], rsp[256];
    int                ls, c, one = 1;

    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short) atoi(argv[1]));
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (bind(ls, (struct sockaddr*) &sa, sizeof(sa)) < 0 || listen(ls, 10) < 0) {
        return 1;
    }
    for (;;) {
        if ((c = accept(ls, 0, 0)) < 0) {
            continue;
        }
        if (read(c, buf, sizeof(buf)) <= 0) {
            close(c);
            continue;
        }
        snprintf(body, sizeof(body), "fd=%d\n", c);
        snprintf(rsp, sizeof(rsp), "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            (int) strlen(body), body);
        if (write(2, "backend: request\n", 17) < 0) {}
        if (write(c, rsp, strlen(rsp)) < 0) {}
        close(c);
    }
}
CEOF

#   FastCGI responder on the inherited listening socket (descriptor 0): reply with the connection's descriptor
cat > "${WORK}/fastapp.c" <<'CEOF'
#include <string.h>
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

static void record(int fd, int type, int id, const char *data, int len)
{
    unsigned char hdr[8] = {1, (unsigned char) type, (unsigned char) (id >> 8), (unsigned char) id,
        (unsigned char) (len >> 8), (unsigned char) len, 0, 0};
    if (write(fd, hdr, 8) < 0 || (len && write(fd, data, (size_t) len) < 0)) {}
}

int main(void)
{
    unsigned char buf[65536];
    char          out[128], end[8];
    ssize_t       n;
    size_t        have, len, pad;
    int           c, id, done;

    for (;;) {
        if ((c = accept(0, 0, 0)) < 0) {
            continue;
        }
        have = 0;
        done = 0;
        id = 1;
        while (!done && have < sizeof(buf) && (n = read(c, buf + have, sizeof(buf) - have)) > 0) {
            have += (size_t) n;
            while (have >= 8) {
                len = (size_t) ((buf[4] << 8) | buf[5]);
                pad = buf[6];
                if (have < 8 + len + pad) {
                    break;
                }
                if (buf[1] == 1) {
                    id = (buf[2] << 8) | buf[3];
                } else if (buf[1] == 5 && len == 0) {
                    done = 1;
                }
                memmove(buf, buf + 8 + len + pad, have - 8 - len - pad);
                have -= 8 + len + pad;
            }
        }
        if (write(2, "fastapp: request\n", 17) < 0) {}
        snprintf(out, sizeof(out), "Status: 200\r\nContent-Type: text/plain\r\n\r\nfd=%d\n", c);
        record(c, 6, id, out, (int) strlen(out));
        record(c, 6, id, 0, 0);
        memset(end, 0, sizeof(end));
        record(c, 3, id, end, 8);
        close(c);
    }
}
CEOF

cc -o "${WORK}/backend" "${WORK}/backend.c" || fail "cannot compile the HTTP backend"
cc -o "${WORK}/fastapp" "${WORK}/fastapp.c" || fail "cannot compile the FastCGI app"

cat > "${WORK}/appweb.conf" <<CONF
ErrorLog ${WORK}/error.log level=2
Listen 127.0.0.1:${PORT}
Documents ${WORK}/web
AddHandler fileHandler

<Route ^/proxy/(.*)\$>
    Reset pipeline
    SetHandler proxyHandler
    Prefix /proxy
    ProxyConnect 127.0.0.1:${BACKPORT} launch="${WORK}/backend ${BACKPORT}" min=0 max=1 multiplex=1 timeout=1min
</Route>

<Route ^/fast/(.*)\$>
    AddHandler fastHandler fcgi
    Prefix /fast
    Documents ${WORK}/fast-bin
    FastConnect 127.0.0.1:0 launch="${WORK}/fastapp" min=0 max=1 multiplex=1 wait=5secs
    Target run \$1
</Route>
CONF

perl -MPOSIX -e 'POSIX::setsid(); exec @ARGV or die' "${BIN}" --config "${WORK}/appweb.conf" >/dev/null 2>&1 &
server=$!
for _ in $(seq 1 40); do
    curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null && break
    sleep 0.25
done
curl -fsS -o /dev/null "http://127.0.0.1:${PORT}/index.html" 2>/dev/null || fail "server did not start"

check() {
    local name="$1" url="$2" body code fd
    body="${WORK}/${name}.body"
    code=$(curl -s -m 20 -o "${body}" -w "%{http_code}" "${url}")
    fd=$(sed -n 's/^fd=//p' "${body}" 2>/dev/null | head -1)
    #   A connection on descriptor 2 receives the backend's stderr log ahead of its response, so the reply is bad
    [ "${code}" = "200" ] || fail "${name}: expected 200, got ${code} (connection descriptor ${fd:-unknown})"
    [ -n "${fd}" ] && [ "${fd}" -gt 2 ] || fail "${name}: the backend's connection is on descriptor ${fd:-unknown}"
    echo "${name}: connection on descriptor ${fd}"
}

check "Proxy" "http://127.0.0.1:${PORT}/proxy/abc"
check "FastCGI" "http://127.0.0.1:${PORT}/fast/x.fcgi"

echo "PASS: launched backends start with stdio open"
exit 0
