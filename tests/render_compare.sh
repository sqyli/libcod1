#!/bin/sh
# Renderer check: the original MP 1.1 (the loader) and our engine draw the same view of a map,
# 640x480, no HUD or gun; prints the RMSE and writes build/render/<map>-{orig,ours,side}.png.
# usage: [ORIG_GPU=nvidia] [EXTRA="+set r_zfar 600"] tests/render_compare.sh <map> <x> <y> <z> <yaw> (ORIG_GPU: the original on the NVIDIA card, its NV_register_combiners paths)
# The original spectates (Escape closes the team menu); a bound key runs setviewpos, another
# viewpos (the camera it really uses) and screenshot together; ours then renders that camera.
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:?map} X=${2:?x} Y=${3:?y} Z=${4:?z} YAW=${5:-0}
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
OUT=$REPO/build/render
MP11=$(tests/stock.sh)
mkdir -p "$OUT"
start_sway 640x480 c
start_keyboard

# the original; binds in a cfg (the command line splits at ';')
LOG=$OUT/$MAP-orig.log
mkdir -p "$OUT/home/main"
printf 'bind p "setviewpos %s %s %s %s"\nbind o "viewpos; screenshot"\n' "$X" "$Y" "$Z" "$YAW" >"$OUT/home/main/compare.cfg"
(cd "$MP11" && LIBCOD1_GPU=${ORIG_GPU:-default} SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 LIBCOD1_HORPLUS=${LIBCOD1_HORPLUS:-1} exec timeout 90 \
	"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" +set com_introplayed 1 +set r_mode 3 \
	+set cg_draw2D 0 +set cg_drawgun 0 +set cg_fov ${FOV:-80} +set sv_cheats 1 $EXTRA \
	+exec compare.cfg +devmap "$MAP") >"$LOG" 2>&1 &
GAME=$!
t=0
while [ $t -lt 60 ] && ! grep -q "CL_InitCGame" "$LOG"; do sleep 1; t=$((t + 1)); done
sleep 4
wtype -k Escape
sleep 1
[ -z "$NOTELEPORT" ] && wtype -k p
sleep 3 # a teleport throws the player forward (TeleportPlayer): let it settle
rm -rf "$OUT/home/main/screenshots"
wtype -k o
sleep 2
shot=$(ls "$OUT"/home/main/screenshots/*.tga 2>/dev/null | head -1)
[ -z "$shot" ] && { echo "render_compare: no screenshot from the original"; exit 1; }
magick "$shot" "$OUT/$MAP-orig.png"
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
# viewpos: "(x y z) : yaw" (the camera, view height included)
pos=$(sed -n 's/^(\(-\{0,1\}[0-9.]* -\{0,1\}[0-9.]* -\{0,1\}[0-9.]*\)) : \(-\{0,1\}[0-9.]*\).*/\1 \2/p' "$LOG" | tail -1)
[ -z "$pos" ] && { echo "render_compare: no viewpos from the original ($(tail -1 "$LOG"))"; exit 1; }

# ours, from the same camera
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout 20 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-ours" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set cg_fov ${FOV:-80} $EXTRA +viewmap "$MAP" $pos) >"$OUT/$MAP-ours.log" 2>&1 &
GAME=$!
sleep 6
grim "$OUT/$MAP-ours.png"
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
magick "$OUT/$MAP-orig.png" "$OUT/$MAP-ours.png" +append "$OUT/$MAP-side.png"
rmse=$(magick compare -metric RMSE "$OUT/$MAP-orig.png" "$OUT/$MAP-ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "render_compare: $MAP at $pos: RMSE $rmse"
# MAX_RMSE: fail above it (models aren't drawn yet: harbor's barrel and fence)
if [ -n "$MAX_RMSE" ] && awk "BEGIN { exit !($rmse > $MAX_RMSE) }"; then
	echo "FAIL render_compare: RMSE $rmse > $MAX_RMSE (build/render/$MAP-side.png)"
	exit 1
fi
