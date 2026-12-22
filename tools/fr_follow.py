"""Follow the guide robot through the tutorial by teleporting behind it.
python -I fr_follow.py <pid> <camnode-hex> [seconds] [robot-idx]
Finds the player-nav record (hook at RVA 0x50d580), then every step flies (collision-aware,
greedy hops) to ~1.2 m from the robot, printing the robot position and new game dialogue."""
import frida, glob, math, os, struct, sys, time
pid, node = int(sys.argv[1]), int(sys.argv[2], 16)
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 300
robot = int(sys.argv[4]) if len(sys.argv) > 4 else 1589
GAME = r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"

s = frida.attach(pid)
js = r"""
var base = Process.getModuleByName('loneecho.exe').base;
var rec = null;
var h = Interceptor.attach(base.add(0x50d580), { onEnter: function (a) {
  if (rec) return;
  var cs = this.context.rcx, ent = this.context.rdx;
  var i = cs.add(0xb8).readPointer().add(ent.add(0x58).readU16() * 4).readU16();
  rec = cs.add(0xe8).readPointer().add(i * 0x988);
}});
rpc.exports = {
  rec: function () { return rec ? rec.toString() : null; },
  unhook: function () { h.detach(); },
  r: function (a, n) { return ptr(a).readByteArray(n); },
  w: function (a, b) { ptr(a).writeByteArray(b); }
};
"""
sc = s.create_script(js)
sc.load()
api = sc.exports_sync
t0 = time.time()
rec = None
while not rec and time.time() - t0 < 5:
    rec = api.rec()
    time.sleep(0.05)
api.unhook()
if not rec:
    sys.exit("nav record not found")
pos_addr = hex(int(rec, 16) + 0x420)
q = lambda a: struct.unpack("<Q", api.r(hex(a), 8))[0]
owner = q(node + 0x70)
W = q(owner + 0x48)
print("nav rec", rec, "world array", hex(W), flush=True)


def get():
    return list(struct.unpack("<3f", api.r(pos_addr, 12)))


def put(p):
    api.w(pos_addr, list(struct.pack("<3f", *p)))


def world(i):
    return list(struct.unpack("<3f", api.r(hex(W + i * 0x30 + 36), 12)))


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


# room position = player feet-ish; head is ~1.65 above in tracking space. Aim the head near the robot.
HEAD = 1.65
dirs = [(0, 0, 1), (0, 0, -1), (1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0)]


def hop_towards(tgt, maxsteps=12):
    cur = get()
    for _ in range(maxsteps):
        L = dist(cur, tgt)
        if L < 0.3:
            return cur
        to = [(tgt[i] - cur[i]) / L * min(0.6, L) for i in range(3)]
        best, bs = None, None
        for d in [tuple(to)] + [tuple(c * 0.6 for c in dd) for dd in dirs]:
            put([cur[i] + d[i] for i in range(3)])
            time.sleep(0.15)
            p = get()
            sc_ = dist(p, tgt)
            if bs is None or sc_ < bs:
                best, bs = p, sc_
            put(cur)
            time.sleep(0.08)
            cur = get()
        put(best)
        time.sleep(0.15)
        cur = get()
    return cur


def latest_log():
    logs = sorted(glob.glob(os.path.join(GAME, r"_local\r14logs\*.log")), key=os.path.getmtime)
    return logs[-1]


logf = latest_log()
seen = len(open(logf, errors="replace").read().splitlines())
while time.time() - t0 < secs:
    r = world(robot)
    me = get()
    head = [me[0], me[1] + HEAD, me[2]]
    d = dist(head, r)
    if d > 1.6:
        # stand off 1.2 m from the robot, on our side
        k = 1.2 / d
        tgt_head = [r[i] + (head[i] - r[i]) * k for i in range(3)]
        hop_towards([tgt_head[0], tgt_head[1] - HEAD, tgt_head[2]])
        me = get()
    lines = open(logf, errors="replace").read().splitlines()
    for ln in lines[seen:]:
        if "DIALOGUE]" in ln and "REQUEST" not in ln or "LEVELLOAD" in ln:
            print("   log:", ln[ln.find("]: ") + 3:][:140], flush=True)
    seen = len(lines)
    print("t=%5.1f robot (%.2f %.2f %.2f)  me (%.2f %.2f %.2f)  d=%.2f" % (
        time.time() - t0, *r, *me, d), flush=True)
    time.sleep(1.0)
s.detach()
