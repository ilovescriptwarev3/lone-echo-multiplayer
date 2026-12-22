import numpy as np
from PIL import Image
from dds import load,dec
def shapes(n,bb):
    r=[]
    for w0,h0 in [(1,1),(2,1),(1,2),(4,1),(1,4)]:
        for k in (4096,2048,1024,512,256,128):
            w,h=k*w0//max(w0,h0),k*h0//max(w0,h0); t=0;a,b=w,h
            while min(a,b)>=4 and t<n: t+=(a//4)*(b//4)*bb; a//=2;b//=2
            if t==n and max(a,b)<=256: r.append((w,h))
    return r
def tex(h,kind,like=None):
    d=load(h)
    for bb,f in (((16,83),) if kind=='nrm' else ((8,71),(16,77))):
        c=shapes(len(d),bb)
        if like and kind!='nrm': c=[x for x in c if x[0]*like[1]==x[1]*like[0]]
        if c:
            w,hh=c[0]; return np.asarray(dec(d[:(w//4)*(hh//4)*bb],w,hh,f).convert('RGBA'),dtype='f4')/255
    raise ValueError((h,kind,len(d)))
def frags(P,T,W,H):   # P: screen x,y + depth; yields tri id, barycentrics per pixel, vectorised by size class
    a,b,c=P[T[:,0]],P[T[:,1]],P[T[:,2]]
    lo=np.floor(np.minimum(np.minimum(a,b),c)[:,:2]).astype(int); hi=np.ceil(np.maximum(np.maximum(a,b),c)[:,:2]).astype(int)
    ar=(b[:,0]-a[:,0])*(c[:,1]-a[:,1])-(b[:,1]-a[:,1])*(c[:,0]-a[:,0])
    ok=(abs(ar)>1e-9)&(hi[:,0]>0)&(hi[:,1]>0)&(lo[:,0]<W)&(lo[:,1]<H); ok&=(np.minimum(np.minimum(a,b),c)[:,0]<W)&(np.maximum(np.maximum(a,b),c)[:,1]>0); sz=(hi-lo).max(1)+1
    L=[0,2,3,4,6,8,11,16,23,32,45,64,90,128,180,256,512]
    for lim0,lim in zip(L,L[1:]):
        ids=np.nonzero(ok&(sz>lim0)&(sz<=lim))[0]
        gy,gx=np.mgrid[0:lim,0:lim]; gx=gx.ravel(); gy=gy.ravel(); step=max(1,1500000//lim**2)
        for s in range(0,len(ids),step):
            i=ids[s:s+step]; X=lo[i,0][:,None]+gx; Y=lo[i,1][:,None]+gy; px=X+.5; py=Y+.5
            A,B,C,R=a[i][:,None],b[i][:,None],c[i][:,None],ar[i][:,None]
            v=((px-A[...,0])*(C[...,1]-A[...,1])-(py-A[...,1])*(C[...,0]-A[...,0]))/R
            w=((B[...,0]-A[...,0])*(py-A[...,1])-(B[...,1]-A[...,1])*(px-A[...,0]))/R
            m=(v>=0)&(w>=0)&(v+w<=1)&(X>=0)&(X<W)&(Y>=0)&(Y<H); r,k=np.nonzero(m)
            yield i[r],X[r,k],Y[r,k],v[r,k],w[r,k]
