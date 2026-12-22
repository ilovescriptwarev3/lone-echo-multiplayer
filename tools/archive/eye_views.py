import subprocess,sys,time,os,socket
from PIL import Image
S=os.environ.get('TEMP','.'); k=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)
def a(c,p=47800): k.sendto(c.encode(),('127.0.0.1',p)); time.sleep(.05)
def snap(n,crop=None):
    f=S+'/'+n+'.bmp'
    if os.path.exists(f): os.remove(f)
    a('snap '+f.replace('/','\\'))
    for _ in range(40):
        time.sleep(.1)
        if os.path.exists(f) and os.path.getsize(f)>900000: break
    time.sleep(.1); return Image.open(f).convert('RGB')
def sheet(ims,out,cols=4):
    w,h=ims[0].size; o=Image.new('RGB',(w*cols,h*((len(ims)+cols-1)//cols)))
    for i,m in enumerate(ims): o.paste(m,(i%cols*w,i//cols*h))
    o.save(S+'/'+out)
