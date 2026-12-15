"""Compare the bytes at each mapped data address in both executables (337337 old, 337574 new); where the map placed it."""
import json, re, struct, subprocess, sys, os, collections
A='C:/Users/sean/projects/elite-analysis/'
def load(p):
    d=open(p,'rb').read(); pe=struct.unpack_from('<I',d,0x3c)[0]; n=struct.unpack_from('<H',d,pe+6)[0]; opt=struct.unpack_from('<H',d,pe+20)[0]
    o=pe+24+opt; s=[]
    for i in range(n):
        b=d[o+40*i:o+40*i+40]; vs,va,rs,rp=struct.unpack_from('<IIII',b,8); s.append((va,vs,rp,rs))
    return d,s
def rd(x,rva,n):
    d,s=x
    for va,vs,rp,rs in s:
        if va<=rva<va+max(vs,rs): 
            off=rva-va
            if off>=rs: return b'\0'*n
            return d[rp+off:rp+off+n]
    return None
O=load(A+'EliteDangerous64-337337.exe'); N=load(A+'EliteDangerous64-337574.exe')
m=json.load(open('.agents/build-337574/map_all.json'))
VA=0x140000000
HEX=re.compile(r'(?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f]{5,9})[uUlL]*(?![0-9A-Za-z_])')
IDENT=re.compile(r'(?<=_)(14[0-9A-Fa-f]{7})(?![0-9A-Za-z])')
files=subprocess.run(['git','ls-files','src','tools'],capture_output=True,text=True).stdout.split()
where=collections.defaultdict(set)
for f in files:
    if 'expect_' in f or f=='src/common/game_signatures.inc' or re.search(r'\.(dxbc|bin|dll|exe|png|jpg|zip|ico|cso|pyc)$',f,re.I): continue
    t=open(f,'rb').read().decode('utf-8','replace')
    for mm in list(HEX.finditer(t))+list(IDENT.finditer(t)):
        v=int(mm.group(1),16); v=v-VA if v>=VA else v; where[v].add(f)
for e in m:
    if e['kind']!='data' or e['status']=='XREF-EXACT': continue
    o=int(e['rva'],16); nw=int(e['new_rva'],16) if e.get('new_rva') else None
    if nw is None: continue
    a=rd(O,o,32); b=rd(N,nw,32)
    eq=sum(1 for x,y in zip(a or b'',b or b'') if x==y)
    print('0x%X -> 0x%X %-14s eq=%2d/32 %s | %s'%(o,nw,e['status'],eq,'ZERO' if a==b'\0'*32 else '',','.join(sorted(os.path.basename(f) for f in where[o]))[:70]))
