#!/bin/bash
# own database server of the test: db.sh restart|stop (T: work directory)
if [ -e "$T/db/p.pid" ]; then
   mariadb-admin --no-defaults -uroot -h127.0.0.1 -P33077 shutdown 2>/dev/null
   while [ -e "$T/db/p.pid" ]; do sleep .2; done
fi
[ "$1" = restart ] || exit 0
setsid mariadbd --no-defaults --datadir="$T/db" --port=33077 --bind-address=127.0.0.1 --socket="$T/db/s.sock" --pid-file="$T/db/p.pid" >"$T/db.log" 2>&1 </dev/null &
for i in {1..40}; do mariadb --no-defaults -uroot -h127.0.0.1 -P33077 -e "select 1" >/dev/null 2>&1 && exit 0; sleep .3; done
exit 1
