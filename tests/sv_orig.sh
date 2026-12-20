#!/bin/sh
# The original MP 1.1 client (the loader, headless sway) on our server (the 32-bit rig, build/libcod1_32,
# running the original game module): connect, gamestate, the team and weapon menus, spawn, the
# view (screenshot in build/sv_orig/client.png), a clean disconnect.
# usage: tests/sv_orig.sh [map]
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:-mp_harbor} PORT=28995 OUT=$REPO/build/sv_orig
MP11=$(tests/stock.sh)
rm -rf "$OUT" && mkdir -p "$OUT/home/main"
(cd "$MP11" && SDL_AUDIO_DRIVER=dummy SDL_VIDEODRIVER=dummy exec timeout 120 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/server" \
	+set r_headless 1 +set net_port $PORT +set g_gametype dm +set developer 1 +map "$MAP") >"$OUT/server.log" 2>&1 &
SERVER=$!
start_sway 640x480 o
start_keyboard
sleep 4
LOG=$OUT/client.log
printf 'bind o "viewpos; screenshot"\nbind q quit\n' >"$OUT/home/main/orig.cfg"
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 exec timeout 100 \
	"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" +set com_introplayed 1 +set r_mode 3 \
	+set name orig_client +exec orig.cfg +connect 127.0.0.1:$PORT) >"$LOG" 2>&1 &
GAME=$!
t=0
while [ $t -lt 60 ] && ! grep -q "CL_InitCGame" "$LOG"; do sleep 1; t=$((t + 1)); done
sleep 5
wtype 2 # a team
sleep 2
wtype 1 # the first weapon
sleep 5
wtype -k o
sleep 3
wtype -k q
sleep 3
fails=0
shot=$(ls "$OUT"/home/main/screenshots/*.tga 2>/dev/null | head -1)
[ -n "$shot" ] && magick "$shot" "$OUT/client.png"
check "gamestate loaded (CL_InitCGame)" 'grep -q CL_InitCGame "$LOG"'
check "in the world (server: CS_ACTIVE)" 'grep -q "Going from CS_PRIMED to CS_ACTIVE for orig_client" "$OUT/server.log"'
check "no drop or error on the client" '! grep -qiE "ERROR|EXE_DISCONNECTED|dropped|unimplemented" "$LOG"'
check "no error on the server" '! grep -qiE "^ERROR|unimplemented" "$OUT/server.log"'
check "spawned (viewpos printed)" 'grep -qE "^\(-?[0-9]+ -?[0-9]+ -?[0-9]+\) : -?[0-9]+" "$LOG"'
check "screenshot not flat" '[ -f "$OUT/client.png" ] && awk "BEGIN { exit !($(magick "$OUT/client.png" -colorspace gray -format "%[fx:standard_deviation]" info:) > 0.05) }"'
check "disconnected cleanly" 'grep -q "orig_client.*disconnected\|EXE_DISCONNECTED\|disconnected" "$OUT/server.log"'
exit $fails
