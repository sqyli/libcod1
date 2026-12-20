# game_mp_x86.dll's name tables (builtins {name, fn, developer}, methods/spawns {name, fn}); 'v' lists entries.
# Its output is re/export/game_mp_tables.tsv (addr, name, table).
import struct,sys
d=open('re/bin/mp11/game_mp_x86.dll','rb').read()
base=0x20000000
def cstr(v):
    o=v-base
    if not (0<=o<len(d)): return None
    e=d.find(b'\0',o); s=d[o:e]
    return s.decode('latin1') if 0<len(s)<64 and all(32<c<127 for c in s) else None
text=(base+0x1000, base+0x52309)
tables=[]
for stride in (12,8):
  i=0x53000
  while i<0x6e000-stride:
    run=0; j=i
    while j<0x6e000-stride:
        np,fp=struct.unpack_from('<II',d,j)
        dv=struct.unpack_from('<I',d,j+8)[0] if stride==12 else 0
        if cstr(np) and text[0]<=fp<text[1] and dv in (0,1): run+=1; j+=stride
        else: break
    if run>=4: tables.append((i,run,stride)); i=j
    else: i+=4
for t,n,s in tables:
    rows=[(cstr(struct.unpack_from('<I',d,t+s*k)[0]), hex(struct.unpack_from('<I',d,t+s*k+4)[0]), struct.unpack_from('<I',d,t+s*k+8)[0] if s==12 else '') for k in range(n)]
    print('TABLE',hex(base+t),n,s)
    if len(sys.argv)>1:
        for r in rows: print('  ',*r)
