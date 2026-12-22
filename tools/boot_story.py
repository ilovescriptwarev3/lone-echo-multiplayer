"""Start Lone Echo with the fake headset and click Singleplayer -> Continue.

python -I boot_story.py [port] [fps] [--release]
Uses the fake HMD command port. Waits until the story level has loaded.
"""
import glob
import os
import socket
import subprocess
import sys
import time

GAME = r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"


def latest_log():
    logs = sorted(glob.glob(os.path.join(GAME, r"_local\r14logs\*.log")), key=os.path.getmtime)
    return logs[-1] if logs else None


def wait_log(text, since_log, timeout):
    t0 = time.time()
    while time.time() - t0 < timeout:
        lg = latest_log()
        if lg and lg != since_log:
            if text in open(lg, errors="replace").read():
                return lg
        time.sleep(0.5)
    return None


def main():
    pos = [a for a in sys.argv[1:] if not a.startswith('--')]
    port = int(pos[0]) if pos else 47800
    env = dict(os.environ, LONEECHO_FAKEHMD="1", LONEECHO_FAKEHMD_PORT=str(port))
    if len(pos) > 1:
        env["LONEECHO_FAKEHMD_FPS"] = pos[1]
    before = latest_log()
    p = subprocess.Popen([os.path.join(GAME, r"bin\win7\loneecho.exe")], cwd=GAME, env=env,
                         creationflags=0x00000008 | 0x00000200)
    print("pid", p.pid, flush=True)
    lg = wait_log("Enabling level '0xAC360E41E4EDE056'", before, 60)
    if not lg:
        sys.exit("menu never loaded")
    time.sleep(float(os.environ.get('BOOT_MENU_WAIT', '10')))
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def send(cmd, wait=0.15):
        u.sendto(cmd.encode(), ("127.0.0.1", port))
        time.sleep(wait)

    send("head 0 1.65 0 0 0")
    send("reach r 1")
    send("aim r 25 -25", 1.0)
    send("aim r 13 -18", 1.5)       # SINGLEPLAYER
    send("trig r 1", 0.4)
    send("trig r 0", 2.5)
    send("aim r 1.5 -25", 1.0)
    send("aim r 1.5 -16.6", 1.5)    # CONTINUE
    send("trig r 1", 0.4)
    send("trig r 0", 0.5)
    send("reach r 0")
    send("noaim r")
    t0 = time.time()
    while time.time() - t0 < 90:
        if "Enabling level '0x6113BD53BD411194'" in open(lg, errors="replace").read():
            print("story loaded", flush=True)
            if "--release" in sys.argv:
                for attempt in range(6):
                    time.sleep(8)
                    send("head 0 1.65 0 0 40")
                    send("hand r 0.09 1.86 -0.26 22 62", 0.8)
                    send("grip r 1", 0.6)
                    y = 1.86
                    while y > 1.2:
                        send(f"hand r 0.09 {y:.2f} -0.26 22 62", 0.04)
                        y -= 0.02
                    send("grip r 0", 1.0)
                    send("nohand r")
                    send("head 0 1.65 0 0 0", 3.0)
                    if "This labor unit" in open(lg, errors="replace").read():
                        print(f"pod released (attempt {attempt + 1})", flush=True)
                        time.sleep(10)  # let the scripted drift out of the pod finish
                        return
                sys.exit("pod did not release")
            return
        time.sleep(0.5)
    sys.exit("story did not load")


if __name__ == "__main__":
    main()
