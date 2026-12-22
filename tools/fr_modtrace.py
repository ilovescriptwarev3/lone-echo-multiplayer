"""Count calls to every function of a module (from a list of RVAs), record per-second counts.
python -I fr_modtrace.py <pid> <seconds> <module> <rva-list-file> <out.json>
Also keeps, for each function, the first call's args and exe-relative backtrace."""
import frida, json, sys, time
pid, secs, mod, lst, out = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5]
rvas = [int(x, 16) for x in open(lst).read().split()]
js = r"""
var m = Process.getModuleByName(MOD); var exe = Process.getModuleByName('loneecho.exe').base;
var counts = {}, first = {};
RVAS.forEach(function (r) {
  try { Interceptor.attach(m.base.add(r), { onEnter: function (a) {
    counts[r] = (counts[r] || 0) + 1;
    if (!first[r]) {
      first[r] = {t: Date.now(), args: [a[0].toString(), a[1].toString(), a[2].toString(), a[3].toString()],
        bt: Thread.backtrace(this.context, Backtracer.ACCURATE).slice(0, 8).map(function (p) {
          var mm = Process.findModuleByAddress(p); return mm ? mm.name.substring(0, 8) + '+0x' + p.sub(mm.base).toString(16) : p.toString(); })};
    }
  }}); } catch (e) {}
});
rpc.exports = { take: function () { var c = counts; counts = {}; return c; }, first: function () { return first; } };
""".replace("MOD", repr(mod)).replace("RVAS", str(rvas))
s = frida.attach(pid)
sc = s.create_script(js)
sc.load()
series = []
t0 = time.time()
while time.time() - t0 < secs:
    time.sleep(0.5)
    series.append([int(time.time() * 1000), sc.exports_sync.take()])
json.dump({"series": series, "first": sc.exports_sync.first()}, open(out, "w"))
print("done", len(series), flush=True)
s.detach()
