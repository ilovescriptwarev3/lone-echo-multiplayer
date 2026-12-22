"""Fingertip along the line of sight to the console holo-icon, resetting Jack's position
before each try (a hand pushed into the console shoves the body away).
python -I press_console2.py <pid> <game-log>"""
import frida, math, socket, struct, sys, time
pid, LG = int(sys.argv[1]), sys.argv[2]
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
def send(c, w=0.1):
    u.sendto(c.encode(), ("127.0.0.1", 47800)); time.sleep(w)
SKIP = ("REQUEST", "Abort", "Finish", "touch and hold the holo-icon", "press the holo-button")
n0 = len(open(LG, errors="replace").read().splitlines())
def new_lines():
    global n0
    lines = open(LG, errors="replace").read().splitlines()
    out = [l[26:] for l in lines[n0:] if ("DIALOGUE]" in l or "LEVELLOAD" in l or "SAVING" in l) and not any(s in l for s in SKIP)]
    n0 = len(lines)
    for l in out: print("   game:", l[:150], flush=True)
    return out
s = frida.attach(pid)
sc = s.create_script(r"""
var base = Process.getModuleByName('loneecho.exe').base; var rec = null;
var h = Interceptor.attach(base.add(0x50d580), { onEnter: function (a) { if (rec) return;
  var cs = this.context.rcx, ent = this.context.rdx;
  var i = cs.add(0xb8).readPointer().add(ent.add(0x58).readU16() * 4).readU16();
  rec = cs.add(0xe8).readPointer().add(i * 0x988); }});
rpc.exports = { rec: function () { return rec ? rec.toString() : null; }, unhook: function () { h.detach(); },
  r: function (a, n) { return ptr(a).readByteArray(n); }, w: function (a, b) { ptr(a).writeByteArray(b); } };""")
sc.load(); api = sc.exports_sync
t0 = time.time(); rec = None
while not rec and time.time() - t0 < 5: rec = api.rec(); time.sleep(0.05)
api.unhook()
addr = hex(int(rec, 16) + 0x420)
get = lambda: list(struct.unpack("<3f", api.r(addr, 12)))
put = lambda p: api.w(addr, list(struct.pack("<3f", *p)))
home = [-0.2, get()[1], 6.2]
send("head 0 1.65 0 -45 0", 0.3)
send("point r 1", 0.2)
hit = None
for ang_off, el in ((0, 0.052), (3, 0.052), (-3, 0.052), (0, 0.12), (0, -0.02), (6, 0.08), (-6, 0.08)):
    tx = math.tan(math.radians(24.3 + ang_off))
    v = [tx, el, -1.0]
    c, sn = math.cos(math.radians(-45)), math.sin(math.radians(-45))
    w = [v[0] * c + v[2] * sn, v[1], -v[0] * sn + v[2] * c]
    L = math.sqrt(sum(x * x for x in w)); w = [x / L for x in w]
    yaw = math.degrees(math.atan2(-w[0], -w[2])); pitch = math.degrees(math.asin(w[1]))
    for d in (0.25, 0.32, 0.39, 0.46, 0.53, 0.60, 0.67):
        send("nohand r", 0.05)
        put(home); time.sleep(0.25)
        send(f"hand r {w[0] * d:.3f} {1.65 + w[1] * d:.3f} {w[2] * d:.3f} {yaw:.1f} {pitch:.1f}", 1.8)
        if new_lines():
            hit = (ang_off, el, d); break
    if hit: break
print("console reacted at", hit, flush=True)
if hit:
    send("snap " + __import__("os").path.abspath("press_hit.bmp"), 0.5)
    time.sleep(6); new_lines()
s.detach()
