#!/bin/bash
# Test of deviceinfo.c with simulated devices, see README
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); P=$(cd "$HERE/../.." && pwd)
VDRSRC=${VDRSRC:-$P/../vdr}; VDRTAG=${VDRTAG:-2.8.4}
export T=${WORK:-${TMPDIR:-/var/tmp}/device-info-test}; export DBSH=$HERE/db.sh
mkdir -p "$T"; cd "$T"

# VDR itself, without its main()
if [ ! -e vdrmain.o ]; then
   rm -rf vdr; mkdir vdr; git -C "$VDRSRC" archive "$VDRTAG" | tar x -C vdr
   make -C vdr -j"$(nproc)" vdr include-dir CXXFLAGS="-g -O1 -fPIC" >vdr.log 2>&1
   objcopy --redefine-sym main=vdrmain vdr/vdr.o vdrmain.o
fi

make -C "$P/lib" -s lib >lib.log 2>&1
F=(-std=c++14 -g -fPIC -DEPG2VDR -DVDR_PLUGIN "-DLOG_PREFIX=\"t:\"" "-DEPGDAT=\"$P/configs/epg.dat\"" -Ivdr/include "-I$P" $(mariadb_config --include))
g++ "${F[@]}" -c "$HERE/test.cc" -o test.o
g++ "${F[@]}" -c "$P/deviceinfo.c" -o deviceinfo.o
g++ -o test test.o deviceinfo.o vdrmain.o $(ls vdr/*.o | grep -v "vdr/vdr.o\|svdrpsend") vdr/libsi/libsi.a "-L$P/lib" -lhorchi \
   -lrt -larchive -lcrypto -luuid -ltinyxml2 -lmariadb -ljansson -lcurl -lz -ljpeg -lpthread -lcap -ldl -lfontconfig -lfreetype -lfribidi \
   $(python3-config --embed --ldflags)

# the channels of the running VDR
svdrpsend LSTC | tr -d '\r' | grep ^250 | cut -c5- | sed 's/^[0-9]* //' >channels.conf
awk -F: 'NF>11 {print $4"-"$11"-"$12"-"$10}' channels.conf >map.txt
cp vdr/sources.conf .

# own database server
trap 'bash "$DBSH" stop; rm -rf "$T/db"' EXIT
bash "$DBSH" stop; rm -rf db; mkdir db
mariadb-install-db --no-defaults --datadir="$T/db" --auth-root-authentication-method=normal --skip-test-db >/dev/null 2>&1
bash "$DBSH" restart
mariadb --no-defaults -uroot -h127.0.0.1 -P33077 -e "create database epg2vdr character set utf8"

echo "==== one cable, two tuners, all cases";          ./test T1 2 channels.conf "1 1 0 0" all
echo "==== two cables, four tuners";                   ./test T2 4 channels.conf "1 1 2 2 0 0"
echo "==== bondings with an error, nothing is bonded"; ./test T3 -1 channels.conf "1 1 2 2"
echo "==== database restart";                          ./test T4 2 channels.conf "1 1 0 0" RECONN
