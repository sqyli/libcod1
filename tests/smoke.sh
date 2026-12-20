#!/bin/sh
# Boots the original games headless and checks they reach each stage.
# Each case runs in a headless sway (Wayland, GPU rendering): wait for a log line, screenshot
# (grim), check the picture isn't black. Needs sway, grim, wtype.
# Game installs come from LIBCOD1_MP11 / LIBCOD1_SP13 (defaults below); missing ones are skipped.
# Output: build/smoke/<case>.log, .png and .raw (audio). Exit status = number of failed cases.
# Cases run one at a time in the same compositor. ONLY=regex runs matching cases.
# Everything renders on the integrated GPU (LIBCOD1_TEST_DRM, LIBCOD1_GPU=default): waking the discrete
# NVIDIA one from runtime suspend for a headless compositor has hung its driver.
# LIBCOD1_WINDOWED=1: the user's autoexec may ask for fullscreen; tests always use a window.

cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
BIN=$PWD/build/libcod1-loader
OUT=$PWD/build/smoke
MP11=$("$(dirname "$0")/stock.sh") # stock paks only (no downloaded pk3s)
SP13=${LIBCOD1_SP13:-$HOME/Downloads/Call of Duty - R 1.5}
rm -rf "$OUT" && mkdir -p "$OUT"
fails=0

# compositor: short runtime dir (Wayland socket paths are limited to 108 bytes)
RUNDIR=$(mktemp -d /tmp/libcod1w.XXXX)
printf 'output HEADLESS-1 resolution 1920x1080\ndefault_border none\n' >"$RUNDIR/sway.conf"
env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR="$RUNDIR" WLR_BACKENDS=headless WLR_RENDER_DRM_DEVICE=${LIBCOD1_TEST_DRM:-/dev/dri/renderD128} WLR_LIBINPUT_NO_DEVICES=1 \
	sway -c "$RUNDIR/sway.conf" >"$OUT/sway.log" 2>&1 &
SWAY=$!
CLEANUP="$RUNDIR"
for i in 1 2 3 4 5 6 7 8 9 10; do [ -S "$RUNDIR/wayland-1" ] && break; sleep 0.5; done
export XDG_RUNTIME_DIR="$RUNDIR" WAYLAND_DISPLAY=wayland-1
unset DISPLAY
# a virtual keyboard that lives for the whole run: the seat has a keyboard before the game
# starts (each wtype call adds its own short-lived one, too late for the client to bind it)
start_keyboard
# and a pointer, for the same reason (wlrctl adds one per call): tests/vpointer.py reads
# commands from $PTR; fd 9 keeps the fifo open between writers
PTR=$RUNDIR/ptr
mkfifo "$PTR"
python3 tests/vpointer.py "$PTR" >"$OUT/vpointer.log" 2>&1 &
POINTER=$!
exec 9>"$PTR"
export PTR

# case <name> <gamedir> <exe> <marker regex> <timeout s> [game args...]
# SOUND=1: the mixed audio (written to <case>.raw, never the speakers) must not be silent
# INPUT=keys: after the marker, hold each key and check the player moves (tests/input.py)
# CLICK="x,y[;x,y]": after the screenshot, click those menu points (640x480 UI coordinates) and
#   check the screen changed (<case>-click.png, taken CLICK_WAIT seconds later)
# AFTER=regex: must match the log (grep -Pzo, multi-line) once the clicks are done
case_() {
	name=$1 dir=$2 exe=$3 marker=$4 limit=$5
	shift 5
	if [ -n "$ONLY" ] && ! echo "$name" | grep -qE "$ONLY"; then
		unset SOUND INPUT CLICK CLICK_WAIT AFTER
		return
	fi
	HOME_DIR=$OUT/$name.home
	export HOME_DIR INPUT CLICK CLICK_WAIT
	if [ ! -f "$dir/$exe" ]; then
		echo "SKIP $name ($dir/$exe missing)"
		return
	fi
	log=$OUT/$name.log home=$OUT/$name.home
	mkdir -p "$home"
	# fs_homepath keeps configs/screenshots out of the install; the lock file still lands in it
	(
		cd "$dir" || exit
		LIBCOD1_TRACE=${LIBCOD1_TRACE:-} LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE="$OUT/$name.raw" LIBCOD1_WINDOWED=1 \
			"$BIN" "$exe" +set fs_homepath "C:$HOME_DIR" "$@" >"$log" 2>&1 &
		pid=$!
		t=0
		while [ $t -lt "$limit" ] && kill -0 $pid 2>/dev/null && ! grep -qE "$marker" "$log"; do
			sleep 1
			t=$((t + 1))
		done
		if grep -qE "$marker" "$log"; then
			sleep 4 # let a few frames render and sounds start
			grim "$OUT/$name.png"
			if [ -n "$CLICK" ]; then
				python3 "$REPO/tests/input.py" "$log" "click:$CLICK" >"$log.click" 2>&1
				sleep "${CLICK_WAIT:-0}"
				grim "$OUT/$name-click.png"
			fi
			if [ -n "$INPUT" ]; then
				[ -n "$CLICK" ] && export INPUT_NO_ESCAPE=1 # a clicked-into game has no menu open
				python3 "$REPO/tests/input.py" "$log" "$INPUT" >"$log.input" 2>&1
				echo "input exit $?" >>"$log.input"
			fi
		fi
		# a game started by the one under test (MP <-> SP buttons)
		child=$(sed -n 's/^CreateProcess: .*, pid \([0-9]*\)$/\1/p' "$log" | tail -1)
		[ -n "$child" ] && kill -9 "$child" 2>/dev/null
		kill $pid 2>/dev/null
		# known rare hang in Miles shutdown (STATUS.md): don't let it stall the run
		t=0
		while kill -0 $pid 2>/dev/null && [ $t -lt 10 ]; do sleep 0.5; t=$((t + 1)); done
		kill -9 $pid 2>/dev/null
		wait $pid 2>/dev/null
	)
	rm -f "$dir/__CoDMP" "$dir/__CoDSP" "$dir/__CoDSP" "$SP13/__CoDSP" "$MP11/__CoDMP"

	why=
	if grep -q "^unimplemented:" "$log"; then
		why=$(grep -m1 "^unimplemented:" "$log")
	elif ! grep -qE "$marker" "$log"; then
		why="no '$marker' within ${limit}s; last: $(grep -v WARNING "$log" | tail -1)"
	elif [ ! -f "$OUT/$name.png" ]; then
		why="no screenshot"
	else
		mean=$(magick "$OUT/$name.png" -colorspace gray -format "%[fx:mean]" info:)
		awk "BEGIN { exit !($mean < 0.01) }" && why="screenshot is black (mean $mean)"
	fi
	if [ -z "$why" ] && [ -n "$SOUND" ]; then
		peak=$(python3 -c "import array,sys; a=array.array('h',open(sys.argv[1],'rb').read()); print(max(map(abs,a),default=0))" "$OUT/$name.raw")
		[ "$peak" -lt 200 ] && why="audio is silent (peak $peak)"
	fi
	if [ -z "$why" ] && [ -n "$CLICK" ]; then
		if [ ! -f "$OUT/$name-click.png" ]; then
			why="click: no screenshot ($(tail -1 "$log.click" 2>/dev/null))"
		else
			diff=$(magick compare -metric RMSE "$OUT/$name.png" "$OUT/$name-click.png" null: 2>&1 | sed 's/.*(\(.*\))/\1/')
			awk "BEGIN { exit !($diff < 0.02) }" && why="click: screen didn't change (RMSE $diff)"
		fi
	fi
	if [ -z "$why" ] && [ -n "$AFTER" ] && ! grep -Pzoq "$AFTER" "$log"; then
		why="after the clicks: no '$AFTER' in the log"
	fi
	if [ -z "$why" ] && [ -n "$INPUT" ] && ! grep -q "input exit 0" "$log.input"; then
		why="input: $(grep FAIL "$log.input" | tr '\n' ' ')"
	fi
	if [ -n "$why" ]; then
		echo "FAIL $name: $why"
		fails=$((fails + 1))
	else
		echo "ok   $name"
	fi
	unset SOUND INPUT CLICK CLICK_WAIT AFTER # sh keeps "VAR=x func" assignments after the call
}
export BIN REPO

SOUND=1 CLICK="420,287" case_ mp11-menu "$MP11" CoDMP.exe "Common Initialization Complete" 60 +set com_introplayed 1 # click: Options
CLICK="420,287;428,267" case_ mp11-video "$MP11" CoDMP.exe "Common Initialization Complete" 60 +set com_introplayed 1 +set r_mode 17 # Options > Graphics: our extra modes
# Single Player: the MP menu starts SP 1.3 through our loader (CreateProcessA redirect: LIBCOD1_SP_EXE)
LIBCOD1_SP_EXE="$SP13/CoDSP.exe" LIBCOD1_CHILD_ARGS="+set fs_homepath C:$OUT/mp11-switch.home/sp +set com_introplayed 1" \
	CLICK="440,347;277,236" CLICK_WAIT=25 AFTER="CreateProcess: CoDSP.exe(.|\n)*Common Initialization Complete" \
	case_ mp11-switch "$MP11" CoDMP.exe "Common Initialization Complete" 60 +set com_introplayed 1 # Single Player > Yes
SOUND=1 INPUT=wsad case_ mp11-map "$MP11" CoDMP.exe "CL_InitCGame" 120 +set com_introplayed 1 +bind p viewpos +devmap mp_harbor
SOUND=1 case_ sp13-menu "$SP13" CoDSP.exe "Common Initialization Complete" 60 +set com_introplayed 1
case_ sp13-intro "$SP13" CoDSP.exe "Common Initialization Complete" 60 +set r_mode 17 # intro video at 16:9 (was black)
CLICK="320,462" CLICK_WAIT=8 INPUT=wsad case_ sp13-map "$SP13" CoDSP.exe "CL_InitCGame" 180 +set com_introplayed 1 +bind p viewpos +devmap training # click: start the mission

# a fatal error (no game data at the base path) must end the process: the game waits for its
# error console window to be closed, which we answer with a quit
if [ -z "$ONLY" ] || echo mp11-fatal | grep -qE "$ONLY"; then
	mkdir -p "$OUT/mp11-fatal.home"
	(cd "$MP11" && LIBCOD1_GPU=default SDL_VIDEODRIVER=wayland SDL_AUDIO_DRIVER=dummy LIBCOD1_WINDOWED=1 \
		exec timeout -s KILL 30 "$BIN" CoDMP.exe +set fs_basepath "C:$OUT/mp11-fatal.home" \
		+set fs_homepath "C:$OUT/mp11-fatal.home" >"$OUT/mp11-fatal.log" 2>&1)
	status=$?
	rm -f "$MP11/__CoDMP"
	if [ $status -ne 137 ] && grep -q "^\[MessageBox\] Fatal Error" "$OUT/mp11-fatal.log"; then
		echo "ok   mp11-fatal"
	else
		echo "FAIL mp11-fatal: status $status, $(tail -1 "$OUT/mp11-fatal.log")"
		fails=$((fails + 1))
	fi
fi

echo "$fails failed"
exit $fails
