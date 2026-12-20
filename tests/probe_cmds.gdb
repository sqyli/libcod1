# Server-side probe (tests/bots.sh PROBE=tests/probe_cmds.gdb): every Pmove the original server runs
# (game_mp_x86.dll 0x2000c740, pmove_t in esi): "PM <clientNum> <ps commandTime> <cmd serverTime>",
# to see which of a client's usercmds the server ran and when.
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
python
import gdb
inf = lambda: gdb.selected_inferior()
def rd(a, n=4): return int.from_bytes(inf().read_memory(a, n).tobytes(), 'little')
class Pm(gdb.Breakpoint):
	def stop(self):
		pm = int(gdb.parse_and_eval('$esi')) & 0xffffffff
		ps = rd(pm)
		print('PM %d %d %d' % (rd(ps + 172, 1), rd(ps), rd(pm + 4)), flush=True)
		return False
Pm('*0x2000c740', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
end
continue
end
run
