"""Print the call stack whenever the game writes a log line containing a substring.
python -I fr_logstack.py <pid> <seconds> <substring> [maxhits]"""
import frida, sys, time
pid, secs, sub = int(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
maxhits = int(sys.argv[4]) if len(sys.argv) > 4 else 4
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var hits = 0;
var f = Process.getModuleByName('kernel32.dll').findExportByName('WriteFile');
Interceptor.attach(f, { onEnter: function (a) {
  if (hits >= MAXHITS) return;
  var n = a[2].toInt32(); if (n <= 0 || n > 4096) return;
  var s; try { s = a[1].readUtf8String(n); } catch (e) { return; }
  if (s.indexOf(SUB) < 0) return;
  hits++;
  var bt = Thread.backtrace(this.context, Backtracer.ACCURATE).map(function (p) {
    var m = Process.findModuleByAddress(p);
    return m ? (m.name === 'loneecho.exe' ? 'exe+0x' + p.sub(base).toString(16) : m.name + '+0x' + p.sub(m.base).toString(16)) : p.toString(); });
  send({line: s.substring(0, 140), stack: bt});
}});
""".replace("MAXHITS", str(maxhits)).replace("SUB", repr(sub))
s = frida.attach(pid)
sc = s.create_script(js)
def on(m, d):
    if m["type"] == "send":
        print(m["payload"]["line"].strip(), flush=True)
        for x in m["payload"]["stack"]:
            print("    ", x, flush=True)
    else:
        print(m, flush=True)
sc.on("message", on)
sc.load()
time.sleep(secs)
s.detach()
