"""Record every script-node output pin write and report pins that change around a moment.
python -I fr_pins.py <pid> <seconds> <out.json>
Finds the engine's 'set output pin' callback (3rd argument of node wrapper 0x778840), hooks it,
and stores per (caller, node ctx, pin hash) the list of (epoch ms, value hex) changes."""
import frida, json, sys, time
pid, secs, out = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var setFn = null, getFn = null, hooked = false;
var last = {}, hist = {};
function hx(p, n) { var b = new Uint8Array(p.readByteArray(n)); var s = ''; for (var i = 0; i < n; i++) s += ('0' + b[i].toString(16)).slice(-2); return s; }
var w = Interceptor.attach(base.add(0x778840), { onEnter: function (a) {
  if (hooked) return; hooked = true;
  setFn = a[2]; getFn = a[3];
  send({setFn: setFn.toString(), getFn: getFn.toString(),
        mod: (Process.findModuleByAddress(setFn) || {name: '?'}).name});
  Interceptor.attach(setFn, { onEnter: function (b) {
    var n = b[2].toInt32(); if (n <= 0 || n > 16) n = 4;
    var k; try { k = '0x' + this.returnAddress.sub(base).toString(16) + ' ' + b[0] + ' ' + b[1]; } catch (e) { return; }
    var v; try { v = hx(b[3], n); } catch (e) { return; }
    if (last[k] !== v) { last[k] = v; var h = hist[k] || (hist[k] = []); if (h.length < 40) h.push([Date.now(), v]); }
  }});
}});
rpc.exports = { dump: function () { return hist; } };
"""
s = frida.attach(pid)
sc = s.create_script(js)
sc.on("message", lambda m, d: print(m.get("payload", m), flush=True))
sc.load()
time.sleep(secs)
h = sc.exports_sync.dump()
json.dump(h, open(out, "w"))
print("pins recorded:", len(h), flush=True)
s.detach()
