import sys,numpy as np,struct,pickle
from mesh import *
NM=0x916a82bd119c330f
A=Archive('6113bd53bd411194'); b=A.get('CGMeshListResource',NM)
N,recs,rps,vbs,rest=parse(b); g=A.g
# locate this resource's slice of the GPU file by a consistent index buffer
ibs=[rest[3+i*4:7+i*4] for i in range(N)]; gz=rest[-2] if rest[-1]==0 else rest[-1]
print([r[10:12]+(r[18],) for r in rps]);print([v[1:]+(len(v[0]),) for v in vbs]);print('gpu size',gz,'of',len(g),'ibs',ibs[0])
cand=[]
arr=np.frombuffer(g[:len(g)//4*4],'<u2')
def good(base): return all(ibs[i][0]+ibs[i][1]*2+base<=len(g) and np.frombuffer(g,'<u2',ibs[i][1],base+ibs[i][0]).max()==vbs[i][2]-1 for i in range(N))
# meshlist gpu blobs are laid out in resource order: start from the running sum of earlier ones
bases=np.arange(0,len(g)-gz+1,4)
import random
random.seed(1)
for _ in range(60):
    i=random.randrange(N); k=random.randrange(ibs[i][1])
    bases=bases[arr[(bases+ibs[i][0])//2+k]<vbs[i][2]]
print('left',len(bases))
cand=[int(x) for x in bases[:20000] if good(int(x))]
print('base',cand)
B=cand[0]; out=[]
for i in range(N):
    el,off,nv=vbs[i]; st=el[-1][1]+el[-1][5]
    raw=np.frombuffer(g,'u1',nv*st,B+off).reshape(nv,st)
    f=lambda u,ui=0:[e for e in el if e[0]==u and e[4]==ui][0][1]
    fld=lambda o,z,t:np.frombuffer(raw[:,o:o+z].tobytes(),t).reshape(nv,-1)
    # usage 1 uidx0 may be colour; keep all raw candidates
    m=dict(name=struct.unpack_from('<Q',recs[i],0)[0],pos=fld(f(0),12,'<f4'),uv=fld(f(4),8,'<f4'),nrm=fld(f(2),8,'<i2')/32767.,tan=fld(f(3),8,'<i2')/32767.,
      bi=fld(f(5),4,'u1'),bw=fld(f(6),4,'u1')/255.,idx=np.frombuffer(g,'<u2',ibs[i][1],B+ibs[i][0]).reshape(-1,3),sec=[r for r in rps if r[10]==i or True][i] if 0 else None)
    m['col']=fld(f(1),4,'u1'); m['uvs']=[fld(e[1],8,'<f4') for e in el if e[0]==4 and e[2]==8]
    t=m['idx']; fn=np.cross(m['pos'][t[:,1]]-m['pos'][t[:,0]],m['pos'][t[:,2]]-m['pos'][t[:,0]]); 
    d=(fn*m['nrm'][t[:,0],:3]).sum(1)
    print(i,'%016x'%m['name'],nv,len(t),'min',m['pos'].min(0).round(2),'max',m['pos'].max(0).round(2),'uv',m['uv'].min(0).round(2),m['uv'].max(0).round(2),'nrm agree',(d>0).mean().round(2),'bones',m['bi'].max(),'wsum',m['bw'].sum(1).mean().round(3))
    out.append(m)
pickle.dump(out,open('jackg.pkl','wb'))
sk=A.get('CSkeletonResource',NM); open('jackg_skel.bin','wb').write(sk); open('jackg_scene.bin','wb').write(A.get('CGSceneResource',NM)); open('jackg_ts.bin','wb').write(A.get('CGTextureStreamingResource',NM))
