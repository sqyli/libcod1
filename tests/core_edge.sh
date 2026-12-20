#!/bin/sh
# Command line and cvar edge cases: tests/fixtures/core_edge.cfg (quotes, comments, semicolons,
# an unterminated quote, CRLF lines, seta/sets/setu, toggle, a read-only cvar, a colored name)
# run by our engine, its cvars (flags and values; colors stripped, as the original prints them)
# compared with the original's in tests/expected/core_edge.cvars, and what writeconfig wrote (the
# binds, the archived edge cvars, raw) with tests/expected/core_edge.written. --update records
# both again (the loader, headless sway).
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MP11=$(tests/stock.sh)
OUT=$REPO/build/core_edge
rm -rf "$OUT" && mkdir -p "$OUT/home/main"
cp tests/fixtures/core_edge.cfg "$OUT/home/main/"
pick() { grep -aE '^[SURIALC ]{7} ([tT][0-9]+|name|protocol|version|shortversion) "' | sed 's/\^[^^]//g' | sort -k2; }
written() { grep -aE '^(bind |unbindall|// generated|seta ([tT][0-9]+|name) )' "$OUT/home/main/core_out.cfg"; }
if [ "$1" = --update ]; then
	start_sway 1024x768 w
	GAME=
		sleep 2
	(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 \
		exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/home" +exec core_edge.cfg +cvarlist) >"$OUT/orig.log" 2>&1 &
	GAME=$!
	for i in $(seq 60); do grep -q "total cvars" "$OUT/orig.log" 2>/dev/null && break; sleep 1; done
	pick <"$OUT/orig.log" >tests/expected/core_edge.cvars
	written >tests/expected/core_edge.written
	echo "recorded $(wc -l <tests/expected/core_edge.cvars) cvars, $(wc -l <tests/expected/core_edge.written) written lines"
	exit 0
fi
(cd "$MP11" && SDL_AUDIO_DRIVER=dummy exec "$REPO/build/libcod1" +set fs_homepath "$OUT/home" +exec core_edge.cfg +cvarlist) >"$OUT/ours.log" 2>&1
pick <"$OUT/ours.log" >"$OUT/ours.cvars"
written >"$OUT/ours.written"
fails=0
# our fix (quirks.md, Cmd_TokenizeString): bytes from 0x80 are text, not whitespace, so
# "set t36 é" sets it; the original's signed compare drops the value (no t36). Checked here,
# then left out of the comparison
if grep -q ' t36 "é"$' "$OUT/ours.cvars"; then
	echo "ok   non-ASCII value kept (set t36 é; the original loses it)"
else
	echo "FAIL non-ASCII value: no t36 \"é\""; fails=1
fi
grep -v ' t36 "é"$' "$OUT/ours.cvars" >"$OUT/ours.cvars.cmp" && mv "$OUT/ours.cvars.cmp" "$OUT/ours.cvars"
if diff tests/expected/core_edge.cvars "$OUT/ours.cvars" >"$OUT/diff"; then
	echo "ok   command line / cvar edge cases ($(wc -l <"$OUT/ours.cvars") cvars as the original's)"
else
	echo "FAIL command line / cvar edge cases (< original, > ours):"; cat "$OUT/diff"; fails=1
fi
if diff tests/expected/core_edge.written "$OUT/ours.written" >"$OUT/diff.written"; then
	echo "ok   writeconfig ($(wc -l <"$OUT/ours.written") lines as the original's: binds, archived cvars)"
else
	echo "FAIL writeconfig (< original, > ours):"; cat "$OUT/diff.written"; fails=1
fi
exit $fails
