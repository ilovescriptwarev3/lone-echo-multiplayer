"""How does the engine write its r14 log?  python -I fr_logwrite.py <pid> [seconds]
Hooks KERNELBASE WriteFile/WriteFileEx and prints caller module + first bytes of writes."""
import frida, sys, time
pid = int(sys.argv[1])
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 90
js = r"""
function hook(mod, name) {
  var mm = Process.findModuleByName(mod); var f = mm ? mm.findExportByName(name) : null;
  if (!f) return;
  Interceptor.attach(f, { onEnter: function (a) {
    var n = a[2].toInt32();
    if (n <= 0 || n > 65536) return;
    var s = '';
    try { s = a[1].readUtf8String(Math.min(n, 160)); } catch (e) { try { s = a[1].readUtf16String(Math.min(n/2, 80)); } catch (e2) {} }
    if (s.indexOf('DIALOGUE') < 0 && s.indexOf('LEVEL') < 0 && s.indexOf('evel') < 0) return;
    var m = Process.findModuleByAddress(this.returnAddress);
    send({fn: mod + '!' + name, n: n, caller: m ? m.name + '+' + this.returnAddress.sub(m.base) : this.returnAddress.toString(), s: s.substring(0, 120)});
  }});
}
hook('KERNELBASE.dll', 'WriteFile'); hook('kernel32.dll', 'WriteFile'); hook('ntdll.dll', 'NtWriteFile');
"""
s = frida.attach(pid)
sc = s.create_script(js)
sc.on("message", lambda m, d: print(m.get("payload", m), flush=True))
sc.load()
time.sleep(secs)
s.detach()

