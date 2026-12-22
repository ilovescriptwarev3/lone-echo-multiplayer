"""Log script events delivered by the engine (0x387aa0 / message callback 0xa81420).
python -I fr_events.py <pid> <seconds>"""
import frida, sys, time
pid, secs = int(sys.argv[1]), float(sys.argv[2])
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
function name(p) { var m = Process.findModuleByAddress(p); return m ? m.name.substring(0, 16) + '+0x' + p.sub(m.base).toString(16) : p.toString(); }
function hexd(p, n) { try { var b = new Uint8Array(p.readByteArray(n)); var s = ''; for (var i = 0; i < n; i++) s += ('0' + b[i].toString(16)).slice(-2) + (i % 8 == 7 ? ' ' : ''); return s; } catch (e) { return '?'; } }
function q(p, o) { try { return p.add(o).readU64().toString(16); } catch (e) { return '?'; } }
Interceptor.attach(base.add(0xa81420), { onEnter: function (a) {
  var ctx = a[0].readPointer(), msg = a[1];
  var tbl = ctx.add(8).readPointer(); var h = null; try { h = tbl.add(0x148).readPointer(); } catch (e) {}
  send({t: Date.now(), ctx: ctx.toString(), tbl: tbl.toString(), handler: h ? name(h) : '?',
        m: [q(msg, 0), q(msg, 8), q(msg, 0x10), (msg.add(0x18).readU16()).toString(16), q(msg, 0x20), q(msg, 0x28), q(msg, 0x30)],
        x18: q(ctx, 0x18), raw: hexd(msg, 0x48), rcv: hexd(ctx, 0x40), tblmod: name(tbl)});
}});
"""
s = frida.attach(pid)
sc = s.create_script(js)
def on(m, d):
    if m["type"] == "send":
        p = m["payload"]
        print("%d handler %s tbl %s (%s) ctx %s\n   msg %s\n   raw %s\n   rcv %s" % (p["t"], p["handler"], p["tbl"], p["tblmod"], p["ctx"], " ".join(p["m"]), p["raw"], p["rcv"]), flush=True)
    else:
        print(m, flush=True)
sc.on("message", on)
sc.load()
time.sleep(secs)
s.detach()
