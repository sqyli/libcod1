#!/bin/sh
# Import + analyze the target binaries into re/ghidra/libcod1, then export decompilation to re/export.
# "re/import.sh export" only re-runs the export on the existing project.
cd "$(dirname "$0")/.." || exit 1
# sets: mp11, sp13, mp15, mss (Miles 6.5 mss32.dll: its software reverb) (Windows; mp15 = 1.5 MP, to read later fixes), lnx11 (1.1d Linux server: cod_lnxded + game.mp.i386.so, with symbols)
for set in ${SETS:-mp11 sp13 lnx11}; do
	if [ "$1" != export ]; then
		analyzeHeadless re/ghidra "libcod1/$set" -import re/bin/$set/* -overwrite -max-cpu 6 \
			> re/ghidra/import_$set.log 2>&1
	fi
	LIBCOD1_SET=$set analyzeHeadless re/ghidra "libcod1/$set" -process -noanalysis -readOnly \
		-scriptPath re/scripts -postScript ExportDecomp.java \
		> re/ghidra/export_$set.log 2>&1
done
echo done > re/ghidra/import.done
