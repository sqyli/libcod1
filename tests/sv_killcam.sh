#!/bin/sh
# Our server's killcam archive against the original's: an original MP 1.1 dedicated server (the
# loader, headless sway) and our rig (build/libcod1_32), devmap mp_harbor dm; on each our victim and
# our killer (--console) are moved face to face (setviewpos), the killer fires until the kill, and
# the victim dumps its snapshot inside the killcam (snapshot_dump): the killer's archived playerstate,
# the archived entities and clients. Both dumps must match but for times.
# usage: tests/sv_killcam.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_killcam ORIG=28983 OURS=28984
rm -rf "$OUT" && mkdir -p "$OUT"
SETS="+set sv_pure 0 +set g_gametype dm +set sv_hostname kc_test"
start_sway 640x480 c
sleep 2
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 150 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +devmap mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 150 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set net_port $OURS $SETS +devmap mp_harbor) >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do oob $ORIG getstatus >/dev/null && oob $OURS getstatus >/dev/null && break; sleep 1; done
client() { # port, name, team, weapon: our client on a fifo
	mkfifo "$R/$2.$1"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 100 "$REPO/build/libcod1" --console +set fs_homepath "$OUT/$2.$1" +set r_headless 1 \
		+set name "kc_$2" +set cl_team "$3" +set cl_weapon "$4" +connect 127.0.0.1:$1) <"$R/$2.$1" >"$OUT/$2.$1.log" 2>&1 &
	PIDS="$PIDS $!"
}
for p in $ORIG $OURS; do client $p victim allies ppsh_mp; done
exec 5>"$R/victim.$ORIG" 6>"$R/victim.$OURS"
sleep 12
echo "cmd setviewpos -11000 -7440 10 0" >&5; echo "cmd setviewpos -11000 -7440 10 0" >&6
for p in $ORIG $OURS; do client $p killer axis kar98k_mp; done
exec 7>"$R/killer.$ORIG" 8>"$R/killer.$OURS"
sleep 10
echo "cmd setviewpos -10700 -7440 10 180" >&7; echo "cmd setviewpos -10700 -7440 10 180" >&8
sleep 10 # the killcam replays the last seconds: the killer standing at its spot
kill_on() { # port, the killer's fifo fd: fire until the server lists a kill
	for i in $(seq 10); do
		sleep 2
		echo "+attack" >&$2; sleep 0.1; echo "-attack" >&$2
		sleep 0.5
		players $1 | grep -q '^1 [0-9]* "kc_killer"' && return 0
	done
	return 1
}
kill_on $ORIG 7; ko=$?
sleep 3.5 # the killcam starts 2 s after the death
echo "snapshot_dump $OUT/snap$ORIG.txt" >&5
kill_on $OURS 8; ku=$?
sleep 3.5
echo "snapshot_dump $OUT/snap$OURS.txt" >&6
echo "gamestate_dump $OUT/gs$ORIG.txt" >&5; echo "gamestate_dump $OUT/gs$OURS.txt" >&6
sleep 1
for fd in 5 6 7 8; do echo quit >&$fd; done
exec 5>&- 6>&- 7>&- 8>&-
sleep 1
fails=0
check "a kill on the original" '[ $ko = 0 ]'
check "a kill on ours" '[ $ku = 0 ]'
check "no error on ours" '! grep -qiE "^ERROR|unimplemented" "$OUT/ours.log"'
# masked: what depends on when each kill happened (the playerstate's commandTime, the entities'
# pos.trTime, the clients' attachModelIndex: random heads and gear at each spawn); the
# killer's height within 0.1 (where its fall from setviewpos stopped, inside the ground's 0.125 gap,
# depends on its command timing)
python3 - "$OUT/snap$ORIG.txt" "$OUT/snap$OURS.txt" >"$OUT/diff.txt" <<'EOF'
import struct, sys
def load(f):
    try: return {(l.split()[0], l.split()[1] if l[:2] != 'ps' else ''): l.split() for l in open(f)}
    except OSError: return {}
a, b = load(sys.argv[1]), load(sys.argv[2])
if not a or not b: print('missing dump'); sys.exit()
flt = lambda h: struct.unpack('<f', struct.pack('<I', int(h, 16)))[0]
for k in sorted(set(a) | set(b)):
    x, y = a.get(k), b.get(k)
    if x and y and len(x) == len(y):
        skip = {'ps': (1,), 'ent': (2,), 'client': (5, 6, 7, 9, 12, 19)}.get(k[0], ())
        near = (4,) if k[0] == 'ps' else ()  # origin[2]
        if all(i in skip or u == v or (i in near and abs(flt(u) - flt(v)) < 0.1) for i, (u, v) in enumerate(zip(x, y))):
            continue
    print('orig', x); print('ours', y)
EOF
check "the killcam snapshot: the killer's archived state" '[ -s "$OUT/snap$OURS.txt" ] && ! [ -s "$OUT/diff.txt" ] || { cut -c1-300 "$OUT/diff.txt" | head -12; false; }'
exit $fails
