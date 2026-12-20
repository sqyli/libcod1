#!/bin/sh
# Our server (the 32-bit rig, build/libcod1_32, running the original game module) with one of our
# clients: connect, gamestate, the team/weapon menus, snapshots; the client then spawns.
# usage: tests/sv_check.sh [map]
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy SDL_VIDEODRIVER=dummy
MAP=${1:-mp_harbor} PORT=28996 OUT=$REPO/build/sv_check
MP11=$(tests/stock.sh)
rm -rf "$OUT" && mkdir -p "$OUT/cl/main"
(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/home" +set r_headless 1 \
	+set net_port $PORT +set g_gametype dm +set developer 1 +map "$MAP") >"$OUT/server.log" 2>&1 &
SERVER=$!
sleep 6
printf 'wait 600\nsnapinfo\ndisconnect\nquit\n' >"$OUT/cl/main/c.cfg"
(cd "$MP11" && exec timeout 30 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl" +set r_headless 1 +set cl_bot 1 \
	+set cl_team allies +set cl_weapon mosin_nagant_mp +connect 127.0.0.1:$PORT +exec c.cfg) >"$OUT/client.log" 2>&1
fail=0
for want in "gamestate: map $MAP" "first snapshot" "menu weapon_russian: mosin_nagant_mp"; do
	grep -q "$want" "$OUT/client.log" || { echo "sv_check: client log lacks '$want' (build/sv_check/client.log)"; fail=1; }
done
grep -q "Going from CS_PRIMED to CS_ACTIVE" "$OUT/server.log" || { echo "sv_check: the client never entered the world"; fail=1; }
[ $fail = 0 ] && echo "sv_check: $MAP: connected, $(grep -o '[0-9]* received' "$OUT/client.log" | tail -1) snapshots"
exit $fail
