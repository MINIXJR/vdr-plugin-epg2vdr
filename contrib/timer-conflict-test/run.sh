#!/bin/bash
#
# build and run the standalone test of the timer conflicts of epghttpd
#

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../.." && pwd)
WORK=${WORK:-${TMPDIR:-/var/tmp}/timer-conflict-test}

mkdir -p "$WORK" || exit 1

g++ -std=c++14 -g -Wall -Wextra -I"$SRC" "$HERE/test.cc" "$SRC/conflicts.c" -o "$WORK/test" -ljansson || exit 1

"$WORK/test" "$HERE/conflicts.json"
