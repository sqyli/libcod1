#!/bin/sh
# Server shutdown, ours against the original: an original MP 1.1 dedicated server (the loader,
# headless sway) and our rig (build/libcod1_32) on mp_harbor, one of our clients on each; rcon
# "killserver" on both (SV_Shutdown 0x459600: each client told with a game message and dropped):
# both clients get the same lines, both servers stop answering getinfo/getstatus the same way and
# ignore rcon from then on (a killed server takes no packets).
# ERROR=1: a Com_Error instead (developer 1 and a mod whose dm.gsc fails 15 s in: a script runtime
# error drops the map, 0x435910), the same checks.
# usage: [ERROR=1] tests/sv_shutdown.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_shutdown ORIG=28993 OURS=28994
rm -rf "$OUT" && mkdir -p "$OUT"
SETS="+set sv_hostname sd_test +set g_gametype dm +set sv_pure 0 +set rconPassword sdpw"
if [ -n "$ERROR" ]; then
	for d in orig ours; do
		mkdir -p "$OUT/$d/errmod/maps/mp/gametypes"
		(cd "$MP11" && unzip -p main/pak5.pk3 maps/MP/gametypes/dm.gsc) | tr -d '\r' |
			sed 's|^\tlevel.callbackStartGameType = ::Callback_StartGameType;|\tthread errlater();\n&|' >"$OUT/$d/errmod/maps/mp/gametypes/dm.gsc"
		printf 'errlater()\n{\n\twait 15;\n\tx = undefined;\n\tx.y = 1;\n}\n' >>"$OUT/$d/errmod/maps/mp/gametypes/dm.gsc"
	done
	SETS="$SETS +set developer 1 +set fs_game errmod"
fi
start_sway 640x480 d
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 90 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +map mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 90 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set dedicated 1 +set net_port $OURS $SETS +map mp_harbor) >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do [ "$(oob $ORIG getinfo)" != NO-REPLY ] && [ "$(oob $OURS getinfo)" != NO-REPLY ] && break; sleep 1; done
client() { # port, log name
	mkdir -p "$OUT/$2/main"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 40 "$REPO/build/libcod1" +set fs_homepath "$OUT/$2" +set r_headless 1 \
		+set cl_bot 1 +set name sd_bot +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$1) >"$OUT/$2.log" 2>&1 &
	PIDS="$PIDS $!"
}
for p in $ORIG $OURS; do client $p cl$p; done
sleep 12
if [ -n "$ERROR" ]; then
	sleep 6 # the script fails 15 s after the map start
	for p in $ORIG $OURS; do oob $p "rcon sdpw status" >/dev/null; echo >"$OUT/kill$p.txt"; done
else
	for p in $ORIG $OURS; do oob $p "rcon sdpw killserver" | tr -d '\r' >"$OUT/kill$p.txt"; done
fi
sleep 3
for p in $ORIG $OURS; do oob $p getinfo >"$OUT/info$p.txt"; oob $p getstatus >"$OUT/status$p.txt"; done
fails=0
# what each client printed from the kill on (the server's last words and the drop)
for p in $ORIG $OURS; do sed -n "/${ERROR:+ERROR\\|error}${ERROR:-Server killed}/,\$p" "$OUT/cl$p.log" | grep -v "^bot:\|^Sending\|^\[" | head -5 >"$OUT/drop$p.txt"; done
check "the clients told the server was killed, the same lines (after an error: none)" '{ [ -n "$ERROR" ] || [ -s "$OUT/drop$OURS.txt" ]; } && cmp -s "$OUT/drop$ORIG.txt" "$OUT/drop$OURS.txt" || { head "$OUT/drop$ORIG.txt" "$OUT/drop$OURS.txt"; false; }'
check "rcon killserver answered the same" 'cmp -s "$OUT/kill$ORIG.txt" "$OUT/kill$OURS.txt" || { cat "$OUT/kill$ORIG.txt" "$OUT/kill$OURS.txt"; false; }'
check "getinfo after the kill: the same" 'cmp -s "$OUT/info$ORIG.txt" "$OUT/info$OURS.txt" || { cat "$OUT/info$ORIG.txt"; echo; cat "$OUT/info$OURS.txt"; false; }'
check "getstatus after the kill: the same" 'cmp -s "$OUT/status$ORIG.txt" "$OUT/status$OURS.txt" || { cat "$OUT/status$ORIG.txt"; echo; cat "$OUT/status$OURS.txt"; false; }'
for p in $ORIG $OURS; do oob $p "rcon sdpw map mp_harbor" >"$OUT/map$p.txt"; done
sleep 8
# a killed server takes no packets: rcon too (the console still could)
check "rcon map after the kill: the same (no answer, no map)" 'cmp -s "$OUT/map$ORIG.txt" "$OUT/map$OURS.txt" && [ "$(oob $ORIG getinfo)" = "$(oob $OURS getinfo)" ]'
check "no error on ours (ERROR=1: the same error lines as the original)" '! grep -qi "unimplemented" "$OUT/ours.log" && { [ -z "$ERROR" ] && ! grep -q "^ERROR" "$OUT/ours.log" || [ "$(grep -A1 "^ERROR" "$OUT/ours.log")" = "$(grep -A1 "^ERROR" "$OUT/orig.log")" ]; }'
exit $fails
