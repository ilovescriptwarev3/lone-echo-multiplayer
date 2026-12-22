"""Catch the instruction that writes an address (hardware watchpoint on all threads).

python -I fr_watch.py <pid> <addr-hex> <trigger-cmd> [size]
Sends <trigger-cmd> to the fake HMD port after arming, prints writer pc (as exe
offset), registers and a short backtrace for the first few hits.
"""
import socket
import sys
import time

import frida

JS = r"""
const exe = Process.getModuleByName('loneecho.exe');
const hits = [];
let armed = [];
Process.setExceptionHandler(d => {
  if (hits.length < 4) {
    const c = d.context;
    const regs = {};
    for (const r of ['rax','rbx','rcx','rdx','rsi','rdi','rbp','rsp','r8','r9','r10','r11','r12','r13','r14','r15'])
      regs[r] = c[r].toString();
    let bt = [];
    try { bt = Thread.backtrace(c, Backtracer.FUZZY).slice(0, 8).map(a => {
      const m = Process.findModuleByAddress(a); return m ? m.name + '+' + a.sub(m.base) : a.toString(); }); } catch (e) {}
    hits.push({type: d.type, pc: d.address.sub(exe.base).toString(), regs, bt});
  }
  if (hits.length >= 4) {
    for (const t of armed) { try { t.unsetHardwareWatchpoint(0); } catch (e) {} }
    armed = [];
  }
  return true;
});
rpc.exports = {
  arm(addr, size) {
    for (const t of Process.enumerateThreads()) {
      try { t.setHardwareWatchpoint(0, ptr(addr), size, 'w'); armed.push(t); } catch (e) {}
    }
    return armed.length;
  },
  disarm() { for (const t of armed) { try { t.unsetHardwareWatchpoint(0); } catch (e) {} } armed = []; },
  hits() { return hits; }
};
"""


def main():
    pid, addr, cmd = int(sys.argv[1]), sys.argv[2], sys.argv[3]
    size = int(sys.argv[4]) if len(sys.argv) > 4 else 4
    s = frida.attach(pid)
    sc = s.create_script(JS)
    sc.load()
    print("armed on", sc.exports_sync.arm(addr, size), "threads")
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for c in cmd.split(";"):
        c, _, w = c.partition("@")
        u.sendto(c.strip().encode(), ("127.0.0.1", 47800))
        time.sleep(float(w) if w else 0.3)
    time.sleep(1)
    sc.exports_sync.disarm()
    for h in sc.exports_sync.hits():
        print(h["type"], "pc=+" + h["pc"])
        print("   ", " ".join(f"{k}={v}" for k, v in h["regs"].items()))
        print("    bt:", " ".join(h["bt"]))
    s.detach()


if __name__ == "__main__":
    main()
