"""Find qwords in writable memory that point into [lo, hi). python -I fr_ptrsto.py <pid> <lo> <hi>"""
import sys, frida
JS = r"""
rpc.exports = { find(lo, hi) {
  lo = ptr(lo); hi = ptr(hi);
  const out = []; const CH = 32*1024*1024;
  for (const r of Process.enumerateRanges('rw-')) {
    for (let off = 0; off < r.size; off += CH) {
      const sz = Math.min(CH, r.size - off) & ~7; let b;
      try { b = r.base.add(off).readByteArray(sz); } catch (e) { continue; }
      const u = new BigUint64Array(b); const L = BigInt(lo.toString()), H = BigInt(hi.toString());
      for (let i = 0; i < u.length; i++) { const v = u[i]; if (v >= L && v < H) { out.push([r.base.add(off + i*8).toString(), '0x' + v.toString(16)]); if (out.length > 200) return out; } }
    }
  }
  return out; } };
"""
s = frida.attach(int(sys.argv[1])); sc = s.create_script(JS); sc.load()
for a, v in sc.exports_sync.find(sys.argv[2], sys.argv[3]): print(a, '->', v)
s.detach()
