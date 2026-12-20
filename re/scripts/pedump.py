#!/usr/bin/env python3
# pedump.py <pe file> <hex va> <dwords> [cols]: dwords at va, pointers to C strings shown as strings
import struct, sys
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3c)[0]
base = struct.unpack_from('<I', d, pe + 52)[0]
n, opt = struct.unpack_from('<H', d, pe + 6)[0], struct.unpack_from('<H', d, pe + 20)[0]
secs = [struct.unpack_from('<8sIIII', d, pe + 24 + opt + i * 40) for i in range(n)]
def off(va, data_only=False):
	rva = va - base
	for nm, vs, sva, rs, ro in secs:
		if rs and sva <= rva < sva + min(vs, rs):
			return None if data_only and nm.startswith(b'.text') else ro + rva - sva
	return None
def show(v):
	o = off(v, True)
	if o is not None and v >= base:
		e = d.find(b'\0', o)
		s = d[o:e]
		if 0 < len(s) < 80 and all(32 <= c < 127 for c in s):
			return '"%s"' % s.decode()
	f = struct.unpack('<f', struct.pack('<I', v))[0]
	if v and 1e-4 < abs(f) < 1e7:
		return '%#x(%g)' % (v, f)
	return '%#x' % v
va, cnt = int(sys.argv[2], 16), int(sys.argv[3])
cols = int(sys.argv[4]) if len(sys.argv) > 4 else 1
for i in range(0, cnt, cols):
	o = off(va + i * 4)
	if o is None:
		print('%#x: (bss)' % (va + i * 4)); break
	print('%#x: ' % (va + i * 4) + ' '.join(show(struct.unpack_from('<I', d, o + j * 4)[0]) for j in range(cols)))
