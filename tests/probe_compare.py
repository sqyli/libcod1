#!/usr/bin/env python3
# probe_compare.py <server.log> <replay output>: lines up the server's traces (tests/probe_trace.gdb)
# with the replay's (TALL=1) by start point and prints the first ones that differ.
import sys
srv = [l.split()[1:] for l in open(sys.argv[1], errors='replace') if l.startswith('T ') and len(l.split()) == 14]
ours = [l.split()[1:] for l in open(sys.argv[2], errors='replace') if l.startswith('T ') and len(l.split()) == 14]
by_start = {}
for t in srv:
	by_start.setdefault(tuple(t[:6]), []).append(t)
shown = same = missing = 0
for t in ours:
	cand = by_start.get(tuple(t[:6]))
	if not cand:
		missing += 1  # our start differs from every server trace: an earlier step diverged
		continue
	if t in cand:
		same += 1
		continue
	if shown < int(sys.argv[3] if len(sys.argv) > 3 else 10):
		print('ours  ', ' '.join(t))
		for c in cand[:3]:
			print('server', ' '.join(c))
		shown += 1
print(f'{same} traces identical, {len(ours) - same - missing} differ, {missing} with no server trace from that start')
