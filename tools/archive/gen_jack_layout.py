exec(open('tx.py').read().split("for nm,b in((")[0])
NM=0x916a82bd119c330f
N,recs,rps,vbs,rest=parse(A.get('CGMeshListResource',NM)); ibs=[rest[3+i*4:7+i*4] for i in range(N)]
for r in rps: print(r)
mats=[V(sc,0x1378+i*8) for i in range(10)]; shs=[V(sc,0x13cc+i*8) for i in range(10)]
SL=dict(base=0xe348dd9cd3fdc817,nrm=0xe342db88d8e9d701,spec=0x33d1823268b0a40c,mask=0xd000069cc9204803,emis=0x36edc221250ba1a0)
allpk=set(int(x,16) for x in pk); o=[]
o.append('// Where Jack lives in the installed game\'s own archives (Lone Echo 3.17.4). Generated; offsets only,\n// no game data. The model is read from the player\'s own install at run time.\n#pragma once\n')
o.append('#define JACK_ARCHIVE "6113bd53bd411194"\n#define JACK_GPU_BASE 88131536u\n#define JACK_GPU_SIZE %du\n#define JACK_SKEL_OFF %du\n#define JACK_SKEL_SIZE %du\n'%(rest[-2] or rest[-1],2048+A.res[hash_name('CSkeletonResourceWin7'),NM][0],A.res[hash_name('CSkeletonResourceWin7'),NM][1]))
o.append('typedef struct { unsigned vb, nv, stride, ib, ni; unsigned char uv, nrm, tan, bi, bw; } JackMesh;\nstatic const JackMesh kJackMesh[] = {')
for i in range(N):
    el,off,nv=vbs[i]; f=lambda u:[e for e in el if e[0]==u and e[4]==0][0][1]
    o.append('    {%d, %d, %d, %d, %d, %d, %d, %d, %d, %d},'%(off,nv,el[-1][1]+el[-1][5],ibs[i][0],ibs[i][1],f(4),f(2),f(3),f(5),f(6)))
o.append('};\ntypedef struct { unsigned char mesh, mat; unsigned start, count; } JackPart;\nstatic const JackPart kJackPart[] = {')
for k,r in enumerate(rps): o.append('    {%d, %d, %d, %d},'%([0,1,2,3,4,5,6,7,7,8][k],r[10],r[17],r[18]))
o.append('};\n// base colour, normal, specular+gloss, mask, emissive\nstatic const char* const kJackTex[10][5] = {')
for i in range(10):
    b=A.get('CGShaderSetResource',shs[i]); row=[]
    for s in('base','nrm','spec','mask','emis'):
        x=[V(b,k+16-0) for k in range(0,len(b)-32,4) if V(b,k)==SL[s] and V(b,k+8) in allpk]
        x=[V(b,k+8) for k in range(0,len(b)-32,4) if V(b,k)==SL[s] and V(b,k+8) in allpk]
        row.append('"%016x"'%x[0] if x else 'NULL')
    o.append('    {%s},  // %s'%(', '.join(row),names.get(mats[i],'%016x'%mats[i])))
o.append('};')
open(__import__('os').path.join(__import__('os').path.dirname(__file__),'..','..','src','fakehmd','jack_layout.h'),'w').write('\n'.join(o)+'\n')
print('\n'.join(o))
