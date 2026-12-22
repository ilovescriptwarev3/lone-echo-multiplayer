"""Spawn Lone Echo in -novr mode with Frida and redirect the boot level.

python -I fr_boot.py <level-hash-hex|none> <seconds> [--patch=rva:hexbytes ...] [extra game args...]
Logs every LoadLevel call (with caller) to tools/fr_boot.log, swaps
mnu_master for the given level, keeps hooks for <seconds>, then detaches and
leaves the game running. Prints the PID.
"""
import os
import sys
import time

import frida

GAME = r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"
EXE = os.path.join(GAME, r"bin\win7\loneecho.exe")
LOG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fr_boot.log")

JS = r"""
const base = Process.getModuleByName('loneecho.exe').base;
const MENU = ptr('0xac360e41e4ede056');
const TARGET = %TARGET%;
const PATCHES = %PATCHES%;
const SOFT_ERRORS = %SOFT%;
Interceptor.attach(base.add(0x2d0a70), {
  onEnter(args) {
    const ret = this.returnAddress.sub(base);
    send(`LoadLevel this=${args[0]} level=${args[1]} r8=${args[2]} caller=+${ret}`);
    send('  bt: ' + Thread.backtrace(this.context, Backtracer.ACCURATE).map(a => a.sub(base)).filter(a => a.compare(ptr(0x2000000)) < 0).map(a => '+' + a).join(' '));
    if (TARGET !== null && args[1].equals(MENU)) {
      args[1] = TARGET;
      send(`  -> redirected to ${TARGET}`);
    }
  }
});
for (const [rva, hex] of PATCHES) {
  const bytes = hex.match(/../g).map(h => parseInt(h, 16));
  Memory.patchCode(base.add(rva), bytes.length, code => code.writeByteArray(bytes));
  send(`patched +${rva.toString(16)} = ${hex}`);
}
if (SOFT_ERRORS) {
  Interceptor.attach(base.add(0x8d4710), {
    onEnter(args) {
      let f = '', m = '';
      try { f = args[0].readCString(); } catch (e) {}
      try { m = args[3].readCString(); } catch (e) {}
      this.info = `${f}:${args[1].toInt32()} ${m}`;
    },
    onLeave(ret) {
      send(`soft-error (was ${ret}) ${this.info}`);
      ret.replace(ptr(0));
    }
  });
}
send('hooked, base=' + base);
"""


def main():
    target = sys.argv[1]
    secs = float(sys.argv[2])
    soft = "--soft-errors" in sys.argv[3:]
    extra = [a for a in sys.argv[3:] if not a.startswith("--")]
    patches = [a[8:].split(":") for a in sys.argv[3:] if a.startswith("--patch=")]
    js = JS.replace("%TARGET%", "null" if target == "none" else f"ptr('{target}')")
    js = js.replace("%PATCHES%", "[" + ",".join(f"[{int(r, 16)},'{h}']" for r, h in patches) + "]")
    js = js.replace("%SOFT%", "true" if soft else "false")
    log = open(LOG, "w", encoding="utf-8")

    def on_msg(msg, data):
        line = msg.get("payload") if msg["type"] == "send" else str(msg)
        log.write(f"{time.strftime('%H:%M:%S')} {line}\n")
        log.flush()

    dev = frida.get_local_device()
    pid = dev.spawn([EXE, "-novr", *extra], cwd=GAME)
    sess = dev.attach(pid)
    script = sess.create_script(js)
    script.on("message", on_msg)
    script.load()
    dev.resume(pid)
    print(pid, flush=True)
    time.sleep(secs)
    try:
        sess.detach()
    except Exception:
        pass
    log.close()


if __name__ == "__main__":
    main()
