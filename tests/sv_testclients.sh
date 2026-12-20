#!/bin/sh
# Test clients (AddTestClient, SV_BotFrame) and our server against the original with players moving
# and shooting: an original MP 1.1 dedicated server (the loader, headless sway) and our rig
# (build/libcod1_32), both under gdb (tests/probe_seed.gdb fixes the clock seeds: the exe's rand at
# the map start, GAME_INIT's, randomint's), devmap mp_harbor dm with a test mod (fs_game: stock dm.gsc
# with its addBotClients on, 15 s in): two test clients that fire, go prone, walk forward and back at
# random from the exe's rand. A spectator of ours on each, connected before them, follows one
# (+attack) and logs every snapshot (snapshot_log): every snapshot both have from when both follow
# the same player must be the same, the followed playerstate included.
# PROBE_GSC=<file>: its functions appended to the mod's dm.gsc, probe() started from main (tests/probe_scr.gsc).
# PROBE_GDB=<file>: a gdb script loaded on both servers before tests/probe_seed.gdb (tests/probe_link.gdb).
# MIN_SNAPS=<n>: the fewest compared snapshots (default 1000; the comparison ends when the
# spectators stop following: the followed player died).
# NOSPEC=1: no spectators (StuckInClient's search ends at a client that isn't playing, a spectator
# connected later draws from the exe's rand in another frame on each server): only the probe's lines.
# PROBE_ALLOW=<name>: a game object kept in dm (tests/probe_lookat.gsc: bombzone, S&D's lookat trigger).
# SV_SETS="+set ...": more settings on both servers (sv_privateClients 2 +set sv_privatePassword x).
# MAP=<map>: another map than mp_harbor (tests/probe_turret.gsc: mp_carentan, which has MG42s).
# usage: [MAP=<map>] [NOSPEC=1] [MIN_SNAPS=<n>] [PROBE_ALLOW=<name>] [PROBE_GDB=<file>] [PROBE_GSC=<file>] tests/sv_testclients.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy LIBCOD1_SV_SEED=1234 LIBCOD1_PROBE_GAMESEED=1
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_testclients ORIG=28986 OURS=28987
rm -rf "$OUT"
for d in orig ours; do
	mkdir -p "$OUT/$d/tcmod/maps/mp/gametypes"
	(cd "$MP11" && unzip -p main/pak5.pk3 maps/MP/gametypes/dm.gsc) | tr -d '\r' |
		sed 's|^//\tthread addBotClients();|\tthread addBotClients();|; /^addBotClients()$/,/wait 5;/ s/wait 5;/wait 15;/' \
			>"$OUT/$d/tcmod/maps/mp/gametypes/dm.gsc"
	[ -n "$PROBE_ALLOW" ] && sed -i "s|^\tallowed\[0\] = \"dm\";|&\n\tallowed[1] = \"$PROBE_ALLOW\";|" "$OUT/$d/tcmod/maps/mp/gametypes/dm.gsc"
	if [ -n "$PROBE_GSC" ]; then
		sed -i 's|^\tthread addBotClients();|&\n\tthread probe();|' "$OUT/$d/tcmod/maps/mp/gametypes/dm.gsc"
		cat "$PROBE_GSC" >>"$OUT/$d/tcmod/maps/mp/gametypes/dm.gsc"
	fi
done
SETS="$SV_SETS ${DEV:++set developer 1 }+set sv_pure 0 +set fs_game tcmod +set scr_numbots 2 +set g_gametype dm +set g_log games_mp.log +set g_logSync 1"
start_sway 640x480 t
sleep 2
(cd "$MP11" && LIBCOD1_PROBE_SEED=1 SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 100 gdb -q -batch ${PROBE_GDB:+-x "$REPO/$PROBE_GDB"} -x "$REPO/tests/probe_seed.gdb" \
	--args "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" +set dedicated 1 +set net_port $ORIG $SETS +devmap ${MAP:-mp_harbor}) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 100 gdb -q -batch ${PROBE_GDB:+-x "$REPO/$PROBE_GDB"} -x "$REPO/tests/probe_seed.gdb" \
	--args "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 +set net_port $OURS $SETS +devmap ${MAP:-mp_harbor}) >"$OUT/ours.log" 2>&1 &
GAME=$!
for p in $ORIG $OURS; do
	[ -n "$NOSPEC" ] && break
	wait_server $p 60
	mkdir -p "$OUT/spec$p/main"
	printf 'snapshot_log %s\nwait 2500\n+attack\nwait 5\n-attack\nwait 6000\n' "$OUT/log$p.txt" >"$OUT/spec$p/main/s.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 90 "$REPO/build/libcod1" +set fs_homepath "$OUT/spec$p" +set r_headless 1 \
		+set name spec +set cl_team spectator +connect 127.0.0.1:$p +exec s.cfg) >"$OUT/spec$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
wait $SERVER $GAME
fails=0
for d in orig ours; do grep "J;" "$OUT/$d/tcmod/games_mp.log" 2>/dev/null | cut -c8- >"$OUT/$d.joins"; done
check "the spectator and two test clients joined, the same on both" 'grep -q "J;[0-9];bot1" "$OUT/ours.joins" && cmp -s "$OUT/orig.joins" "$OUT/ours.joins"'
check "no error on ours" '! grep -qiE "^ERROR|unimplemented" "$OUT/ours.log"'
[ -n "$PROBE_GSC" ] && check "the probe's lines in games_mp.log: the same" 'for d in orig ours; do grep -a "probe:" "$OUT/$d/tcmod/games_mp.log" | cut -c8- >"$OUT/$d.probe"; done; [ -s "$OUT/ours.probe" ] && cmp -s "$OUT/orig.probe" "$OUT/ours.probe" || { diff "$OUT/orig.probe" "$OUT/ours.probe" | head -30; false; }'
[ -z "$NOSPEC" ] && check "the snapshots following a test client: the same" 'python3 tests/snaplog_cmp.py "$OUT/log$ORIG.txt" "$OUT/log$OURS.txt" >"$OUT/cmp.txt"; r=$?; cat "$OUT/cmp.txt"; [ $r = 0 ] && [ "$(sed -n "s/^\([0-9]*\) of .*/\1/p" "$OUT/cmp.txt")" -ge "${MIN_SNAPS:-1000}" ]'
exit $fails
