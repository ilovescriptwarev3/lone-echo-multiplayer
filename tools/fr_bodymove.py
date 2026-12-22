"""Which head-linked triples also move when the body moves?

python -I fr_bodymove.py <pid>
Reads the addresses saved by fr_worldhead.py, pins head and hands, reads them,
pulls the body along a rail with the left hand, reads again, prints triples
that changed although the head did not move.
"""
import json
import socket
import struct
import sys
import time

import frida

pid = int(sys.argv[1])
hits = json.load(open("worldhead_hits.json"))
s = frida.attach(pid)
sc = s.create_script("rpc.exports={read(as){return as.map(a=>{try{return Array.from(new Float32Array(ptr(a).readByteArray(12)));}catch(e){return null;}});}};")
sc.load()
api = sc.exports_sync
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)


def send(c, w=0.05):
    u.sendto(c.encode(), ("127.0.0.1", 47800))
    time.sleep(w)


addrs = [h[0] for h in hits]
send("head 0 1.65 0 0 0")
send("hand r 0.2 1.2 -0.3 0 -20", 0.5)
A = api.read(addrs)
# pull: left hand grabs whatever is to the left and pulls back
send("head 0 1.65 0 30 0")
send("hand l -0.45 1.5 -0.35 40 0", 0.8)
send("grip l 1", 0.5)
z = -0.35
while z < 0.30:
    send(f"hand l -0.45 1.5 {z:.2f} 40 0", 0.03)
    z += 0.03
send("grip l 0", 0.2)
send("hand l -0.2 1.2 -0.3 0 -20")
send("head 0 1.65 0 0 0", 2.0)
B = api.read(addrs)
moved = []
for a, x, y in zip(addrs, A, B):
    if x and y and None not in x and None not in y:
        d = [y[i] - x[i] for i in range(3)]
        dist = sum(v * v for v in d) ** 0.5
        if 0.1 < dist < 20:
            moved.append((dist, a, x, y))
moved.sort(reverse=True)
print(f"{len(moved)} of {len(addrs)} moved with the body")
for dist, a, x, y in moved[:60]:
    print(f"  {a}: ({x[0]:8.3f} {x[1]:8.3f} {x[2]:8.3f}) -> ({y[0]:8.3f} {y[1]:8.3f} {y[2]:8.3f})  |d|={dist:.2f}")
send("nohand l")
send("nohand r")
s.detach()
