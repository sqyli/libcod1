#!/bin/sh
# One of our clients leaves a server for another: connect A, then "connect B" from the game.
# Two fresh servers share sv_serverid 0x10: a client still sending A's id to B looked like a
# map_restart to B, which never sent the gamestate (the client hung on "connected").
# connect while connected disconnects from A first (its player gone at once).
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy SDL_VIDEODRIVER=dummy
A=28993 B=28994 OUT=$REPO/build/reconnect
MP11=$(tests/stock.sh)
rm -rf "$OUT" && mkdir -p "$OUT/cl/main"
for p in $A $B; do
	(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1_ded" +set fs_homepath "$OUT/sv$p" +set net_port $p \
		+set g_gametype dm +set developer 1 +map mp_harbor) >"$OUT/server$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
wait_server $A && wait_server $B || { echo "reconnect: servers didn't start"; exit 1; }
printf 'wait 300\nconnect 127.0.0.1:%s\nwait 400\ndisconnect\nquit\n' $B >"$OUT/cl/main/c.cfg"
(cd "$MP11" && exec timeout 40 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl" +set r_headless 1 +set cl_bot 1 \
	+set cl_team allies +set cl_weapon mosin_nagant_mp +connect 127.0.0.1:$A +exec c.cfg) >"$OUT/client.log" 2>&1
check "gamestate from A, then from B" '[ $(grep -c "gamestate: map mp_harbor" "$OUT/client.log") = 2 ]'
check "entered the world on B" 'grep -q "Going from CS_PRIMED to CS_ACTIVE" "$OUT/server$B.log"'
check "A told we left (not a timeout)" 'grep -q "EXE_DISCONNECTED" "$OUT/server$A.log"'
[ $fails = 0 ] || echo "reconnect: logs in build/reconnect/"
exit $fails
