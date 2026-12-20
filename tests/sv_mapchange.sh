#!/bin/sh
# A map change with a client connected, our server against the original's: an original MP 1.1
# dedicated server (the loader, headless sway) and our rig (build/libcod1_32) on mp_harbor, one of our
# clients on each; rcon "map mp_carentan" on both: the client is told (loadingnewmap), stays
# connected, gets the new gamestate (the same as the original's) and plays on (in the status again);
# then "map mp_carentan" again restarts the map instead (map_restart); "map MP/mp_harbor" loads
# harbor (the prefix rule), "map" alone answers as the original.
# usage: tests/sv_mapchange.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_mapchange ORIG=28991 OURS=28992
rm -rf "$OUT" && mkdir -p "$OUT"
SETS="+set sv_hostname mc_test +set g_gametype dm +set sv_pure 0 +set rconPassword mcpw"
start_sway 640x480 m
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 110 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +map mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 110 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set net_port $OURS $SETS +map mp_harbor) >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do [ "$(oob $ORIG getinfo)" != NO-REPLY ] && [ "$(oob $OURS getinfo)" != NO-REPLY ] && break; sleep 1; done
for p in $ORIG $OURS; do
	mkdir -p "$OUT/cl$p/main"
	printf 'wait 2400\ngamestate_dump %s\n' "$OUT/gamestate$p.txt" >"$OUT/cl$p/main/g.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 85 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl$p" +set r_headless 1 \
		+set cl_bot 1 +set name mc_bot +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$p +exec g.cfg) >"$OUT/cl$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
sleep 12
for p in $ORIG $OURS; do oob $p "rcon mcpw map mp_carentan" >/dev/null; done
sleep 20
for p in $ORIG $OURS; do oob $p getstatus | sed 's/^\(-\?[0-9]*\) [0-9]* "/\1 PING "/' >"$OUT/status$p.txt"; done
fails=0
check "the client told of the new map (ours)" 'grep -q "Server changing map mp_carentan, gametype dm" "$OUT/cl$OURS.log"'
check "the client on carentan on ours" 'grep -q "mapname\\\\mp_carentan" "$OUT/status$OURS.txt" && grep -q "\"mc_bot\"" "$OUT/status$OURS.txt"'
check "the client on carentan on the original" 'grep -q "\"mc_bot\"" "$OUT/status$ORIG.txt"'
check "status after the change: the same" 'cmp -s "$OUT/status$ORIG.txt" "$OUT/status$OURS.txt" || { diff "$OUT/status$ORIG.txt" "$OUT/status$OURS.txt" | head -6; false; }'
check "the client got carentan's gamestate from ours" 'grep -q "^gamestate: map mp_carentan" "$OUT/cl$OURS.log"'
for p in $ORIG $OURS; do oob $p "rcon mcpw map mp_carentan" >/dev/null; done
sleep 8
# the map's start time (the server time it began at: cs 3's music start, cs 13) differs: masked
for p in $ORIG $OURS; do sed 's/^\(cs 3 .*\\t\\\)[0-9]*$/\1T/; s/^cs 13 [0-9]*$/cs 13 T/' "$OUT/gamestate$p.txt" >"$OUT/gamestate$p.cmp" 2>/dev/null; done
check "the gamestate after the change: the same as the original's (but its start time)" '[ -s "$OUT/gamestate$OURS.txt" ] && grep -q mp_carentan "$OUT/gamestate$OURS.txt" && cmp -s "$OUT/gamestate$ORIG.cmp" "$OUT/gamestate$OURS.cmp" || { diff "$OUT/gamestate$ORIG.cmp" "$OUT/gamestate$OURS.cmp" | cut -c1-200 | head -8; false; }'
check "map to the same map: restarted, not loaded (one loadingnewmap on both)" '[ "$(grep -c "Server changing map" "$OUT/cl$OURS.log")" = 1 ] && [ "$(grep -c "Server changing map" "$OUT/cl$ORIG.log")" = 1 ] && grep -q "\"mc_bot\"" "$(oob $OURS getstatus >"$OUT/st2"; echo "$OUT/st2")"'
# the "mp/" prefix (any case): maps/MP/mp_harbor.bsp, the map name without it; no argument: not found
for p in $ORIG $OURS; do oob $p "rcon mcpw map" | tr -d '\r' >"$OUT/noarg$p.txt"; sleep 1; oob $p "rcon mcpw map MP/mp_harbor" >/dev/null; done
sleep 12
check "map with no name: the original's answer" 'grep -q "Can.t find map maps/mp/.bsp" "$OUT/noarg$OURS.txt" && cmp -s "$OUT/noarg$ORIG.txt" "$OUT/noarg$OURS.txt" || { cat "$OUT/noarg$ORIG.txt" "$OUT/noarg$OURS.txt"; false; }'
check "map MP/mp_harbor: harbor on both" 'oob $ORIG getstatus | grep -q "mapname\\\\mp_harbor\\\\" && oob $OURS getstatus | grep -q "mapname\\\\mp_harbor\\\\"'
check "no error on ours" '! grep -qiE "^ERROR|unimplemented|Segmentation" "$OUT/ours.log"'
exit $fails
