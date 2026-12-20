#!/bin/sh
# Player anim indices (entityState legsAnim/torsoAnim & 511): the original MP 1.1 game module's
# animations[] (BG_FinalizePlayerAnims 0x20001500: array at *0x200a06a4, 0x5c bytes per entry,
# name first, moveSpeed at +0x44, flags at +0x50 (0x40 death), count at +0xb800), dumped by gdb
# when it returns, against ours (`dumpanims`): names, move speeds, death flags.
# usage: tests/animtree_check.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
OUT=$REPO/build/animtree
MP11=$(tests/stock.sh)
mkdir -p "$OUT"
rm -f "$OUT/anims.orig" "$OUT/anims.ours"
start_sway 640x480 a

cat >"$R/g" <<GDB
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
python
import gdb
inf = lambda: gdb.selected_inferior()
def rd(a, n=4): return int.from_bytes(inf().read_memory(a, n).tobytes(), 'little')
class Done(gdb.Breakpoint):
	def stop(self):
		base = rd(0x200a06a4)
		with open('$OUT/anims.orig', 'w') as f:
			for i in range(rd(base + 0xb800)):
				f.write('%d %s %d %d\n' % (i, inf().read_memory(base + i * 0x5c, 64).tobytes().split(b'\0')[0].decode(), rd(base + i * 0x5c + 0x44), rd(base + i * 0x5c + 0x50) >> 6 & 1))
		gdb.execute('kill')
		gdb.execute('quit')
class Entry(gdb.Breakpoint):
	def stop(self):
		Done('*%d' % rd(int(gdb.parse_and_eval('\$esp')) & 0xffffffff), type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
		return False
Entry('*0x20001500', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
end
continue
end
run
GDB
(cd "$MP11" && SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_GPU=default exec timeout 120 \
	gdb -q -batch -x "$R/g" --args "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" \
	+set dedicated 1 +set sv_pure 0 +set net_port 28982 +map mp_harbor) >"$OUT/orig.log" 2>&1
[ -s "$OUT/anims.orig" ] || { echo "animtree_check: no dump from the original ($(tail -1 "$OUT/orig.log"))"; exit 1; }

(cd "$MP11" && exec timeout 30 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-ours" +dumpanims "$OUT/anims.ours" +quit) \
	>"$OUT/ours.log" 2>&1
[ -s "$OUT/anims.ours" ] || { echo "animtree_check: no dump from ours ($(tail -1 "$OUT/ours.log"))"; exit 1; }
# the game module names group nodes and the MG42 gunner clips "unused" (it only names the ones
# the anim script plays); ours names every clip
awk 'NR == FNR { orig[$1] = tolower($2); rest[$1] = $3 " " $4; n++; next }
	{ $2 = tolower($2); ours++; if (!($1 in orig) || (orig[$1] != $2 && orig[$1] != "unused") || (orig[$1] != "unused" && rest[$1] != $3 " " $4)) { bad++; if (bad <= 10) print "  " $1 ": orig " orig[$1] " " rest[$1] ", ours " $2 " " $3 " " $4 } }
	END { if (ours != n) { print "  count: orig " n ", ours " ours; bad++ }
	      if (bad) { print "FAIL animtree_check: build/animtree/anims.{orig,ours}"; exit 1 }
	      print "animtree_check: " n " anims equal" }' "$OUT/anims.orig" "$OUT/anims.ours" || exit 1
grep -q ", 0 failed to load" "$OUT/ours.log" || { echo "FAIL animtree_check: $(grep dumpanims: "$OUT/ours.log")"; exit 1; }
