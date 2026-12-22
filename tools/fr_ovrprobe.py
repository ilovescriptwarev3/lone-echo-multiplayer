"""Log every LibOVR runtime call Lone Echo makes (VR mode, real runtime).

python -I fr_ovrprobe.py <seconds>   -> tools/fr_ovrprobe.log
"""
import os
import sys
import time

import frida

GAME = r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"
EXE = os.path.join(GAME, r"bin\win7\loneecho.exe")
LOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fr_ovrprobe.log")

JS = r"""
const counts = {};
const exe = Process.getModuleByName('loneecho.exe').base;
function wrap(name, addr) {
  Interceptor.attach(addr, {
    onEnter(args) {
      counts[name] = (counts[name] || 0) + 1;
      this.show = counts[name] <= 3;
      this.name = name;
      if (!this.show) return;
      let extra = '';
      if (name === 'ovr_Initialize' && !args[0].isNull())
        extra = ` flags=${args[0].readU32()} minor=${args[0].add(4).readU32()}`;
      send(`call ${name}(${args[0]}, ${args[1]}, ${args[2]}, ${args[3]})${extra} from +${this.returnAddress.sub(exe)}`);
    },
    onLeave(ret) { if (this.show) send(`  ${this.name} -> ${ret}`); }
  });
}
const gpa = Process.getModuleByName('kernel32.dll').getExportByName('GetProcAddress');
Interceptor.attach(gpa, {
  onEnter(args) {
    try { this.n = args[1].readCString(); } catch (e) { this.n = null; }
  },
  onLeave(ret) {
    if (this.n && this.n.startsWith('ovr_') && !ret.isNull()) {
      send(`resolve ${this.n} -> ${ret}`);
      try { wrap(this.n, ret); } catch (e) { send('wrap fail ' + this.n + ' ' + e); }
    }
  }
});
setInterval(() => send('counts ' + JSON.stringify(counts)), 3000);
"""


def main():
    secs = float(sys.argv[1])
    log = open(LOG, "w", encoding="utf-8")

    def on_msg(msg, data):
        line = msg.get("payload") if msg["type"] == "send" else str(msg)
        log.write(f"{time.strftime('%H:%M:%S')} {line}\n")
        log.flush()

    dev = frida.get_local_device()
    pid = dev.spawn([EXE, *sys.argv[2:]], cwd=GAME)
    sess = dev.attach(pid)
    sc = sess.create_script(JS)
    sc.on("message", on_msg)
    sc.load()
    dev.resume(pid)
    print(pid, flush=True)
    time.sleep(secs)
    try:
        sess.detach()
    except Exception:
        pass


if __name__ == "__main__":
    main()
