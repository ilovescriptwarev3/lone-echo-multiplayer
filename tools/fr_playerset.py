"""Which transform entries belong to the local player?  python -I fr_playerset.py <pid> <arr-hex> <hmd-port>"""
import frida, socket, struct, sys, time
pid, arr, port = int(sys.argv[1]), int(sys.argv[2], 16), int(sys.argv[3])
N = 60000
s = frida.attach(pid)
sc = s.create_script("rpc.exports={read(a,n){return ptr(a).readByteArray(n);}};"); sc.load(); api = sc.exports_sync
u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
def send(c, w=0.4): u.sendto(c.encode(), ("127.0.0.1", port)); time.sleep(w)
def snap():
    b = api.read(hex(arr), N * 0x30)
    return [b[i * 0x30:i * 0x30 + 0x1c] for i in range(N)]
def changed(a, b): return {i for i in range(N) if a[i] != b[i]}
send("head 0 1.65 0 0 0"); send("hand l -0.2 1.3 -0.3 0 -20"); send("hand r 0.2 1.3 -0.3 0 -20", 0.8)
S0 = snap(); time.sleep(0.6); S1 = snap()
natural = changed(S0, S1)
moves = ["head 0.2 1.8 -0.1 30 10", "hand l -0.4 1.6 -0.5 20 20", "hand r 0.4 1.0 -0.2 -20 -40"]
player = set()
prev = S1
for m in moves:
    send(m, 0.8)
    cur = snap()
    player |= changed(prev, cur) - natural
    prev = cur
send("head 0 1.65 0 0 0"); send("nohand l"); send("nohand r")
print("natural movers:", sorted(natural)[:60], len(natural))
print("player entries:", sorted(player), len(player))
s.detach()
