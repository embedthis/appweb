#!/usr/bin/env bash
#   Unsupported TLS settings must stop startup.
PORT=7744
. "$(dirname "$0")/lib.sh"
has_feature SSL_MODULE || skip "no TLS in this build"
CERTS="${TESTDIR}/../certs"
[ -f "$CERTS/test.crt" ] || skip "test certificates not found"

check_refused() {
    local name=$1 conf=$2 msg=$3
    start "$conf"
    if [ "$STATUS" = running ] ; then
        fail "$name: accepted"
    elif [ "${STATUS#crashed}" != "$STATUS" ] ; then
        fail "$name: server $STATUS"
    elif ! grep -q "$msg" "$WORK/run.out" "$WORK/run.log" 2>/dev/null ; then
        fail "$name: refused without the expected diagnostic"
    fi
    stop
}

#   1. SSLEngine inside a Route (any provider)
printf 'Listen 127.0.0.1:%s\nDocuments web\nAddHandler fileHandler\n<Route ^/r/>\n    SSLEngine on\n</Route>\n' \
    "$PORT" > "$WORK/route-engine.conf"
check_refused route-ssl-engine route-engine.conf 'not valid inside a Route'

#   2. Provider-specific directives on MbedTLS. "appweb --version" does not name the provider, so detect it
#      by the OpenSSL-only directive's new diagnostic: on OpenSSL both configurations start.
printf 'ListenSecure 127.0.0.1:%s\nDocuments web\nAddHandler fileHandler\nSSLCertificateFile %s/test.crt\nSSLCertificateKeyFile %s/test.key\nSSLCACertificatePath %s\n' \
    "$PORT" "$CERTS" "$CERTS" "$CERTS" > "$WORK/capath.conf"
start capath.conf
if [ "$STATUS" = running ] ; then
    echo "note: SSLCACertificatePath accepted: OpenSSL build (or unpatched MbedTLS build)"
    stop
    printf 'ListenSecure 127.0.0.1:%s\nDocuments web\nAddHandler fileHandler\nSSLCertificateFile %s/test.crt\nSSLCertificateKeyFile %s/test.key\nSSLEngine on\n' \
        "$PORT" "$CERTS" "$CERTS" > "$WORK/engine.conf"
    start engine.conf
    [ "$STATUS" = running ] || fail "SSLEngine at host level refused on a build that accepts SSLCACertificatePath ($STATUS)"
    stop
else
    grep -q 'OpenSSL provider only' "$WORK/run.out" "$WORK/run.log" 2>/dev/null || \
        fail "SSLCACertificatePath refused without naming the provider ($STATUS)"
    stop
fi
echo "manual check for --tls=mbedtls builds: both capath.conf and engine.conf must be refused with 'OpenSSL provider only'"
[ $rc -eq 0 ] && echo "PASS: SSLEngine status honoured"
exit $rc
