import os,sys,struct,pickle
from multiprocessing import Pool
def job(f):
    from ood_lib import DP,unpack
    try:
        p=os.path.join(DP,f)
        _,h,raw=unpack(p,0,32); ds,gs=struct.unpack_from('<2Q',h,0)
        first,t,_=unpack(p,min(ds,raw-1)); base=max(0,ds-first)
        # find count+list: last list {type,name,index} with n = u32 before it
        from csym import MESH
        out=[]
        j=t.find(MESH,base)
        if j<0: return f,ds,gs,0,None
        while j>=24:
            a,b,c=struct.unpack_from('<3Q',t,j-24)
            if c>200000 or a<1<<20: break
            j-=24
        n=struct.unpack_from('<I',t,j-4)[0]
        tb=j-4-n*8
        tab=[struct.unpack_from('<II',t,tb+i*8) for i in range(n)]
        res=[]
        for i in range(n):
            a,b,c=struct.unpack_from('<3Q',t,j+i*24); res.append((a,b)+tab[c])
        return f,ds,gs,n,res
    except Exception as e: return f,0,0,-1,repr(e)[:100]
if __name__=='__main__':
    from arc import hash_name
    open('csym.py','w').write('MESH=%r\n'%struct.pack('<Q',hash_name('CGMeshListResourceWin7')))
    from ood_lib import DP
    fs=os.listdir(DP)
    with Pool(8) as p: r=p.map(job,fs,chunksize=8)
    pickle.dump(r,open('index.pkl','wb'))
    print(len(r),'ok',sum(isinstance(x[4],list) for x in r),'err',[x for x in r if x[3]==-1][:3])
