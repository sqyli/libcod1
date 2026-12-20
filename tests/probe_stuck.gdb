# StuckInClient's push on the original server (tests/sv_testclients.sh PROBE_GDB=tests/probe_stuck.gdb):
# at 0x20018ac6 (the push's z read from an uninitialized stack word, [esp+0x24]) logs
# "STUCK <self entnum> <other entnum> <dir x> <dir y> <z word> <level.time>" as hex words; plus the
# stack words around it (esp+0x00..0x40) to see what left the value. Ours prints nothing (no symbol hook).
set pagination off
set confirm off
python
import gdb
inf = lambda: gdb.selected_inferior()
reg = lambda r: int(gdb.parse_and_eval(r)) & 0xffffffff
rd = lambda a: int.from_bytes(inf().read_memory(a, 4).tobytes(), 'little')
words = lambda a, n: ' '.join('%08x' % rd(a + 4 * i) for i in range(n))
class At(gdb.Breakpoint):
	def __init__(self, spec, fn, **kw):
		super().__init__(spec, internal=True, **kw); self.fn = fn
	def stop(self):
		self.fn(); return False
def stuck():
	esp = reg('$esp')
	print('STUCK %08x %08x %s' % (rd(reg('$ebx')), rd(reg('$edi')), words(esp + 0x1c, 3)), flush=True)
	print('STACK %s' % words(esp, 24), flush=True)
calls = [0]
def entry():
	calls[0] += 1
	if calls[0] % 2000 == 1:
		print('STUCK calls %d' % calls[0], flush=True)
def arm(): # once: x86 has 4 hardware breakpoints (probe_seed.gdb takes 2)
	if gdb.lookup_global_symbol('StuckInClient') is None and not calls[0]:
		calls[0] = 1
		print('STUCK armed', flush=True)
		At('*0x200185f0', entry, type=gdb.BP_HARDWARE_BREAKPOINT)
		At('*0x20018ac6', stuck, type=gdb.BP_HARDWARE_BREAKPOINT)
At('pe_entry', arm)
end
