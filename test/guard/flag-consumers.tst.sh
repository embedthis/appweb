#!/usr/bin/env bash
#
#   flag-consumers.tst.sh - Every feature flag the build sets is consumed, and <if PAM> tells the truth
#
#   1. Each define in the projects/premake5.lua feature table must appear in a preprocessor conditional
#      under src/. A flag nothing reads cannot compile anything out, whatever an integrator believes.
#   2. The <if PAM> configuration conditional must require ME_COMPILER_HAS_PAM, the guard the PAM auth
#      store is compiled under. Otherwise it is true on platforms where "AuthStore system" is refused.
#   3. Each feature has an <if> condition, and 4. the shipped configurations use it to gate Cache and
#      the per-client limits.
#
set -u
TOP=$(cd "$(dirname "$0")/../.." && pwd)
rc=0
flags=$(grep -oE 'define = "ME_(COM|HTTP)_[A-Z0-9_]+"' "$TOP/projects/premake5.lua" | cut -d'"' -f2 | sort -u)
if [ -z "${flags}" ] ; then
    echo "FAIL: no feature table found in projects/premake5.lua" ; exit 1
fi
for flag in ${flags} ; do
    #   An #ifndef default alone is not a consumer
    if ! grep -rqE "^[[:space:]]*#[[:space:]]*(if|elif)[[:space:]].*\b$flag\b" "$TOP/src" --include='*.c' --include='*.h' ; then
        echo "FAIL: $flag is set by premake5.lua but no #if consumes it" ; rc=1
    fi
done
#   A flag emitted outside the table escapes --without
if grep -qE '"ME_(COM_(CGI|FAST|PROXY)|HTTP_[A-Z0-9_]+)=[01]"' "$TOP/projects/premake5.lua" ; then
    echo "FAIL: premake5.lua sets a feature define outside the feature table" ; rc=1
fi
if ! grep -A2 'scaselessmatch(key, "PAM")' "$TOP/src/config.c" | grep -q 'ME_COMPILER_HAS_PAM' ; then
    echo "FAIL: <if PAM> does not require ME_COMPILER_HAS_PAM" ; rc=1
fi
#   3. Every feature premake can compile out has an <if> condition, so a shipped configuration can gate the
#      directives that feature owns. Without one a --without build refuses the shipped configuration.
for name in $(grep -oE '\{ name = "[a-z0-9]+"' "$TOP/projects/premake5.lua" | cut -d'"' -f2) ; do
    key=$(echo "$name" | tr a-z A-Z)
    case "$key" in CGI|FAST|PROXY) key="${key}_MODULE" ;; WEBSOCKETS) key=WEB_SOCKETS ;; SENDFILE) continue ;; esac
    if ! grep -q "scaselessmatch(key, \"$key\")" "$TOP/src/config.c" ; then
        echo "FAIL: no <if $key> condition for --without=$name" ; rc=1
    fi
done
#   4. The shipped configurations gate the Cache and per-client Limit directives on the feature that owns them
for conf in "$TOP"/src/server/*.conf ; do
    awk -v f="$(basename "$conf")" '
        /^[ \t]*<if /           { depth++; cond[depth] = $2 }
        /^[ \t]*<\/if>/         { depth-- }
        /^[ \t]*#/              { next }
        /^[ \t]*Cache[ \t]/     { if (!inside("CACHE>")) { print "FAIL: " f ":" NR " Cache outside <if CACHE>"; bad=1 } }
        /^[ \t]*(LimitClients|LimitConnectionsPerClient|LimitRequestsPerClient|Defense|Monitor)[ \t]/ {
                                  if (!inside("DEFENSE>")) { print "FAIL: " f ":" NR " " $1 " outside <if DEFENSE>"; bad=1 } }
        function inside(c,  i) { for (i = 1; i <= depth; i++) if (cond[i] == c) return 1; return 0 }
        END { exit bad }' "$conf" || rc=1
done
[ $rc -eq 0 ] && echo "PASS: flags consumed"
exit $rc
