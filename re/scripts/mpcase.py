#!/usr/bin/env python3
# mpcase.py <n>...: the disassembly of MP 1.1 SV_GameSystemCalls (0x456800) case n, up to its next jump
import struct, subprocess, sys
exe = 're/bin/mp11/CoDMP.exe'
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
n, opt = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
secs = [struct.unpack_from('<8sIIII', d, pe + 24 + opt + i * 40) for i in range(n)]
def off(va):
	for _, vs, v, rs, ro in secs:
		if v <= va - 0x400000 < v + max(vs, rs):
			return ro + va - 0x400000 - v
for a in sys.argv[1:]:
	k = int(a, 0)
	target = struct.unpack_from('<I', d, off(0x45764c) + 4 * d[off(0x45789c) + k])[0]
	out = subprocess.run(['objdump', '-d', '--no-show-raw-insn', exe, '--start-address=%#x' % target,
			      '--stop-address=%#x' % (target + 160)], capture_output=True, text=True).stdout
	print('== case %d at %#x' % (k, target))
	for line in out.splitlines()[7:]:
		print(line)
		if 'ret' in line.split('\t')[-1] or 'jmp ' in line:
			break
