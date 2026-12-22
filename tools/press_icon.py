"""Touch a world point with the host's pointing fingertip and watch the door move.
python -I press_icon.py <pid> <camnode-hex> <game-log> wx wy wz [door-idx]"""
import frida, math, socket, struct, sys, time
pid, node, LG = int(sys.argv[1]), int(sys.argv[2], 16), sys.argv[3]
W_icon = [float(v) for v in sys.argv[4:7]]
door = int(sys.argv[7]) if len(sys.argv) > 7 else 1649
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
def send(c, w=0.1):
    u.sendto(c.encode(), ("127.0.0.1", int(__import__("os").environ.get("HMD_PORT", "47800")))); time.sleep(w)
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
q = lambda a: struct.unpack("<Q", api.r(hex(a), 8))[0]
owner = q(node + 0x70); Larr = q(owner + 0x28); Warr = q(owner + 0x48)
def door_state():
    return struct.unpack("<7f", api.r(hex(Larr + door * 0x30), 28))
d0 = door_state()
print("door", door, "local", ["%.3f" % v for v in d0], flush=True)
# stand so the icon is ~0.45 m in front of the head, a bit below eye level
home = [W_icon[0] + 0.19, W_icon[1] + 0.10 - 1.65, W_icon[2] - 0.46]
send("head 0 1.65 0 -20 -10", 0.3)
send("point r 1", 0.2)
hit = None
for jx, jy in ((0, 0), (0.03, 0), (-0.03, 0), (0, 0.03), (0, -0.03), (0.05, 0.05), (-0.05, -0.05)):
    for tip in (0.0, 0.04, 0.08, 0.12, 0.16, 0.20):
        send("nohand r", 0.05)
        put(home); time.sleep(0.25)
        room = get()
        t = [W_icon[0] + jx - room[0], W_icon[1] + jy - room[1], W_icon[2] - room[2]]   # engine offset
        p = [-t[0], t[1], -t[2]]                                                       # tracking
        hd = [p[0], p[1] - 1.65, p[2]]
        L = math.sqrt(sum(v * v for v in hd)); dirv = [v / L for v in hd]
        hp = [p[i] - dirv[i] * (0.12 - tip) for i in range(3)]
        yaw = math.degrees(math.atan2(-dirv[0], -dirv[2])); pitch = math.degrees(math.asin(dirv[1]))
        send(f"hand r {hp[0]:.3f} {hp[1]:.3f} {hp[2]:.3f} {yaw:.1f} {pitch:.1f}", 2.2)
        moved = sum(abs(a - b) for a, b in zip(door_state(), d0)) > 1e-3
        if new_lines() or moved:
            hit = (jx, jy, tip, "door moved" if moved else "dialogue"); break
    if hit: break
print("result", hit, flush=True)
if hit:
    for _ in range(8):
        time.sleep(1); print("door", ["%.3f" % v for v in door_state()], flush=True); new_lines()
s.detach()
