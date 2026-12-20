#!/bin/sh
# Pure servers and downloads, our server against the original's: an original MP 1.1 dedicated
# server (the loader, headless sway) and our rig (build/libcod1_32), both sv_pure 1, sv_allowDownload 1,
# on one copy of the install with a custom pak (z_dltest.pk3: harbor's level script, referenced).
# On each, three of our clients with empty homes: one downloads the pak (byte for byte), passes
# "cp" and plays; one sends a wrong "cp" (dropped: EXE_UNPURECLIENTDETECTED); one sends "vdr"
# (unchecked again) and moves (dropped: EXE_CANNOTVALIDATEPURECLIENT); one asks for a file the server
# lacks (refused: EXE_AUTODL_FILENOTONSERVER, shown localized). The pure lists in
# systeminfo (sv_paks, sv_pakNames, sv_referencedPaks/Names) must be the original's. Ours only:
# a config asked for by name or through ".." is refused (the original sent any file: dirtrav).
# usage: tests/sv_pure.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
MP11=$(tests/stock.sh)
OUT=$REPO/build/sv_pure ORIG=28993 OURS=28994
rm -rf "$OUT" && mkdir -p "$OUT/pak"
cp -R "$MP11" "$OUT/srv" # CoD 1.1 loads no pk3 from fs_homepath: the pak goes into the install
unzip -qoC "$MP11/main/pak5.pk3" maps/mp/mp_harbor.gsc -d "$OUT/pak"
printf '\n// z_dltest\n' >>"$(find "$OUT/pak" -iname mp_harbor.gsc)"
(cd "$OUT/pak" && zip -qrDX "$OUT/srv/main/z_dltest.pk3" .)
echo 'set rcon_password secret' >"$OUT/srv/main/secret.cfg"
CLEANUP="$OUT/srv/__CoDMP"
SETS="+set g_gametype dm +set sv_pure 1 +set sv_allowDownload 1"
start_sway 640x480 p
sleep 2
(cd "$OUT/srv" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 120 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig" \
	+set dedicated 1 +set net_port $ORIG $SETS +map mp_harbor) >"$OUT/orig.log" 2>&1 &
SERVER=$!
(cd "$OUT/srv" && SDL_VIDEODRIVER=dummy exec timeout 120 "$REPO/build/libcod1_32" +set fs_homepath "$OUT/ours" +set r_headless 1 \
	+set net_port $OURS $SETS +map mp_harbor) >"$OUT/ours.log" 2>&1 &
GAME=$!
for i in $(seq 40); do [ "$(oob $ORIG getstatus)" != NO-REPLY ] && [ "$(oob $OURS getstatus)" != NO-REPLY ] && break; sleep 1; done
client() { # port, name, commands after the first snapshot (a config; "cmd" goes to the server)
	mkdir -p "$OUT/$2.$1/main"
	printf 'wait 1500\n%s\n' "$3" >"$OUT/$2.$1/main/c.cfg"
	(cd "$MP11" && SDL_VIDEODRIVER=dummy exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/$2.$1" +set r_headless 1 \
		+set cl_bot 1 +set name "pu_$2" +set cl_team axis +set cl_weapon kar98k_mp +set cl_allowDownload 1 +set developer 1 \
		+connect 127.0.0.1:$1 +exec c.cfg) >"$OUT/$2.$1.log" 2>&1 &
	PIDS="$PIDS $!"
}
for p in $ORIG $OURS; do
	client $p good "gamestate_dump $OUT/gs$p.txt"
	client $p badcp "cmd cp 1 2 @ 3 4"
	client $p vdr "cmd vdr"
	client $p nofile "cmd download main/z_nothere.pk3"
done
client $OURS steal "cmd download main/secret.cfg"
client $OURS steal2 "cmd download main/../main/secret.cfg"
sleep 35
for p in $ORIG $OURS; do oob $p getstatus >"$OUT/status$p.txt"; done
fails=0
for p in $ORIG $OURS; do
	[ $p = $ORIG ] && w=original || w=ours
	check "$w: the pak downloaded byte for byte" 'cmp -s "$OUT/srv/main/z_dltest.pk3" "$OUT/good.$p/main/downloads/z_dltest.pk3"'
	check "$w: the good client plays (cp accepted)" 'grep -q "\"pu_good\"" "$OUT/status$p.txt"'
	check "$w: a wrong cp: dropped as unpure" '! grep -q "\"pu_badcp\"" "$OUT/status$p.txt" && grep -q "EXE_UNPURECLIENTDETECTED" "$OUT/$( [ $p = $ORIG ] && echo orig || echo ours).log"'
	check "$w: vdr then moves: dropped, cannot validate" '! grep -q "\"pu_vdr\"" "$OUT/status$p.txt" && grep -q "EXE_CANNOTVALIDATEPURECLIENT" "$OUT/$( [ $p = $ORIG ] && echo orig || echo ours).log"'
	check "$w: a file not on the server: refused (localized)" 'grep -q "^File main/z_nothere.pk3 not found on server for autodownloading" "$OUT/nofile.$p.log"'
done
for p in $ORIG $OURS; do
	tr -d '\r' <"$OUT/nofile.$p.log" | grep -E "not found on server for autodownloading" | head -1 >"$OUT/nofile$p.txt"
done
check "ours: a config by name or through .. refused" 'grep -q "main/secret.cfg not found on server" "$OUT/steal.$OURS.log" && grep -q "main/../main/secret.cfg not found on server" "$OUT/steal2.$OURS.log" && ! grep -rqs rcon_password "$OUT/steal.$OURS" "$OUT/steal2.$OURS"'
check "the refusal's text: the original's" '[ -s "$OUT/nofile$OURS.txt" ] && cmp -s "$OUT/nofile$ORIG.txt" "$OUT/nofile$OURS.txt" || { cat "$OUT/nofile$ORIG.txt" "$OUT/nofile$OURS.txt"; false; }'
# systeminfo's pak lists (cs 1)
for p in $ORIG $OURS; do python3 -c "
import sys
for l in open(sys.argv[1], encoding='latin1'):
    if l.startswith('cs 1 '):
        v = l[5:].rstrip('\n').split('\\\\')[1:]
        d = dict(zip(v[::2], v[1::2]))
        for k in ('sv_pure', 'sv_paks', 'sv_pakNames', 'sv_referencedPaks', 'sv_referencedPakNames'): print(k, d.get(k))
" "$OUT/gs$p.txt" >"$OUT/paks$p.txt" 2>/dev/null; done
check "systeminfo's pak lists: the original's" '[ -s "$OUT/paks$OURS.txt" ] && grep -q "sv_paks -\?[0-9]" "$OUT/paks$OURS.txt" && cmp -s "$OUT/paks$ORIG.txt" "$OUT/paks$OURS.txt" || { diff "$OUT/paks$ORIG.txt" "$OUT/paks$OURS.txt" | cut -c1-200; false; }'
check "no error on ours" '! grep -qiE "^ERROR|unimplemented|Segmentation" "$OUT/ours.log"'
exit $fails
