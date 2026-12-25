#!/bin/bash
#
# test of the EPG rules for the DVB events: a VDR with this plugin and the plugin 'rulestest', which hands over
#   the events, against a TEST database (call from the source root after 'make')
#
#   EPGD  source tree of the epgd (built), its driver of contrib/epgrules-test creates the tables
#
#   it replaces the content of the database, never use a real one. No other VDR or epgd is contacted
#

EPGD=${EPGD:-../vdr-epg-daemon}
DB_HOST=${DB_HOST:-127.0.0.1}
DB_PORT=${DB_PORT:-33077}
DB_NAME=${DB_NAME:-rules_vdr}
DB_USER=${DB_USER:-epg2vdr}
DB_PASS=${DB_PASS:-epg}
PORT=${PORT:-16610}
WORK=${WORK:-${TMPDIR:-/usr/local/src/user/CLAUDE_TMP}/epgrules-vdr-test}
DRIVER=${DRIVER:-${TMPDIR:-/usr/local/src/user/CLAUDE_TMP}/epgrules-db-test/driver}
UUID=RULESTEST
CH=S19.2E-1-1019-10301

if [ "$DB_PORT" = 3306 ] || [ "$DB_NAME" = epg2vdr ]; then
   echo "refusing to run: this looks like the production database"
   exit 2
fi

[ -x "$DRIVER" ] || { echo "missing $DRIVER, call contrib/epgrules-test/db-test.sh of the epgd first"; exit 2; }

HERE=$(cd "$(dirname "$0")" && pwd)
API=$(pkg-config --variable=apiversion vdr)

mkdir -p "$WORK"/{lib,etc,cache,vcache,video,conf/plugins/epg2vdr} || exit 2

sql() { mariadb --no-defaults -N -B -h"$DB_HOST" -P"$DB_PORT" -u"$DB_USER" -p"$DB_PASS" "$DB_NAME" -e "$1"; }

# ------------------------------------------
# plugins, database

g++ -std=c++14 -g -Wall -fPIC -shared $(pkg-config --cflags vdr) -DPLUGIN_NAME_I18N='"rulestest"' \
    "$HERE/rulestest/rulestest.c" -o "$WORK/lib/libvdr-rulestest.so.$API" || exit 2
cp libvdr-epg2vdr.so "$WORK/lib/libvdr-epg2vdr.so.$API" || exit 2

mariadb --no-defaults -h"$DB_HOST" -P"$DB_PORT" -u"$DB_USER" -p"$DB_PASS" \
   -e "drop database if exists $DB_NAME; create database $DB_NAME character set utf8mb3 collate utf8mb3_general_ci" || exit 2

cp "$EPGD"/configs/epg.dat "$EPGD"/configs/recording.py "$EPGD"/configs/*.sql "$WORK/etc/"
echo "vdr:000:0 = $CH // Test" >"$WORK/etc/channelmap.conf"
printf '%s\n' "DbHost = $DB_HOST" "DbPort = $DB_PORT" "DbName = $DB_NAME" "DbUser = $DB_USER" "DbPass = $DB_PASS" "EpgView = eventsview.sql" \
   "EpgViewWeb = eventsviewplain.sql" "TheTvDBView = thetvdbview.sql" "CachePath = $WORK/cache" "SeriesEnabled = 0" "scrapEpg = 0" "scrapRecordings = 0" >"$WORK/etc/epgd.conf"
LANG=de_DE.UTF-8 "$DRIVER" "$WORK/etc" init >"$WORK/init.log" 2>&1

DBAPI=$(sed -n 's/^#define DB_API *//p' lib/epgservice.h configs/*.h HISTORY.h 2>/dev/null | head -1)
sql "insert ignore into channelmap (extid, source, channelid, merge, mergesp) values ('000', 'vdr', '$CH', 0, 0);
     insert into vdrs (uuid, name, state, dbapi) values ('epgd', 'epgd', 'standby', ${DBAPI:-9}) on duplicate key update state = 'standby', dbapi = values(dbapi), pid = null, svdrp = null" || exit 2

# ------------------------------------------
# VDR

cp configs/epg.dat "$WORK/conf/plugins/epg2vdr/"
echo "Test;Test:11494:HC23M5O35P0S1:S19.2E:22000:5101=27:5102=deu@3:5104:0:10301:1:1019:0" >"$WORK/conf/channels.conf"
echo "S19.2E Astra" >"$WORK/conf/sources.conf"
echo 127.0.0.1 >"$WORK/conf/svdrphosts.conf"
printf '%s\n' "epg2vdr.DbHost = $DB_HOST" "epg2vdr.DbPort = $DB_PORT" "epg2vdr.DbName = $DB_NAME" "epg2vdr.DbUser = $DB_USER" "epg2vdr.DbPass = $DB_PASS" \
   "epg2vdr.LoadImages = 0" "epg2vdr.LogLevel = 2" "epg2vdr.MasterMode = 1" "epg2vdr.Uuid = $UUID" >"$WORK/conf/setup.conf"

PID=
vstart()
{
   sql "delete from vdrs where uuid = '$UUID'"
   LANG=C.UTF-8 /usr/bin/vdr -D- -L "$WORK/lib" -c "$WORK/conf" --cachedir="$WORK/vcache" --resdir="$WORK/conf" -v "$WORK/video" -E- --port=$PORT -l 3 \
      --no-kbd -P rulestest -P epg2vdr >"$WORK/vdr.out" 2>&1 &
   PID=$!

   for i in {1..100}; do
      svdr epg2vdr STATE standby >/dev/null 2>&1          # the epgd informs about its state, activates the handler
      [ "$(sql "select concat(state, master) from vdrs where uuid = '$UUID'")" = attachedY ] && svdr rulestest SEND "$CH|78|0|1|1|1|x||||" | grep -q -v ignored && return
      kill -0 $PID 2>/dev/null || break
      sleep .2
   done

   echo "VDR isn't ready, see $WORK/vdr.out and: journalctl _PID=$PID"
   exit 2
}

vstop() { [ -n "$PID" ] && kill -TERM $PID && wait $PID; PID=; } 2>/dev/null
trap vstop EXIT

svdr() { svdrpsend -d 127.0.0.1 -p $PORT PLUG "$@" | sed '1d;$d' | tr -d '\r'; }
vlog() { journalctl _PID=$PID --no-pager -o cat; }

# ------------------------------------------

passed=0
failed=0

is()
{
   if [ "$2" = "$3" ]; then
      passed=$((passed+1)); echo "ok   - $1"
   else
      failed=$((failed+1)); echo "FAIL - $1 (expected '$2', got '$3')"
   fi
}

DAY=$(date -d "2 days 12:00" +%s)
version=0
changed=100

send() # <event id> <title> <shorttext> <description> [content]      each time with a new version of the table
{
   version=$(((version + 1) % 32))
   svdr rulestest SEND "$CH|80|$version|$1|$((DAY + $1 * 3600))|3600|$2|$3|$4|$5" >"$WORK/send.out"
   grep -q stored "$WORK/send.out" || echo "event $1: $(cat "$WORK/send.out")"
}

row() { sql "select concat_ws('|', $2) from events where eventid = $1"; }

clear() { sql "truncate epgrules; delete from events"; release; }

rule() # <pos> <field> <pattern> <substitute> [replacement] [sources]
{
   sql "insert into epgrules (pos, active, name, sources, field, pattern, flags, substitute, replacement)
           values ($1, 1, 'rule$1', '${6:-vdr}', '$2', '$3', 'u', $4, '$5')"
   release
}

release() { changed=$((changed+1)); sql "replace into parameters (owner, name, value) values ('epgd', 'epgRulesVersion', $changed)"; }

NUMBER='\\s*\\(\\d+\\)$'
MARKS="ifnull(ruleflg,'-'), ifnull(origtitle,'-'), ifnull(origshorttext,'-'), ifnull(origlongdescription,'-')"
TEXTS="title, ifnull(shorttext,'-'), ifnull(longdescription,'-')"
COMP="ifnull(comptitle,'-'), ifnull(compshorttext,'-'), ifnull(complongdescription,'-')"

vstart

echo "== without rules"
clear
send 1 "Panda (358)" "Folge 1" "Text"
is "texts" "Panda (358)|Folge 1|Text" "$(row 1 "$TEXTS")"
is "not marked" "-|-|-|-" "$(row 1 "$MARKS")"

echo "== rule for several fields"
clear
rule 1 title,shorttext,description 'a' 1 'b'
send 1 "aXa" "a" "Tag"
is "replaced in all fields" "bXa|b|Tbg|7|aXa|a|Tag" "$(row 1 "$TEXTS, $MARKS")"
clear

echo "== rule stored while the VDR is running"
rule 1 title "$NUMBER" 1
send 1 "Panda (358)" "Folge 1" "Text"
is "texts" "Panda|Folge 1|Text" "$(row 1 "$TEXTS")"
is "original" "1|Panda (358)|-|-" "$(row 1 "$MARKS")"
is "compare fields" "PANDA|FOLGE1|TEXT" "$(row 1 "$COMP")"

echo "== received again"
rule 2 description '^' 1 'Original: '
send 1 "Panda (358)" "Folge 1" "Text"
send 1 "Panda (358)" "Folge 1" "Text"
is "applied to the original" "Panda|Folge 1|Original: Text" "$(row 1 "$TEXTS")"
is "originals" "5|Panda (358)|-|Text" "$(row 1 "$MARKS")"

echo "== title without number"
send 1 "Panda" "Folge 1" "Text"
is "only the description is marked" "4|-|-|Text" "$(row 1 "$MARKS")"

echo "== rules removed"
sql "truncate epgrules"; release
send 1 "Panda (358)" "Folge 1" "Text"
is "texts" "Panda (358)|Folge 1|Text" "$(row 1 "$TEXTS")"
is "not marked" "-|-|-|-" "$(row 1 "$MARKS")"

echo "== rule for the external sources"
clear; rule 1 title "$NUMBER" 1 '' extern
send 1 "Panda (358)" "Folge 1" ""
is "not used" "Panda (358)|-|-|-|-" "$(row 1 "title, $MARKS")"
sql "update epgrules set sources = 'extern,vdr'"; release
send 1 "Panda (358)" "Folge 1" ""
is "for both" "Panda" "$(row 1 title)"

echo "== broken rule"
clear; rule 1 title '(abc' 1; rule 2 title "$NUMBER" 1
send 1 "Panda (358)" "" ""
is "the others are used" "Panda" "$(row 1 title)"
is "reported" 1 "$(vlog | grep -c "Ignoring EPG rule 'rule1'")"

echo "== groups, umlauts"
clear; rule 1 title '^(?<title>Tatort): (?<shorttext>.*)$' 0; rule 2 shorttext '^(?<genre>[^,]+), (?<year>\\d+)$' 0; rule 3 title '^Kino$' 1 'Film'
send 1 "Tatort: Über Bord" "" "Text"
is "title -> shorttext" "Tatort|Über Bord|3|Tatort: Über Bord|-" "$(row 1 "title, shorttext, ruleflg, origtitle, ifnull(origshorttext,'-')")"
send 1 "Tatort: Über Bord" "" "Text"
is "received again" "Tatort|Über Bord|3|Tatort: Über Bord|-" "$(row 1 "title, shorttext, ruleflg, origtitle, ifnull(origshorttext,'-')")"
send 2 "Kino" "Krimi, 1999" "Alter Text" 0x10
is "genre, year" "Film|Krimi|1999|0x10," "$(row 2 "title, genre, year, contents")"

echo "== other programme at the same time, without shorttext and description"
send 2 "Nachrichten" "" ""
is "nothing of the old one is left" "Nachrichten|-|-|NACHRICHTEN|-|-|-|-|-" "$(row 2 "$TEXTS, $COMP, ifnull(genre,'-'), ifnull(year,'-'), ifnull(contents,'-')")"

echo "== same programme, the shorttext isn't sent anymore"
clear; rule 1 shorttext '^' 1 'X '
send 1 "Titel" "Unter" "Text"
send 1 "Titel" "" "Text"
is "kept" "Titel|X Unter|Unter" "$(row 1 "title, shorttext, origshorttext")"
send 3 "Der Titel" "Unter" "Text"
send 3 "Der  Titel " "" ""
is "kept, other blanks in the title" "X Unter|Text" "$(row 3 "shorttext, longdescription")"
sql "update events set episodecompname = 'E', episodecomppartname = 'P' where eventid = 3"
send 3 "Anderes" "" ""
is "episode of the other programme is removed" "-|-" "$(row 3 "ifnull(episodecompname,'-'), ifnull(episodecomppartname,'-')")"
long=$(printf 'Ä%.0s' {1..150})
send 2 "$long" "Unter" "Text"
send 2 "$long" "" "Text"
is "kept, title longer than its field" "X Unter" "$(row 2 shorttext)"

echo "== title in front of the shorttext"
clear; rule 1 title "$NUMBER" 1; rule 2 shorttext '^{title}(?:[\\s:|]+|$)' 1
send 1 "Die Mumie (1)" "Die Mumie Action, USA 1999" "Text"
is "removed" "Die Mumie|Action, USA 1999|Text" "$(row 1 "$TEXTS")"

echo "== rules can't be read"
clear; rule 1 title "$NUMBER" 1
vstop; sql "alter table epgrules rename epgrules_off"
vstart
send 1 "Panda (358)" "Folge 1" "Text"
is "stored without corrections" "Panda (358)|Folge 1|Text" "$(row 1 "$TEXTS")"
sql "drop table if exists epgrules; alter table epgrules_off rename epgrules"
vstop

if [ -f "$EPGD/lib/epgrules.c" ]; then
   echo "== same files as in the epgd"
   for f in epgrules.c epgrules.h epgrulerow.h; do is "$f" "" "$(diff -q "lib/$f" "$EPGD/lib/$f" 2>&1)"; done
fi

echo "$passed passed, $failed failed"
[ "$failed" = 0 ]
