"""Read or write floats in a process.  python -I fr_poke.py <pid> <addr-hex> [f0 f1 ...]
With values: writes them (float32) at addr, then reads back after 0.5 s."""
import frida, struct, sys, time
pid, addr = int(sys.argv[1]), sys.argv[2]
vals = [float(v) for v in sys.argv[3:]]
s = frida.attach(pid)
sc = s.create_script("rpc.exports={r(a,n){return ptr(a).readByteArray(n);},w(a,b){ptr(a).writeByteArray(b);}};")
sc.load()
api = sc.exports_sync
print("before", struct.unpack("<4f", api.r(addr, 16)))
if vals:
    api.w(addr, list(struct.pack("<%df" % len(vals), *vals)))
    time.sleep(0.5)
    print("after ", struct.unpack("<4f", api.r(addr, 16)))
s.detach()
