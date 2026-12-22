"""Snapshot / diff the live component-system objects of given classes.
python -I fr_csdiff.py snap <pid> <out.pkl> name=vtable_rva ...
python -I fr_csdiff.py diff <a.pkl> <b.pkl>
A snapshot holds each object found by vtable (0x400 bytes) and, one level down, 0x8000 bytes behind
every heap pointer stored in the object."""
import frida, pickle, struct, sys

if sys.argv[1] == "diff":
    A = pickle.load(open(sys.argv[2], "rb"))
    B = pickle.load(open(sys.argv[3], "rb"))
    for key in sorted(set(A) & set(B)):
        a, b = A[key], B[key]
        if a is None or b is None or len(a) != len(b):
            continue
        diffs = [i for i in range(0, len(a), 4) if a[i:i + 4] != b[i:i + 4]]
        if not diffs or len(diffs) > 300:
            if diffs:
                print(key, "%d dwords changed (too many, skipped)" % len(diffs))
            continue
        print(key, "%d dwords changed" % len(diffs))
        for i in diffs[:40]:
            va, vb = struct.unpack_from("<I", a, i)[0], struct.unpack_from("<I", b, i)[0]
            fa, fb = struct.unpack_from("<f", a, i)[0], struct.unpack_from("<f", b, i)[0]
            print("   +%05x  %08x -> %08x   (%g -> %g)" % (i, va, vb, fa, fb))
    sys.exit(0)

pid, out = int(sys.argv[2]), sys.argv[3]
classes = dict(a.split("=") for a in sys.argv[4:])
s = frida.attach(pid)
sc = s.create_script(r"""
var base = Process.getModuleByName('loneecho.exe').base;
rpc.exports = {
  find: function (rva) {
    var v = base.add(rva); var pat = [];
    for (var i = 0; i < 8; i++) { pat.push(('0' + v.and(0xff).toInt32().toString(16)).slice(-2)); v = v.shr(8); }
    var hits = [];
    Process.enumerateRanges({protection: 'rw-', coalesce: false}).forEach(function (r) {
      var CH = 0x8000000;
      for (var off = 0; off < r.size; off += CH) {
        var n = Math.min(CH, r.size - off);
        try { Memory.scanSync(r.base.add(off), n, pat.join(' ')).forEach(function (m) {
          if (m.address.and(7).isNull()) hits.push(m.address.toString()); }); } catch (e) {}
      }
    });
    return hits;
  },
  r: function (a, n) { try { return ptr(a).readByteArray(n); } catch (e) { return null; } }
};""")
sc.load()
api = sc.exports_sync
snap = {}
for name, rva in classes.items():
    objs = api.find(int(rva, 16))
    print(name, "objects:", objs, flush=True)
    for o in objs[:4]:
        d = api.r(o, 0x400)
        snap[(name, o, "obj")] = d
        if not d:
            continue
        for off in range(0, 0x400, 8):
            p = struct.unpack_from("<Q", d, off)[0]
            if 0x10000000000 < p < 0x7ff000000000 and p & 7 == 0:
                snap[(name, o, "+%03x" % off)] = api.r(hex(p), 0x8000)
pickle.dump(snap, open(out, "wb"))
print("saved", len(snap), "blocks", flush=True)
s.detach()
