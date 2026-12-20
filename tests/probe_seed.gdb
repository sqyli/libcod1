# Server-side probe (a server under gdb: the original through the loader, or the rig).
# LIBCOD1_PROBE_SEED=1 (the original): SpawnServer's srand(Sys_Milliseconds()) (0x4589c7) and GAME_INIT's
# random seed (Com_Milliseconds, 0x457a96) get LIBCOD1_SV_SEED, as our server does with that variable:
# both then draw the same rand() streams (the exe's: checksum feed, challenges, test clients' moves;
# the game's). LIBCOD1_RAND_RET=<hex>: a rand()'s ret (the exe's 0x526352, game_mp_x86.dll's 0x2003fefa)
# logged as "RAND <caller> <result>". LIBCOD1_PROBE_GAMESEED=1 (either server): G_InitGame's seed for
# randomint's own generator (syscall 3, the clock: game_mp_x86.dll 0x20025e29) gets LIBCOD1_SV_SEED.
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
python
import gdb, os
inf = lambda: gdb.selected_inferior()
reg = lambda r: int(gdb.parse_and_eval(r)) & 0xffffffff
class Seed(gdb.Breakpoint):
	def stop(self):
		inf().write_memory(reg('$esp'), int(os.environ['LIBCOD1_SV_SEED']).to_bytes(4, 'little'))
		return False
class GameSeed(gdb.Breakpoint):
	def stop(self):
		gdb.execute('set $eax = %d' % int(os.environ['LIBCOD1_SV_SEED']))
		return False
class Rand(gdb.Breakpoint):
	def stop(self):
		ret = int.from_bytes(inf().read_memory(reg('$esp'), 4).tobytes(), 'little')
		print('RAND %x %d' % (ret, reg('$eax')), flush=True)
		return False
if os.environ.get('LIBCOD1_PROBE_SEED'):
	Seed('*0x4589c7', internal=True)
	GameSeed('*0x457a9b', internal=True)
if os.environ.get('LIBCOD1_PROBE_GAMESEED'):
	GameSeed('*0x20025e2f', type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
if os.environ.get('LIBCOD1_RAND_RET'):
	Rand('*0x' + os.environ['LIBCOD1_RAND_RET'], type=gdb.BP_HARDWARE_BREAKPOINT, internal=True)
end
continue
end
run
