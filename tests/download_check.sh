#!/bin/sh
# Pure servers and downloads: an original CoD 1.1 dedicated server (the loader, headless) with
# sv_pure 1, sv_allowDownload 1 and a custom pak in its home (z_dltest.pk3: harbor's level
# script, so the server references the pak), and our engine (build/libcod1) on the stock install
# with an empty home: it downloads the pak, restarts its search path, answers "cp" with its pure
# checksums and plays (the server drops unpure clients when their first move arrives).
# WWW=1: the server also offers sv_wwwBaseURL (HTTP downloads, here a local python
# HTTP server with the pak): ours fetches it over HTTP. WWW=404: the URL has nothing: HTTP fails
# and the pak comes over UDP.
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy # our engine plays sound: never on the speakers
MP11=$("$(dirname "$0")/stock.sh")
OUT=$REPO/build/download
PORT=28979
rm -rf "$OUT" && mkdir -p "$OUT/pak" "$OUT/client/main"
# the server's own install: the stock one plus the pak (CoD 1.1 loads no pk3 from fs_homepath)
cp -R "$MP11" "$OUT/srv"
unzip -qoC "$MP11/main/pak5.pk3" maps/mp/mp_harbor.gsc -d "$OUT/pak"
printf '\n// z_dltest\n' >>"$(find "$OUT/pak" -iname mp_harbor.gsc)"
(cd "$OUT/pak" && zip -qrDX "$OUT/srv/main/z_dltest.pk3" .)
WWW_ARGS=
if [ -n "$WWW" ]; then
	HPORT=28989
	mkdir -p "$OUT/www/main"
	[ "$WWW" = 404 ] || cp "$OUT/srv/main/z_dltest.pk3" "$OUT/www/main/"
	python3 -m http.server $HPORT --bind 127.0.0.1 --directory "$OUT/www" >"$OUT/http.log" 2>&1 &
	BOT=$!
	WWW_ARGS="+sets sv_wwwBaseURL \"http://127.0.0.1:$HPORT\"" # quoted: // starts a comment
fi
start_sway 640x480 d
sleep 2
(cd "$OUT/srv" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy \
	LIBCOD1_GPU=default exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" +set dedicated 1 +set sv_pure 1 \
	+set sv_allowDownload 1 +set net_port $PORT $WWW_ARGS +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
CLEANUP="$OUT/srv/__CoDMP"

for i in $(seq 30); do [ "$(players $PORT)" != NO-REPLY ] && break; sleep 1; done

fails=0

printf 'wait 300\n+forward\nwait 100\n-forward\nwait 100\ndisconnect\nquit\n' >"$OUT/client/main/dl.cfg"
(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 SDL_VIDEODRIVER=wayland exec timeout 90 "$REPO/build/libcod1" \
	+set fs_homepath "$OUT/client" +set r_lowpower 1 +set name libcod1_dl +set cl_allowDownload 1 +set developer 1 \
	+set cl_team axis +set cl_weapon kar98k_mp +connect 127.0.0.1:$PORT) >"$OUT/client.log" 2>&1 &
CLIENT=$!
for i in $(seq 60); do grep -q "^first snapshot" "$OUT/client.log" && break; sleep 1; done
sleep 3
during=$(players $PORT)
kill $CLIENT 2>/dev/null
wait $CLIENT 2>/dev/null

check "the server loads the pak" 'grep -q "z_dltest.pk3 (" "$OUT/server.log"'
check "missing pak listed for download (into main/downloads/)" 'grep -q "^Need paks: @main/z_dltest.pk3@main/downloads/z_dltest.pk3" "$OUT/client.log"'
check "downloaded byte for byte" 'cmp -s "$OUT/srv/main/z_dltest.pk3" "$OUT/client/main/downloads/z_dltest.pk3" && [ ! -e "$OUT/client/main/downloads/z_dltest.pk3.tmp" ]'
check "the gamestate again after donedl, nothing missing" '[ "$(grep -c "^gamestate: map mp_harbor" "$OUT/client.log")" -ge 2 ]'
check "pure: not dropped (cp accepted), in the world" 'echo "$during" | grep -q "^0 [0-9]\{1,3\} \"libcod1_dl\"" && ! echo "$during" | grep -q " 999 " && ! grep -qi "unpure\|CANNOTVALIDATEPURE" "$OUT/client.log" "$OUT/server.log"'
if [ "$WWW" = 1 ]; then
	check "over HTTP" 'grep -q "^HTTP download: http://127.0.0.1:$HPORT/main/z_dltest.pk3" "$OUT/client.log" && grep -q "GET /main/z_dltest.pk3 HTTP/1.1\" 200" "$OUT/http.log" && ! grep -q "failed: over UDP" "$OUT/client.log"'
elif [ "$WWW" = 404 ]; then
	check "HTTP failed, then UDP" 'grep -q "\" 404" "$OUT/http.log" && grep -q "HTTP download of main/z_dltest.pk3 failed: over UDP" "$OUT/client.log"'
fi
exit $fails
