#!/bin/sh
# The `give` cheat on our dedicated server (build/libcod1_ded) against the original's (devmap
# mp_harbor): one of our clients spawns, dumps its snapshot, gives, dumps again. The playerstate
# changes (past the origin/time fields) and the server's ERROR line must be the same: a weapon not
# owned isn't picked up (touch mode 1), `give all` gets every weapon, `give ammo` drops the map
# ("game tried to register the item ...": Scr_Error outside a script, a plain ERR_DROP). g_dumpAnims 0
# on both: player 0's animation tree printed every frame (DObjDisplayAnim), the same lines.
# usage: tests/sv_give.sh [give args...] (default: the four cases)
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
OUT=$REPO/build/sv_give MP11=$(tests/stock.sh)
make -s build/libcod1_ded >/dev/null || exit 1
rm -rf "$OUT" && mkdir -p "$OUT"
start_sway 640x480 v
fails=0
[ $# -gt 0 ] || set -- mp44_mp panzerfaust_mp all ammo
ps_changes() { # <dir> <port>: the playerstate words past the origin/time fields that the give changed
	python3 -I - "$1" "$2" <<'EOF'
import sys
d, p = sys.argv[1:]
a, b = ([l.split() for l in open(f'{d}/{w}{p}.txt') if l.startswith('ps ')][0] for w in ('pre', 'post'))
print([(i, x, y) for i, (x, y) in enumerate(zip(a, b)) if x != y and i > 16])
EOF
}
for w in "$@"; do
	D=$OUT/$w
	mkdir -p "$D/cl/main"
	(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 70 "$REPO/build/libcod1-loader" +set fs_homepath "C:$D/orig" \
		+set dedicated 1 +set net_port 28971 +set g_gametype dm +set g_dumpAnims 0 +devmap mp_harbor) >"$D/orig.log" 2>&1 &
	SERVER=$!
	(cd "$MP11" && exec timeout 70 "$REPO/build/libcod1_ded" +set fs_homepath "$D/ours" +set net_port 28972 +set g_gametype dm \
		+set g_dumpAnims 0 +devmap mp_harbor) >"$D/ours.log" 2>&1 </dev/null &
	GAME=$!
	wait_server 28971 && wait_server 28972
	for p in 28971 28972; do
		printf 'wait 800\nsnapshot_dump %s/pre%s.txt\ncmd give %s\nwait 300\nsnapshot_dump %s/post%s.txt\nwait 100\nquit\n' \
			"$D" $p "$w" "$D" $p >"$D/cl/main/c.cfg"
		(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 40 "$REPO/build/libcod1" +set fs_homepath "$D/cl" +set r_headless 1 \
			+set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$p +exec c.cfg) >"$D/cl$p.log" 2>&1
	done
	sleep 2
	kill $SERVER $GAME 2>/dev/null
	wait $SERVER $GAME 2>/dev/null
	o=$(ps_changes "$D" 28971) u=$(ps_changes "$D" 28972)
	eo=$(tr -d '\r' <"$D/orig.log" | grep "^ERROR") eu=$(grep "^ERROR" "$D/ours.log")
	tr -d '\r' <"$D/orig.log" | grep -a "^ *(name)\|^ *(index)\|NO TREE" >"$D/orig.anims"
	grep "^ *(name)\|^ *(index)\|NO TREE" "$D/ours.log" >"$D/ours.anims"
	# the dumps both printed (where a dropped map ends falls on either side of a frame)
	n=$(wc -l <"$D/orig.anims") m=$(wc -l <"$D/ours.anims")
	[ "$m" -lt "$n" ] && n=$m
	head -n "$n" "$D/orig.anims" >"$D/orig.anims.cut" && mv "$D/orig.anims.cut" "$D/orig.anims"
	head -n "$n" "$D/ours.anims" >"$D/ours.anims.cut" && mv "$D/ours.anims.cut" "$D/ours.anims"
	check "g_dumpAnims 0: player 0's tree, $(grep -c "(index) 0:" "$D/orig.anims") dumps the same" '[ -s "$D/orig.anims" ] && cmp -s "$D/orig.anims" "$D/ours.anims" || { diff "$D/orig.anims" "$D/ours.anims" | head; false; }'
	check "give $w: ${o:-no snapshot} ${eo:+($eo)}" '[ -f "$D/post28971.txt" ] && [ "$o" = "$u" ] && [ "$eo" = "$eu" ] ||
		{ echo "  ours: $u $eu"; false; }'
done
exit $fails
