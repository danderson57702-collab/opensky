#!/bin/bash
# Runs a scripted test (engine/src/autotest.h commands) in Vita3K with engine/build's program.
#   tools/vita3k_run.sh <script> <seconds> [sync] [<log pattern> <shot name> <delay> <count> <gap>]...
# "sync" copies pack/ into Vita3K first. SAVES_FROM=<folder> puts those saves in (Vita3K's own moved aside).
# Each group waits for its pattern in the log, then captures the game's window (never the screen) as
# $OUT/<name>_<k>.png. The log ends up in $OUT/last.log. OUT defaults to /tmp/opensky-vita3k.
# NATIVE=1 runs the native build instead (engine/build-native, OSKY00003: installed into Vita3K once from its VPK).
V="$HOME/Library/Application Support/Vita3K/Vita3K/fs/ux0"
R=$(cd "$(dirname "$0")/.." && pwd); OUT=${OUT:-/tmp/opensky-vita3k}; mkdir -p "$OUT/shots"
APP=OSKY00001; BUILD=build; [ -n "$NATIVE" ] && APP=OSKY00003 BUILD=build-native
LW="$OUT/winlist"; [ -x "$LW" ] || swiftc -O -o "$LW" "$R/tools/vita3k_winlist.swift" 2>/dev/null
cap() { # (Vita3K in front first: covered, it stops drawing and the shot is a stale frame)
  osascript -e "tell application \"System Events\" to set frontmost of (first process whose unix id is $vpid) to true" >/dev/null 2>&1; sleep 1
  id=$("$LW" | awk -v p="$vpid" '$2 == p && /'$APP'/ {print $1; exit}') # (this run's own window)
  [ -n "$id" ] && screencapture -x -o -l "$id" "$1"; }
if [ ! -d "$V/app/$APP" ]; then # (first run: installed from its VPK)
  /Applications/Vita3K.app/Contents/MacOS/Vita3K "$R/engine/$BUILD/opensky.vpk" >/dev/null 2>&1 & ipid=$!; sleep 15; kill -9 $ipid 2>/dev/null; fi
mkdir -p "$V/app/$APP/shaderset"; cp "$R/engine/$BUILD/eboot.bin" "$V/app/$APP/eboot.bin"
[ -n "$NATIVE" ] && cp "$R"/engine/shaderset/*.gxp "$V/app/$APP/shaderset/"
t=$1; total=$2; shift 2
if [ "$1" = sync ]; then shift; rsync -a --delete --exclude autotest.txt --exclude baked_hold --exclude "*.skpak.new" "$R/pack/" "$V/data/opensky/"; fi
cp "$t" "$V/data/opensky/autotest.txt"
rm -f "$V/data/opensky_log.txt"; keep="$OUT/vita3k_saves/$(date +%s)"; mkdir -p "$keep"
mv "$V/data/opensky_saves" "$V/data/opensky_save.dat" "$V/data/opensky_items.dat" "$keep/" 2>/dev/null
[ -n "$SAVES_FROM" ] && cp -R "$SAVES_FROM" "$V/data/opensky_saves"
caffeinate -u -t 2; (caffeinate -d -t $total &)
/Applications/Vita3K.app/Contents/MacOS/Vita3K -r $APP >/dev/null 2>&1 & vpid=$! # (only this one is closed after: not one the user has open)
start=$(date +%s)
while [ $# -ge 5 ]; do
  pat=$1 pre=$2 delay=$3 n=$4 gap=$5; shift 5
  while [ $(( $(date +%s) - start )) -lt $total ]; do grep -q "$pat" "$V/data/opensky_log.txt" 2>/dev/null && break; sleep 1; done
  sleep $delay
  for k in $(seq 1 $n); do cap "$OUT/shots/${pre}_$k.png"; sleep $gap; done
done
while [ $(( $(date +%s) - start )) -lt $total ]; do
  grep -q "autotest: end\|log end" "$V/data/opensky_log.txt" 2>/dev/null && break; kill -0 $vpid 2>/dev/null || break; sleep 2
done
sleep 1; cp "$V/data/opensky_log.txt" "$OUT/last.log"
kill -9 $vpid 2>/dev/null; rm -f "$V/data/opensky/autotest.txt"
