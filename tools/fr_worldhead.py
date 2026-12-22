"""Find the player's head position in world space.

python -I fr_worldhead.py <pid> [min-world-magnitude]
For every chunk of writable memory: head at origin -> read, head moved 0.4 m
-> read, head back -> read. Keeps float triples whose change is a 0.4 m vector
(any direction), that return when the head returns, and that look like world
coordinates (some component larger than min-world-magnitude, default 50).
Hands are pinned in place first so only head-attached values respond.
"""
import socket
import sys
import time

import frida

JS = r"""
const hmd = Process.getModuleByName('dinput8.dll');
const setHead = new NativeFunction(hmd.getExportByName('FakeHmd_SetHead'), 'void',
                                   ['float', 'float', 'float', 'float', 'float']);
const frameCount = new NativeFunction(hmd.getExportByName('FakeHmd_FrameCount'), 'int64', []);
function waitFrames(n) {
  const f0 = frameCount();
  const t0 = Date.now();
  while (frameCount().sub(f0).toNumber() < n && Date.now() - t0 < 500) Thread.sleep(0.005);
}
rpc.exports = {
  scan(minMag) {
    const out = [];
    const CH = 32 * 1024 * 1024;
    for (const r of Process.enumerateRanges('rw-')) {
      for (let off = 0; off < r.size; off += CH) {
        const sz = Math.min(CH, r.size - off) & ~3;
        const p = r.base.add(off);
        let A, B, C;
        try {
          setHead(0, 1.65, 0, 0, 0); waitFrames(3);
          A = new Float32Array(p.readByteArray(sz));
          setHead(0.4, 1.65, 0, 0, 0); waitFrames(3);
          B = new Float32Array(p.readByteArray(sz));
          setHead(0, 1.65, 0, 0, 0); waitFrames(3);
          C = new Float32Array(p.readByteArray(sz));
        } catch (e) { continue; }
        const n = A.length - 2;
        for (let i = 0; i < n; i++) {
          const d0 = B[i] - A[i];
          if (!(d0 > -0.45 && d0 < 0.45)) continue;
          const d1 = B[i + 1] - A[i + 1], d2 = B[i + 2] - A[i + 2];
          const len = Math.sqrt(d0 * d0 + d1 * d1 + d2 * d2);
          if (!(len >= 0.36 && len <= 0.44)) continue;
          if (!(Math.abs(C[i] - A[i]) <= 0.03 && Math.abs(C[i + 1] - A[i + 1]) <= 0.03 &&
                Math.abs(C[i + 2] - A[i + 2]) <= 0.03)) continue;
          const mag = Math.max(Math.abs(A[i]), Math.abs(A[i + 1]), Math.abs(A[i + 2]));
          if (!(mag >= minMag && mag <= 1e6)) continue;
          out.push([p.add(i * 4).toString(), A[i], A[i + 1], A[i + 2], d0, d1, d2]);
          i += 2;
          if (out.length >= 3000) return out;
        }
      }
    }
    return out;
  }
};
"""


def main():
    pid = int(sys.argv[1])
    min_mag = float(sys.argv[2]) if len(sys.argv) > 2 else 50.0
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    # pin both hands so they do not follow the head
    for c in ("hand l -0.2 1.2 -0.3 0 -20", "hand r 0.2 1.2 -0.3 0 -20"):
        u.sendto(c.encode(), ("127.0.0.1", 47800))
    time.sleep(0.3)
    s = frida.attach(pid)
    sc = s.create_script(JS)
    sc.load()
    t0 = time.time()
    hits = sc.exports_sync.scan(min_mag)
    print(f"{len(hits)} hits in {time.time() - t0:.0f}s")
    import json
    json.dump(hits, open("worldhead_hits.json", "w"))
    groups = {}
    for h in hits:
        a, x, y, z, dx, dy, dz = h
        key = (round(x, 1), round(y, 1), round(z, 1), round(dx, 1), round(dy, 1), round(dz, 1))
        groups.setdefault(key, []).append(a)
    for key, addrs in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        print(f"  pos=({key[0]:8.1f} {key[1]:6.1f} {key[2]:8.1f}) d=({key[3]:+.1f} {key[4]:+.1f} {key[5]:+.1f})"
              f"  x{len(addrs)}  e.g. {addrs[:3]}")
    for c in ("nohand l", "nohand r"):
        u.sendto(c.encode(), ("127.0.0.1", 47800))
    s.detach()


if __name__ == "__main__":
    main()
