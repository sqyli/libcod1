#!/bin/sh
# Our server's out-of-band answers (getinfo, getstatus, rcon) against the original's: an original MP 1.1
# dedicated server (the loader, headless sway) and our rig (build/libcod1_32), same map and settings,
# each with one of our bots connected; the answers must be the same but for the bot's ping, and
# the gamestate each bot got (gamestate_dump) and a spectator's snapshot (snapshot_dump) the same.
# usage: tests/oob_compare.sh [map]
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MAP=${1:-mp_harbor} OUT=$REPO/build/oob ORIG=28981 OURS=28982
MP11=$(tests/stock.sh)
rm -rf "$OUT" && mkdir -p "$OUT"
SETS="+set sv_hostname oob_test +set g_gametype dm +set sv_maxclients 12 +set sv_pure 0 +set rconPassword oobpw"
start_sway 640x480 q
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 80 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +devmap "$MAP") >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 80 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set net_port $OURS $SETS +devmap "$MAP") >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do [ "$(oob $ORIG getinfo)" != NO-REPLY ] && [ "$(oob $OURS getinfo)" != NO-REPLY ] && break; sleep 1; done
for p in $ORIG $OURS; do # a spectator (devmap: setviewpos to one spot): its snapshot
	mkdir -p "$OUT/spec$p/main"
	printf 'wait 400\ncmd setviewpos -9690 -8003 120 30\nwait 200\nsnapshot_dump %s\nwait 300\ndisconnect\nquit\n' "$OUT/snap$p.txt" >"$OUT/spec$p/main/s.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 40 "$REPO/build/libcod1" +set fs_homepath "$OUT/spec$p" +set r_headless 1 \
		+set name oob_spec +set cl_team spectator +connect 127.0.0.1:$p +exec s.cfg) >"$OUT/spec$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
sleep 10
for p in $ORIG $OURS; do
	mkdir -p "$OUT/bot$p/main"
	printf 'wait 300\ngamestate_dump %s\nwait 1700\ndisconnect\nquit\n' "$OUT/gamestate$p.txt" >"$OUT/bot$p/main/b.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 40 "$REPO/build/libcod1" +set fs_homepath "$OUT/bot$p" +set r_headless 1 \
		+set cl_bot 1 +set name oob_bot +set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$p +exec b.cfg) >"$OUT/bot$p.log" 2>&1 &
	PIDS="$PIDS $!"
done
sleep 12
fails=0
for q in "getinfo xyz" "getinfo" "getstatus abc" "rcon nope echo hi" "rcon oobpw echo hi there"; do
	sleep 0.6 # rcon: one per 500 ms
	f=$(echo "$q" | tr ' ' _)
	oob $ORIG "$q" | sed 's/^\(-\?[0-9]*\) [0-9]* "/\1 PING "/' >"$OUT/$f.orig"
	oob $OURS "$q" | sed 's/^\(-\?[0-9]*\) [0-9]* "/\1 PING "/' >"$OUT/$f.ours"
	check "$q: the same answer" 'cmp -s "$OUT/$f.orig" "$OUT/$f.ours" || { diff "$OUT/$f.orig" "$OUT/$f.ours" | head -8; false; }'
done
check "the gamestate: the same configstrings and baselines" 'cmp -s "$OUT/gamestate$ORIG.txt" "$OUT/gamestate$OURS.txt" || { diff "$OUT/gamestate$ORIG.txt" "$OUT/gamestate$OURS.txt" | cut -c1-200 | head -8; false; }'
# the spectator's snapshot: playerstate (but commandTime), entities, client states
for p in $ORIG $OURS; do awk '$1 == "ps" { $2 = "T" } { print }' "$OUT/snap$p.txt" >"$OUT/snap$p.cmp" 2>/dev/null; done
check "a spectator's snapshot: the same (but its commandTime)" '[ -s "$OUT/snap$ORIG.cmp" ] && cmp -s "$OUT/snap$ORIG.cmp" "$OUT/snap$OURS.cmp" || { diff "$OUT/snap$ORIG.cmp" "$OUT/snap$OURS.cmp" | cut -c1-200 | head -8; false; }'
check "the bot listed with a ping under 999 on ours" 'oob $OURS getstatus | grep -qE "^-?[0-9]+ ([0-9]|[1-9][0-9]{1,2}) \"oob_bot\""'
exit $fails
