"""Drive the host through module M-205 up to opening the first door.
python -I door_host.py <pid> <game-log> [port]
Thrusters (Y then B), pull the pod release handle, teleport (collision-aware) next to the
door's holo-icon, then touch it with a pointing left index finger until the script reacts."""
import frida, math, socket, struct, sys, time
pid, LG = int(sys.argv[1]), sys.argv[2]
port = int(sys.argv[3]) if len(sys.argv) > 3 else 47800
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
SKIP = ("REQUEST", "Abort", "Finish", "touch and hold the holo-icon", "press the holo-button",
        "engage your", "Please reach up")


def send(c, w=0.1):
    u.sendto(c.encode(), ("127.0.0.1", port))
    time.sleep(w)


n0 = len(open(LG, errors="replace").read().splitlines())


def new_lines():
    global n0
    lines = open(LG, errors="replace").read().splitlines()
    out = [l[26:] for l in lines[n0:] if ("DIALOGUE]" in l or "LEVELLOAD" in l or "SAVING" in l)
           and not any(s in l for s in SKIP)]
    n0 = len(lines)
    for l in out:
        print("   game:", l[:150], flush=True)
    return out


def wait_for(text, secs):
    t0 = time.time()
    while time.time() - t0 < secs:
        if any(text in l for l in new_lines()):
            return True
        time.sleep(0.3)
    return False


print("thrusters", flush=True)
wait_for("Activate left thruster", 20)
send("reach l 1", 0.3); send("btn 200", 2); send("reset", 1)
wait_for("Activate right thruster", 10)
send("reach r 1", 0.3); send("btn 2", 2); send("reset", 1)
wait_for("reach the door ahead", 15)

print("release pod", flush=True)
send("head 0 1.65 0 0 40")
send("hand r 0.09 1.86 -0.26 22 62", 0.8)
send("grip r 1", 0.6)
y = 1.86
while y > 1.2:
    send(f"hand r 0.09 {y:.2f} -0.26 22 62", 0.04)
    y -= 0.02
send("grip r 0", 1.0); send("nohand r"); send("head 0 1.65 0 0 0", 4.0)
new_lines()

s = frida.attach(pid)
sc = s.create_script(r"""
var base = Process.getModuleByName('loneecho.exe').base;
var rec = null;
var h = Interceptor.attach(base.add(0x50d580), { onEnter: function (a) {
  if (rec) return;
  var cs = this.context.rcx, ent = this.context.rdx;
  var i = cs.add(0xb8).readPointer().add(ent.add(0x58).readU16() * 4).readU16();
  rec = cs.add(0xe8).readPointer().add(i * 0x988);
}});
rpc.exports = { rec: function () { return rec ? rec.toString() : null; }, unhook: function () { h.detach(); },
  r: function (a, n) { return ptr(a).readByteArray(n); }, w: function (a, b) { ptr(a).writeByteArray(b); } };
""")
sc.load()
api = sc.exports_sync
t0 = time.time()
rec = None
while not rec and time.time() - t0 < 5:
    rec = api.rec(); time.sleep(0.05)
api.unhook()
addr = hex(int(rec, 16) + 0x420)
get = lambda: list(struct.unpack("<3f", api.r(addr, 12)))
put = lambda p: api.w(addr, list(struct.pack("<3f", *p)))
dist = lambda a, b: math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def fly(tgt, steps=20):
    cur = get()
    dirs = [(0, 0, 1), (0, 0, -1), (1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0)]
    for _ in range(steps):
        L = dist(cur, tgt)
        if L < 0.15:
            break
        to = [(tgt[i] - cur[i]) / L * min(0.6, L) for i in range(3)]
        best, bs = None, None
        for d in [tuple(to)] + [tuple(c * 0.6 for c in dd) for dd in dirs]:
            put([cur[i] + d[i] for i in range(3)]); time.sleep(0.15)
            p = get()
            if bs is None or dist(p, tgt) < bs:
                best, bs = p, dist(p, tgt)
            put(cur); time.sleep(0.08); cur = get()
        put(best); time.sleep(0.15); cur = get()
    return cur


start = get()
print("fly to the holo-icon from", ["%.2f" % v for v in start], flush=True)
p = fly([0.0, start[1], 5.76])
print("at", ["%.2f" % v for v in p], flush=True)
s.detach()

if "--nopress" in sys.argv:
    print("ready at the door, not pressing", flush=True)
    sys.exit(0)
print("touch the holo-icon with a pointing left finger", flush=True)
send("head 0 1.65 0 85 0", 0.5)
send("point l 1", 0.3)
hit = None
for yaw in (88, 84, 92, 80, 96):
    for d in (0.9, 1.1, 1.3, 1.5, 1.7):
        for dy in (0.0, -0.12, 0.12):
            a = math.radians(yaw)
            send(f"hand l {-math.sin(a) * d:.2f} {1.65 + dy:.2f} {-math.cos(a) * d:.2f} {yaw} 0", 2.0)
            if new_lines():
                hit = (yaw, d, dy)
                break
        if hit:
            break
    if hit:
        break
print("holo-icon reacted at", hit, flush=True)
time.sleep(3)
new_lines()
send("point l 0"); send("nohand l"); send("head 0 1.65 0 0 0")
