"""Record output-pin changes of every script node run by one level-script DLL.
python -I fr_pins2.py <pid> <seconds> <out.json> <script-dll-name>
Hooks all exe node wrappers (tools/wrappers.txt). When a wrapper is called with a 'set pin' callback
(r8) inside the given script DLL, that callback is hooked; changes are recorded per
(wrapper rva, node instance, pin hash) with epoch-ms timestamps. Inputs (16 bytes read through the
wrapper's own stack after the call) are not needed: the node instance pointer identifies the node."""
import frida, json, sys, time
pid, secs, out, dll = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3], sys.argv[4]
wr = [int(x, 16) for x in open("wrappers.txt").read().split()]
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var mod = Process.getModuleByName(DLL); var lo = mod.base, hi = mod.base.add(mod.size);
var hookedSet = {}, last = {}, hist = {}, wrapOf = {};
function hx(p, n) { var b = new Uint8Array(p.readByteArray(n)); var s = ''; for (var i = 0; i < n; i++) s += ('0' + b[i].toString(16)).slice(-2); return s; }
function hookSet(fn) {
  hookedSet[fn] = true;
  Interceptor.attach(ptr(fn), { onEnter: function (b) {
    var n = b[2].toInt32(); if (n <= 0 || n > 16) n = 4;
    var k = (wrapOf[b[0]] || '?') + ' ' + b[0] + ' ' + b[1];
    var v; try { v = hx(b[3], n); } catch (e) { return; }
    if (last[k] !== v) { last[k] = v; var h = hist[k] || (hist[k] = []); if (h.length < 60) h.push([Date.now(), v]); }
  }});
}
WRAPS.forEach(function (r) {
  try {
    Interceptor.attach(base.add(r), { onEnter: function (a) {
      var f = a[2];
      if (f.compare(lo) >= 0 && f.compare(hi) < 0) {
        wrapOf[a[1]] = '0x' + r.toString(16);
        if (!hookedSet[f]) hookSet(f.toString());
      }
    }});
  } catch (e) {}
});
rpc.exports = { dump: function () { return {hist: hist, setters: Object.keys(hookedSet).length}; } };
""".replace("DLL", repr(dll)).replace("WRAPS", str(wr))
s = frida.attach(pid)
sc = s.create_script(js)
sc.on("message", lambda m, d: print(m, flush=True))
sc.load()
print("hooked", len(wr), "wrappers", flush=True)
time.sleep(secs)
d = sc.exports_sync.dump()
json.dump(d["hist"], open(out, "w"))
print("setters hooked:", d["setters"], "pins:", len(d["hist"]), flush=True)
s.detach()
