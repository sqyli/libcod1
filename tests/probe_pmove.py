#!/usr/bin/env python3
# probe_pmove.py <movelog> <command time>: the step of a pmove capture that ends at <command time>,
# for tests/probe_pmove.gdb: "P" the playerstate before it, "O" the command before, "C" its commands
# (every command sent after the previous playerstate up to <command time>, as pmove_replay runs them).
import sys
log, end = sys.argv[1], int(sys.argv[2])
ps, cmds = [], []
for l in open(log):
	w = l.split()
	if w and w[0] == 'ps':
		ps.append([int(x) for x in w[2:105]])
	elif w and w[0] == 'cmd':
		cmds.append([int(x) for x in w[1:11]])
prev = max((p for p in ps if p[0] < end), key=lambda p: p[0])
run = sorted({c[0]: c for c in cmds if prev[0] < c[0] <= end}.values())
before = max((c for c in cmds if c[0] <= prev[0]), key=lambda c: c[0])
print('P', *prev)
print('O', *before)
for c in run:
	print('C', *c)
