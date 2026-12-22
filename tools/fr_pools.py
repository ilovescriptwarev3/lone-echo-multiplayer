"""Dump the transform-owner pools for some indices.  python -I fr_pools.py <pid> <camnode-hex> idx...
owner (= [node+0x70]) has 4 pools {vtbl, ptr, cap, cap} at +0x00/+0x20/+0x40/+0x60."""
import frida, struct, sys
pid, node = int(sys.argv[1]), int(sys.argv[2], 16)
idxs = [int(v) for v in sys.argv[3:]]
s = frida.attach(pid)
sc = s.create_script("rpc.exports={r(a,n){return ptr(a).readByteArray(n);}};")
sc.load()
api = sc.exports_sync
q = lambda a: struct.unpack("<Q", api.r(hex(a), 8))[0]
owner = q(node + 0x70)
hdr = api.r(hex(owner), 0x80)
print("owner", hex(owner))
for o in range(0, 0x80, 8):
    print("  +%02x %016x" % (o, struct.unpack_from("<Q", hdr, o)[0]))
p08 = q(owner + 0x08)
for i in idxs:
    u = struct.unpack("<I", api.r(hex(p08 + i * 4), 4))[0]
    print("idx %5d  u32 %08x  (%d / lo16 %d hi16 %d)" % (i, u, u, u & 0xffff, u >> 16))
s.detach()
