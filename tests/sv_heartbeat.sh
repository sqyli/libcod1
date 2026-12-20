#!/bin/sh
# Master server heartbeats, our server against the original's: an original MP 1.1 dedicated
# server (the loader, headless sway) and our rig (build/libcod1_32), both dedicated 2 with sv_master1
# 127.0.0.1:<port> (the port is ignored: both send to 20510, a local UDP listener, docs/quirks.md)
# and sv_master2 a name that doesn't resolve. Heartbeats come at the map
# start, when our client connects (the first client), when it leaves (none left) and on rcon
# heartbeat, then gameCompleteStatus (the status to the masters): the same packets ("heartbeat COD-1\n") and console lines on both; sv_master2 is
# cleared after its failed lookup.
# usage: tests/sv_heartbeat.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_heartbeat ORIG=28995 OURS=28996
rm -rf "$OUT" && mkdir -p "$OUT"
python3 -u -c "
import socket, select, time, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(('127.0.0.1', 20510))
t0 = time.time()
while True:
    d, a = s.recvfrom(65536)
    print(a[1], '%.1f' % (time.time() - t0), repr(d))
" >"$OUT/master.log" 2>&1 &
BOT=$!
SETS="+set g_gametype dm +set sv_pure 0 +set rconPassword hbpw +set dedicated 2 +set sv_master2 nothere.invalid"
start_sway 640x480 h
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 90 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set net_port $ORIG +set sv_master1 127.0.0.1:28997 $SETS +map mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 90 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set net_port $OURS +set sv_master1 127.0.0.1:28998 $SETS +map mp_harbor) >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do [ "$(oob $ORIG getinfo)" != NO-REPLY ] && [ "$(oob $OURS getinfo)" != NO-REPLY ] && break; sleep 1; done
sleep 3
for p in $ORIG $OURS; do
	mkdir -p "$OUT/cl$p/main"
	printf 'wait 600\nquit\n' >"$OUT/cl$p/main/q.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl$p" +set r_headless 1 \
		+set name hb_bot +set cl_team spectator +connect 127.0.0.1:$p +exec q.cfg) >"$OUT/cl$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
sleep 25
for p in $ORIG $OURS; do oob $p "rcon hbpw heartbeat" >/dev/null; done
sleep 3
for p in $ORIG $OURS; do oob $p "rcon hbpw gameCompleteStatus abc" | sed "s/127.0.0.1:2899[78]/M/" >"$OUT/gcs.$p.txt"; done
sleep 2
for p in $ORIG $OURS; do oob $p "rcon hbpw sv_master2" >"$OUT/m2.$p.txt"; done
fails=0
for p in $ORIG $OURS; do grep "^$p " "$OUT/master.log" | cut -d' ' -f3- >"$OUT/beats$p.txt"; done
check "the original: heartbeats at the start, the join, the leave, the command" '[ "$(grep -c "heartbeat COD-1" "$OUT/beats$ORIG.txt")" = 4 ]'
check "the original: no gameCompleteStatus packet (its own address list, never resolved)" '! grep -q "gameCompleteStatus" "$OUT/beats$ORIG.txt"'
check "ours: the same packets" 'cmp -s "$OUT/beats$ORIG.txt" "$OUT/beats$OURS.txt" || { diff "$OUT/beats$ORIG.txt" "$OUT/beats$OURS.txt"; false; }'
for f in orig ours; do tr -d '\r' <"$OUT/$f.log" | grep -E "^(Resolving|Couldn't resolve|Sending heartbeat|Sending gameCompleteStatus|.* resolved to)" | sed "s/127.0.0.1:2899[78]/M/" >"$OUT/$f.hb"; done
check "the console lines: the same" '[ -s "$OUT/ours.hb" ] && cmp -s "$OUT/orig.hb" "$OUT/ours.hb" || { diff "$OUT/orig.hb" "$OUT/ours.hb"; false; }'
check "the unresolvable master cleared on both" 'grep -qF "is:\"^7\"" "$OUT/m2.$OURS.txt" && grep -qF "is:\"^7\"" "$OUT/m2.$ORIG.txt" || { cat "$OUT/m2.$ORIG.txt" "$OUT/m2.$OURS.txt"; false; }'
check "gameCompleteStatus's rcon reply: the same" 'grep -q "Sending gameCompleteStatus to M" "$OUT/gcs.$ORIG.txt" && cmp -s "$OUT/gcs.$ORIG.txt" "$OUT/gcs.$OURS.txt" || { cat "$OUT/gcs.$ORIG.txt" "$OUT/gcs.$OURS.txt"; false; }'
check "no error on ours" '! grep -qiE "^ERROR|unimplemented|Segmentation" "$OUT/ours.log"'
exit $fails
