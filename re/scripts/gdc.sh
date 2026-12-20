#!/bin/sh
# (re/export/extra/mp11: DecompileAt.java output for functions Ghidra missed: data/code-referenced ones)
# dc <addr>...: the Windows game_mp decompilation of each function (blank lines and warnings dropped)
cd "$(dirname "$0")/../export"
for a in "$@"; do
	echo "=== $a"
	cat mp11/game_mp_x86.dll/${a}_*.c extra/mp11/game_mp_x86.dll/${a}.c 2>/dev/null | grep -v '^$\|WARNING'
done
