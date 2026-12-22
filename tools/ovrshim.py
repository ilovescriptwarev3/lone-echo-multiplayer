"""Locate LibOVR shim wrappers inside loneecho.exe.

python -I ovrshim.py <exe> [name ...]
For each ovr_* name: finds the GetProcAddress call that resolves it, the API
slot it is stored into, and the wrapper functions that read that slot, then
disassembles each wrapper (this shows memset sizes of by-value structs).
"""
import re
import subprocess
import sys

import capstone
import pefile

sys.path.insert(0, ".")
import xref  # noqa: E402


def main():
    exe = sys.argv[1]
    names = sys.argv[2:]
    pe, img, base, lo, hi = xref.load(exe)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    for name in names:
        s = img.find(name.encode() + b"\0")
        while s > 0 and img[s - 1] != 0:
            s = img.find(name.encode() + b"\0", s + 1)
        sites = xref.lea_sites(exe, s)
        print(f"== {name} str@{s:#x} lea sites {[hex(x) for x in sites]}")
        for site in sites:
            # follow the next ~12 instructions for a store to [rip+X]
            for ins in md.disasm(img[site:site + 80], base + site):
                m = re.match(r"qword ptr \[rip \+ (0x[0-9a-f]+)\], rax", ins.op_str)
                if ins.mnemonic == "mov" and m:
                    slot = ins.address - base + ins.size + int(m.group(1), 16)
                    print(f"   slot {slot:#x}")
                    out = subprocess.run([sys.executable, "-I", "riprefs.py", exe, hex(slot)],
                                         capture_output=True, text=True).stdout
                    for line in out.splitlines():
                        rva = int(line.split(":")[1].strip(), 16)
                        if "mov" in line and ", qword ptr" in line:
                            f = xref.find_func_start(exe, rva)
                            print(f"   wrapper reads slot at {rva:#x}, func {f:#x}")
                            for l in xref.dis(exe, f, 28):
                                print("      " + l)
                    break


if __name__ == "__main__":
    main()
