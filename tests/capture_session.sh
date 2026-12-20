#!/bin/sh
# Records a network fixture of a playing original client: the original MP 1.1 dedicated server
# (the loader, devmap: setviewpos) on mp_harbor S&D, our client on the allies with a PPSh (the
# round starts; driven through --console), and the original client (LIBCOD1_NETLOG) joining German
# with the first weapon. Both are moved face to face 300 units apart in the yard, ours fires two
# short bursts (damage, not a kill), then the original runs fixtures/session_play.cfg: shots, ADS,
# reload, melee, moves, a grenade, a kill. The capture covers the paths a spectator's doesn't:
# ammo and clip, weapon state, objectives, server HUD elements, damage, death. Check it with build/net_capture <out.log> -v.
# usage: tests/capture_session.sh <out.log>
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
LOG=$(realpath -m "${1:?out.log}")
export SDL_AUDIO_DRIVER=dummy # never the speakers
MP11=$(tests/stock.sh)
OUT=$REPO/build/capture-session
PORT=28976
rm -rf "$OUT" && mkdir -p "$OUT/home/main"
start_sway 640x480 n
start_keyboard
GAME= BOT=

(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" \
	+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
	+set g_gametype sd +devmap mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do
	oob $PORT getstatus >/dev/null && break
	sleep 1
done

mkfifo "$R/enemy"
(cd "$MP11" && exec timeout 120 "$REPO/build/libcod1" --console +set fs_homepath "$OUT/enemy" +set r_headless 1 \
	+set name libcod1_enemy +set cl_team allies +set cl_weapon ppsh_mp +connect 127.0.0.1:$PORT) <"$R/enemy" >"$OUT/enemy.log" 2>&1 &
BOT=$!
exec 8>"$R/enemy"

cp tests/fixtures/session_play.cfg "$OUT/home/main/play.cfg"
printf 'bind f "exec play.cfg"\nbind q quit\nbind p "setviewpos -11000 -7440 10 0"\n' >"$OUT/home/main/capture.cfg"
(cd "$MP11" && LIBCOD1_NETLOG="$LOG" LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec \
	"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" +set com_introplayed 1 +set r_mode 3 \
	+set name libcod1_capture +exec capture.cfg +connect 127.0.0.1:$PORT) >"$OUT/client.log" 2>&1 &
GAME=$!
t=0
while [ $t -lt 60 ] && ! grep -q "CL_InitCGame" "$OUT/client.log"; do sleep 1; t=$((t + 1)); done
sleep 4
wtype 2 # German
sleep 2
wtype 1 # the first weapon
sleep 6
wtype p # into the yard, facing ours
echo "cmd setviewpos -10700 -7440 10 180" >&8
sleep 3
for burst in 1 2; do echo "+attack" >&8; sleep 0.15; echo "-attack" >&8; sleep 2; done
wtype f # the script: ~35 s
sleep 40
wtype q # a clean disconnect
sleep 2
kill -9 $GAME 2>/dev/null
wait $GAME 2>/dev/null
echo "$(wc -l <"$LOG") datagrams in $LOG"
