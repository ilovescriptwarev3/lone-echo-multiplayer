"""Find the player-nav record that feeds the camera node.  python -I fr_nav.py <pid>
Hooks the nav update at RVA 0x50d580 (rcx = component system, rdx = entity) once and dumps
the per-entity record (stride 0x988): +0x470 quaternion, +0x480 position, +0x410 offset."""
import frida, struct, sys, time
pid = int(sys.argv[1])
s = frida.attach(pid)
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var done = false;
var h = Interceptor.attach(base.add(0x50d580), { onEnter: function (a) {
  if (done) return; done = true;
  var cs = this.context.rcx, ent = this.context.rdx;
  var slot = ent.add(0x58).readU16();
  var map = cs.add(0xb8).readPointer();
  var i = map.add(slot * 4).readU16();
  var rec = cs.add(0xe8).readPointer().add(i * 0x988);
  send({cs: cs.toString(), ent: ent.toString(), slot: slot, i: i, rec: rec.toString(),
        csvt: cs.readPointer().sub(base).toString(), entvt: ent.readPointer().sub(base).toString()},
       rec.readByteArray(0x988));
}});
rpc.exports = { stop: function () { h.detach(); } };
"""
out = {}
def on(m, data):
    if m["type"] == "send":
        out["info"] = m["payload"]; out["data"] = data
    else:
        print(m)
sc = s.create_script(js); sc.on("message", on); sc.load()
t0 = time.time()
while "info" not in out and time.time() - t0 < 5:
    time.sleep(0.05)
sc.exports_sync.stop(); s.detach()
print(out.get("info"))
d = out.get("data")
if d:
    f = struct.unpack("<%df" % (len(d) // 4), d)
    for off in range(0, len(d), 16):
        v = f[off // 4: off // 4 + 4]
        if any(abs(x) > 1e-6 and abs(x) < 1e5 for x in v):
            print("+%03x  %s" % (off, "  ".join("%10.4f" % x for x in v)))
