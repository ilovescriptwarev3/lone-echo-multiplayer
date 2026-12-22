"""Find object instances by vtable and diff them across a head movement.

python -I fr_find.py <pid> <vtable-rva-hex> [bytes] [move-cmd] [back-cmd]
Scans writable memory for pointers to loneecho.exe+vtable, dumps each instance,
sends <move-cmd> to the fake HMD, dumps again and prints floats that changed.
"""
import socket
import struct
import sys
import time

import frida

JS = r"""
const base = Process.getModuleByName('loneecho.exe').base;
rpc.exports = {
  find(rva) {
    const v = base.add(rva);
    const pat = [0,1,2,3,4,5,6,7].map(i => ('0' + v.shr(i * 8).and(0xff).toString(16)).slice(-2)).join(' ');
    const hits = [];
    const CH = 32 * 1024 * 1024;
    for (const r of Process.enumerateRanges('rw-')) {
      for (let off = 0; off < r.size; off += CH) {
        const sz = Math.min(CH, r.size - off);
        try {
          for (const m of Memory.scanSync(r.base.add(off), sz, pat)) {
            if (m.address.and(7).isNull()) hits.push(m.address.toString());
            if (hits.length > 64) return hits;
          }
        } catch (e) {}
      }
    }
    return hits;
  },
  read(addr, n) { return ptr(addr).readByteArray(n); },
  base() { return base.toString(); }
};
"""


def floats(b):
    return struct.unpack(f"<{len(b) // 4}f", b[: len(b) // 4 * 4])


def main():
    pid = int(sys.argv[1])
    rva = int(sys.argv[2], 16)
    n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x400
    move = sys.argv[4] if len(sys.argv) > 4 else "head 0.5 1.65 0 0 0"
    back = sys.argv[5] if len(sys.argv) > 5 else "head 0 1.65 0 0 0"
    sess = frida.attach(pid)
    sc = sess.create_script(JS)
    sc.load()
    api = sc.exports_sync
    hits = api.find(rva)
    print(f"{len(hits)} instance(s) of vtable +{rva:#x}: {hits[:10]}")
    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.sendto(back.encode(), ("127.0.0.1", 47800))
    time.sleep(0.5)
    before = {h: api.read(h, n) for h in hits[:16]}
    udp.sendto(move.encode(), ("127.0.0.1", 47800))
    time.sleep(0.5)
    after = {h: api.read(h, n) for h in hits[:16]}
    udp.sendto(back.encode(), ("127.0.0.1", 47800))
    for h in before:
        a, b = floats(before[h]), floats(after[h])
        diffs = [(i * 4, x, y) for i, (x, y) in enumerate(zip(a, b))
                 if x != y and abs(x) < 1e5 and abs(y) < 1e5]
        print(f"== {h}: {len(diffs)} changed floats")
        for off, x, y in diffs[:40]:
            print(f"   +{off:#05x}: {x:10.4f} -> {y:10.4f}  (d={y - x:+.4f})")
    sess.detach()


if __name__ == "__main__":
    main()
