# tests/lib.sh: what the test scripts share; sourced after `cd` to the repo root (". tests/lib.sh").
#   start_sway [WxH] [tag]   a headless sway on the iGPU (LIBCOD1_TEST_DRM; waking the NVIDIA card for
#                            it hung its driver), borderless windows, runtime dir $R (a short /tmp
#                            path: the socket path limit); exports its display
#   start_keyboard           a long-lived keyboard on the seat (per-call devices come too late for SDL)
#   start_pointer            a long-lived pointer: tests/vpointer.py fed through the fifo $PTR (fd 9)
#   wait_server PORT [tries] until a server answers getinfo on 127.0.0.1:PORT (1 if never)
#   oob PORT QUERY           a connectionless query to 127.0.0.1:PORT: the reply (all its packets)
#                            without their 0xffffffff headers, else NO-REPLY (status 1)
#   players PORT             the player lines of its getstatus, else NO-REPLY
#   check NAME CONDITION     prints ok/FAIL, counts $fails;  peak FILE: the largest s16 sample
# At exit: the processes in GAME SERVER CLIENT PIDS BOT KILLER PLAYER VIEWER with everything they
# started (a game under timeout or a subshell), the input devices, sway, $R, the install's
# __CoDMP and the paths in $CLEANUP. Only our own processes: the user may be playing.
REPO=$PWD
fails=0

# a process and its descendants, gathered first (a parent may exit before its child)
kill_tree()
{
	_k="$*" _all=
	while [ -n "$_k" ]; do
		_all="$_all $_k"
		_k=$(for _p in $_k; do pgrep -P "$_p"; done)
	done
	[ -n "$_all" ] && kill -9 $_all 2>/dev/null
	return 0
}

cleanup()
{
	kill_tree $GAME $SERVER $CLIENT $PIDS $BOT $KILLER $PLAYER $VIEWER
	kill $KEYBOARD $POINTER $SWAY 2>/dev/null
	rm -rf "$R" ${MP11:+"$MP11/__CoDMP"} $CLEANUP
}
trap cleanup EXIT

start_sway()
{
	R=$(mktemp -d /tmp/libcod1${2:-t}.XXXX)
	printf 'output HEADLESS-1 resolution %s\ndefault_border none\n' "${1:-640x480}" >"$R/c"
	env -u WAYLAND_DISPLAY -u DISPLAY XDG_RUNTIME_DIR=$R WLR_BACKENDS=headless WLR_RENDER_DRM_DEVICE=${LIBCOD1_TEST_DRM:-/dev/dri/renderD128} \
		WLR_LIBINPUT_NO_DEVICES=1 sway -c "$R/c" >/dev/null 2>&1 &
	SWAY=$!
	for i in 1 2 3 4 5 6 7 8 9 10; do [ -S "$R/wayland-1" ] && break; sleep 0.5; done
	export XDG_RUNTIME_DIR=$R WAYLAND_DISPLAY=wayland-1
	unset DISPLAY
}

start_keyboard()
{
	wtype -s 3600000 &
	KEYBOARD=$!
}

start_pointer()
{
	export PTR=$R/ptr
	mkfifo "$PTR"
	python3 tests/vpointer.py "$PTR" >/dev/null 2>&1 &
	POINTER=$!
	exec 9>"$PTR"
}

oob() { python3 -c "
import socket,sys
s=socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2)
s.sendto(b'\xff\xff\xff\xff' + sys.argv[2].encode(), ('127.0.0.1', int(sys.argv[1])))
out=b''
try:
  while True: out+=s.recv(65536)[4:]; s.settimeout(0.3)
except socket.timeout: pass
sys.stdout.write(out.decode('latin1') if out else 'NO-REPLY\n'); sys.exit(not out)" "$1" "$2"; }
players() { r=$(oob "$1" getstatus) || { echo NO-REPLY; return 1; }; printf '%s\n' "$r" | tail -n +3 | grep .; }
wait_server() { for i in $(seq ${2:-40}); do oob "$1" "getinfo xxx" >/dev/null && return 0; sleep 1; done; return 1; }

check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
peak() { python3 -c "import array,sys; a=array.array('h',open(sys.argv[1],'rb').read()); print(max(map(abs,a),default=0))" "$1"; }
