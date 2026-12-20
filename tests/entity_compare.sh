#!/bin/sh
# Entity check: the original MP 1.1 client (the loader) and ours spectate the same original
# dedicated server (devmap: cheats for setviewpos), one after the other, from the same camera;
# 640x480, no HUD or gun. Prints the RMSE and writes build/entity/<map>-<gt>-{orig,ours,side}.png. RES=WxH: the output's size (default 640x480).
# usage: tests/entity_compare.sh <map> <gametype> <x> <y> <z> [yaw]
# DROP=<weapon>: first our client joins with that weapon and dies (kill); the camera is then
# where it died, raised by z, facing the dropped weapon (x y yaw unused).
# STAND=<weapon>: our client joins with that weapon and stays at its spawn; the camera is x units
# in front of it, raised by z, facing it (y yaw unused); STAND_CMDS: its commands after spawning
# (setangles is relative to the spawn yaw).
# VIEW=1: both clients play (German, the first weapon of the menu, ours cl_weapon kar98k_mp) and
# compare their first-person view (gun included) from the setviewpos.
# WEAPON / WEAPON_KEY (with VIEW=1): another weapon for both (ours cl_weapon, the original's German
# weapon menu key), e.g. WEAPON=kar98k_sniper_mp WEAPON_KEY=4. ADS=1: both aim down the sight
# (+speed) before the shot.
# EXTRA_PAK=<file.pk3>: a custom map's pak for the server and the original (main/), ours as a
# download (main/downloads/: shown while the server references it).
# SCORES=1: the scoreboard held up (+scores) in both.
# MENU=1 (with HUD=1): the team menu the server opens on connect stays up in both (the original's
# camera moved through its console);
# MENU_KEYS: keys typed into both then, one every 2 s (MENU_KEYS=2: German, then the weapon menu);
# MENU_CLICK: then menu clicks in UI coordinates, "x,y[;x,y...]" (tests/input.py, the suite's pointer).
# RIG=1: the server is ours (build/libcod1_32; LIBCOD1_ORIGGAME=1: with the original game DLL).
# ORIG_ARGS / OURS_ARGS / SERVER_ARGS: more arguments for the original / our client / the server.
# MSG=1 (with VIEW=1 HUD=1): after the setviewpos each says something and kills itself: the chat
# line, the kill feed and the death view (third person behind the corpse, dead HUD) in the shot.
# Each client rolls its own death clip, so the corpses' poses may differ.
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:?map} GT=${2:?gametype} X=${3:?x} Y=${4:?y} Z=${5:?z} YAW=${6:-0}
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
OUT=$REPO/build/entity
MP11=$(tests/stock.sh)
PORT=28979
NAME=$MAP-$GT
rm -rf "$OUT/home" "$OUT/server" "$OUT/home-ours" && mkdir -p "$OUT/home/main" "$OUT/home-ours/main"
if [ -n "$EXTRA_PAK" ]; then
	mkdir -p "$OUT/server/main" "$OUT/home-ours/main/downloads"
	for d in "$OUT/server/main" "$OUT/home/main" "$OUT/home-ours/main/downloads"; do ln -s "$EXTRA_PAK" "$d/"; done
fi
start_sway ${RES:-640x480} e
start_keyboard
start_pointer
GAME=
PLAYER=

if [ -n "$RIG" ]; then
	(cd "$MP11" && SDL_VIDEODRIVER=dummy SDL_AUDIO_DRIVER=dummy exec "$REPO/build/libcod1_32" +set r_headless 1 \
		+set fs_homepath "$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
		+set g_gametype "$GT" $SERVER_ARGS +devmap "$MAP") >"$OUT/$NAME-server.log" 2>&1 &
else
	(cd "$MP11" && SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" \
		+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
		+set g_gametype "$GT" $SERVER_ARGS +devmap "$MAP") >"$OUT/$NAME-server.log" 2>&1 &
fi
SERVER=$!
for i in $(seq 40); do
	oob $PORT getstatus >/dev/null && break
	sleep 1
done

if [ -n "$DROP" ]; then
	mkdir -p "$OUT/home-drop/main"
	printf 'wait 300\ncmd kill\nwait 300\nsnapinfo\nquit\n' >"$OUT/home-drop/main/drop.cfg"
	(cd "$MP11" && exec timeout 30 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-drop" +set r_headless 1 \
		+set name libcod1_drop +set cl_team axis +set cl_weapon "$DROP" +connect 127.0.0.1:$PORT +exec drop.cfg) >"$OUT/$NAME-drop.log" 2>&1
	item=$(grep "^model entity .*$DROP\|^model entity xmodel/weapon_" "$OUT/$NAME-drop.log" | tail -1)
	[ -z "$item" ] && { echo "entity_compare: no dropped weapon (build/entity/$NAME-drop.log)"; exit 1; }
	set -- $(echo "$item" | sed 's/.* at \(-\{0,1\}[0-9]*\) \(-\{0,1\}[0-9]*\) .*/\1 \2/') \
		$(sed -n 's/^player: origin \([-0-9]*\)[.0-9]* \([-0-9]*\)[.0-9]* \([-0-9]*\).*/\1 \2 \3/p' "$OUT/$NAME-drop.log" | tail -1)
	X=$3 Y=$4 Z=$(($5 + Z)) YAW=$(awk "BEGIN { printf \"%d\", atan2($2 - $4, $1 - $3) * 180 / 3.14159265 }")
	echo "entity_compare: $item, camera $X $Y $Z"
fi

if [ -n "$STAND" ]; then
	mkdir -p "$OUT/home-stand/main"
	printf 'wait 300\nsnapinfo\n%s\n' "$STAND_CMDS" >"$OUT/home-stand/main/stand.cfg"
	(cd "$MP11" && exec timeout 120 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-stand" +set r_headless 1 \
		+set name libcod1_stand +set cl_team axis +set cl_weapon "$STAND" +connect 127.0.0.1:$PORT +exec stand.cfg) >"$OUT/$NAME-stand.log" 2>&1 &
	PLAYER=$!
	t=0
	while [ $t -lt 30 ] && ! grep -q "^player: origin" "$OUT/$NAME-stand.log"; do sleep 1; t=$((t + 1)); done
	set -- $(sed -n 's/^player: origin \([-0-9.]*\) \([-0-9.]*\) \([-0-9.]*\), yaw \([-0-9.]*\).*/\1 \2 \3 \4/p' "$OUT/$NAME-stand.log")
	[ $# -lt 4 ] && { echo "entity_compare: our player didn't spawn (build/entity/$NAME-stand.log)"; exit 1; }
	read X Y Z YAW <<-E
	$(awk "BEGIN { a = $4 * 3.14159265 / 180; printf \"%d %d %d %d\", $1 + $X * cos(a), $2 + $X * sin(a), $3 + $Z, $4 + 180 }")
	E
	echo "entity_compare: our player at $1 $2 $3 yaw $4, camera $X $Y $Z $YAW"
fi

# the original: Escape closes the team menu (spectator), p moves the camera, o logs it + screenshot
LOG=$OUT/$NAME-orig.log
printf 'bind p "setviewpos %s %s %s %s"\nbind o "viewpos; screenshot"\nbind q quit\nbind i +scores\nbind m \"say hello there\"\nbind n kill\nset ads +speed\nbind k "vstr ads"\n' "$X" "$Y" "$Z" "$YAW" >"$OUT/home/main/compare.cfg"
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 exec \
	"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" +set com_introplayed 1 +set r_mode 3 \
	+set name libcod1_entity +set cg_draw2D ${HUD:-0} +set cg_drawgun ${VIEW:-0} $ORIG_ARGS +exec compare.cfg +connect 127.0.0.1:$PORT) >"$LOG" 2>&1 &
GAME=$!
t=0
while [ $t -lt 60 ] && ! grep -q "CL_InitCGame" "$LOG"; do sleep 1; t=$((t + 1)); done
sleep 4
if [ -n "$VIEW" ]; then
	wtype 2 # German
	sleep 2
	wtype ${WEAPON_KEY:-1} # the first weapon
	sleep 4
elif [ -z "$MENU" ]; then
	wtype -k Escape
	sleep 1
fi
[ -z "$MENU" ] && { wtype -k p; sleep 2; }
[ -n "$SCORES" ] && { wtype -P i; sleep 3; }
[ -n "$ADS" ] && { wtype k; sleep 3; } # held: a vstr's +speed gets no release
[ -n "$MSG" ] && { sleep 1; wtype m; sleep 1.5; wtype n; sleep 1.5; } # sv_floodprotect: a command a second
if [ -n "$MENU" ]; then # keys go to the menu: the camera through the console, a grab of the output
	wtype -k grave; sleep 1; wtype "/setviewpos $X $Y $Z $YAW"; wtype -k Return; sleep 1; wtype -k grave; sleep 2
	for k in $(echo "$MENU_KEYS" | sed 's/./& /g'); do wtype -P "$k" -s 200 -p "$k"; sleep 2; done
	[ -n "$MENU_CLICK" ] && python3 tests/input.py "$LOG" "click:$MENU_CLICK"
	sleep 2
	grim "$OUT/$NAME-orig.png"
else
	wtype -k o
	sleep 2
	shot=$(ls "$OUT"/home/main/screenshots/*.tga 2>/dev/null | head -1)
	[ -z "$shot" ] && { echo "entity_compare: no screenshot from the original"; exit 1; }
	magick "$shot" "$OUT/$NAME-orig.png"
fi
wtype -k q # a clean disconnect: a killed client's player stays in the world until it times out
sleep 2
kill -9 $GAME 2>/dev/null
wait $GAME 2>/dev/null
pos=$(sed -n 's/^(\(-\{0,1\}[0-9.]* -\{0,1\}[0-9.]* -\{0,1\}[0-9.]*\)) : \(-\{0,1\}[0-9.]*\).*/\1 \2/p' "$LOG" | tail -1)

# ours: no team answer (spectator: Escape closes the menu), the same setviewpos through the server
SETPOS="cmd setviewpos $X $Y $Z $YAW"
printf 'wait %s\n%s\nwait 200\n%s\n%s\nwait 100\nviewpos\nsnapinfo\n' "${VIEW:+9}00" "$SETPOS" "$SETPOS" "${SCORES:++scores; wait 200}${ADS:++speed; wait 300}${MSG:+wait 100; cmd say hello there; wait 120; cmd kill; wait 60}" >"$OUT/home-ours/main/compare.cfg"
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout ${MENU:+1}60 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-ours" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set name libcod1_entity ${VIEW:++set cl_team axis +set cl_weapon ${WEAPON:-kar98k_mp}} +set cg_draw2D ${HUD:-0} $OURS_ARGS \
	+connect 127.0.0.1:$PORT +exec compare.cfg) >"$OUT/$NAME-ours.log" 2>&1 &
GAME=$!
t=0
if [ -z "$VIEW" ]; then # the team menu is up, as in the original: answered with keys or closed
	# the menu comes before the window: wait for the world (R_LoadWorld's line)
	while [ $t -lt 250 ] && ! { grep -q "^menu team_" "$OUT/$NAME-ours.log" && grep -q " materials, .* lightmaps" "$OUT/$NAME-ours.log"; }; do sleep 0.2; t=$((t + 1)); done
	sleep 2
	if [ -n "$MENU" ]; then
		for k in $(echo "$MENU_KEYS" | sed 's/./& /g'); do wtype -P "$k" -s 200 -p "$k"; sleep 2; done
		[ -n "$MENU_CLICK" ] && python3 tests/input.py "$OUT/$NAME-ours.log" "click:$MENU_CLICK"
	else
		wtype -k Escape
	fi
	sleep 2
fi
while [ $t -lt 250 ] && ! grep -q "^-\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]*$" "$OUT/$NAME-ours.log"; do sleep 0.2; t=$((t + 1)); done
grim "$OUT/$NAME-ours.png"
ours=$(grep "^-\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]* -\{0,1\}[0-9]*$" "$OUT/$NAME-ours.log" | tail -1)
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
magick "$OUT/$NAME-orig.png" "$OUT/$NAME-ours.png" +append "$OUT/$NAME-side.png"
rmse=$(magick compare -metric RMSE "$OUT/$NAME-orig.png" "$OUT/$NAME-ours.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
echo "entity_compare: $NAME, original camera ($pos), ours ($ours): RMSE $rmse"
if [ -n "$MAX_RMSE" ] && awk "BEGIN { exit !($rmse > $MAX_RMSE) }"; then
	echo "FAIL entity_compare: RMSE $rmse > $MAX_RMSE (build/entity/$NAME-side.png)"
	exit 1
fi
