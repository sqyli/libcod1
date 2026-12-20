#!/bin/sh
# Model lighting check: the light vis cache (per grid corner: visible lights + sky) right after
# the static models are lit, the original MP 1.1's (gdb at the end of 0x5050a0, memory at
# 0xca28d0) against ours (dumplightvis). Corners the map's cache lacks are traced at load by the
# first model that needs them, so equal caches mean equal corner traces and model order.
# usage: tests/lightvis_check.sh <map>
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MAP=${1:?map}
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
OUT=$REPO/build/lightvis
MP11=$(tests/stock.sh)
mkdir -p "$OUT"
rm -f "$OUT/$MAP.orig" "$OUT/$MAP.ours"
start_sway 640x480 v

cat >"$R/g" <<EOF
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
break *0x50521e
commands
silent
dump binary memory $OUT/$MAP.orig 0xca28d0 0xea28d0
kill
quit
end
continue
end
run
EOF
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 exec timeout 120 \
	gdb -q -batch -x "$R/g" --args "$REPO/build/libcod1-loader" CoDMP.exe +set fs_homepath "C:$OUT/home" \
	+set com_introplayed 1 +set r_mode 3 +set sv_cheats 1 +devmap "$MAP") >"$OUT/$MAP-orig.log" 2>&1
[ -s "$OUT/$MAP.orig" ] || { echo "lightvis_check: no dump from the original ($(tail -1 "$OUT/$MAP-orig.log"))"; exit 1; }

(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout 30 "$REPO/build/libcod1" +set fs_homepath "$OUT/home-ours" \
	+set r_lowpower 1 +viewmap "$MAP" +dumplightvis "$OUT/$MAP.ours" +quit) >"$OUT/$MAP-ours.log" 2>&1
[ -s "$OUT/$MAP.ours" ] || { echo "lightvis_check: no dump from ours ($(tail -1 "$OUT/$MAP-ours.log"))"; exit 1; }
python3 - "$OUT/$MAP.orig" "$OUT/$MAP.ours" "$MAP" <<'EOF'
import sys
a, b = open(sys.argv[1], 'rb').read(), open(sys.argv[2], 'rb').read()
n = len(a) // 8
used = sum(a[i * 8 + 4] != 0 for i in range(n))
diff = [i for i in range(n) if a[i * 8:i * 8 + 8] != b[i * 8:i * 8 + 8]]
print(f"lightvis_check: {sys.argv[3]}: {used} corners, {len(diff)} differ")
for i in diff[:10]:
    print(f"  bucket {i // 32} slot {i % 32}: orig {a[i * 8:i * 8 + 8].hex()} ours {b[i * 8:i * 8 + 8].hex()}")
sys.exit(1 if diff else 0)
EOF
