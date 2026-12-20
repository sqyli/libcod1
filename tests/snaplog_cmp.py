# snaplog_cmp.py <a> <b>: two snapshot_log files (libcod1's snapshot_log) compared at the server times
# both have, from when both viewers stand at the same spot while both follow the same player: the first
# that differs, its lines named by the net fields; the count the same.
# MASK=ps:commandTime,ent:*,... leaves fields (or a whole kind) out.
import os, re, sys
src = open(os.path.join(os.path.dirname(__file__), '../engine/netfields.h')).read()
def names(t):
    i = src.index(t + '['); return re.findall(r'\{"([^"]+)"', src[i:src.index('};', i)])
N = {'ps': names('player_fields'), 'ent': names('entity_fields'), 'client': names('client_fields'), 'cmd': []}
mask = {tuple(m.split(':')) for m in os.environ.get('MASK', '').split(',') if m}
def load(f):
    snaps, t, cmds = {}, None, []
    for l in open(f):
        w = l.split()
        if w[0] == 'time': t = int(w[1]); snaps[t] = {}; pend = cmds; cmds = []
        elif w[0] == 'cmd': cmds.append(l[4:].rstrip('\n')) # server commands: with the snapshot after them
        elif t is not None and w[0] != 'flags': snaps[t][(w[0], '' if w[0] == 'ps' else w[1])] = w[1 if w[0] == 'ps' else 2:]
        if w[0] == 'time':
            for i, c in enumerate(pend): snaps[t][('cmd', str(i))] = [c]
    return snaps
a, b = load(sys.argv[1]), load(sys.argv[2])
common = sorted(set(a) & set(b))
# after the last time the two viewers stood at different spots (each moved itself at its own time)
o = [N['ps'].index(n) for n in ('origin[0]', 'origin[1]', 'origin[2]')]
spot = lambda s: [s[('ps', '')][i] for i in o] if ('ps', '') in s else None
last = max([i for i, t in enumerate(common) if spot(a[t]) != spot(b[t])], default=-1)
common = common[last + 1:]
# while both follow the player they followed at the start: once following ends (the player died
# and the follow dropped), the viewer's own state turns over when its next command arrives, which
# is the viewer's timing, not the server's
cn = N['ps'].index('clientNum')
followed = lambda s: s[('ps', '')][cn] if ('ps', '') in s else None
if common:
    f0 = followed(a[common[0]])
    end = next((i for i, t in enumerate(common) if followed(a[t]) != f0 or followed(b[t]) != f0), len(common))
    if end < len(common): print('following ended at %d' % common[end])
    common = common[:end]
same = 0
for t in common:
    diff = []
    for k in sorted(set(a[t]) | set(b[t])):
        x, y = a[t].get(k), b[t].get(k)
        if x is None or y is None: diff.append('%s %s: only in %s' % (k[0], k[1], 'b' if x is None else 'a')); continue
        for i, (u, v) in enumerate(zip(x, y)):
            n = N[k[0]][i] if i < len(N[k[0]]) else str(i)
            if u != v and (k[0], n) not in mask and (k[0], '*') not in mask: diff.append('%s %s %s: %s %s' % (k[0], k[1], n, u, v))
    if diff:
        print('time %d (%d/%d the same before):' % (t, same, len(common))); print('\n'.join(diff[:20])); sys.exit(1)
    same += 1
print('%d of %d common snapshots the same (times %d..%d)' % (same, len(common), common[0] if common else 0, common[-1] if common else 0))
