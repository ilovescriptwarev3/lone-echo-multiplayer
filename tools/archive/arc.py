import struct,sys,json
sys.path.insert(0,r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-echo-arena\.work\qcp\tools")
from csymbol64 import hash_name
L=json.load(open(r'C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-echo-arena\.work\qcp\data\hash_lookup.json'))
names={int(k,16):v for k,v in L.items()}
for v in list(L.values()):
    if v.endswith('Win10'): names[hash_name(v[:-5]+'Win7')]=v[:-5]+'Win7'
    if v.endswith('Win10GPU'): names[hash_name(v[:-8]+'Win7GPU')]=v[:-8]+'Win7GPU'
for p in 'backpack helmet arm leg head hand body arm_tool_left arm_tool_right'.split(): names[hash_name('jck_'+p)]='jck_'+p
class Arc:
    def __init__(s,f,g=None):
        d=s.d=open(f,'rb').read(); s.g=open(g,'rb').read() if g else None
        ds,s.gs,_,s.base=struct.unpack_from('<4Q',d,0)
        # name list: u32 count followed by count*{type,name,index}, preceded by count*{off,size}
        t=struct.pack('<Q',hash_name('CGMeshListResourceWin7')); p=d.find(t,ds)
        while True:
            a,b,c=struct.unpack_from('<3Q',d,p-24)
            if c>100000 or a<1<<20: break
            p-=24
        s.S=p; s.n=struct.unpack_from('<I',d,p-4)[0]
        s.tab=[struct.unpack_from('<II',d,p-4-s.n*8+i*8) for i in range(s.n)]
        s.lst=[struct.unpack_from('<3Q',d,p+i*24) for i in range(s.n)]
    def of(s,ty):
        h=hash_name(ty+'Win7')
        return [(n,c)+s.tab[c] for t,n,c in s.lst if t==h]
    def get(s,o,z,base=0): return s.d[base+o:base+o+z]
