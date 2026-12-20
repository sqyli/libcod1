#!/bin/sh
# Compares our engine (build/libcod1) with the original game on the user's install:
#   - file system search path (pk3 names, file counts, order)
#   - cvar values after the startup configs (every cvar we have must match the original)
# The original's output is recorded once with --update (runs it through the loader in a
# headless sway); normal runs only start our engine. Expected files: tests/expected/<target>.*
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
MP11=$("$(dirname "$0")/stock.sh") # stock paks only (no downloaded pk3s)
OUT=$PWD/build/conformance
mkdir -p "$OUT"
fails=0

# normalize "path" output to "pk3name count" / "<dir>" lines, in order
paths() { sed -n '/^Current search path:/,/^$/p' | grep -aE '\.pk3 \([0-9]+ files\)|/main$|/Main$' |
	sed -E 's|.*[/\\]([^/\\]+\.pk3) \(([0-9]+) files\)|\1 \2|; s|.*[/\\][mM]ain$|<dir>|' | head -40; }
cvars() { grep -aE '^[SURIALC ]{7} [A-Za-z0-9_]+ "' | sed -E 's/^.{7} //' | sort; }

if [ "$1" = --update ]; then
	start_sway 1024x768 w
	rm -rf "$OUT/orig.home" && mkdir -p "$OUT/orig.home" # a fresh profile: no config from an earlier run
	(cd "$MP11" && XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1 LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 \
		exec "$REPO/build/libcod1-loader" +set fs_homepath "C:$OUT/orig.home" +path +cvarlist >"$OUT/orig.log" 2>&1) &
	GAME=$!
	for i in $(seq 60); do grep -q "total cvars" "$OUT/orig.log" 2>/dev/null && break; sleep 1; done
	# the second "Current search path" is the +path one (the first is FS_Startup)
	awk '/^Current search path:/{n++} n==2' "$OUT/orig.log" | paths >tests/expected/mp11.path
	cvars <"$OUT/orig.log" | sed -E "s|[/\\\\]home[/\\\\]$USER|~|g; s|^username \".*\"$|username \"user\"|" >tests/expected/mp11.cvars # (no personal paths)
	echo "recorded $(wc -l <tests/expected/mp11.path) search path entries, $(wc -l <tests/expected/mp11.cvars) cvars"
	exit 0
fi

(cd "$MP11" && "$REPO/build/libcod1" +set fs_homepath "$OUT/home" +path +cvarlist >"$OUT/ours.log" 2>&1)
awk '/^Current search path:/{n++} n==2' "$OUT/ours.log" | paths >"$OUT/ours.path"
cvars <"$OUT/ours.log" >"$OUT/ours.cvars"

# the original lists our home dir too only when it exists; ours always matches its own setup
if diff <(grep -v '<dir>' tests/expected/mp11.path) <(grep -v '<dir>' "$OUT/ours.path") >"$OUT/path.diff"; then
	echo "ok   search path ($(wc -l <"$OUT/ours.path") entries)"
else
	echo "FAIL search path:"; cat "$OUT/path.diff"; fails=$((fails + 1))
fi

# every cvar we set must have the original's value. Known differences (cvar names) in
# tests/expected/mp11.cvars.skip: fs paths (host vs C:\ form), and
# cl_maxpackets (ours 125: a move every frame, the original 30), rate (ours 25000, the original 5000).
join -j1 <(sed 's/ /\t/' "$OUT/ours.cvars" | sort -t"$(printf '\t')" -k1,1) \
	<(sed 's/ /\t/' tests/expected/mp11.cvars | sort -t"$(printf '\t')" -k1,1) -t"$(printf '\t')" |
	awk -F'\t' 'NR == FNR { skip[$1] = 1; next } !($1 in skip) && $2 != $3' tests/expected/mp11.cvars.skip - >"$OUT/cvars.diff"
# our engine's own cvars (test/debug knobs the original doesn't have): tests/expected/ours.cvars
missing=$(cut -d' ' -f1 "$OUT/ours.cvars" | while read n; do grep -q "^$n " tests/expected/mp11.cvars || grep -qx "$n" tests/expected/ours.cvars || echo "$n"; done)
if [ ! -s "$OUT/cvars.diff" ] && [ -z "$missing" ]; then
	echo "ok   cvars ($(wc -l <"$OUT/ours.cvars") match the original)"
else
	echo "FAIL cvars:"; sed 's/^/  differs: /' "$OUT/cvars.diff"; for n in $missing; do echo "  not in original: $n"; done
	fails=$((fails + 1))
fi
exit $fails
