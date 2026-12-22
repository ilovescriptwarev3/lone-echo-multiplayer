import ctypes as C, struct, os
G=r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"
DP=G+r"\_data\5828984418\win7\primary\e5bd8207135b8887\v13363680368"
DG=G+r"\_data\5828984418\win7\GPU\005a5579fb36b249\v13363680368"
_d=C.CDLL(G+r"\bin\win7\oodle_11_win64.dll")
_d.Oodle_Init_Default(0x10008,0,0)
_f=_d.OodleLZ_Decompress; _f.restype=C.c_longlong
_f.argtypes=[C.c_void_p,C.c_longlong,C.c_void_p,C.c_longlong,C.c_int,C.c_int,C.c_void_p,C.c_void_p,C.c_void_p,C.c_void_p]
def blocks(d):
    raw=struct.unpack_from('<Q',d,8)[0]; o=0x18; b=[]
    while o+16<=len(d):
        ro,cs=struct.unpack_from('<QQ',d,o); b.append((ro,o+16,cs)); o+=16+cs
    return raw,b
def unpack(path,start=0,end=None):
    """raw bytes [start,end) of an archive; returns (first_raw_offset, data, rawsize)"""
    d=open(path,'rb').read(); raw,b=blocks(d); end=raw if end is None else end
    out=[];first=None
    for k,(ro,at,cs) in enumerate(b):
        e=b[k+1][0] if k+1<len(b) else raw
        if e<=start or ro>=end: continue
        if first is None: first=ro
        rl=e-ro
        if cs==rl: out.append(d[at:at+cs]); continue
        dst=C.create_string_buffer(rl+64); src=C.create_string_buffer(d[at:at+cs],cs+64)
        r=_f(src,cs,dst,rl,0,0,None,None,None,None)
        assert r==rl,(path,k,r,rl)
        out.append(dst.raw[:rl])
    return first,b''.join(out),raw
