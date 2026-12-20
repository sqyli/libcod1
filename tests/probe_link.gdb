# A linked entity's tag on either server (tests/sv_testclients.sh PROBE_GDB=tests/probe_link.gdb
# PROBE_GSC=tests/probe_scr.gsc), logged as hex words:
# "LINK BONE <bone matrix 4x4> <parent axis 4x3>": G_CalcTagParentAxis' MatrixMultiply (0x2003b36a);
# "ROT IN <entnum> <bone> <angles>", "ROT OUT <rot/trans 8>": the bone controllers' G_DObjSetRotTrans
# (0x2003b790); "SKEL <masks 12> <rot/trans: bones x 8>": the last DObjCalcSkel's input (0x481780)
# before each LINK BONE. The original: hardware breakpoints in game_mp_x86.dll (4 with probe_seed's); ours:
# by symbol.
set pagination off
set confirm off
python
import gdb
inf = lambda: gdb.selected_inferior()
reg = lambda r: int(gdb.parse_and_eval(r)) & 0xffffffff
words = lambda a, n: ' '.join('%08x' % int.from_bytes(inf().read_memory(a + 4 * i, 4).tobytes(), 'little') for i in range(n))
def out(s):
	print(s, flush=True)
skel = {}
class At(gdb.Breakpoint):
	def __init__(self, spec, fn, **kw):
		super().__init__(spec, internal=True, **kw); self.fn = fn
	def stop(self):
		self.fn(); return False
if gdb.lookup_global_symbol('G_GeneralLink') is not None:
	class Ret(gdb.FinishBreakpoint):
		def __init__(self, fr, ptr, n, tag):
			super().__init__(fr, internal=True); self.ptr, self.n, self.tag = ptr, n, tag
		def stop(self):
			out('%s %s' % (self.tag, words(self.ptr, self.n))); return False
	def calcskel():
		e = int(gdb.selected_frame().read_var('entnum'))
		skel['last'] = (int(gdb.parse_and_eval('SV_DObjSkelMasks(%d)' % e)), int(gdb.parse_and_eval('SV_DObjGetRotTransArray(%d)' % e)), int(gdb.parse_and_eval('SV_DObjNumBones(%d)' % e)))
	def bone():
		m, rt, nb = skel['last']
		out('SKEL %s %s' % (words(m, 12), words(rt, nb * 8)))
		c = int(gdb.parse_and_eval('SV_DObjGetMatrixArray(parent->s.number) + ti->index * 16'))
		out('LINK BONE %s %s' % (words(c, 16), words(int(gdb.parse_and_eval('&a[0][0]')), 12)))
	def rot():
		f = gdb.selected_frame()
		e, b = int(f.read_var('entnum')), int(f.read_var('bone'))
		out('ROT IN %08x %08x %s' % (e, b, words(int(f.read_var('angles')), 3)))
		Ret(f, int(gdb.parse_and_eval('(float *)SV_DObjGetRotTransArray(%d) + %d * 8' % (e, b))), 8, 'ROT OUT')
	src = gdb.lookup_global_symbol('G_GeneralLink').symtab.fullname()
	line = next(i + 1 for i, l in enumerate(open(src)) if 'MatrixMultiply44_43(SV_DObjGetMatrixArray' in l)
	At('%s:%d' % (src, line), bone)
	At('G_DObjSetRotTrans', rot)
	At('SV_DObjCalcSkel', calcskel)
else:
	def oskel():
		d = int.from_bytes(inf().read_memory(reg('$esp') + 4, 4).tobytes(), 'little')
		s = int.from_bytes(inf().read_memory(d + 4, 4).tobytes(), 'little')
		nb = inf().read_memory(d + 0x17, 1).tobytes()[0]
		skel['last'] = (s, s + 0x30 + nb * 0x40, nb)
	def obone():
		m, rt, nb = skel['last']
		out('SKEL %s %s' % (words(m, 12), words(rt, nb * 8)))
		out('LINK BONE %s %s' % (words(reg('$ecx'), 16), words(reg('$eax'), 12)))
	def orot():
		out('ROT IN %s %08x %s' % (words(reg('$eax'), 1), reg('$ecx'), words(reg('$ebx'), 3)))
	def arm(): # once the exe and DLL are mapped; hardware breakpoints in the DLL (it is mapped later)
		hw = gdb.BP_HARDWARE_BREAKPOINT
		At('*0x481780', oskel)
		At('*0x2003b36a', obone, type=hw)
		At('*0x2003b790', orot, type=hw)
		At('*0x2003b8b1', lambda: out('ROT OUT %s' % words(reg('$esi'), 8)), type=hw)
	At('pe_entry', arm, temporary=True)
end
