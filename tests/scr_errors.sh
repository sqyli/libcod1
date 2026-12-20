#!/bin/sh
# GSC compile errors, our dedicated server (build/libcod1_ded) against the original's: a mod's dm.gsc
# with a broken line at the top (#include: CoD 1 has none, "bad syntax"; an unknown function; a
# missing semicolon), developer 0 (the message only) and 1 (file, line, the line, a caret): the
# blocks from the banner to the ERROR lines the same.
# usage: tests/scr_errors.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MP11=$(tests/stock.sh)
OUT=$REPO/build/scr_errors
rm -rf "$OUT" && mkdir -p "$OUT"
make -s build/libcod1_ded >/dev/null || exit 1
start_sway 640x480 e
sleep 2
fails=0
n=0
block() { tr -d '\r' <"$1" | sed -n '/^\*\*\*\*\*\*\* script compile error/,/^(see console for details)/p'; }
for line in '#include maps\\mp\\gametypes\\_callbacksetup;' 'probe_x() { x = probe_nosuchfunc(); }' 'probe_x() { x = 1 }'; do
	n=$((n + 1))
	mkdir -p "$OUT/$n/errmod/maps/mp/gametypes"
	(cd "$MP11" && unzip -p main/pak5.pk3 maps/MP/gametypes/dm.gsc) | tr -d '\r' | sed "1i $line" >"$OUT/$n/errmod/maps/mp/gametypes/dm.gsc"
	for dev in 0 1; do
		(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 40 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/$n" \
			+set fs_game errmod +set developer $dev +set dedicated 1 +set net_port 28999 +set g_gametype dm +map mp_harbor) >"$OUT/$n.$dev.orig.log" 2>&1 &
		SERVER=$!
		(cd "$MP11" && exec timeout 40 "$REPO/build/libcod1_ded" +set fs_homepath "$OUT/$n" +set fs_game errmod +set developer $dev \
			+set net_port 28998 +set g_gametype dm +map mp_harbor) >"$OUT/$n.$dev.ours.log" 2>&1 </dev/null &
		GAME=$!
		for i in $(seq 40); do grep -q "see console for details" "$OUT/$n.$dev.orig.log" 2>/dev/null && grep -q "see console for details" "$OUT/$n.$dev.ours.log" 2>/dev/null && break; sleep 1; done
		kill $SERVER $GAME 2>/dev/null; wait $SERVER $GAME 2>/dev/null
		block "$OUT/$n.$dev.orig.log" >"$OUT/$n.$dev.orig"
		block "$OUT/$n.$dev.ours.log" >"$OUT/$n.$dev.ours"
		check "case $n, developer $dev: $(head -2 "$OUT/$n.$dev.orig" | tail -1 | cut -c1-60)" '[ -s "$OUT/$n.$dev.orig" ] && cmp -s "$OUT/$n.$dev.orig" "$OUT/$n.$dev.ours" || { diff "$OUT/$n.$dev.orig" "$OUT/$n.$dev.ours"; false; }'
	done
done
exit $fails
