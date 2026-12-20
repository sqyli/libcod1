# Server DObj probe for the original MP 1.1 server (tests/bots.sh PROBE=tests/probe_dobj.gdb,
# DOBJLOG=<absolute path>): records DObjCalcSkel (0x481780) and the bone hit-box trace (0x482750)
# with their whole input state and their results, for build/dobj_replay (our sv_dobj.c on the
# same input). Lines (32-bit words in hex):
#   D <models> <bones> then per model: <name> <attach> <first>
#   S <part bits x4> <masks x12> <rot/trans words: bones x8> <matrix words: bones x16>   (CalcSkel in)
#   s <rot/trans words> <matrix words>                                                  (its out)
#   T <start x3> <end x3> <fraction> <priority table: 64 bytes> <matrix words>          (bone trace in)
#   t <fraction> <surface flags> <normal x3> <part name> <part class> <startsolid> <allsolid>
# DOBJ_MAX (default 400) calls of each.
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
python
import gdb, os
out = open(os.environ['DOBJLOG'], 'w')
cap = int(os.environ.get('DOBJ_MAX', '400'))
state = {'skel': 0, 'trace': 0, 'pending': None, 'r': 0}
inf = lambda: gdb.selected_inferior()
def mem(a, n): return inf().read_memory(a, n).tobytes()
def rd(a): return int.from_bytes(mem(a, 4), 'little')
def words(a, n): return ' '.join('%08x' % rd(a + 4 * i) for i in range(n))
def cstr(a): return mem(a, 64).split(b'\0')[0].decode('latin1')
def reg(r): return int(gdb.parse_and_eval(r)) & 0xffffffff
def sl_text(h): # script string h (0x8e6208: 8-byte entries, the text at +4)
	return cstr(rd(0x8e6208) + 4 + 8 * h) if h else ''
def dobj_line(d):
	nm, nb = mem(d + 0x16, 1)[0], mem(d + 0x17, 1)[0]
	parts = []
	for i in range(nm):
		parts += [cstr(rd(rd(d + 0x18 + 4 * i))), str(mem(d + 0x48 + i, 1)[0]), str(mem(d + 0x50 + i, 1)[0])]
	out.write('D %d %d %s\n' % (nm, nb, ' '.join(parts)))
	return nb
class SkelIn(gdb.Breakpoint):
	def stop(self):
		if state['skel'] >= cap:
			return False
		bits, d = reg('$eax'), rd(reg('$esp') + 4)
		skel = rd(d + 4)
		nb = dobj_line(d)
		mats, rt = skel + 0x30, skel + 0x30 + nb * 0x40
		out.write('S %s %s %s %s\n' % (words(bits, 4), words(skel, 12), words(rt, nb * 8), words(mats, nb * 16)))
		state['pending'] = (mats, rt, nb)
		state['skel'] += 1
		return False
class SkelOut(gdb.Breakpoint):
	def stop(self):
		p = state['pending']
		if p:
			mats, rt, nb = p
			out.write('s %s %s\n' % (words(rt, nb * 8), words(mats, nb * 16)))
			out.flush()
			state['pending'] = None
		return False
class TraceIn(gdb.Breakpoint):
	def stop(self):
		if state['trace'] >= cap:
			return False
		esp = reg('$esp')
		d, start, end, table, res = rd(esp + 4), rd(esp + 8), rd(esp + 12), rd(esp + 16), reg('$edi')
		nb = dobj_line(d)
		mats = rd(d + 4) + 0x30 + mem(d + 0x50, 1)[0] * 0x40
		out.write('T %s %s %08x %s %s\n' % (words(start, 3), words(end, 3), rd(res), mem(table, 64).hex(), words(mats, nb * 16)))
		state['r'] = res
		state['trace'] += 1
		return False
class TraceOut(gdb.Breakpoint):
	def stop(self):
		r = state['r']
		if r:
			b = mem(r, 0x1a)
			name = sl_text(int.from_bytes(b[0x14:0x16], 'little'))
			out.write('t %s %s %d %d %d\n' % (words(r, 5), name or '-', int.from_bytes(b[0x16:0x18], 'little'), b[0x18], b[0x19]))
			out.flush()
			state['r'] = 0
		return False
end
tbreak pe_entry
run
python
SkelIn('*0x481780', internal=True)
SkelOut('*0x481e82', internal=True)
TraceIn('*0x482750', internal=True)
TraceOut('*0x482cd2', internal=True)
end
continue
