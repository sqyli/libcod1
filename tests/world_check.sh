#!/bin/sh
# Entity world check: the sector tree right after a map's static models are linked (CM_LoadMap
# 0x419c90, after 0x41f950), the original MP 1.1's (gdb, tests/world_tree.py) against ours
# (LIBCOD1_DUMPWORLD from SV_ClearWorld): same sectors, splits, contents and static models in each.
# INIT=1: after the game's init instead (0x457ab6: its entities spawned, linked, dropped by traces),
# ours from the 32-bit rig running the original game module (build/libcod1_32, g_gametype dm).
# usage: [INIT=1] tests/world_check.sh <map>...
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
[ $# -gt 0 ] || { echo "usage: tests/world_check.sh <map>..."; exit 1; }
export SDL_AUDIO_DRIVER=dummy
OUT=$REPO/build/world
MP11=$(tests/stock.sh)
mkdir -p "$OUT"
start_sway 640x480 w
fail=0
BREAK=0x419ec6 BIN=libcod1 VAR=LIBCOD1_DUMPWORLD
[ -n "$INIT" ] && BREAK=0x457ab6 BIN=libcod1_32 VAR=LIBCOD1_DUMPWORLD_INIT
for MAP in "$@"; do
	rm -f "$OUT/$MAP.orig" "$OUT/$MAP.ours"
	cat >"$R/g" <<EOG
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
break *$BREAK
commands
silent
python exec(open("$REPO/tests/world_tree.py").read())
kill
quit
end
continue
end
run
EOG
	(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland WORLD_OUT="$OUT/$MAP.orig" WORLD_ENTS="$INIT" exec timeout 120 \
		gdb -q -batch -x "$R/g" --args "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" \
		+set dedicated 1 +set sv_pure 0 +set net_port 28994 +set g_gametype dm +map "$MAP") >"$OUT/$MAP-orig.log" 2>&1
	(cd "$MP11" && env $VAR="$OUT/$MAP.ours" SDL_VIDEODRIVER=dummy timeout 60 "$REPO/build/$BIN" +set fs_homepath "$OUT/home-ours" \
		+set r_headless 1 +set g_gametype dm +map "$MAP" +quit) >"$OUT/$MAP-ours.log" 2>&1
	if [ ! -s "$OUT/$MAP.orig" ] || [ ! -s "$OUT/$MAP.ours" ]; then
		echo "world_check: $MAP: no dump (build/world/$MAP-*.log)"
		fail=1
	elif cmp -s "$OUT/$MAP.orig" "$OUT/$MAP.ours"; then
		echo "world_check: $MAP: $(wc -l <"$OUT/$MAP.ours") sectors, same"
	else
		echo "world_check: $MAP: differs (diff build/world/$MAP.orig build/world/$MAP.ours)"
		fail=1
	fi
done
exit $fail
