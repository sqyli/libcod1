#!/bin/sh
# Our engine (build/libcod1) against an original CoD 1.1 dedicated server (the loader, headless):
# connect, receive the gamestate, show up in the server's player list, render the server's
# view of us (screenshot in build/net_live/client.png), disconnect cleanly.
# Our side renders on the integrated GPU (r_lowpower, LIBCOD1_TEST_DRM): waking the discrete
# one from runtime suspend has hung the NVIDIA driver.
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
MP11=$("$(dirname "$0")/stock.sh") # stock paks only (no downloaded pk3s)
# CLIENT_BASE=<install>: our client on another install (a 1.5 one plays as 1.1); SV_PURE=1: a pure server
CLIENT_BASE=${CLIENT_BASE:-$MP11}
ENGINE=${ENGINE:-$REPO/build/libcod1} # ENGINE=build/linux/libcod1: the release build (make linux)
OUT=$REPO/build/net_live
PORT=28977
rm -rf "$OUT" && mkdir -p "$OUT"
start_sway 640x480 w
sleep 2
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure ${SV_PURE:-0} +set net_port $PORT +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
# -9: the original can hang in Miles' shutdown (STATUS.md); its shutdown isn't under test
CLIENT=

for i in $(seq 30); do [ "$(players $PORT)" != NO-REPLY ] && break; sleep 1; done

fails=0

# join, walk, jump and strafe so prediction gets checked against the server's playerstates
mkdir -p "$OUT/client/main"
printf 'wait 400\n+forward\nwait 150\n+moveup\nwait 5\n-moveup\nwait 100\n+moveright\nwait 100\n-moveright\n-forward\nwait 60\nsnapinfo\ndisconnect\nquit\n' >"$OUT/client/main/live.cfg"
(cd "$CLIENT_BASE" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland exec timeout 60 "$ENGINE" +set fs_homepath "$OUT/client" +set r_lowpower 1 +set name libcod1_test \
	+set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$PORT +exec live.cfg) >"$OUT/client.log" 2>&1 &
CLIENT=$! # the timeout wrapper; the game is its child
for i in $(seq 20); do grep -q gamestate "$OUT/client.log" && break; sleep 1; done
during=$(players $PORT)
sleep 2
XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 grim "$OUT/client.png"
for i in $(seq 60); do grep -q "^disconnected" "$OUT/client.log" && break; sleep 1; done
sleep 1
after=$(players $PORT)

check "handshake + gamestate" 'grep -q "gamestate: map mp_harbor, gametype dm" "$OUT/client.log"'
check "listed by the server while connected" 'echo "$during" | grep -q libcod1_test'
check "in the world (usercmds accepted: ping not 999)" 'echo "$during" | grep -q "^0 [0-9]\{1,3\} \"libcod1_test\"" && ! echo "$during" | grep -q " 999 "'
check "snapshots: 50+ received, our own name in the client states" 'grep -qE "^snapshot [0-9]+: server time [0-9]+, ([5-9][0-9]|[0-9]{3,}) received" "$OUT/client.log" && grep -q "^client 0: libcod1_test" "$OUT/client.log"'
check "renders the map from the player's view (screenshot not flat)" 'grep -q "^R_LoadWorld: mp_harbor" "$OUT/client.log" && [ -f "$OUT/client.png" ] && awk "BEGIN { exit !($(magick "$OUT/client.png" -colorspace gray -format "%[fx:standard_deviation]" info:) > 0.05) }"'
# (the script lasts ~185 snapshots, one check each once spawned)
check "prediction: 150+ checks against the server, no miss" 'grep -qE "^prediction: (1[5-9][0-9]|[2-9][0-9]{2}|[0-9]{4,}) checked, 0 missed" "$OUT/client.log"'
check "gone after disconnect (reliable command decoded)" '! echo "$after" | grep -q libcod1_test'
exit $fails
