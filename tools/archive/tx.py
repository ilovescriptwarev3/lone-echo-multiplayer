from mesh import *
import os,pickle
A=Archive('6113bd53bd411194'); pickle.dump
sc=open('jackg_scene.bin','rb').read(); ts=open('jackg_ts.bin','rb').read()
V=lambda b,o:struct.unpack_from('<Q',b,o)[0]
PK=r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo\_data\5828984418\win7\primary\51e6cb2d64c65e4f\v4487852041"
pk=set(os.listdir(PK))
res={}
for (t,n) in A.res: res.setdefault(n,[]).append(names.get(t,hex(t)))
def cls(v):
    r=[]
    if '%016x'%v in pk: r.append('PACK')
    if v in res: r+=res[v]
    if v in names: r.append(names[v])
    return r
for nm,b in(('scene',sc),('texstream',ts)):
    print('==',nm,len(b))
    k=0x1300 if nm=='scene' else 0
    while k<len(b)-8:
        c=cls(V(b,k)) if V(b,k)>1<<32 else []
        if c: print(hex(k),'%016x'%V(b,k),c)
        k+=4
print('---');
for k in range(0x1340,min(len(sc),0x1b98),32): print('%5x'%k,' '.join(sc[k+j:k+j+4].hex() for j in range(0,32,4)))
