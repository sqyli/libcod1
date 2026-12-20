#!/bin/sh
# Our engine's sound (build/libcod1), recorded through SDL's disk audio driver (never the speakers):
#   menu: the main menu (+ui_open main) plays music_mainmenu (a looping mp3 stream), a click plays
#         mouse_click; the recording must not be silent
#   game: an original dedicated server (mp_harbor), ours joins, walks and fires: the map's ambient
#         track (configstring 3), footsteps and the rifle (with developer 1 each start is logged),
#         then a local shell shock (cg_shellshock 2 default): its loop and its end sound
# Output in build/sound/ (*.log, *.raw: s16 stereo 44.1 kHz).
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MP11=$(tests/stock.sh)
OUT=$REPO/build/sound
PORT=28985
rm -rf "$OUT" && mkdir -p "$OUT/menu/main" "$OUT/game/main" "$OUT/server"
start_sway 640x480 s
export XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=disk
unset DISPLAY
start_keyboard
start_pointer
GAME= SERVER=

fails=0

# the main menu: its music, then a click on Options (mouse_over, mouse_click)
(cd "$MP11" && SDL_AUDIO_DISK_OUTPUT_FILE="$OUT/menu.raw" exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/menu" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set developer 1 +ui_open main) >"$OUT/menu.log" 2>&1 &
GAME=$!
sleep 5
python3 tests/input.py "$OUT/menu.log" "click:400,287"
sleep 2
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
check "menu: music_mainmenu streams" 'grep -q "^play music_mainmenu (music/mainmenu1.mp3)" "$OUT/menu.log"'
check "menu: the click plays mouse_click" 'grep -q "^play mouse_click" "$OUT/menu.log"'
check "menu: audio not silent (peak $(peak "$OUT/menu.raw"))" '[ "$(peak "$OUT/menu.raw")" -ge 200 ]'

# a game: the ambient track, our footsteps and shots
(cd "$MP11" && SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 \
	+set sv_pure 0 +set net_port $PORT +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
wait_server $PORT
printf 'wait 400\n+forward\nwait 100\n-forward\nwait 50\n+attack\nwait 5\n-attack\nwait 150\ncg_shellshock 2 default\nwait 900\ndisconnect\nquit\n' >"$OUT/game/main/sound.cfg"
(cd "$MP11" && SDL_AUDIO_DISK_OUTPUT_FILE="$OUT/game.raw" exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/game" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set developer 1 +set name libcod1_sound +set cl_team axis \
	+set cl_weapon kar98k_mp +connect 127.0.0.1:$PORT +exec sound.cfg) >"$OUT/game.log" 2>&1 &
GAME=$!
for i in $(seq 60); do grep -q "^disconnected" "$OUT/game.log" && break; sleep 1; done
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
check "game: the map's ambient track (ambient_mp_harbor)" 'grep -q "^play ambient_mp_harbor" "$OUT/game.log"'
check "game: our footsteps" 'grep -q "^play step_run_" "$OUT/game.log"'
check "game: the rifle (weap_kar98k_fire)" 'grep -q "^play weap_kar98k_fire" "$OUT/game.log"'
check "game: shell shock loop (shellshock_loop)" 'grep -q "^play shellshock_loop" "$OUT/game.log"'
check "game: shell shock end (shellshock_end)" 'grep -q "^play shellshock_end " "$OUT/game.log"'
check "game: audio not silent (peak $(peak "$OUT/game.raw"))" '[ "$(peak "$OUT/game.raw")" -ge 200 ]'
exit $fails
