#!/usr/bin/env bash
#   Check the documented listener against the shipped install.conf.
set -u
TOP=${TOP:-$(cd "$(dirname "$0")/../.." && pwd)}
V=$(sed -n 's/.*"version": "\([0-9.]*\)".*/\1/p' "$TOP/package.json" | head -1)
UI="$TOP/doc/releases/$V/user-information.md"
CONF="$TOP/src/server/install.conf"
rc=0

[ -f "$UI" ] || { echo "SKIP: no user information in this tree" ; exit 0 ; }
[ -f "$CONF" ] || { echo "FAIL: $CONF is missing" ; exit 1 ; }

listen=$(sed -E -n 's/^[[:space:]]*Listen[[:space:]]+([^[:space:]]+).*/\1/p' "$CONF" | head -1)
[ -n "$listen" ] || { echo "FAIL: install.conf has no Listen directive" ; exit 1 ; }
addr=${listen%:*}
port=${listen##*:}
[ "$addr" = "$port" ] && addr=""

while IFS= read -r line ; do
    case "$line" in
    *install.conf*)
        if echo "$line" | grep -qE 'install\.conf` listens (on|for)[^.;]*(port 80|every interface|all interfaces)' ; then
            case "$addr" in
            127.0.0.1|localhost|\[::1\])
                echo "FAIL: user information says install.conf listens on every interface or port 80; the file says 'Listen $listen': $line"
                rc=1 ;;
            esac
        fi
        if echo "$line" | grep -qE 'install\.conf` listens (on|for)[^.;]*loopback' && [ "$addr" != "127.0.0.1" ] && [ "$addr" != "localhost" ] ; then
            echo "FAIL: user information says install.conf listens on the loopback interface; the file says 'Listen $listen': $line"
            rc=1
        fi ;;
    esac
done < "$UI"

[ $rc -eq 0 ] && echo "PASS: the user information describes install.conf's listener (Listen $listen) correctly"
exit $rc
