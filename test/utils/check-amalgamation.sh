#!/bin/bash
#
#   check-amalgamation.sh - Verify the amalgamated sources match their pak sources
#
#   src/http/httpLib.c and src/mpr/mprLib.c are generated from paks/http/dist and paks/mpr/dist by
#   "make cache" and "pak sync". Nothing verified they still matched. The upstream suites
#   test the upstream sources, and Appweb's suite does not run them, so a dropped or mangled hunk
#   would be caught only by whatever functional coverage happens to touch the damaged code.
#
#   Every file "pak sync" overwrites must be listed below, not just the two big amalgamations.
#   src/osdep/osdep.h was omitted and diverged unnoticed: it holds compile-time platform gating, so
#   a reverted hunk there does not fail a test -- it changes which targets build at all. A file this
#   script does not name is a file the guard does not guard.
#
#   paks/ is gitignored, so it is absent in a fresh clone and in every git worktree. That is a
#   skip, not a failure -- but a loud one, reported on stdout and distinguished by exit code, so
#   "nothing to check" is never mistaken for "everything matched".
#
#   Exit codes:  0 verified   2 skipped, paks absent   1 divergent or malformed
#
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

if [ ! -d "$ROOT/paks" ]; then
    echo "SKIP: paks/ is absent (gitignored; run 'pak install' in a full checkout to enable)"
    exit 2
fi

status=0
checked=0

check() {
    local pak="$1" src="$2"
    if [ ! -f "$ROOT/$pak" ]; then
        echo "FAIL: $pak is absent, so $src cannot be verified"
        status=1
        return
    fi
    if [ ! -f "$ROOT/$src" ]; then
        echo "FAIL: $src is absent"
        status=1
        return
    fi
    checked=$((checked + 1))
    if ! cmp -s "$ROOT/$pak" "$ROOT/$src"; then
        echo "FAIL: $src differs from $pak"
        diff "$ROOT/$pak" "$ROOT/$src" | head -20
        status=1
    fi
}

check paks/http/dist/httpLib.c  src/http/httpLib.c
check paks/http/dist/http.h     src/http/http.h
check paks/http/dist/http.c     src/http/http.c
check paks/mpr/dist/mprLib.c    src/mpr/mprLib.c
check paks/mpr/dist/mpr.h       src/mpr/mpr.h
check paks/osdep/dist/osdep.h   src/osdep/osdep.h
check paks/watchdog/dist/watchdog.c src/watchdog/watchdog.c
check paks/makerom/dist/makerom.c   src/makerom/makerom.c

#   The licence and readme each pak writes beside its code ship in the archive too
for f in LICENSE.md README.md; do
    check paks/http/dist/$f src/http/$f
    check paks/mpr/dist/$f src/mpr/$f
    check paks/osdep/dist/$f src/osdep/$f
    check paks/watchdog/dist/$f src/watchdog/$f
done

#   The certs pak replaces these on every sync and never the keys and certificates, which a product keeps as its own
for f in Makefile README.md aws.crt openssl.conf roots.crt roots-min.crt ec.ans self.ans test.ans; do
    check paks/certs/dist/$f certs/$f
done

#   The shipped API reference for each vendored header comes from the pak that owns the header
check paks/http/doc/api/http.html   doc/api/http.html
check paks/mpr/doc/api/mpr.html     doc/api/mpr.html
check paks/osdep/doc/api/osdep.html doc/api/osdep.html

#   The man pages for the vendored programs come from the pak that owns the program
for ext in 1 txt html; do
    check paks/watchdog/doc/contents/man/watchdog.$ext doc/man/watchdog.$ext
    check paks/http/doc/contents/man/http.$ext doc/man/http.$ext
done

#   A run that checked nothing must not report success
if [ "$checked" -eq 0 ]; then
    echo "FAIL: paks/ exists but nothing was checked"
    exit 1
fi

if [ "$status" -eq 0 ]; then
    echo "OK: $checked amalgamated file(s) match their pak sources"
fi
exit $status
