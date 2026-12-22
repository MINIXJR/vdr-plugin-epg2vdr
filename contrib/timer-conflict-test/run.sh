#!/bin/bash
#
# build and run the standalone test of the timer conflicts of epghttpd
#   with a fake epghttpd (server.py) at 127.0.0.1
#

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../.." && pwd)
WORK=${WORK:-${TMPDIR:-/var/tmp}/timer-conflict-test}

mkdir -p "$WORK" || exit 1

g++ -std=c++14 -g -Wall -Wextra -I"$SRC" "$HERE/test.cc" "$SRC/conflicts.c" "$SRC/conflictclient.c" -o "$WORK/test" -ljansson -lcurl || exit 1

PORT=${PORT:-19998}

python3 "$HERE/server.py" "$PORT" "$HERE/conflicts.json" &
SERVER=$!
trap 'kill $SERVER' EXIT

for i in {1..50}; do
   (: >"/dev/tcp/127.0.0.1/$PORT") 2>/dev/null && break
   sleep .1
done

"$WORK/test" "$HERE/conflicts.json" "http://127.0.0.1:$PORT"
