#!/bin/sh
# The server's drop message: an original MP 1.1 dedicated server kicks the client (rcon clientkick),
# for ours and then for the original client, each in a headless sway; the screens (main menu with
# the error popup) are compared. Writes build/drop/{ours,orig,side}.png; prints the RMSE.
# usage: [MAX_RMSE=x] tests/drop_compare.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/drop
PORT=28974
rm -rf "$OUT" && mkdir -p "$OUT/orig/main" "$OUT/ours/main"
start_sway 640x480 d
SERVER= GAME=
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 \
	+set sv_pure 0 +set net_port $PORT +set rconPassword droptest +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do oob $PORT getstatus >/dev/null && break; sleep 1; done
kick() { # wait until the server lists a player, kick it, let the popup come up, grab the screen
	for i in $(seq 40); do players $PORT | grep -q '"' && break; sleep 1; done
	sleep 12 # past the loading screen
	oob $PORT "rcon droptest clientkick 0" >/dev/null
	sleep 4
	grim "$OUT/$1.png"
}
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec "$REPO/build/libcod1" +set fs_homepath "$OUT/ours" +set r_lowpower 1 +set r_width 640 +set r_height 480 \
	+set r_fullscreen 0 +set name libcod1_drop +connect 127.0.0.1:$PORT) >"$OUT/ours.log" 2>&1 &
GAME=$!
kick ours
kill -9 $GAME; wait $GAME 2>/dev/null
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/orig" \
	+set com_introplayed 1 +set r_mode 3 +set name libcod1_drop +connect 127.0.0.1:$PORT) >"$OUT/orig.log" 2>&1 &
GAME=$!
kick orig
kill -9 $GAME; wait $GAME 2>/dev/null
magick "$OUT/orig.png" "$OUT/ours.png" +append "$OUT/side.png"
rmse=$(magick compare -metric RMSE "$OUT/orig.png" "$OUT/ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "drop_compare: RMSE $rmse"
[ -z "$MAX_RMSE" ] || awk "BEGIN { exit !($rmse <= $MAX_RMSE) }"
