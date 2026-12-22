"""Launch Lone Echo with the fake headset.

python -I run_fake.py [seconds-to-wait] [fps]
Starts the game detached with LONEECHO_FAKEHMD=1, waits, then prints the PID,
the fake HMD log and the tail of the game log. The game keeps running.
"""
import glob
import os
import subprocess
import sys
import time

GAME = r"C:\Program Files\Meta Horizon\Software\Software\ready-at-dawn-lone-echo"


def main():
    wait = float(sys.argv[1]) if len(sys.argv) > 1 else 20
    env = dict(os.environ, LONEECHO_FAKEHMD="1")
    if len(sys.argv) > 2:
        env["LONEECHO_FAKEHMD_FPS"] = sys.argv[2]
    p = subprocess.Popen([os.path.join(GAME, r"bin\win7\loneecho.exe")], cwd=GAME, env=env,
                         creationflags=0x00000008 | 0x00000200)
    time.sleep(wait)
    print("pid", p.pid, "running" if p.poll() is None else f"EXITED {p.returncode:#x}")
    print("---- loneecho_mp.log")
    print(open(os.path.join(GAME, r"bin\win7\loneecho_mp.log"), errors="replace").read()[-4000:])
    logs = sorted(glob.glob(os.path.join(GAME, r"_local\r14logs\*.log")), key=os.path.getmtime)
    print("---- game log", os.path.basename(logs[-1]))
    lines = [l for l in open(logs[-1], errors="replace").read().splitlines()
             if not any(k in l for k in ("Interface Id", "Class Id", "Library:")) and not l.startswith(" ")]
    print("\n".join(l[:220] for l in lines[-25:]))


if __name__ == "__main__":
    main()
