#!/bin/sh
# A mounted gun: an original MP 1.1 dedicated server (devmap mp_carentan dm); the client is moved
# behind carentan's MG42 and uses it, then its view on the gun is grabbed (TURN=1: after turning to
# the gun's left arc limit). Ours, then the original.
# Writes build/mounted/{ours,orig,side}.png; prints the RMSE.
# usage: [MAX_RMSE=x] tests/mounted_compare.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/mounted
PORT=28969
rm -rf "$OUT" && mkdir -p "$OUT/orig/main" "$OUT/ours/main"
start_sway
start_keyboard
SERVER= GAME=
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 \
	+set sv_pure 0 +set net_port $PORT +set g_gametype dm +devmap mp_carentan) >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do oob $PORT getstatus >/dev/null && break; sleep 1; done
POS="1745 1868 8 229"
mkfifo "$R/in"
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec "$REPO/build/libcod1" --console +set fs_homepath "$OUT/ours" +set r_lowpower 1 +set r_width 640 \
	+set r_height 480 +set r_fullscreen 0 +set name libcod1_gunner +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$PORT) \
	<"$R/in" >"$OUT/ours.log" 2>&1 &
GAME=$!
exec 8>"$R/in"
sleep 14
echo "cmd setviewpos $POS" >&8; sleep 2
echo "+activate" >&8; sleep 0.2; echo "-activate" >&8; sleep 3
[ -n "$TURN" ] && { echo "+left" >&8; sleep 1.5; echo "-left" >&8; sleep 1; }
echo viewpos >&8; sleep 0.5
grim "$OUT/ours.png"
echo quit >&8; exec 8>&-; sleep 1
kill -9 $GAME 2>/dev/null; wait $GAME 2>/dev/null
printf 'bind p "setviewpos %s"\nbind q quit\nbind l +left\nbind o viewpos\n' "$POS" >"$OUT/orig/main/mg.cfg"
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/orig" \
	+set com_introplayed 1 +set r_mode 3 +set name libcod1_gunner +exec mg.cfg +connect 127.0.0.1:$PORT) >"$OUT/orig.log" 2>&1 &
GAME=$!
for i in $(seq 60); do grep -q "CL_InitCGame" "$OUT/orig.log" && break; sleep 1; done
sleep 4
wtype 2 # German
sleep 2
wtype 1 # the first weapon
sleep 6
wtype p; sleep 2
wtype f; sleep 3 # +activate
[ -n "$TURN" ] && { wtype -P l; sleep 1.5; wtype -p l; sleep 1; }
wtype o; sleep 0.5
grim "$OUT/orig.png"
wtype q; sleep 1
kill -9 $GAME 2>/dev/null; wait $GAME 2>/dev/null
echo "mounted_compare: cameras: original $(grep -a "^(" "$OUT/orig.log" | tail -1), ours $(grep -aE "^-?[0-9]+ -?[0-9]+ -?[0-9]+ -?[0-9]+ -?[0-9]+$" "$OUT/ours.log" | tail -1)"
magick "$OUT/orig.png" "$OUT/ours.png" +append "$OUT/side.png"
rmse=$(magick compare -metric RMSE "$OUT/orig.png" "$OUT/ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "mounted_compare: RMSE $rmse"
[ -z "$MAX_RMSE" ] || awk "BEGIN { exit !($rmse <= $MAX_RMSE) }"
