# Server-side probe for tests/capture_moves.sh (PROBE=tests/probe_trace.gdb): prints every SV_Trace
# of the MP 1.1 server (CoDMP.exe 0x45f8b0) as raw bits: start, end, fraction, endpos, normal.
# 0x45fc86: both return paths; esi = result, ebp = start, ebx = end. Set once the loader has mapped
# the exe (pe_entry).
set pagination off
set confirm off
handle SIGSEGV SIGILL SIGBUS SIGFPE SIGUSR1 SIGUSR2 SIGPIPE SIGALRM SIGCHLD nostop noprint pass
tbreak pe_entry
commands
silent
dprintf *0x45fc86,"T %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", *(int*)$ebp, *(int*)($ebp+4), *(int*)($ebp+8), *(int*)$ebx, *(int*)($ebx+4), *(int*)($ebx+8), *(int*)$esi, *(int*)($esi+4), *(int*)($esi+8), *(int*)($esi+12), *(int*)($esi+16), *(int*)($esi+20), *(int*)($esi+24)
continue
end
run
