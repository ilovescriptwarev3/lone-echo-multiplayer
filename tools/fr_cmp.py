"""Compare an entry in host and client; optionally move it on the host.
python -I fr_cmp.py <pidA> <nodeA> <pidB> <nodeB> <idx> [dy]"""
import frida, struct, sys, time
pa, na, pb, nb, idx = int(sys.argv[1]), int(sys.argv[2], 16), int(sys.argv[3]), int(sys.argv[4], 16), int(sys.argv[5])
dy = float(sys.argv[6]) if len(sys.argv) > 6 else 0
JS = "rpc.exports={read(a,n){return ptr(a).readByteArray(n);},write(a,b){ptr(a).writeByteArray(b);}};"
def att(pid, node):
    s = frida.attach(pid); sc = s.create_script(JS); sc.load(); api = sc.exports_sync
    owner = struct.unpack('<Q', api.read(hex(node + 0x70), 8))[0]
    arr = struct.unpack('<Q', api.read(hex(owner + 0x28), 8))[0]
    return s, api, arr
sa, A, arrA = att(pa, na); sb, B, arrB = att(pb, nb)
def pos(api, arr): return [round(x, 3) for x in struct.unpack('<3f', api.read(hex(arr + idx * 0x30 + 0x10), 12))]
for k in range(3):
    print('A', pos(A, arrA), ' B', pos(B, arrB)); time.sleep(0.5)
if dy:
    p = struct.unpack('<3f', A.read(hex(arrA + idx * 0x30 + 0x10), 12))
    for k in range(30):  # hold it on the host for 3 s (the host's game keeps animating it)
        A.write(hex(arrA + idx * 0x30 + 0x10), list(struct.pack('<3f', p[0], p[1] + dy, p[2])))
        time.sleep(0.1)
    for k in range(3):
        print('after move: A', pos(A, arrA), ' B', pos(B, arrB)); time.sleep(0.3)
sa.detach(); sb.detach()
