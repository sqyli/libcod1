#!/bin/sh
# Demos (record / playback / timedemo) recorded against an original CoD 1.1 dedicated server (the
# loader, headless), proving our demo format round-trips and is byte-compatible with the original:
#   A  libcod1 records a demo         D  libcod1 plays the original's demo (our reader vs their writer)
#   B  libcod1 plays its own demo     E  the original plays libcod1's demo (our writer vs their reader)
#   C  the original records a demo  F  libcod1 timedemo of its own demo (uncapped, prints fps)
# libcod1 plays back headless (r_headless); the original server and client open a GL window (sway, iGPU).
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
MP11=$("$(dirname "$0")/stock.sh")
OUT=$REPO/build/demo_check
PORT=28978
rm -rf "$OUT" && mkdir -p "$OUT"
start_sway 640x480 d
sleep 2
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 \
	+set net_port $PORT +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
wait_server $PORT 40 || { echo "FAIL server never came up"; exit 1; }

# a cfg that records once in the level, then leaves: connect + spawn, record, ~3 s, stop, quit
rec_cfg() { # $1 = demo name
	printf 'wait 300\nrecord %s\nwait 250\nstoprecord\nwait 30\ndisconnect\nquit\n' "$1"
}

# A: libcod1 records (headless)
mkdir -p "$OUT/rec_x/main"
rec_cfg rec_x >"$OUT/rec_x/main/rec.cfg"
(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/rec_x" +set r_headless 1 \
	+set name libcod1_rec +set cl_team axis +set cl_weapon kar98k_mp \
	+connect 127.0.0.1:$PORT +exec rec.cfg) >"$OUT/rec_x.log" 2>&1
DEMO_X=$OUT/rec_x/main/demos/rec_x.dm_1

# C: the original records (renders in sway)
mkdir -p "$OUT/rec_o/main"
rec_cfg rec_o >"$OUT/rec_o/main/rec.cfg"
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec timeout -k 5 60 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/rec_o" +set name orig_rec \
	+connect 127.0.0.1:$PORT +exec rec.cfg) >"$OUT/rec_o.log" 2>&1
DEMO_O=$OUT/rec_o/main/demos/rec_o.dm_1

kill_tree $SERVER; SERVER=

# play one demo back and wait for it to finish (nextdemo quit ends the process at EOF)
play_ours() { # $1 = homepath holding demos/<name>.dm_1  $2 = name  $3 = log  $4 = extra args
	(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$1" +set r_headless 1 \
		+set nextdemo quit $4 +demo "$2") >"$3" 2>&1
}

# B: libcod1 plays its own demo
play_ours "$OUT/rec_x" rec_x "$OUT/play_xx.log"
# D: libcod1 plays the original's demo
play_ours "$OUT/rec_o" rec_o "$OUT/play_ox.log"
# F: libcod1 timedemo of its own demo (uncapped, prints fps at EOF)
(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/rec_x" +set r_headless 1 \
	+set nextdemo quit +timedemo rec_x) >"$OUT/timedemo.log" 2>&1

# E: the original plays libcod1's demo (renders in sway); nextdemo quit ends it at EOF
# (-k: the original ignores SIGTERM in Miles shutdown, so SIGKILL it if it lingers)
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec timeout -k 5 60 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/rec_x" \
	+set nextdemo quit +demo rec_x) >"$OUT/play_xe.log" 2>&1

check "A libcod1 recorded a demo" '[ -s "$DEMO_X" ] && [ "$(wc -c <"$DEMO_X")" -gt 2000 ]'
check "A libcod1: recording to / stopped" 'grep -q "recording to .*rec_x.dm_1" "$OUT/rec_x.log" && grep -q "Stopped demo" "$OUT/rec_x.log"'
check "C the original recorded a demo" '[ -s "$DEMO_O" ] && [ "$(wc -c <"$DEMO_O")" -gt 2000 ]'
check "B libcod1 plays its own demo (gamestate + snapshots)" 'grep -q "gamestate: map mp_harbor" "$OUT/play_xx.log" && grep -q "first snapshot:" "$OUT/play_xx.log"'
check "D libcod1 plays the original demo (our reader vs their writer)" 'grep -q "gamestate: map mp_harbor" "$OUT/play_ox.log" && grep -q "first snapshot:" "$OUT/play_ox.log"'
check "D no demo parse error" '! grep -qiE "truncated|demoMsglen|bad gamestate" "$OUT/play_ox.log"'
check "E the original plays libcod1'\''s demo (their reader vs our writer)" 'grep -q mp_harbor "$OUT/play_xe.log" && ! grep -qiE "truncated|ERROR:" "$OUT/play_xe.log"'
check "F timedemo prints frames/seconds/fps" 'grep -qE "[0-9]+ frames, [0-9.]+ seconds: [0-9.]+ fps" "$OUT/timedemo.log"'
exit $fails
