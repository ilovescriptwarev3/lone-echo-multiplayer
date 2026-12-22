"""Fuzzy-search game memory for a float triple.

python -I fr_fuzzy.py <pid> <x> <y> <z> [tol]
Prints addresses where three consecutive floats are within tol of (x, y, z).
"""
import sys

import frida

JS = r"""
rpc.exports = {
  search(x, y, z, tol, ty) {
    const out = [];
    const CH = 16 * 1024 * 1024;
    for (const r of Process.enumerateRanges('rw-')) {
      for (let off = 0; off < r.size; off += CH) {
        const sz = Math.min(CH, r.size - off) & ~3;
        let buf;
        try { buf = r.base.add(off).readByteArray(sz); } catch (e) { continue; }
        if (!buf) continue;
        const f = new Float32Array(buf);
        const n = f.length - 2;
        for (let i = 0; i < n; i++) {
          const a = f[i];
          if (a > x - tol && a < x + tol) {
            const b = f[i + 1], c = f[i + 2];
            if (b > y - ty && b < y + ty && c > z - tol && c < z + tol) {
              out.push(r.base.add(off + i * 4).toString());
              if (out.length >= 200) return out;
            }
          }
        }
      }
    }
    return out;
  }
};
"""


def main():
    pid = int(sys.argv[1])
    x, y, z = map(float, sys.argv[2:5])
    tol = float(sys.argv[5]) if len(sys.argv) > 5 else 0.002
    ty = float(sys.argv[6]) if len(sys.argv) > 6 else tol
    s = frida.attach(pid)
    sc = s.create_script(JS)
    sc.load()
    hits = sc.exports_sync.search(x, y, z, tol, ty)
    print(f"{len(hits)} hits for ({x}, {y}, {z}) +-{tol}")
    for h in hits:
        print(" ", h)
    s.detach()


if __name__ == "__main__":
    main()
