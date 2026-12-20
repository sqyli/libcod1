#!/bin/sh
# Records a pmove parity fixture: an original CoD 1.1 dedicated server (the loader, headless) on
# <map>, our client running tests/fixtures/pmove_moves.cfg with cl_movelog.
# usage: tests/capture_moves.sh <map> <out.log> [cl_weapon] (SCRIPT=weapon_moves.cfg for the weapon script)
# SV_SETS="+set ...": server settings (the bg_* movement cvars); DEVMAP=1: cheats (setviewpos in the script)
# PROBE=<gdb script>: run the server under gdb with it, output in build/capture/server.log
# (tests/probe_trace.gdb: every SV_Trace; probe_inject.gdb: given traces; probe_pmove.gdb: a given pmove step)
# Then: build/pmove_replay <out.log> maps/mp/<map>.bsp
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:?map}
LOG=$(realpath -m "${2:?out.log}")
export LIBCOD1_REPO=$PWD # for the probes
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
[ -n "$PROBE" ] && PROBE=$(realpath "$PROBE")
MP11=$("$(dirname "$0")/stock.sh") # stock paks only (no downloaded pk3s)
OUT=$REPO/build/capture
PORT=28978
rm -rf "$OUT" && mkdir -p "$OUT"
start_sway 640x480 w
sleep 2
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec ${PROBE:+gdb -q -batch -x "$PROBE" --args} "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT $SV_SETS +${DEVMAP:+dev}map "$MAP") >"$OUT/server.log" 2>&1 &
SERVER=$!
sleep 15 # map load

mkdir -p "$OUT/client/main"
cp tests/fixtures/${SCRIPT:-pmove_moves.cfg} "$OUT/client/main/script.cfg"
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland exec timeout 120 "$REPO/build/libcod1" \
	+set fs_homepath "$OUT/client" +set r_lowpower 1 +set name libcod1_capture +set cl_movelog "$LOG" \
	+set cl_team ${CL_TEAM:-axis} +set cl_weapon "${3:-}" +connect 127.0.0.1:$PORT +exec script.cfg) >"$OUT/client.log" 2>&1
echo "$(grep -c '^ps ' "$LOG") playerstates, $(grep -c '^cmd ' "$LOG") commands in $LOG"
