"""Press the M-205 door console holo-button with the host's pointing right finger.
python -I press_console.py <pid> <game-log>"""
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
cur = get()
for z in (6.0, 6.2):
    put([-0.2, cur[1], z]); time.sleep(0.3)
print("at", ["%.2f" % v for v in get()], flush=True)
s.detach()
send("head 0 1.65 0 -45 0", 0.5)
send("point r 1", 0.3)
hit = None
for yaw in (-45, -38, -52, -30, -60):
    for d in (0.4, 0.55, 0.7, 0.85, 1.0, 1.2):
        for dy in (0.0, -0.1, 0.1, -0.2):
            a = math.radians(yaw)
            send(f"hand r {-math.sin(a) * d:.2f} {1.65 + dy:.2f} {-math.cos(a) * d:.2f} {yaw} 0", 1.6)
            if new_lines(): hit = (yaw, d, dy); break
        if hit: break
    if hit: break
print("console reacted at", hit, flush=True)
if hit:
    time.sleep(6); new_lines()
