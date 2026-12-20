# re/scripts/asm.py [exe] <start> <end>: the DLL's (exe: CoDMP.exe's) disassembly with the strings/floats
# behind its constants
import struct,subprocess,re,sys
import os
exe=sys.argv[1]=='exe'
if exe: del sys.argv[1]
P=os.path.join(os.path.dirname(os.path.abspath(__file__)), '../bin/mp11/'+('CoDMP.exe' if exe else 'game_mp_x86.dll'))
d=open(P,'rb').read()
base=0x400000 if exe else 0x20000000
CONST=r'0x([45][0-9a-f]{5})\b' if exe else r'0x(200[5-6][0-9a-f]{4})\b'
pe=struct.unpack_from('<I',d,0x3c)[0]; n=struct.unpack_from('<H',d,pe+6)[0]; opt=struct.unpack_from('<H',d,pe+20)[0]
secs=[struct.unpack_from('<8sIIII',d,pe+24+opt+40*i) for i in range(n)]
def v2f(v):
  for nm,vs,va,rs,ro in secs:
    if base+va<=v<base+va+rs: return v-base-va+ro
def ann(v):
  o=v2f(v)
  if o is None: return ''
  e=d.find(b'\0',o); t=d[o:e]
  if 0<len(t)<120 and all(c>=1 for c in t) and sum(32<=c<127 for c in t)*2>=len(t): return repr(t)[1:]
  if not exe and 0x2005f000<=v<0x20060000: return 'f=%g'%struct.unpack_from('<f',d,o)[0]
  return ''
out=subprocess.run(['objdump','-d','--no-show-raw-insn','--start-address='+sys.argv[1],'--stop-address='+sys.argv[2],P],capture_output=True,text=True).stdout
for l in out.splitlines()[7:]:
  if l.strip().endswith('nop'): continue
  a=[ann(int(m,16)) for m in re.findall(CONST,l)]
  a=[x for x in a if x]
  print(l.split('\t',1)[-1].strip() if '\t' in l else l, ('   ; '+' '.join(a)) if a else '')
