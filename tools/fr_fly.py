"""Greedy fly toward a world target by writing the player-nav record position (collision still
applies, so blocked hops just stop at the obstacle).
python -I fr_fly.py <pid> <rec-hex> tx ty tz [steps]"""
import frida, math, struct, sys, time
pid, rec = int(sys.argv[1]), int(sys.argv[2], 16)
tgt = [float(v) for v in sys.argv[3:6]]
steps = int(sys.argv[6]) if len(sys.argv) > 6 else 40
addr = hex(rec + 0x420)
s = frida.attach(pid)
sc = s.create_script("rpc.exports={r(a,n){return ptr(a).readByteArray(n);},w(a,b){ptr(a).writeByteArray(b);}};")
sc.load()
api = sc.exports_sync


def get():
    return list(struct.unpack("<3f", api.r(addr, 12)))


def put(p):
    api.w(addr, list(struct.pack("<3f", *p)))


def dist(a, b):
    return math.sqrt(sum((x - y) ** 2 for x, y in zip(a, b)))


def tryhop(p, d):
    put([p[i] + d[i] for i in range(3)])
    time.sleep(0.18)
    return get()


H = 0.6
dirs = [(0, 0, 1), (0, 0, -1), (1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0),
        (1, 0, 1), (-1, 0, 1), (0, 1, 1), (0, -1, 1), (1, 1, 0), (-1, 1, 0), (1, -1, 0), (-1, -1, 0)]
cur = get()
visited = []
for step in range(steps):
    if dist(cur, tgt) < 0.4:
        break
    to = [tgt[i] - cur[i] for i in range(3)]
    L = max(dist(cur, tgt), 1e-6)
    cands = [tuple(t / L * min(H, L) for t in to)] + [tuple(c * H for c in d) for d in dirs]
    best, bestScore = None, None
    for d in cands:
        p = tryhop(cur, d)
        moved = dist(p, cur)
        # prefer getting closer, penalise revisiting
        score = dist(p, tgt) + sum(0.5 for v in visited if dist(v, p) < 0.25) - (0.05 if moved > 0.2 else -1)
        if bestScore is None or score < bestScore:
            best, bestScore = p, score
        put(cur)
        time.sleep(0.12)
        cur = get()
    put(best)
    time.sleep(0.2)
    cur = get()
    visited.append(cur)
    print("step %2d  pos (%.2f %.2f %.2f)  dist %.2f" % (step, cur[0], cur[1], cur[2], dist(cur, tgt)), flush=True)
s.detach()
