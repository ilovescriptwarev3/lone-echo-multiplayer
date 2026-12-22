import pickle,sys
from rast import *
HB=np.array([0,1.622,-.027]); GL=[0,4,9]
def parts(helmet,body=True):
    out=[]
    ms,tx,mats,runs=pickle.load(open('livfull.pkl','rb'))
    for j,m in enumerate(ms):
        mt=tx[runs[j][0][3]]
        if 'base' not in mt or not body: continue
        if not helmet and j in (2,11): continue
        s=runs[j][0]; out.append((m,m['idx'][s[1]//3:(s[1]+s[2])//3],mt,np.zeros(3),None,1.))
    ms,tx,mats,runs=pickle.load(open('head.pkl','rb')); H='1e68a4db58abc273'
    for j,mt,al,gl in ((9,tx[15],None,.35),(7,tx[12],None,1),(6,tx[13],None,1),(5,dict(base='cd6b26c5b398f080'),None,1),
        (8,dict(solid=(.05,.035,.025)),'8f0ae8f3a1776c9e',.2),*[(k,dict(base=H),'1e68a4db58bbde62',.5) for k in (0,1,3,4)]):
        out.append((ms[j],ms[j]['idx'],mt,HB,al,gl))
    return out
def render(name,helmet,W,H,c,span,yaw,S=2):
    w,h=W*S,H*S; sc=h/span; zb=np.full((h,w),-9.); im=np.zeros((h,w,3))+np.linspace(.09,.025,h)[:,None,None]*np.array([.8,.95,1.15])
    a=np.radians(yaw); R=np.array([[np.cos(a),0,np.sin(a)],[0,1,0],[-np.sin(a),0,np.cos(a)]]); c=np.array(c)
    for m,T,mt,off,al,gl in parts(helmet):
        p=(m['pos']+off-c)@R.T
        if abs(p[:,1]).min()>span*.55: continue
        n=m['nrm'][:,:3]@R.T; tn=m['tan'][:,:3]@R.T; tw=np.sign(m['tan'][:,3:4]); P=np.stack([p[:,0]*sc+w/2,h/2-p[:,1]*sc,p[:,2]],1)
        L=lambda k,l=None:tex(mt[k],'nrm' if k=='nrm' else 'base',l) if k in mt else None
        nt=L('nrm'); lk=nt.shape[1::-1] if nt is not None else None; base,ao,sp=L('base',lk),L('mask',lk),L('spec',lk); at=None
        if al: d=load(al); aw,ah=shapes(len(d),16)[0]; at=np.asarray(dec(d[:aw*ah],aw,ah,77).convert('RGBA'),dtype='f4')[...,3:]/255
        T=T[(abs(p[T][:,:,1]).min(1)<span*.5)&(abs(p[T][:,:,0]).min(1)<span*.5*W/H)]
        for i,X,Y,v,u2 in frags(P,T,w,h):
            u=1-v-u2; g=(P[T[i,0],2]*u+P[T[i,1],2]*v+P[T[i,2],2]*u2)>zb[Y,X]
            i,X,Y,v,u2,u=[k[g] for k in (i,X,Y,v,u2,u)]
            if not len(i): continue
            q=lambda a:a[T[i,0]]*u[:,None]+a[T[i,1]]*v[:,None]+a[T[i,2]]*u2[:,None]
            z=q(P[:,2:])[:,0]; uv=q(m['uv']); nn=lambda x:x/(np.linalg.norm(x,axis=1,keepdims=True)+1e-9)
            def sm(t):
                y=uv[:,1]*t.shape[0]-.5; x=uv[:,0]*t.shape[1]-.5; y0=np.floor(y).astype(int); x0=np.floor(x).astype(int); fy=(y-y0)[:,None]; fx=(x-x0)[:,None]; A,B=t.shape[:2]
                return (t[y0%A,x0%B]*(1-fx)+t[y0%A,(x0+1)%B]*fx)*(1-fy)+(t[(y0+1)%A,x0%B]*(1-fx)+t[(y0+1)%A,(x0+1)%B]*fx)*fy
            N=nn(q(n))
            if nt is not None:
                t=q(tn); t=nn(t-N*(t*N).sum(1,keepdims=True)); bt=np.cross(N,t)*q(tw); k=sm(nt)[:,:2]*2-1; N=nn(t*k[:,:1]+bt*k[:,1:2]+N*np.sqrt(np.clip(1-(k**2).sum(1,keepdims=True),0,1)))
            if al: N=np.where(N[:,2:]<0,-N,N)
            if base is not None: b=sm(base); alpha=b[:,3]; b=b[:,:3]**2.2
            else: b=np.zeros((len(i),3))+np.array(mt['solid']); alpha=np.ones(len(i))
            if al: alpha=sm(at)[:,0]
            A=sm(ao)[:,1:2] if ao is not None else 1
            K=np.array([.45,.5,.74]);K/=np.linalg.norm(K); F=np.array([-.7,.15,.7]);F/=np.linalg.norm(F); rm=np.array([-.6,.4,-.7]);rm/=np.linalg.norm(rm); sk=gl==.35; wr=.25 if sk else 0
            d=np.clip((N@K+wr)/(1+wr),0,1)[:,None]; f=np.clip(N@F,0,1)[:,None]; r=np.clip(N@rm,0,1)[:,None]
            col=b*(d*np.array([1.75,1.62,1.45])+f*np.array([.35,.42,.52])+(N[:,1:2]*.5+.5)*.3*A+.1*A+r*.6)
            if sp is not None:
                sg=sm(sp); hv=K+np.array([0,0,1.]); hv/=np.linalg.norm(hv); e=2**(1+sg[:,3:4]*7); col=col+gl*sg[:,:3]**2.2*np.clip(N@hv,0,1)[:,None]**e*(e+8)/25*d
            ok=alpha>.4; X,Y,z,col=X[ok],Y[ok],z[ok],col[ok]; o=np.argsort(z); X,Y,z,col=X[o],Y[o],z[o],col[o]; g=z>zb[Y,X]; X,Y,z,col=X[g],Y[g],z[g],col[g]; zb[Y,X]=z; im[Y,X]=col
    im=im/(1+im*.25)*1.12; im=np.clip(im,0,1).reshape(H,S,W,S,3).mean((1,3))**(1/2.2); Image.fromarray((im*255).astype('u1')).save(name)
if __name__=='__main__':
    from multiprocessing import Process
    J=[('l1.png',True,560,1000,(0,.92,0),2.02,-20,3),('l2.png',False,700,1000,(0,1.63,0),.5,-22),('l3.png',True,560,1000,(0,1.66,0),.62,18)]
    P=[Process(target=render,args=a) for a in J]; [p.start() for p in P]; [p.join() for p in P]
    Image.fromarray(np.concatenate([np.asarray(Image.open(a[0])) for a in J],1)).save('liv.png')
