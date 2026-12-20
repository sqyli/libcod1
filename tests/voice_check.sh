#!/bin/sh
# Voice chats (cg_voice.c) against the original client: an original dedicated server, a test
# mp/allies_chat.voice and mp/axis_chat.voice in each client's home (stock ships none), each client
# a spectator saying "vsay hello" then "vsay_team hello": the console lines the same (the chat line,
# the file loading), and no error on ours.
# usage: tests/voice_check.sh
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
export SDL_AUDIO_DRIVER=dummy
OUT=$REPO/build/voice_check MP11=$(tests/stock.sh) PORT=28966
rm -rf "$OUT" && mkdir -p "$OUT"
for h in orig ours; do
	mkdir -p "$OUT/$h/main/mp"
	mkdir -p "$OUT/$h/main/soundaliases"
	printf 'name,file,subtitle,channel\nlibcod1_subtitle,misc/pu_weapon01.wav,CGAME_UNKNOWN,local\n' >"$OUT/$h/main/soundaliases/libcod1_test.csv"
	printf 'male\n// a test list\nhello\n{\n\tlibcod1_subtitle\n\tlibcod1_subtitle headiconTalkBalloon\n}\n' >"$OUT/$h/main/mp/allies_chat.voice"
	cp "$OUT/$h/main/mp/allies_chat.voice" "$OUT/$h/main/mp/axis_chat.voice"
	printf 'wait 900\nvsay hello\nwait 200\nvsay_team hello\nwait 100\nscreenshot\nwait 200\nquit\n' >"$OUT/$h/main/v.cfg"
done
start_sway 640x480 v
(cd "$MP11" && SDL_VIDEODRIVER=wayland LIBCOD1_GPU=default exec timeout 120 "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/server" \
	+set dedicated 1 +set sv_pure 0 +set net_port $PORT +set g_gametype dm +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
wait_server $PORT
(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland LIBCOD1_WINDOWED=1 exec timeout 60 ${ORIG_GDB:+gdb -q -batch -x "$ORIG_GDB" --args} "$REPO/build/libcod1-loader" CoDMP.exe \
	+set fs_homepath "C:$OUT/orig" +set com_introplayed 1 +set r_mode 3 +set cg_subtitleMinTime 30 +set name voice_o +connect 127.0.0.1:$PORT +exec v.cfg) >"$OUT/orig.log" 2>&1
(cd "$MP11" && SDL_VIDEODRIVER=wayland exec timeout 60 "$REPO/build/libcod1" +set fs_homepath "$OUT/ours" +set r_lowpower 1 \
	+set r_width 640 +set r_height 480 +set cg_subtitleMinTime 30 +set name voice_o +set cl_team spectator +connect 127.0.0.1:$PORT +exec v.cfg) >"$OUT/ours.log" 2>&1
kill $SERVER 2>/dev/null
wait $SERVER 2>/dev/null
fails=0
# the lines without color codes (the original's log strips them); "voice chat memory size" left out
# (its hunk bytes for the lists: 2240 with these files; ours keeps fixed arrays)
for f in orig ours; do tr -d '\r' <"$OUT/$f.log" | grep -a "voice chat file\|voice_o.*unknown" | sed 's/\^[0-9]//g' >"$OUT/$f.lines"; done
check "the original: the lists loaded and two chat lines" '[ "$(grep -c unknown "$OUT/orig.lines")" = 2 ]'
check "ours: the same lines" 'cmp -s "$OUT/orig.lines" "$OUT/ours.lines" || { diff "$OUT/orig.lines" "$OUT/ours.lines"; false; }'
for f in orig ours; do magick "$(ls "$OUT/$f/main/screenshots/"*.tga | head -1)" "$OUT/$f-shot.png" 2>/dev/null; done
magick "$OUT/orig-shot.png" "$OUT/ours-shot.png" +append "$OUT/side.png" 2>/dev/null
check "no error on ours" '! grep -qiE "^ERROR|unimplemented" "$OUT/ours.log"'
exit $fails
