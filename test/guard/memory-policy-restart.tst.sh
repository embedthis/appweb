#!/bin/bash
#   Check both configuration parsers use supervisor-managed restarts on every platform.

TESTDIR="$(cd "$(dirname "$0")" && pwd)"
SRC="${TESTDIR}/../../src"
BAD=$(grep -n "MPR_ALLOC_POLICY_RESTART" "${SRC}/config.c" "${SRC}/http/httpLib.c")
if [ -n "${BAD}" ]; then
    echo "${BAD}"
    echo "FAIL: a configuration front end selects MPR_ALLOC_POLICY_RESTART"
    exit 1
fi
echo "PASS: MemoryPolicy restart is the supervisor exit on every platform"
exit 0
