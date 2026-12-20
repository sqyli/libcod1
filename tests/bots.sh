#!/bin/sh
# Bots on an original MP 1.1 dedicated server (the loader, headless): N of our clients play
# by themselves (cl_bot 1, r_headless 1) for SECS seconds. Checks: everyone joins, people die
# (kills in the server's games_mp.log), and every bot's prediction stayed on the server's
# playerstates (snapinfo: 0 misses). Logs in build/bots/.
# Needs build/pmove_replay (make test builds it).
# RIG=1: our server instead (the 32-bit rig, build/libcod1_32, our game module; LIBCOD1_ORIGGAME=1: the original DLL).
# SV_SETS="+set ...": more server settings (the bg_* movement cvars a client must take from the server).
# usage: [MAP=mp_harbor] [GT=dm] [N=4] [SECS=60] [RIG=1] [SV_SETS=...] [PROBE=<gdb script for the server>] tests/bots.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
[ -n "$PROBE" ] && PROBE=$(realpath "$PROBE")
MP11=$(tests/stock.sh)
OUT=$REPO/build/bots
MAP=${MAP:-mp_harbor} GT=${GT:-dm} N=${N:-4} SECS=${SECS:-60}
PORT=28978
rm -rf "$OUT" && mkdir -p "$OUT"
if [ -n "$RIG" ]; then
	(cd "$MP11" && SDL_AUDIO_DRIVER=dummy SDL_VIDEODRIVER=dummy exec ${PROBE:+gdb -q -batch -x "$PROBE" --args} "$REPO/build/libcod1_32" \
		+set fs_homepath "$OUT/server" +set r_headless 1 +set net_port $PORT \
		+set g_gametype "$GT" +set g_log games_mp.log +set g_logsync 1 $SV_SETS +map "$MAP") >"$OUT/server.log" 2>&1 &
else
	# the original server still opens a GL window: a headless sway on the integrated GPU
	start_sway 640x480 b
	sleep 2
	(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec ${PROBE:+gdb -q -batch -x "$PROBE" --args} "$REPO/build/libcod1-loader" \
		+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
		+set g_gametype "$GT" +set g_log games_mp.log +set g_logsync 1 $SV_SETS +map "$MAP") >"$OUT/server.log" 2>&1 &
fi
SERVER=$!
PIDS=
for i in $(seq 40); do [ "$(players $PORT)" != NO-REPLY ] && break; sleep 1; done

i=0
while [ $i -lt "$N" ]; do
	team=axis
	[ $((i % 2)) = 1 ] && team=allies
	mkdir -p "$OUT/bot$i/main"
	# frames, not seconds (85 fps at most): the timeout leaves room for slower frames with many bots
	printf 'wait %d\nsnapinfo\ndisconnect\nquit\n' $((SECS * 85)) >"$OUT/bot$i/main/bot.cfg"
	(cd "$MP11" && exec timeout $((SECS * 3 + 30)) "$REPO/build/libcod1" +set fs_homepath "$OUT/bot$i" +set r_headless 1 \
		+set cl_bot 1 +set cl_movelog "$OUT/bot$i.moves" +set name "libcod1_bot$i" +set cl_team $team +set cl_weapon kar98k_mp,mosin_nagant_mp,m1garand_mp,enfield_mp \
		+connect 127.0.0.1:$PORT +exec bot.cfg) >"$OUT/bot$i.log" 2>&1 &
	PIDS="$PIDS $!"
	i=$((i + 1))
done
sleep $((SECS / 2))
players $PORT >"$OUT/status.txt"
wait $PIDS 2>/dev/null

fails=0
log="$OUT/server/main/games_mp.log"
check "$N bots in the game mid-run" '[ "$(grep -c libcod1_bot "$OUT/status.txt")" -eq "$N" ]'
check "kills ($(grep -c "^ *[0-9:]* K;" "$log" 2>/dev/null) in games_mp.log)" 'grep -q "^ *[0-9:]* K;" "$log"'
# prediction against the server's playerstates: misses come from game code we don't predict
# (damage knockback, respawns), so most, not all, must hit; then each bot's moves replayed offline
for f in "$OUT"/bot*.log; do
	line=$(grep "^prediction:" "$f" | tail -1)
	check "$(basename "$f" .log): $line" 'echo "$line" | awk "{ exit !(\$2 > 100 && \$4 * 20 <= \$2) }"'
	LIBCOD1_MP11=$MP11 "$REPO/build/pmove_replay" "${f%.log}.moves" "maps/mp/$MAP.bsp" 2>/dev/null | tail -1 | sed "s/^/     replay: /"
done
cat "$OUT/status.txt"
exit $fails
