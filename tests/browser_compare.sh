#!/bin/sh
# The server browser: the original MP 1.1 client (the loader) and ours, each from its main menu
# (ours: +ui_open main), Join Game, a new favorite for an original dedicated server started here,
# Refresh List; then the browser lists the server. Same clicks (UI coordinates) in both, 640x480;
# prints the RMSE and writes build/browser/<NAME>-{orig,ours,side}.png.
# CLICK: other clicks from the main menu instead, "x,y[;x,y...]" (tests/input.py); NAME: the output's name.
# MORE: clicks after those (with the server). OURS_ARGS: more arguments for ours.
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
OUT=$REPO/build/browser
MP11=$(tests/stock.sh)
PORT=28983
NAME=${NAME:-browser}
rm -rf "$OUT/home" "$OUT/home-ours" "$OUT/server" && mkdir -p "$OUT/home/main" "$OUT/home-ours/main" "$OUT/server"
start_sway 640x480 b
start_keyboard
start_pointer
GAME=

if [ -z "$CLICK" ]; then # the browser's server (the option tabs need none)
	(cd "$MP11" && SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" \
		+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
		+set sv_hostname libcod1_browser +set g_gametype dm +map mp_harbor) >"$OUT/server.log" 2>&1 &
	SERVER=$!
	wait_server $PORT
fi

# the main menu's Join Game, New Favorite, its OK, the message's OK, Refresh List
CLICK=${CLICK:-"400,197;320,117;265,347;322,267;320,57${MORE:+;$MORE}"}
FAV="+set ui_netSource 2 +set ui_favoriteName libcod1 +set ui_favoriteAddress 127.0.0.1:$PORT"

(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 exec \
	"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" +set com_introplayed 1 +set r_mode 3 $FAV) >"$OUT/$NAME-orig.log" 2>&1 &
GAME=$!
t=0
while [ $t -lt 60 ] && ! grep -q "Common Initialization Complete" "$OUT/$NAME-orig.log"; do sleep 1; t=$((t + 1)); done
sleep 5
python3 tests/input.py "$OUT/$NAME-orig.log" "click:$CLICK"
sleep 3
grim "$OUT/$NAME-orig.png"
kill -9 $GAME 2>/dev/null
wait $GAME 2>/dev/null

(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout 120 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-ours" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set rate 5000 $FAV $OURS_ARGS +ui_open main) >"$OUT/$NAME-ours.log" 2>&1 &
GAME=$!
sleep 4
python3 tests/input.py "$OUT/$NAME-ours.log" "click:$CLICK"
sleep 3
grim "$OUT/$NAME-ours.png"
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
magick "$OUT/$NAME-orig.png" "$OUT/$NAME-ours.png" +append "$OUT/$NAME-side.png"
rmse=$(magick compare -metric RMSE "$OUT/$NAME-orig.png" "$OUT/$NAME-ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "browser_compare: $NAME: RMSE $rmse"
if [ -n "$MAX_RMSE" ] && awk "BEGIN { exit !($rmse > $MAX_RMSE) }"; then
	echo "FAIL browser_compare: RMSE $rmse > $MAX_RMSE (build/browser/$NAME-side.png)"
	exit 1
fi
