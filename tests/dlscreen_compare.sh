#!/bin/sh
# The download screen: an original MP 1.1 dedicated server (sv_pure 1, sv_allowDownload 1) with a
# custom pak padded to 20 MB of incompressible data, each client on the stock install with an empty
# home and rate 5000 (minutes of download): ours, then the original, each grabbed 3 s after its
# download file appears (ours starts from the main menu: its window is up, as in a game). Writes build/dlscreen/{ours,orig,side}.png; prints the RMSE.
# usage: [MAX_RMSE=x] tests/dlscreen_compare.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/dlscreen
PORT=28972
rm -rf "$OUT" && mkdir -p "$OUT/pak" "$OUT/ours/main" "$OUT/orig/main"
cp -R "$MP11" "$OUT/srv"
unzip -qoC "$MP11/main/pak5.pk3" maps/mp/mp_harbor.gsc -d "$OUT/pak"
printf '\n// z_dlscreen\n' >>"$(find "$OUT/pak" -iname mp_harbor.gsc)"
python3 -c "import random; random.seed(1); open('$OUT/pak/padding.bin','wb').write(random.randbytes(20 << 20))"
(cd "$OUT/pak" && zip -qrDX0 "$OUT/srv/main/z_dlscreen.pk3" .)
start_sway 640x480 s
SERVER= GAME=
CLEANUP="$OUT/srv"
(cd "$OUT/srv" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 \
	+set sv_pure 1 +set sv_allowDownload 1 +set net_port $PORT +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do oob $PORT getstatus >/dev/null && break; sleep 1; done
grab() { # 3 s into the download (ours writes into main/downloads/, the original into main/)
	for i in $(seq 60); do [ -e "$OUT/$1/main/$2z_dlscreen.pk3.tmp" ] && break; sleep 0.5; done
	sleep 3
	grim "$OUT/$1.png"
	kill -9 $GAME; wait $GAME 2>/dev/null
}
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec "$REPO/build/libcod1" +set fs_homepath "$OUT/ours" +set r_lowpower 1 +set r_width 640 +set r_height 480 \
	+set r_fullscreen 0 +set cl_allowDownload 1 +set rate 5000 +ui_open main +connect 127.0.0.1:$PORT) >"$OUT/ours.log" 2>&1 &
GAME=$!
grab ours downloads/
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/orig" \
	+set com_introplayed 1 +set r_mode 3 +set cl_allowDownload 1 +set rate 5000 +connect 127.0.0.1:$PORT) >"$OUT/orig.log" 2>&1 &
GAME=$!
grab orig
rm -f "$MP11/__CoDMP"
magick "$OUT/orig.png" "$OUT/ours.png" +append "$OUT/side.png"
rmse=$(magick compare -metric RMSE "$OUT/orig.png" "$OUT/ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "dlscreen_compare: RMSE $rmse"
[ -z "$MAX_RMSE" ] || awk "BEGIN { exit !($rmse <= $MAX_RMSE) }"
