#!/bin/sh
# The killcam: an original MP 1.1 dedicated server (devmap mp_harbor dm), our client as the killer
# (driven through --console) and a victim, both moved face to face; the killer fires until the
# server logs the kill, and the victim's screen is grabbed in the killcam (the killer's archived
# view, the script's bars and texts, our body with headiconYouInKillCam). Ours as the victim, then
# the original. Writes build/killcam/{ours,orig,side}.png; prints the RMSE.
# usage: [MAX_RMSE=x] tests/killcam_compare.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/killcam
PORT=28971
rm -rf "$OUT" && mkdir -p "$OUT/orig/main" "$OUT/ours/main" "$OUT/killer"
start_sway 640x480 k
start_keyboard
SERVER= GAME= KILLER=
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 \
	+set sv_pure 0 +set net_port $PORT +set g_gametype dm +devmap mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do oob $PORT getstatus >/dev/null && break; sleep 1; done
round() { # $1: ours/orig; the victim is up and at its spot: the killer joins, moves, fires until a kill
	mkfifo "$R/killer.$1"
	(cd "$MP11" && exec timeout 120 "$REPO/build/libcod1" --console +set fs_homepath "$OUT/killer" +set r_headless 1 \
		+set name libcod1_killer +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$PORT) <"$R/killer.$1" >"$OUT/killer.$1.log" 2>&1 &
	KILLER=$!
	exec 8>"$R/killer.$1"
	sleep 10
	echo "cmd setviewpos -10700 -7440 10 180" >&8
	sleep 10 # the killcam replays the last 9 s: only the moved killer in it
	for i in $(seq 10); do
		sleep 2
		echo "+attack" >&8; sleep 0.1; echo "-attack" >&8
		sleep 0.5
		[ "$(players $PORT | awk '/libcod1_killer/ { print $1 }')" = 1 ] && break
	done
	sleep 3.5 # the killcam starts 2 s after the death
	grim "$OUT/$1.png"
	if [ "$1" = ours ]; then echo quit >&9; else wtype q; fi # leave cleanly: a killed client stays until it times out
	echo quit >&8
	exec 8>&-
	sleep 1
	kill -9 $KILLER $GAME 2>/dev/null; wait $KILLER $GAME 2>/dev/null
	rm -f "$R/killer.$1"
}
mkfifo "$R/victim"
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec "$REPO/build/libcod1" --console +set fs_homepath "$OUT/ours" +set r_lowpower 1 +set r_width 640 \
	+set r_height 480 +set r_fullscreen 0 +set name libcod1_victim +set cl_team allies +set cl_weapon ppsh_mp +connect 127.0.0.1:$PORT) \
	<"$R/victim" >"$OUT/ours.log" 2>&1 &
GAME=$!
exec 9>"$R/victim"
sleep 12
echo "cmd setviewpos -11000 -7440 10 0" >&9
round ours
exec 9>&-
printf 'bind p "setviewpos -11000 -7440 10 0"\nbind q quit\n' >"$OUT/orig/main/kc.cfg"
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/orig" \
	+set com_introplayed 1 +set r_mode 3 +set name libcod1_victim +exec kc.cfg +connect 127.0.0.1:$PORT) >"$OUT/orig.log" 2>&1 &
GAME=$!
for i in $(seq 60); do grep -q "CL_InitCGame" "$OUT/orig.log" && break; sleep 1; done
sleep 4
wtype 1 # Russian
sleep 2
wtype 2 # the second weapon (PPSh)
sleep 6
wtype p
round orig
magick "$OUT/orig.png" "$OUT/ours.png" +append "$OUT/side.png"
rmse=$(magick compare -metric RMSE "$OUT/orig.png" "$OUT/ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "killcam_compare: RMSE $rmse"
[ -z "$MAX_RMSE" ] || awk "BEGIN { exit !($rmse <= $MAX_RMSE) }"
