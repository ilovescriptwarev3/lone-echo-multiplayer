"""Compare whole transform pools.
python -I fr_cmpall.py <src1> <src2> [--save1 file] [--save2 file]
A source is pid:node-hex (a running copy) or a file written with --saveN.
Prints entries whose local transform differs by more than 1e-3."""
import frida, struct, sys
N = 60000


def live(pid, node):
    s = frida.attach(pid)
    sc = s.create_script("rpc.exports={r(a,n){return ptr(a).readByteArray(n);}};")
    sc.load()
    api = sc.exports_sync
    owner = struct.unpack("<Q", api.r(hex(node + 0x70), 8))[0]
    arr = struct.unpack("<Q", api.r(hex(owner + 0x28), 8))[0]
    b = api.r(hex(arr), N * 0x30)
    s.detach()
    return b


def load(src):
    if ":" in src and not src[1:3] == ":\\":
        pid, node = src.split(":")
        return live(int(pid), int(node, 16))
    return open(src, "rb").read()


args = sys.argv[1:]
saves = {}
for k in ("--save1", "--save2"):
    if k in args:
        i = args.index(k)
        saves[k] = args[i + 1]
        del args[i:i + 2]
raw = [load(args[0]), load(args[1]) if len(args) > 1 else None]
for n, k in enumerate(("--save1", "--save2")):
    if k in saves and raw[n]:
        open(saves[k], "wb").write(raw[n])
if raw[1] is None:
    sys.exit(0)
A = [struct.unpack_from("<7f", raw[0], i * 0x30) for i in range(N)]
B = [struct.unpack_from("<7f", raw[1], i * 0x30) for i in range(N)]
diff = []
for i in range(N):
    d = sum(abs(a - b) for a, b in zip(A[i], B[i]) if a == a and b == b)
    if d > 1e-3:
        diff.append((i, d))
print("differing entries:", len(diff))
for i, d in diff[:100]:
    print("%5d d=%.3f  1: q(%.2f %.2f %.2f %.2f) p(%.2f %.2f %.2f)  2: q(%.2f %.2f %.2f %.2f) p(%.2f %.2f %.2f)" % (
        i, d, *A[i], *B[i]))
