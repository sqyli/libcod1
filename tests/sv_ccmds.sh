#!/bin/sh
# The server operator's commands, our dedicated server (build/libcod1_ded) against the original's: an
# original MP 1.1 dedicated server (the loader, headless sway) and ours on mp_harbor, one of our bots
# on each; the same rcon commands to both, their answers compared (status's ping/lastmsg/address/
# qport columns masked): status, serverinfo, systeminfo, dumpuser, kick/clientkick/banClient
# usage and lookup errors, say (the bot gets "console: ..."), map_rotate through sv_mapRotation
# (gametype then map, the list again at its end; the answers up to "Setting map": the map
# load's own prints differ, STATUS Deferred), clientkick and kick all (the bot dropped).
# usage: tests/sv_ccmds.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_ccmds ORIG=28993 OURS=28994
rm -rf "$OUT" && mkdir -p "$OUT"
make -s build/libcod1_ded >/dev/null || exit 1
ROT="gametype tdm map mp_carentan gametype dm map mp_harbor"
SETS="+set sv_hostname cc_test +set g_gametype dm +set sv_pure 0 +set rconPassword ccpw"
start_sway 640x480 c
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 150 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +set sv_mapRotation "$ROT" +map mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && exec timeout 150 "$REPO/build/libcod1_ded" +set fs_homepath "$OUT/ours" \
	+set net_port $OURS $SETS +set sv_mapRotation "$ROT" +map mp_harbor) >"$OUT/ours.log" 2>&1 </dev/null &
GAME=$!
# status: the player rows' ping, lastmsg, address and qport differ by nature; dumpuser's qport,
# challenge and port too
mask() { python3 -c "
import sys,re
for l in sys.stdin.read().replace('\r','').split('\n'):
  m=re.match(r'^( *\d+ +-?\d+ )(....) (.{15}) +\d+ \S+ +\d+ +(\d+)$', l)
  l=re.sub(r'^(qport|challenge) +-?\d+$', r'\1 N', l)
  l=re.sub(r'^(ip +[\d.]+:)-?\d+$', r'\1PORT', l)
  print(m.group(1)+'PING '+m.group(3).rstrip()+' RATE '+m.group(4) if m else l)"; }
for i in $(seq 40); do [ "$(oob $ORIG getinfo)" != NO-REPLY ] && [ "$(oob $OURS getinfo)" != NO-REPLY ] && break; sleep 1; done
for p in $ORIG $OURS; do
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 120 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl$p" +set r_headless 1 \
		+set cl_bot 1 +set name "^1cc^7_bot" +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$p) >"$OUT/cl$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
sleep 15
fails=0
n=0
same() { # name, rcon command[, a line to stop at]: the answers of both servers the same
	n=$((n + 1))
	for p in $ORIG $OURS; do oob $p "rcon ccpw $2" | mask | sed "/${3:-^NEVER$}/q" >"$OUT/$n.$p.txt"; sleep 1.1; done # sv_floodProtect-safe
	check "$1" 'grep -qv NO-REPLY "$OUT/$n.$OURS.txt" && cmp -s "$OUT/$n.$ORIG.txt" "$OUT/$n.$OURS.txt" || { diff "$OUT/$n.$ORIG.txt" "$OUT/$n.$OURS.txt" | head -12; false; }'
}
same "status with the bot" status
check "the bot in our status" 'grep -qF "cc^7_bot" "$OUT/1.$OURS.txt"'
same serverinfo serverinfo
same "systeminfo (our and the original's paks the same)" systeminfo
same "dumpuser by the name without colors" "dumpuser cc_bot"
same "dumpuser of nobody" "dumpuser nobody"
same "dumpuser usage" dumpuser
same "kick usage" kick
same "kick of nobody" "kick nobody"
same "clientkick of a bad slot" "clientkick x"
same "clientkick of an empty slot" "clientkick 7"
same "clientkick out of range" "clientkick 99"
same "banClient usage" banClient
same "say" "say \"hello all\""
check "the bot got the console's chat line" 'grep -q "console: hello all" "$OUT/cl$OURS.log"'
same "map_rotate: gametype tdm, mp_carentan" map_rotate "^Setting map"
sleep 12
same "status on carentan (tdm)" status
check "ours on carentan tdm" 'oob $OURS getinfo | grep -q "mapname\\\\mp_carentan.*gametype\\\\tdm\|gametype\\\\tdm.*mapname\\\\mp_carentan"'
same "map_rotate: dm, mp_harbor" map_rotate "^Setting map"
sleep 12
same "map_rotate: the list again" map_rotate "^Setting map"
sleep 12
same "clientkick 0" "clientkick 0"
sleep 2
same "status after the kick" status
check "no error on ours" '! grep -qiE "^ERROR|Segmentation|Unknown command" "$OUT/ours.log"'
exit $fails
