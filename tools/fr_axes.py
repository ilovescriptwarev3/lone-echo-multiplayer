"""Move the fake head along x, y, z and report how floats in a block respond.

python -I fr_axes.py <pid> <addr-hex> <bytes>
"""
import socket
import struct
import sys
import time

import frida


def main():
    pid, addr, n = int(sys.argv[1]), int(sys.argv[2], 16), int(sys.argv[3], 0)
    s = frida.attach(pid)
    sc = s.create_script("rpc.exports={read(a,n){return ptr(a).readByteArray(n);}};")
    sc.load()
    api = sc.exports_sync
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def at(cmd):
        udp.sendto(cmd.encode(), ("127.0.0.1", 47800))
        time.sleep(0.6)
        b = api.read(hex(addr), n)
        return struct.unpack(f"<{n // 4}f", b)

    base = at("head 0 1.65 0 0 0")
    moves = {"x": at("head 0.3 1.65 0 0 0"), "y": at("head 0 1.95 0 0 0"), "z": at("head 0 1.65 0.3 0 0")}
    at("head 0 1.65 0 0 0")
    for i, v in enumerate(base):
        d = {k: m[i] - v for k, m in moves.items()}
        if any(0.05 < abs(x) < 0.5 for x in d.values()) and abs(v) < 1e4:
            print(f"+{i * 4:#06x} {v:9.4f}  dx={d['x']:+.3f} dy={d['y']:+.3f} dz={d['z']:+.3f}")
    s.detach()


if __name__ == "__main__":
    main()
