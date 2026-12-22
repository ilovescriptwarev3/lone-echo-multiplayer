"""Count calls to a set of functions, per second.  python -I fr_trace.py <pid> <seconds> rva [rva ...]
Prints, every second, the functions whose call count changed versus their running average, and on
the first call of a 'quiet' function its arguments (rcx rdx r8 r9) and a short backtrace."""
import frida, sys, time
pid, secs = int(sys.argv[1]), float(sys.argv[2])
rvas = [int(a, 16) for a in sys.argv[3:]]
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var counts = {}; var first = {};
function mk(r) {
  counts[r] = 0;
  Interceptor.attach(base.add(r), { onEnter: function (a) {
    counts[r]++;
    if (first[r] === undefined || first[r] === null) {
      var bt = Thread.backtrace(this.context, Backtracer.FUZZY).slice(0, 6).map(function (p) {
        var m = Process.findModuleByAddress(p); return m && m.name === 'loneecho.exe' ? '0x' + p.sub(base).toString(16) : p.toString(); });
      first[r] = {rcx: this.context.rcx.toString(), rdx: this.context.rdx.toString(), r8: this.context.r8.toString(), r9: this.context.r9.toString(), bt: bt};
    }
  }});
}
rpc.exports = {
  init: function (list) { list.forEach(function (r) { try { mk(r); } catch (e) { send('fail ' + r.toString(16) + ' ' + e); } }); },
  take: function () { var c = counts, f = first; counts = {}; first = {}; for (var k in c) counts[k] = 0; return [c, f]; }
};
"""
s = frida.attach(pid)
sc = s.create_script(js)
sc.on("message", lambda m, d: print(m, flush=True))
sc.load()
api = sc.exports_sync
api.init(rvas)
hist = {}
t0 = time.time()
sec = 0
while time.time() - t0 < secs:
    time.sleep(1.0)
    sec += 1
    c, f = api.take()
    for k, v in c.items():
        r = int(k)
        h = hist.setdefault(r, [])
        avg = sum(h[-10:]) / max(1, len(h[-10:]))
        if sec > 3 and v != 0 and (avg == 0 or v > 3 * avg + 2):
            print("t=%3d  %x  calls %d (avg %.1f)  first: %s" % (sec, r, v, avg, f.get(k)), flush=True)
        h.append(v)
print("quiet functions never called:", " ".join("%x" % r for r in rvas if sum(hist.get(r, [0])) == 0))
print("busy:", " ".join("%x:%d" % (r, sum(hist[r])) for r in rvas if sum(hist.get(r, [0])) > 0))
s.detach()
