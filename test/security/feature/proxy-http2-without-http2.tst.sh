#!/usr/bin/env bash
#   A build without HTTP/2 must reject ProxyConnect http2.
PORT=7743
. "$(dirname "$0")/lib.sh"
has_feature HTTP2 && skip "HTTP/2 is compiled in; this test needs a --without=http2 build"
has_feature PROXY_MODULE || skip "proxy handler is not compiled in"

printf 'Listen 127.0.0.1:%s\nDocuments web\nAddHandler fileHandler\n<Route ^/backend/>\n    SetHandler proxyHandler\n    ProxyConnect 127.0.0.1:%s http2\n</Route>\n' \
    "$PORT" "$((PORT + 1))" > "$WORK/appweb.conf"
start appweb.conf
if [ "$STATUS" = running ] ; then
    fail "ProxyConnect http2 accepted in a build without HTTP/2"
elif ! grep -q 'HTTP/2 is not enabled' "$WORK/run.out" "$WORK/run.log" 2>/dev/null ; then
    fail "refused without the HTTP/2 diagnostic ($STATUS)"
fi
stop
[ $rc -eq 0 ] && echo "PASS: ProxyConnect http2 refused without HTTP/2"
exit $rc
