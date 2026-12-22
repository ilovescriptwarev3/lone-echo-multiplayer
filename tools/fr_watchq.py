"""Who posts script messages? Hardware write-watchpoint on the queue counter (+0x258) of the
script bus that carries a given receiver script.  python -I fr_watchq.py <pid> <receiver-hash> <seconds>"""
import frida, sys, time
pid, rcv, secs = int(sys.argv[1]), sys.argv[2].lower(), float(sys.argv[3])
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
function scanBuses() {
  var v = base.add(0xb8f870), pat = [], out = [];
  for (var i = 0; i < 8; i++) { pat.push(('0' + v.and(0xff).toInt32().toString(16)).slice(-2)); v = v.shr(8); }
  var want = base.add(0x9f940);
  Process.enumerateRanges({protection: 'rw-', coalesce: false}).forEach(function (r) {
    for (var off = 0; off < r.size; off += 0x8000000) {
      try { Memory.scanSync(r.base.add(off), Math.min(0x8000000, r.size - off), pat.join(' ')).forEach(function (m) {
        try { if (m.address.add(0x170).readPointer().equals(want)) out.push(m.address); } catch (e) {} }); } catch (e) {}
    }
  });
  return out;
}
function has(bus, h) {
  var heads = bus.add(0x180).readPointer(), nodes = bus.add(0x1c0).readPointer(), nch = bus.add(0x188).readU64().toNumber() / 16;
  for (var ch = 0; ch < nch; ch++) {
    var idx = heads.add(8 + ch * 16).readS64(), n = 0;
    while (idx >= 0 && n++ < 64) { var node = nodes.add(idx * 32);
      try { if (node.add(8).readPointer().add(0x18).readU64().toString(16) === h) return true; } catch (e) {}
      idx = node.add(0x18).readS64(); }
  }
  return false;
}
var hits = [], seen = {}, threads = [];
Process.setExceptionHandler(function (d) {
  var pc = d.address.sub(base);
  var k = pc.toString();
  if (!seen[k] && hits.length < 30) {
    seen[k] = 1;
    var bt = []; try { bt = Thread.backtrace(d.context, Backtracer.ACCURATE).slice(0, 10).map(function (a) {
      var m = Process.findModuleByAddress(a); return m ? m.name.substring(0, 16) + '+0x' + a.sub(m.base).toString(16) : a.toString(); }); } catch (e) {}
    hits.push({pc: '0x' + pc.toString(16), bt: bt});
  }
  return true;
});
rpc.exports = {
  arm: function (h) {
    var bus = null; scanBuses().forEach(function (b) { if (!bus && has(b, h)) bus = b; });
    if (!bus) return 'no bus';
    Process.enumerateThreads().forEach(function (t) { try { t.setHardwareWatchpoint(0, bus.add(0x258), 8, 'w'); threads.push(t); } catch (e) {} });
    return 'armed on ' + bus + ' threads ' + threads.length;
  },
  disarm: function () { threads.forEach(function (t) { try { t.unsetHardwareWatchpoint(0); } catch (e) {} }); return hits; }
};
"""
s = frida.attach(pid)
sc = s.create_script(js)
sc.load()
print(sc.exports_sync.arm(rcv), flush=True)
time.sleep(secs)
for h in sc.exports_sync.disarm():
    print(h["pc"], " < ".join(h["bt"]), flush=True)
s.detach()
