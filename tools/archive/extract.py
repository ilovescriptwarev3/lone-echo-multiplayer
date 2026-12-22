# extract.py <archive> <meshlist hash> <out.pkl> : geometry + texture ids of any model
from mesh import *
import pickle,sys
from dds import PK
A=Archive(sys.argv[1]); NM=int(sys.argv[2],16); g=A.g; arr=np.frombuffer(g[:len(g)//2*2],'<u2')
SH=hash_name('CGShaderSetResourceWin7'); shs=set(n for t,n in A.res if t==SH); pk=set(int(x,16) for x in os.listdir(PK))
SL=dict(base=0xe348dd9cd3fdc817,nrm=0xe342db88d8e9d701,spec=0x33d1823268b0a40c,mask=0xd000069cc9204803,emis=0x36edc221250ba1a0)
V=lambda b,o:struct.unpack_from('<Q',b,o)[0]
N,recs,rps,vbs,rest=parse(A.get('CGMeshListResource',NM)); gz=[x for x in rest[-3:] if x][-1]
ibs=[rest[3+i*4:7+i*4] for i in range(N)]
if any(x[2]!=2 for x in ibs):   # expression shapes come first: the index table is at the end
    k=next(k for k in range(len(rest)-4*N,-1,-1) if all(rest[k+i*4+2]==2 and rest[k+i*4+3]==0 and rest[k+i*4+1]%3==0 for i in range(N))); ibs=[rest[k+i*4:k+4+i*4] for i in range(N)]
bs=np.arange(0,len(g)-gz+1,4); rng=np.random.default_rng(1)
for _ in range(80):
    i=rng.integers(N); k=rng.integers(ibs[i][1]); bs=bs[arr[(bs+ibs[i][0])//2+k]<vbs[i][2]]
B=[int(b) for b in bs if all(np.frombuffer(g,'<u2',ibs[i][1],b+ibs[i][0]).max()==vbs[i][2]-1 for i in range(N))]
def unit(b):   # normals must have length 1
    el,off,nv=vbs[0]; st=el[-1][1]+el[-1][5]; o=[x[1] for x in el if x[0]==2][0]
    n=np.frombuffer(np.frombuffer(g,'u1',nv*st,b+off).reshape(nv,st)[:,o:o+6].tobytes(),'<i2').reshape(nv,3)/32767.
    return abs(np.linalg.norm(n,axis=1)-1).mean()
B.sort(key=unit); print('bases',B,'gz',gz)
sc=A.get('CGSceneResource',NM); M=[]
for k in range(0,len(sc)-12,4):
    n=struct.unpack_from('<I',sc,k)[0]
    if 0<n<64 and k+4+n*8<=len(sc) and all(V(sc,k+4+i*8) in shs for i in range(n)): M=[V(sc,k+4+i*8) for i in range(n)]; mats=[V(sc,k-n*8+i*8) for i in range(n)]; break
tx=[]
for s in M:
    b=A.get('CGShaderSetResource',s); r={}
    for k in range(0,len(b)-16,4):
        v=V(b,k)
        if v>>32 and V(b,k+8) in pk: r[next((q for q in SL if SL[q]==v),'%016x'%v)]='%016x'%V(b,k+8)
    tx.append(r)
# sections: consecutive runs starting at 0 that fill one index buffer
runs=[];
q=list(rps)
for x in ibs:
    run=[];n=0
    while n<x[1]: r=q.pop(0); run.append((r[10],r[17],r[18],r[11])); n+=r[18]
    runs.append(run)
print('runs',runs); print('ib counts',[x[1] for x in ibs])
ms=[]
for i in range(N):
    el,off,nv=vbs[i]; st=el[-1][1]+el[-1][5]; raw=np.frombuffer(g,'u1',nv*st,B[0]+off).reshape(nv,st)
    e=lambda u:[x for x in el if x[0]==u and x[4]==0][0]; f=lambda o,z,t:np.frombuffer(raw[:,o:o+z].tobytes(),t).reshape(nv,-1)
    uvs=[f(x[1],x[5],'<f4' if x[5]>=8 else '<f2').astype('f4') for x in el if x[0]==4]
    m=dict(pos=f(e(0)[1],12,'<f4'),uvs=uvs,uv=uvs[0],nrm=f(e(2)[1],8,'<i2')/32767.,tan=f(e(3)[1],8,'<i2')/32767. if any(x[0]==3 for x in el) else None,idx=np.frombuffer(g,'<u2',ibs[i][1],B[0]+ibs[i][0]).reshape(-1,3)); ms.append(m)
    t=m['idx'];p=m['pos'];d=(np.cross(p[t[:,1]]-p[t[:,0]],p[t[:,2]]-p[t[:,0]])*m['nrm'][t[:,0],:3]).sum(1)
    print('mesh',i,nv,ibs[i][1],p.min(0).round(2),p.max(0).round(2),'agree',(d>0).mean().round(2),'uv',[u.shape[1] for u in uvs],'elems',[(x[0],x[2],x[4],x[5]) for x in el])
for i,r in enumerate(tx): print('mat',i,names.get(mats[i],hex(mats[i])),r)
pickle.dump((ms,tx,mats,runs),open(sys.argv[3],'wb'))
