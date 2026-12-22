"""Start one fake-headset copy and stop at the main menu: python -I boot_menu.py [port] [fps]
Full quality; set LONEECHO_FAKEHMD_PPT=250 and fps 20 when two copies run at once."""
import os, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_story as b
port = sys.argv[1] if len(sys.argv) > 1 else "47800"
env = dict(os.environ, LONEECHO_FAKEHMD="1", LONEECHO_FAKEHMD_PORT=port, LONEECHO_FAKEHMD_FPS=sys.argv[2] if len(sys.argv) > 2 else "60")
before = b.latest_log()
p = subprocess.Popen([os.path.join(b.GAME, r"bin\win7\loneecho.exe")], cwd=b.GAME, env=env, creationflags=0x208)
print("pid", p.pid, flush=True)
print("menu" if b.wait_log("Enabling level '0xAC360E41E4EDE056'", before, 80) else "menu never loaded", b.latest_log())
