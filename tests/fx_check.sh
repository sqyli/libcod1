#!/bin/sh
# Effects check: our client plays on an original dedicated server (devmap: cheats for setviewpos)
# and fires a weapon at a wall from a setviewpos; shots of the burst (muzzle flash, impacts,
# brass) and after it (smoke, marks) go to build/fx/<map>-{fire,after}.png. Fails when no effect
# spawned (fxinfo) or the log has an effect load error.
# ORIG=1: the original client first, the same way (keys), for build/fx/<map>-side-{fire,after}.png.
# MOUNT=1: first use (+activate) what is in front: a mounted gun at the camera fires instead.
# TRAIL=1: the MP44 becomes the panzerfaust with a projTrailEffect (loose files in every home; no stock
# weapon has a trail and no MP map registers the panzerfaust): the rocket's trail on both clients
# (build/fx/<map>-side-trail.png; the puffs of fx/test/libcod1_puff). The emitter needs useModel: without
# it the original's bolted emitter flings its effects off the map (docs/quirks.md). LOOKUP=<frames> of +lookup first.
# usage: tests/fx_check.sh [map x y z yaw [weapon]]
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:-mp_harbor} X=${2:--10008} Y=${3:--8696} Z=${4:-224} YAW=${5:-0} WEAPON=${6:-mp44_mp}
export SDL_AUDIO_DRIVER=dummy # never on the speakers
OUT=$REPO/build/fx
MP11=$(tests/stock.sh)
PORT=28981
rm -rf "$OUT" && mkdir -p "$OUT/home/main"
if [ -n "$TRAIL" ]; then
	for h in server orig home; do
		mkdir -p "$OUT/$h/main/weapons/mp" "$OUT/$h/main/fx/test"
		unzip -p "$MP11/main/pak0.pk3" weapons/mp/panzerfaust_mp | # altWeapon kept: mp44_semi_mp names mp44_mp back
			sed -e 's|\\projTrailEffect\\\\|\\projTrailEffect\\fx/test/libcod1_trail.efx\\|' -e 's|\\altWeapon\\\\|\\altWeapon\\mp44_semi_mp\\|' >"$OUT/$h/main/weapons/mp/mp44_mp"
		printf 'Emitter\n{\n\tflags emitFx relative useModel\n\tlife 4000\n\tdensity 16\n\tmodels\n\t[\n\t\txmodel/weapon_panzerfaust_rocket\n\t]\n\temitfx\n\t[\n\t\tfx/test/libcod1_puff\n\t]\n}\n' \
			>"$OUT/$h/main/fx/test/libcod1_trail.efx"
		printf 'Particle\n{\n\tflags useAlpha\n\tlife 3000\n\trgb\n\t{\n\t\tstart 1 1 1\n\t\tend 1 1 1\n\t}\n\tsize\n\t{\n\t\tstart 20\n\t\tend 20\n\t}\n\tshaders\n\t[\n\t\tgfx/effects/explosion/smokeplume1\n\t]\n}\n' \
			>"$OUT/$h/main/fx/test/libcod1_puff.efx"
	done
	grep -q 'projTrailEffect\\fx/test' "$OUT/home/main/weapons/mp/mp44_mp" || { echo "FAIL fx_check: trail mod"; exit 1; }
fi
start_sway 640x480 f
start_keyboard
GAME=

(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" \
	+set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 0 +set net_port $PORT \
	+set g_gametype dm +devmap "$MAP") >"$OUT/server.log" 2>&1 &
SERVER=$!
for i in $(seq 40); do
	oob $PORT getstatus >/dev/null && break
	sleep 1
done

BURST=${BURST:-1} # seconds of fire
# the same keys for both: p moves the camera (twice: the first may come before the spawn), f fires
# for BURST seconds (frames at com_maxfps 85: a held key floods SDL with repeats in the headless sway)
FIRE="+attack; wait $(awk "BEGIN { print int($BURST * 85) }"); -attack"
[ -n "$TRAIL" ] && LOOKUP=${LOOKUP:-25} # into the sky: the whole trail in view
[ -n "$LOOKUP" ] && FIRE="+lookup; wait $LOOKUP; -lookup; wait 20; $FIRE"
[ -n "$MOUNT" ] && FIRE="+activate; wait 10; -activate; wait 150; $FIRE"
# SUN=1: no shots; at the spot in noclip (held in the air), LOOKUP frames up: the sun's flare, glare
# and blind (scripts/<map>.sun), shots 1.5 s and 3 s after (the fades)
[ -n "$SUN" ] && FIRE="@setviewpos $X $Y $Z $YAW; @noclip; wait 60; +lookup; wait ${LOOKUP:-0}; -lookup" BURST=1.5
burst() { # <name>
	wtype -k p; sleep 1.5; wtype -k p; sleep 1.5
	wtype -k f
	sleep ${MOUNT:+2}${SUN:+2}.6 # mounting takes ~1.8 s; the sun's flare fades in over 1 s
	grim "$OUT/$MAP-$1fire.png"
	[ -n "$TRAIL" ] && { sleep 0.3; grim "$OUT/$MAP-$1trail.png"; }
	sleep $BURST
	grim "$OUT/$MAP-$1after.png"
}
if [ -n "$ORIG" ]; then
	mkdir -p "$OUT/orig/main"
	printf 'bind p "setviewpos %s %s %s %s"\nbind f "%s"\nbind q quit\n' "$X" "$Y" "$Z" "$YAW" "$(echo "$FIRE" | sed 's/@//g')" >"$OUT/orig/main/fx.cfg"
	(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 exec ${ORIG_GDB:+gdb -q -batch -x "$ORIG_GDB" --args} \
		"$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/orig" +set com_introplayed 1 +set r_mode 3 \
		+set name libcod1_fx +exec fx.cfg +connect 127.0.0.1:$PORT) >"$OUT/orig.log" 2>&1 &
	GAME=$!
	t=0
	while [ $t -lt 60 ] && ! grep -q "CL_InitCGame" "$OUT/orig.log"; do sleep 1; t=$((t + 1)); done
	sleep 4
	wtype 2 # German
	sleep 2
	wtype 3 # the MP44 (weapon_german.menu: 3)
	sleep 4
	burst orig-
	wtype -k q
	sleep 2
	kill -9 $GAME 2>/dev/null
	wait $GAME 2>/dev/null
	GAME=
fi

printf 'bind p "cmd setviewpos %s %s %s %s"\nbind f "%s"\nbind o "fxinfo; echo DONE"\n' "$X" "$Y" "$Z" "$YAW" "$(echo "$FIRE" | sed 's/@/cmd /g')" >"$OUT/home/main/fx.cfg"
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout 90 "$REPO/build/libcod1" +set fs_homepath "$OUT/home" \
	+set r_lowpower 1 +set r_width 640 +set r_height 480 +set name libcod1_fx +set developer ${DEV:-0} $OURS_ARGS +set cl_team axis +set cl_weapon "$WEAPON" \
	+connect 127.0.0.1:$PORT +exec fx.cfg) >"$OUT/ours.log" 2>&1 &
GAME=$!
LOG=$OUT/ours.log
t=0
while [ $t -lt 300 ] && ! grep -q "^player: origin\|first snapshot" "$LOG"; do sleep 0.2; t=$((t + 1)); done
sleep 6
burst ""
wtype -k o
while [ $t -lt 400 ] && ! grep -q "^DONE" "$LOG"; do sleep 0.2; t=$((t + 1)); done
kill $GAME 2>/dev/null
wait $GAME 2>/dev/null
if [ -n "$ORIG" ]; then
	magick "$OUT/$MAP-orig-fire.png" "$OUT/$MAP-fire.png" +append "$OUT/$MAP-side-fire.png"
	[ -n "$TRAIL" ] && magick "$OUT/$MAP-orig-trail.png" "$OUT/$MAP-trail.png" +append "$OUT/$MAP-side-trail.png"
	magick "$OUT/$MAP-orig-after.png" "$OUT/$MAP-after.png" +append "$OUT/$MAP-side-after.png"
fi
info=$(grep "^fx: " "$LOG" | tail -1)
echo "fx_check: $MAP $WEAPON: $info (build/fx/$MAP-fire.png, -after.png)"
grep "Effect file load failed\|no entry for effect type\|unknown impact type" "$LOG" && { echo "FAIL fx_check: effect load errors"; exit 1; }
spawned=$(echo "$info" | sed -n 's/.*, \([0-9]*\) spawned/\1/p')
[ -n "$SUN" ] || [ "${spawned:-0}" -gt 0 ] || { echo "FAIL fx_check: no effect spawned (build/fx/ours.log)"; exit 1; }
if [ -n "$SUN" ]; then # the flare and glare: the middle of the view near white (the sky alone is greyer)
	lit=$(magick "$OUT/$MAP-fire.png" -crop 200x200+220+140 -colorspace gray -threshold 90% -format '%[fx:mean]' info:)
	echo "fx_check: sun: $lit of the middle near white"
	awk "BEGIN { exit !($lit > 0.2) }" || { echo "FAIL fx_check: no sun flare ($OUT/$MAP-side-fire.png)"; exit 1; }
fi
if [ -n "$TRAIL" ]; then # the puffs (white, constant) in the middle of the shot 0.3 s after the fire one
	lit=$(magick "$OUT/$MAP-trail.png" -crop 200x200+220+140 -colorspace gray -threshold 50% -format '%[fx:mean]' info:)
	echo "fx_check: trail: $lit of the middle lit (no trail: ~0.002)"
	awk "BEGIN { exit !($lit > 0.01) }" || { echo "FAIL fx_check: no trail"; exit 1; }
fi
exit 0
