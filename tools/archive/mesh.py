import struct, numpy as np, os
from arc import names, hash_name
from ood_lib import *
class Archive:
    def __init__(s,f):
        s.f=f; _,s.d,_=unpack(os.path.join(DP,f)); s.ds,s.gs=struct.unpack_from('<2Q',s.d,0)
        p=os.path.join(DG,f); s.g=unpack(p)[1] if os.path.exists(p) else b''
        t=struct.pack('<Q',hash_name('CGMeshListResourceWin7')); j=s.d.find(t,s.ds)
        while True:
            a,b,c=struct.unpack_from('<3Q',s.d,j-24)
            if c>200000 or a<1<<20: break
            j-=24
        s.n=struct.unpack_from('<I',s.d,j-4)[0]; tb=j-4-s.n*8
        tab=[struct.unpack_from('<II',s.d,tb+i*8) for i in range(s.n)]
        s.res={}; s.order=[None]*s.n
        for i in range(s.n):
            a,b,c=struct.unpack_from('<3Q',s.d,j+i*24); s.res[a,b]=tab[c]; s.order[c]=(a,b)
    def get(s,ty,nm):
        h=nm if isinstance(nm,int) else hash_name(nm)
        o,z=s.res[hash_name(ty+'Win7'),h]; return s.d[2048+o:2048+o+z]
def parse(b):
    o=0; N,=struct.unpack_from('<I',b,o); o=4
    recs=[b[o+i*128:o+i*128+128] for i in range(N)]; o+=128*N
    R,=struct.unpack_from('<I',b,o); o+=4
    rps=[struct.unpack_from('<26I',b,o+i*104) for i in range(R)]; o+=104*R
    V,=struct.unpack_from('<I',b,o); o+=4
    vbs=[]
    for i in range(V):
        el=[tuple(b[o+k*8:o+k*8+8]) for k in range(36)]; used,off,nv=struct.unpack_from('<QII',b,o+288)
        vbs.append((el[:used],off,nv)); o+=304
    rest=struct.unpack_from('<%dI'%((len(b)-o)//4),b,o)
    return N,recs,rps,vbs,rest
if __name__=='__main__':
    import sys
    A=Archive(sys.argv[1]); b=A.get('CGMeshListResource',sys.argv[2])
    N,recs,rps,vbs,rest=parse(b)
    print('meshes',N,'sections',len(rps),'vbs',len(vbs),'gpu',len(A.g))
    for r in recs: print(' mesh',names.get(struct.unpack_from('<Q',r,0)[0],r[:8].hex()),[round(v,2) for v in struct.unpack_from('<10f',r,40)],struct.unpack_from('<I',r,124))
    for r in rps: print(' sec',r)
    for v in vbs: print(' vb',v[1:],len(v[0]),v[0])
    print('rest',rest)
    from collections import Counter
    c=Counter(names.get(t,hex(t)) for t,_ in A.res); print(c.most_common(40))
    for (t,n) in A.res:
        if n in names and names[n].startswith(('jck','pty')): print(names.get(t,hex(t)),names[n],A.res[t,n])
