#!/usr/bin/env python3
# pestr.py <pe file> <hex va>...: the C strings at those virtual addresses
import struct, sys
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
base = struct.unpack_from('<I', d, pe + 52)[0]
n, opt = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
secs = [struct.unpack_from('<8sIIII', d, pe + 24 + opt + i * 40) for i in range(n)]
for a in sys.argv[2:]:
	rva = int(a, 16) - base
	for _, vs, va, rs, ro in secs:
		if va <= rva < va + max(vs, rs):
			o = ro + rva - va
			print(a, d[o:d.index(b'\0', o)])
