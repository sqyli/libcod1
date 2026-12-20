# Server-side injection probe for tests/capture_moves.sh (PROBE=tests/probe_inject.gdb, INJECT=<file>):
# runs given traces through the original server's SV_Trace (CoDMP.exe 0x45f8b0). INJECT (absolute
# path) holds lines from `TBITS=1 TDEBUG=<time> build/pmove_replay ...` ("I" + start, end, mins, maxs as raw bits). Once
# the player has made INJECT_AFTER (default 3000) traces, the next player traces (maxs z = 70) get
# these inputs instead (the server's own player moves glitch for that frame); every result prints as
# "T" lines like tests/probe_trace.gdb, the injected ones as "R". INJECT_DEBUG=1 prints every
# trace's mins/maxs ("M"). The client must spawn (give capture_moves.sh a weapon).
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
python
import gdb, os
items = [[int(x, 16) for x in l.split()[1:]] for l in open(os.environ['INJECT']) if l.startswith('I ')]
after = int(os.environ.get('INJECT_AFTER', '3000'))
state = {'n': 0, 'buf': None, 'pending': False}
inf = lambda: gdb.selected_inferior()
def rd(a): return int.from_bytes(inf().read_memory(a, 4).tobytes(), 'little')
def wr(a, v): inf().write_memory(a, v.to_bytes(4, 'little'))
class Entry(gdb.Breakpoint):
	def stop(self):
		esp = int(gdb.parse_and_eval('$esp')) & 0xffffffff
		maxs = rd(esp + 0x10)
		if os.environ.get('INJECT_DEBUG') and maxs: print('M', ' '.join('%08x' % rd(p + 4 * i) for p in (rd(esp + 0xc), maxs) for i in range(3)), flush=True)
		if not maxs or rd(maxs + 8) != 0x428c0000:
			return False
		state['n'] += 1
		k = state['n'] - after
		if k < 0 or k >= len(items):
			return False
		b, v = state['buf'], items[k]
		for i in range(12):
			wr(b + 4 * i, v[i])
		wr(esp + 0x8, b)       # start
		gdb.execute('set $eax = %d' % (b + 12))  # end
		wr(esp + 0xc, b + 24)  # mins
		wr(esp + 0x10, b + 36) # maxs
		state['pending'] = True
		return False
class Exit(gdb.Breakpoint):
	def stop(self):
		f = lambda e: rd(int(gdb.parse_and_eval(e)) & 0xffffffff)
		ebp, ebx, esi = (int(gdb.parse_and_eval(r)) & 0xffffffff for r in ('$ebp', '$ebx', '$esi'))
		vals = [rd(ebp), rd(ebp + 4), rd(ebp + 8), rd(ebx), rd(ebx + 4), rd(ebx + 8)] + [rd(esi + 4 * i) for i in range(7)]
		line = ' '.join('%08x' % x for x in vals)
		print(('R ' if state['pending'] else 'T ') + line, flush=True)
		state['pending'] = False
		return False
end
tbreak pe_entry
run
python
state['buf'] = int(gdb.parse_and_eval('(unsigned)malloc(64)'))
Entry('*0x45f8b0', internal=True)
Exit('*0x45fc86', internal=True)
end
continue
