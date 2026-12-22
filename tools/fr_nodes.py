"""Watch script-node implementations: print whenever a node's outputs change for a given input key.
python -I fr_nodes.py <pid> <seconds> impl_rva[:outbytes] ...
impl(rcx = &inputs (16 bytes), rdx = &outputs, r8 = context)."""
import frida, sys, time
pid, secs = int(sys.argv[1]), float(sys.argv[2])
specs = []
for a in sys.argv[3:]:
    r, _, n = a.partition(":")
    specs.append((int(r, 16), int(n) if n else 16))
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var last = {}; var t0 = Date.now();
function hx(p, n) { var b = new Uint8Array(p.readByteArray(n)); var s = ''; for (var i = 0; i < n; i++) s += ('0' + b[i].toString(16)).slice(-2); return s; }
SPECS.forEach(function (sp) {
  var r = sp[0], n = sp[1];
  Interceptor.attach(base.add(r), {
    onEnter: function (a) { this.inp = a[0]; this.out = a[1]; },
    onLeave: function () {
      var k, o; try { k = r.toString(16) + ' ' + hx(this.inp, 16); o = hx(this.out, n); } catch (e) { return; }
      if (last[k] !== o) { send({t: (Date.now() - t0) / 1000, k: k, from: last[k] === undefined ? null : last[k], to: o}); last[k] = o; }
    }});
});
""".replace("SPECS", str([list(s) for s in specs]))
s = frida.attach(pid)
sc = s.create_script(js)
def on(m, d):
    if m["type"] == "send":
        p = m["payload"]
        print("t=%6.2f %s  %s -> %s" % (p["t"], p["k"], p["from"], p["to"]), flush=True)
    else:
        print(m, flush=True)
sc.on("message", on)
sc.load()
time.sleep(secs)
s.detach()
