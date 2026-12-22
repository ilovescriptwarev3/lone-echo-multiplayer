"""Diff an object and everything it points to (one or two levels) across a head move.

python -I fr_deep.py <pid> <addr-hex> [obj-bytes] [child-bytes] [depth]
"""
import socket
import struct
import sys
import time

import frida

JS = r"""
rpc.exports = {
  read(addr, n) { try { return ptr(addr).readByteArray(n); } catch (e) { return null; } },
};
"""


def ptrs(b, lo=0x10000000000, hi=0x7f0000000000):
    out = []
    for i in range(0, len(b) - 7, 8):
        v = struct.unpack_from("<Q", b, i)[0]
        if lo <= v < hi and v % 8 == 0:
            out.append((i, v))
    return out


def main():
    pid = int(sys.argv[1])
    root = int(sys.argv[2], 16)
    on = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x400
    cn = int(sys.argv[4], 0) if len(sys.argv) > 4 else 0x800
    depth = int(sys.argv[5]) if len(sys.argv) > 5 else 2
    move = "head 0.5 1.65 0 0 0"
    back = "head 0 1.65 0 0 0"
    sess = frida.attach(pid)
    sc = sess.create_script(JS)
    sc.load()
    api = sc.exports_sync

    # collect addresses: root, its pointers, and their pointers
    nodes = {root: ("root", on)}
    frontier = [(root, "root", on)]
    for d in range(depth):
        nxt = []
        for addr, path, n in frontier:
            b = api.read(hex(addr), n)
            if not b:
                continue
            for off, v in ptrs(b):
                if v not in nodes and len(nodes) < 400:
                    nodes[v] = (f"{path}+{off:#x}", cn)
                    nxt.append((v, f"{path}+{off:#x}", cn))
        frontier = nxt
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def snap():
        return {a: api.read(hex(a), n) for a, (p, n) in nodes.items()}

    udp.sendto(back.encode(), ("127.0.0.1", 47800)); time.sleep(0.5)
    A = snap()
    udp.sendto(move.encode(), ("127.0.0.1", 47800)); time.sleep(0.5)
    B = snap()
    udp.sendto(back.encode(), ("127.0.0.1", 47800)); time.sleep(0.5)
    C = snap()
    print(f"{len(nodes)} blocks")
    for a, (path, n) in nodes.items():
        if not A[a] or not B[a] or not C[a]:
            continue
        fa = struct.unpack(f"<{n // 4}f", A[a][: n // 4 * 4])
        fb = struct.unpack(f"<{n // 4}f", B[a][: n // 4 * 4])
        fc = struct.unpack(f"<{n // 4}f", C[a][: n // 4 * 4])
        hits = [(i * 4, x, y, z) for i, (x, y, z) in enumerate(zip(fa, fb, fc))
                if abs(x) < 1e5 and abs(y - x) > 0.05 and abs(y - x) < 0.8 and abs(z - x) < 0.02]
        if hits:
            print(f"== {path} @ {a:#x}")
            for off, x, y, z in hits[:24]:
                print(f"   +{off:#06x}: {x:10.4f} -> {y:10.4f} -> {z:10.4f}")
    sess.detach()


if __name__ == "__main__":
    main()
