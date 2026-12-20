# Server-side probe (tests/bots.sh PROBE=tests/probe_steps.gdb, PROBE_CLIENT=<n>): every Pmove the
# original server runs for that client (game_mp_x86.dll 0x2000c740 .. 0x2000c7ba), as raw bits:
# "S<client> <cmd time> <commandTime> <origin> <velocity> <viewangles> <delta_angles> <pm_flags> <pm_type>" before,
# "E<client> <commandTime> <origin> <velocity> <viewangles> <pm_flags>" after; compare with pmove_replay's
# "after cmd" lines (ZDEBUG=1 TALL=1) from the client's cl_movelog.
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
python
import gdb, os
client = int(os.environ.get('PROBE_CLIENT', '-1')) # -1: all
inf = lambda: gdb.selected_inferior()
def rd(a, n=4): return int.from_bytes(inf().read_memory(a, n).tobytes(), 'little')
def vec(a): return ' '.join('%08x' % rd(a + 4 * i) for i in range(3))
state = {'ps': 0}
class Entry(gdb.Breakpoint):
	def stop(self):
		pm = int(gdb.parse_and_eval('$esi')) & 0xffffffff
		ps = rd(pm)
		state['ps'] = ps if client < 0 or rd(ps + 172, 1) == client else 0
		state['c'] = rd(ps + 172, 1)
		if state['ps']:
			print('S%d %d %d %s %s %s %s %x %d' % (state['c'], rd(pm + 4), rd(ps), vec(ps + 20), vec(ps + 32), vec(ps + 192), vec(ps + 72), rd(ps + 12), rd(ps + 4)), flush=True)
		return False
class Exit(gdb.Breakpoint):
	def stop(self):
		ps = state['ps']
		if ps:
			print('E%d %d %s %s %s %x' % (state['c'], rd(ps), vec(ps + 20), vec(ps + 32), vec(ps + 192), rd(ps + 12)), flush=True)
		return False
end
tbreak pe_entry
run
python
Entry('*0x2000c740', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
Exit('*0x2000c7ba', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
end
continue
