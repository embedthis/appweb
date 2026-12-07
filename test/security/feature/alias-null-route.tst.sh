#!/usr/bin/env bash
#   Invalid alias and redirect patterns must stop startup.
PORT=7742
. "$(dirname "$0")/lib.sh"
check() {
    local name=$1 conf=$2
    start "$conf"
    if [ "$STATUS" = running ] ; then
        fail "$name: uncompilable pattern accepted"
    elif [ "${STATUS#crashed}" != "$STATUS" ] ; then
        fail "$name: server $STATUS (NULL route dereference)"
    elif ! grep -q 'Cannot compile route pattern' "$WORK/run.out" "$WORK/run.log" 2>/dev/null ; then
        fail "$name: refused without naming the pattern"
    fi
    stop
}
base() { printf 'Listen 127.0.0.1:%s\nDocuments web\nAddHandler fileHandler\n' "$PORT"; }

{ base; echo 'Redirect 410 ^/(admin)[/'; } > "$WORK/redirect.conf"
check conf-redirect redirect.conf

{ base; echo "Alias /(admin)[/ $WORK/web"; } > "$WORK/alias-dir.conf"
check conf-alias-dir alias-dir.conf

{ base; echo "Alias /(admin)[/ $WORK/web/index.html"; } > "$WORK/alias-file.conf"
check conf-alias-file alias-file.conf

{ base; echo "ScriptAlias /(cgi)[/ $WORK/cgi-bin fileHandler"; } > "$WORK/scriptalias.conf"
check conf-scriptalias scriptalias.conf

if ! has_feature PCRE2 ; then
    { base; echo 'Redirect 410 ^/(admin|ops)/'; } > "$WORK/redirect-regex.conf"
    check conf-redirect-regex-no-pcre2 redirect-regex.conf
fi

[ $rc -eq 0 ] && echo "PASS: uncompilable alias patterns refused without a crash"
exit $rc
