# gdb python: the original MP 1.1's entity sector tree (root 0x16175a8, 0x28-byte sectors, no
# sector 0x16175d4) in CM_DumpWorld's format, to the file in $WORLD_OUT
import gdb, os, struct
inf = gdb.selected_inferior()
def u32(a): return struct.unpack('<I', bytes(inf.read_memory(a, 4)))[0]
def f32(a): return struct.unpack('<f', bytes(inf.read_memory(a, 4)))[0]
NONE, out = 0x16175d4, []
def walk(s, depth):
    if s == NONE:
        return
    ne, e, nums = 0, u32(s + 0x14), ''
    while e:
        ne, nums, e = ne + 1, nums + ' %d' % ((e - 0x16539b8) // 0x17c), u32(e + 4)
    nm, m = 0, u32(s + 0x18)
    while m:
        nm, m = nm + 1, u32(m + 0x34)
    out.append('%d %d %.3f c%x s%x b%x e%d m%d' % (depth, u32(s), f32(s + 0x10), u32(s + 0xc), u32(s + 4), u32(s + 8), ne, nm) + nums)
    walk(u32(s + 0x20), depth + 1)
    walk(u32(s + 0x24), depth + 1)
walk(0x16175a8, 0)
open(os.environ['WORLD_OUT'], 'w').write('\n'.join(out) + '\n')
# INIT: the game's entities in use (g_entities 0x2016f220, 0x314 each; level.num_entities 0x202c292c)
if os.environ.get('WORLD_ENTS'):
    ents = []
    for i in range(u32(0x202c292c)):
        g = 0x2016f220 + i * 0x314
        if not bytes(inf.read_memory(g + 0x160, 1))[0]:
            continue
        ents.append('E %d %d %x %x %d %s' % (i, u32(g + 4), u32(g + 0x118), u32(g + 0xf4), u32(g + 0xf0),
                    ' '.join('%.3f' % f32(g + 0x11c + 4 * k) for k in range(6))))
    open(os.environ['WORLD_OUT'], 'a').write('\n'.join(ents) + '\n')
