"""Dump the engine transform array that the camera node lives in.

python -I fr_tarray.py <pid> <camnode-hex> <out.json>
"""
import json, struct, sys, frida
pid, node, out = int(sys.argv[1]), int(sys.argv[2], 16), sys.argv[3]
s = frida.attach(pid)
sc = s.create_script("rpc.exports={read(a,n){try{return ptr(a).readByteArray(n);}catch(e){return null;}}};")
sc.load()
api = sc.exports_sync
owner = struct.unpack('<Q', api.read(hex(node + 0x70), 8))[0]
idx = struct.unpack('<H', api.read(hex(node + 0x78), 2))[0]
ob = api.read(hex(owner), 0x80)
print('owner', hex(owner), 'idx', idx)
print('owner qwords', [hex(v) for v in struct.unpack('<16Q', ob)])
arr = struct.unpack_from('<Q', ob, 0x28)[0]
# count: try owner fields that look like a plausible count
cands = [v for v in struct.unpack('<16Q', ob) if idx < v < 100000]
count = min(cands) if cands else 2000
print('array', hex(arr), 'count guess', count, 'candidates', cands)
data = api.read(hex(arr), count * 0x30)
ents = []
for i in range(count):
    f = struct.unpack_from('<12f', data, i * 0x30)
    ents.append([round(x, 4) for x in f])
json.dump({'arr': hex(arr), 'idx': idx, 'entries': ents}, open(out, 'w'))
s.detach()
