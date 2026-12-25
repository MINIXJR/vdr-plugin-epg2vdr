#!/bin/bash
#
# test of the VPS functions with the classes of VDR, call it after 'make'
#
#   VDRDIR    built source tree of VDR (*.o and libsi/libsi.a)
#

cd "$(dirname "$0")/../.." || exit 2
VDRDIR=${VDRDIR:-../vdr}
OUT=$(mktemp) || exit 2
trap 'rm -f "$OUT"' EXIT

if [ ! -f "$VDRDIR/timers.o" ]; then
   echo "VDRDIR isn't set to a built source tree of VDR"
   exit 2
fi

make -s -C "$VDRDIR" include-dir || exit 2

# compiled with the headers of this tree, the installed ones may differ by patches. The rest of
#   the plugin isn't linked, ttools.c only needs it in functions not called here

g++ -I"$VDRDIR/include" -std=c++17 -g -fsanitize=address -fno-omit-frame-pointer -Wno-unused-result \
    -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -D_LARGEFILE64_SOURCE \
    -DEPG2VDR -DVDR_PLUGIN -DLOG_PREFIX='"test: "' -DPLUGIN_NAME_I18N='"epg2vdr"' -DUSEUUID -DUSEMD5 -DUSEJSON -DUSEGUNZIP \
    $(mariadb_config --cflags) -I. contrib/vps-test/test.cc ttools.c $(ls "$VDRDIR"/*.o | grep -v '/vdr\.o$') "$VDRDIR/libsi/libsi.a" \
    -Llib -lhorchi -ljpeg -lpthread -ldl -lcap -lrt $(pkg-config --libs freetype2 fontconfig fribidi uuid tinyxml2 jansson libcurl) \
    -larchive -lcrypto -lpcre2-8 -lz $(mariadb_config --libs_r) -no-pie -Wl,--unresolved-symbols=ignore-all -o "$OUT" || exit 2

ASAN_OPTIONS=detect_leaks=0 "$OUT" 2>&1
