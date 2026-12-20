#!/bin/sh
# Renderer benchmark: an original MP 1.1 dedicated server with N headless bots of ours, and one
# more of ours playing as a bot in a window (headless sway, integrated GPU), uncapped
# (com_maxfps 1000, no vsync), com_speeds 1. Prints its com_speeds lines after the warm-up and
# their average. Logs in build/bench/. Not in make check.
# VIEW="<map> x y z yaw": no server, our client alone at that camera (+viewmap): repeatable numbers
# for the world renderer (no players).
# PERF=1: the window client runs under perf record (build/bench/perf.data; perf report -i it).
# GPU=rtx: our client on the discrete GPU (r_lowpower 0); the compositor stays on the integrated one.
# PERF=stat: counts its user-space instructions instead: the CPU's cost per frame, steadier than ms.
# SPEC=1: that client spectates (no bot logic of its own in the numbers) instead of playing.
# ARGS: more arguments for that client.
# usage: [PERF=1] [MAP=mp_harbor] [GT=dm] [N=6] [SECS=45] [W=1280] [H=720] tests/bench.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MP11=$(tests/stock.sh)
OUT=$REPO/build/bench
MAP=${MAP:-mp_harbor} GT=${GT:-dm} N=${N:-6} SECS=${SECS:-45} W=${W:-1280} H=${H:-720}
PORT=28979
rm -rf "$OUT" && mkdir -p "$OUT"
start_sway "${W}x${H}" p
SERVER= PIDS=
VIEWER=
if [ -z "$VIEW" ]; then
	(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" \
		+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT +set g_gametype "$GT" +map "$MAP") >"$OUT/server.log" 2>&1 &
	SERVER=$!
	for i in $(seq 40); do
		oob $PORT getstatus >/dev/null && break
		sleep 1
	done
fi
weapons=kar98k_mp,mosin_nagant_mp,m1garand_mp,enfield_mp
i=0
[ -n "$VIEW" ] && N=0
while [ $i -lt "$N" ]; do
	team=axis
	[ $((i % 2)) = 1 ] && team=allies
	(cd "$MP11" && exec timeout $((SECS + 20)) "$REPO/build/libcod1" +set fs_homepath "$OUT/bot$i" +set r_headless 1 +set cl_bot 1 \
		+set name "libcod1_bot$i" +set cl_team $team +set cl_weapon $weapons +connect 127.0.0.1:$PORT) >"$OUT/bot$i.log" 2>&1 &
	PIDS="$PIDS $!"
	i=$((i + 1))
done
mkdir -p "$OUT/view/main"
printf 'wait %d\nquit\n' $((SECS * 1000)) >"$OUT/view/main/bench.cfg"
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_LOG="$OUT/view.speeds" \
	exec timeout $((SECS + 20)) $([ "$PERF" = stat ] && echo "perf stat -x , -e instructions:u -o $OUT/perf.stat" || echo ${PERF:+perf record -q -e cycles:u -F 1999 -o $OUT/perf.data}) "$REPO/build/libcod1" +set fs_homepath "$OUT/view" +set r_lowpower $([ "$GPU" = rtx ] && echo 0 || echo 1) +set r_fullscreen 0 \
	+set r_width "$W" +set r_height "$H" +set r_swapinterval 0 +set com_maxfps 1000 +set com_speeds 1 +set cl_bot $([ -n "$SPEC" ] && echo 0 || echo 1) \
	+set name libcod1_view $ARGS +set cl_team $([ -n "$SPEC" ] && echo spectator || echo axis) +set cl_weapon $weapons ${VIEW:++viewmap $VIEW} ${VIEW:-+connect 127.0.0.1:$PORT} \
	+exec bench.cfg) >"$OUT/view.log" 2>&1 &
VIEWER=$!
wait $VIEWER
grep -h "^speeds:" "$OUT/view.speeds" | tail -n +3 >"$OUT/speeds.txt"
cat "$OUT/speeds.txt"
python3 - "$OUT/speeds.txt" <<'PY'
import re,sys
rows=[list(map(float,re.findall(r'[\d.]+',l))) for l in open(sys.argv[1])]
if not rows: print('bench: no com_speeds lines (build/bench/view.log)'); sys.exit(1)
names=['fps','sound','brush/models','players','hud','effects','ui','render','gpu/vsync wait','building models','recording draws','draws','pipeline binds','fps low','ms worst']
avg=[sum(r[i] for r in rows)/len(rows) for i in range(len(names))]
print('average of %d: ' % len(rows) + ', '.join('%s %.2f' % (n,a) for n,a in zip(names,avg)))
PY
if [ "$PERF" = stat ]; then # the frames: every com_speeds line covers 5 s
	frames=$(grep -h "^speeds:" "$OUT/view.speeds" | awk '{n += $2 * 5} END {print n}')
	awk -F, -v f="$frames" '/instructions/ {printf "instructions per frame: %.0f k (%d frames)\n", $1 / f / 1000, f}' "$OUT/perf.stat"
fi
