import struct,numpy as np,pickle
from arc import names
b=open('jackg_skel.bin','rb').read()
q=0x50+4*struct.unpack_from('<I',b,0x4c)[0]; NT=struct.unpack_from('<I',b,q)[0]
NB=188; rec=[struct.unpack_from('<QiiiI',b,0x1974+i*24) for i in range(NB)]
par=np.array([r[1] for r in rec]); nm=[names.get(r[0],'%016x'%r[0]) for r in rec]
print('parents before child',all(p<i for i,p in enumerate(par)),'roots',[(i,nm[i]) for i in range(NB) if par[i]<0])
def qm(a,b):
    x,y,z,w=a;X,Y,Z,W=b
    return np.array([w*X+x*W+y*Z-z*Y,w*Y-x*Z+y*W+z*X,w*Z+x*Y-y*X+z*W,w*W-x*X-y*Y-z*Z])
def qr(q,v): u=q[:3];t=2*np.cross(u,v); return v+q[3]*t+np.cross(u,t)
def fk(L):
    Q=np.zeros((NB,4));P=np.zeros((NB,3)); done=[0]*NB
    def go(i):
        if done[i]: return
        p=par[i]
        if p<0: Q[i]=L[i,:4];P[i]=L[i,4:7]
        else: go(p); Q[i]=qm(Q[p],L[i,:4]); P[i]=P[p]+qr(Q[p],L[i,4:7])
        done[i]=1
    for i in range(NB): go(i)
    return Q,P
if __name__=='__main__':
    ms=pickle.load(open('jackg.pkl','rb'))
    pos=np.concatenate([m['pos'] for m in ms]);bi=np.concatenate([m['bi'] for m in ms]);bw=np.concatenate([m['bw'] for m in ms])
    for st in range(0,8,4):
      for k in range(0,3):
        o=q+4+k*32
        L=np.frombuffer(b,'<f4',NB*8,o).reshape(NB,8).astype(float)
        Q,P=fk(L); d=[]
        for i in range(NB):
            w=(bw*(bi==i)).sum(1); g=w>.6
            if g.sum()>20: d.append(np.linalg.norm(pos[g].mean(0)-P[i]))
        print('offset',k,'median joint-to-skin dist',np.median(d),max(d),len(d))
        for n in('EXP_C1_Head1','EXP_L1_Hand1','EXP_R1_Hand1','EXP_L1_Foot1','EXP_C1_Spine3','EXP_L1_Arm1','EXP_L1_Arm2'):
            print('   ',n,nm.index(n),P[nm.index(n)].round(3), end='')
        print()
      break
    print([(i,n,int(par[i])) for i,n in enumerate(nm)])
