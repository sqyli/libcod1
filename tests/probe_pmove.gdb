# Server-side Pmove probe for tests/capture_moves.sh (PROBE=tests/probe_pmove.gdb, PMOVE=<file>):
# runs a recorded step through the original server's Pmove (game_mp_x86.dll 0x2000c740). PMOVE (absolute
# path) holds the step from tests/probe_pmove.py: "P" + the playerstate's wire fields (engine/netfields.h order),
# "O" the command before, "C" each command (cmd log format). Once the player has run PMOVE_AFTER
# (default 300) Pmoves, the next one starts from P, and it and the following ones get the C commands;
# after each, "R <commandTime> <origin> <velocity>" (raw bits) is printed, and its traces as "T" lines
# (tests/probe_trace.gdb format). Example:
#   tests/probe_pmove.py tests/fixtures/mp11_brecourt_moves.log 30142 >build/step.txt
#   PMOVE=$PWD/build/step.txt PROBE=tests/probe_pmove.gdb tests/capture_moves.sh mp_brecourt build/x.log kar98k_mp
#   ZDEBUG=1 TALL=1 build/pmove_replay tests/fixtures/mp11_brecourt_moves.log maps/mp/mp_brecourt.bsp  (ours)
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
python
import gdb, os, re
offs = [int(m.group(1)) for m in re.finditer(r'\{"[^"]*", (\d+), -?\d+\}', open(os.environ['LIBCOD1_REPO'] + '/engine/netfields.h').read().split('player_fields')[1])][:103]
lines = [l.split() for l in open(os.environ['PMOVE'])]
ps_vals = [int(x) for x in next(l for l in lines if l[0] == 'P')[1:104]]
old = [int(x) for x in next(l for l in lines if l[0] == 'O')[1:]]
cmds = [[int(x) for x in l[1:]] for l in lines if l[0] == 'C']
after = int(os.environ.get('PMOVE_AFTER', '300'))
state = {'n': 0, 'k': -1}
inf = lambda: gdb.selected_inferior()
def rd(a): return int.from_bytes(inf().read_memory(a, 4).tobytes(), 'little')
def wr(a, v, n=4): inf().write_memory(a, (v & (1 << 8 * n) - 1).to_bytes(n, 'little'))
def put_cmd(a, c): # time buttons wbuttons weapon angles[3] forward right up
	wr(a, c[0]); wr(a + 4, c[1], 1); wr(a + 5, c[2], 1); wr(a + 6, c[3], 1); wr(a + 7, 0, 1)
	for i in range(3):
		wr(a + 8 + 4 * i, c[4 + i])
	for i in range(3):
		wr(a + 0x14 + i, c[7 + i], 1)
class Entry(gdb.Breakpoint):
	def stop(self):
		pm = int(gdb.parse_and_eval('$esi')) & 0xffffffff
		state['n'] += 1
		k = state['n'] - after
		state['k'] = k if 0 <= k < len(cmds) else -1
		if state['k'] < 0:
			return False
		ps = rd(pm)
		if k == 0:
			for o, v in zip(offs, ps_vals):
				wr(ps + o, v)
		put_cmd(pm + 4, cmds[k])
		put_cmd(pm + 0x1c, old if k == 0 else cmds[k - 1])
		return False
class Exit(gdb.Breakpoint):
	def stop(self):
		if state['k'] < 0:
			return False
		ps = rd(int(gdb.parse_and_eval('$esi')) & 0xffffffff)
		print('R %d %s' % (rd(ps), ' '.join('%08x' % rd(ps + o) for o in (20, 24, 28, 32, 36, 40))), flush=True)
		state['k'] = -1
		return False
class Trace(gdb.Breakpoint): # SV_Trace's return (as tests/probe_trace.gdb), during the probed Pmoves
	def stop(self):
		if state['k'] < 0:
			return False
		ebp, ebx, esi = (int(gdb.parse_and_eval(r)) & 0xffffffff for r in ('$ebp', '$ebx', '$esi'))
		vals = [rd(ebp), rd(ebp + 4), rd(ebp + 8), rd(ebx), rd(ebx + 4), rd(ebx + 8)] + [rd(esi + 4 * i) for i in range(7)]
		print('T ' + ' '.join('%08x' % x for x in vals), flush=True)
		return False
end
tbreak pe_entry
run
python
Entry('*0x2000c740', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
Exit('*0x2000c7ba', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
Trace('*0x45fc86', internal=True)
end
continue
