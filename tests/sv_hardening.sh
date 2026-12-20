#!/bin/sh
# Our dedicated server limits connectionless packets (fix: the original answered all): 30 getinfo
# at once from the host's LAN address get about 10 answers (per address: 10 a second), rcon tries
# too (the original: one rcon every 500 ms from anyone); from loopback all 30 (never limited). Then,
# a second later, that address is answered again. Chat loses its control bytes (0x14-0x16: the
# localization markers a client would expand; names too, but our tokenizer can't send one).
cd "$(dirname "$0")/.." || exit 1
. tests/lib.sh
PORT=28995 OUT=$REPO/build/sv_hardening
MP11=$(tests/stock.sh)
LAN=$(ip -4 route get 1.1.1.1 2>/dev/null | grep -o 'src [0-9.]*' | cut -d' ' -f2)
[ -n "$LAN" ] || { echo "sv_hardening: skipped, no LAN address"; exit 0; }
rm -rf "$OUT" && mkdir -p "$OUT"
(cd "$MP11" && exec timeout 60 "$REPO/build/libcod1_ded" +set fs_homepath "$OUT/home" +set net_port $PORT \
	+set rcon_password right +set g_gametype dm +map mp_harbor) >"$OUT/server.log" 2>&1 &
SERVER=$!
wait_server $PORT || { echo "sv_hardening: the server didn't start"; exit 1; }
burst() { # source address, command, count: how many answers
	python3 -c "
import socket,sys,time
s=socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind((sys.argv[1], 0)); s.settimeout(0.5)
for i in range(int(sys.argv[3])): s.sendto(b'\xff\xff\xff\xff' + sys.argv[2].encode(), (sys.argv[1], $PORT))
n=0
try:
    while True: s.recv(65536); n+=1
except socket.timeout: pass
print(n)" "$@"
}
lan=$(burst "$LAN" "getinfo x" 30)
lo=$(burst 127.0.0.1 "getinfo x" 30)
sleep 1.2
rcon=$(burst "$LAN" "rcon wrong status" 30)
sleep 1.2
again=$(burst "$LAN" "getinfo x" 1)
mkdir -p "$OUT/cl/main"
printf 'wait 300\nsay "hi\024EXE_DISCONNECTED"\nwait 100\ndisconnect\nquit\n' >"$OUT/cl/main/c.cfg"
(cd "$MP11" && SDL_AUDIO_DRIVER=dummy SDL_VIDEODRIVER=dummy exec timeout 30 "$REPO/build/libcod1" +set fs_homepath "$OUT/cl" \
	+set r_headless 1 +set cl_bot 1 +connect 127.0.0.1:$PORT +exec c.cfg) >"$OUT/client.log" 2>&1
line=$(grep -a "hiEXE_DISCONNECTED" "$OUT/server.log" | grep -av "^say:" | head -1)
check "chat without control bytes" '[ -n "$line" ] && ! echo "${line#*^7: }" | grep -aq "$(printf "\024")"'
check "LAN address: 30 getinfo, about 10 answered ($lan)" '[ "$lan" -ge 9 ] && [ "$lan" -le 12 ]'
check "loopback: all 30 answered ($lo)" '[ "$lo" = 30 ]'
check "LAN address: 30 rcon tries, about 10 answered ($rcon)" '[ "$rcon" -ge 9 ] && [ "$rcon" -le 12 ]'
check "answered again a second later ($again)" '[ "$again" = 1 ]'
exit $fails
