"""Send commands to the fake headset: python -I hmd.py [--port N] "cmd" ["cmd" ...]
Each command may be followed by @seconds to wait after sending, e.g. "trig r 1@0.3"."""
import socket
import sys
import time

args = sys.argv[1:]
port = 47800
if args and args[0] == "--port":
    port = int(args[1])
    args = args[2:]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for a in args:
    cmd, _, wait = a.partition("@")
    s.sendto(cmd.encode(), ("127.0.0.1", port))
    time.sleep(float(wait) if wait else 0.05)
