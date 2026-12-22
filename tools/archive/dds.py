import struct,io
from PIL import Image
import os
PK=r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo\_data\5828984418\win7\primary\51e6cb2d64c65e4f\v4487852041"
def dec(px,w,h,fmt): # dxgi fmt
    hdr=b'DDS '+struct.pack('<7I',124,0x1007,h,w,0,0,1)+b'\0'*44+struct.pack('<8I',32,4,struct.unpack('<I',b'DX10')[0],0,0,0,0,0)+struct.pack('<5I',0x1000,0,0,0,0)+struct.pack('<5I',fmt,3,0,1,0)
    return Image.open(io.BytesIO(hdr+px))
def load(h): return open(PK+'\\'+h,'rb').read()[4:]
def dims(n):
    for s in (4096,2048,1024,512,256,128):
        for bpp,nm in((1,'8'),(.5,'4')):
            t=0;q=s
            while q>=256 or q==s:
                t+=int(q*q*bpp); q//=2
                if t==n: return s,bpp
    return None
