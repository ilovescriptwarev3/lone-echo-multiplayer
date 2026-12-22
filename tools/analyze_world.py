import json, sys
hits = {h[0]: h for h in json.load(open("worldhead_hits.json"))}
moved = {}
for line in open(sys.argv[1]):
    line = line.strip()
    if line.startswith("0x") and "->" in line:
        a = line.split(":")[0]
        nums = line.split("(")[1].split(")")[0].split() + line.split("(")[2].split(")")[0].split()
        x = list(map(float, nums[:3])); y = list(map(float, nums[3:6]))
        moved[a] = (x, y)
res = []
for a, (x, y) in moved.items():
    if a not in hits: continue
    _, ax, ay, az, dx, dy, dz = hits[a]
    h = [dx / 0.4, dy / 0.4, dz / 0.4]
    b = [y[i] - x[i] for i in range(3)]
    bl = sum(v * v for v in b) ** 0.5
    if bl < 0.3: continue
    b = [v / bl for v in b]
    cross = [h[1] * b[2] - h[2] * b[1], h[2] * b[0] - h[0] * b[2], h[0] * b[1] - h[1] * b[0]]
    dot = sum(h[i] * b[i] for i in range(3))
    res.append((abs(dot), a, x, y, [round(v, 2) for v in h], [round(v, 2) for v in b], [round(v, 2) for v in cross], round(bl, 2)))
res.sort()
for r in res[:40]:
    print(r)
