"""Tiny static-analysis helpers for loneecho.exe (capstone based).

python -I xref.py str  <exe> <ascii-string>        -> code sites that LEA the string
python -I xref.py call <exe> <rva-hex>             -> code sites that CALL/JMP rva
python -I xref.py dis  <exe> <rva-hex> [count]     -> disassemble from rva
python -I xref.py ptr  <exe> <rva-hex>             -> qwords in data equal to base+rva
"""
import struct
import sys

import capstone
import pefile

_cache = {}


def load(exe):
    if exe in _cache:
        return _cache[exe]
    pe = pefile.PE(exe, fast_load=True)
    img = pe.get_memory_mapped_image()
    text = [s for s in pe.sections if s.Name.startswith(b".text")][0]
    r = (pe, img, pe.OPTIONAL_HEADER.ImageBase, text.VirtualAddress,
         text.VirtualAddress + text.Misc_VirtualSize)
    _cache[exe] = r
    return r


def rel32_sites(exe, target, opcodes):
    """Find instructions of form <opcode bytes><rel32> whose target == target rva."""
    pe, img, base, lo, hi = load(exe)
    out = []
    for op in opcodes:
        n = len(op)
        i = lo
        while True:
            i = img.find(op, i, hi)
            if i < 0:
                break
            if i + n + 4 <= hi:
                disp = struct.unpack_from("<i", img, i + n)[0]
                if i + n + 4 + disp == target:
                    out.append(i)
            i += 1
    return sorted(set(out))


def lea_sites(exe, target):
    # lea r64, [rip+disp32]: 48/4C 8D modrm(00 reg 101)
    pe, img, base, lo, hi = load(exe)
    out = []
    i = lo
    while i < hi - 7:
        b0 = img[i]
        if b0 in (0x48, 0x4C) and img[i + 1] == 0x8D and (img[i + 2] & 0xC7) == 0x05:
            disp = struct.unpack_from("<i", img, i + 3)[0]
            if i + 7 + disp == target:
                out.append(i)
        i += 1
    return out


def find_func_start(exe, rva):
    """Walk back to the nearest preceding int3/padding boundary."""
    pe, img, base, lo, hi = load(exe)
    i = rva
    while i > lo:
        if img[i - 1] == 0xCC and img[i - 2] == 0xCC:
            return i
        i -= 1
    return lo


def dis(exe, rva, count=40):
    pe, img, base, lo, hi = load(exe)
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    out = []
    for ins in md.disasm(img[rva:rva + count * 15], base + rva):
        out.append(f"{ins.address - base:#09x}: {ins.mnemonic} {ins.op_str}")
        if len(out) >= count:
            break
    return out


def main():
    cmd, exe = sys.argv[1], sys.argv[2]
    pe, img, base, lo, hi = load(exe)
    if cmd == "str":
        s = sys.argv[3].encode() + b"\0"
        j = 0
        while True:
            j = img.find(s, j)
            if j < 0:
                break
            if img[j - 1] == 0:
                for site in lea_sites(exe, j):
                    print(f"str@{j:#x} lea@{site:#x} func~{find_func_start(exe, site):#x}")
            j += 1
    elif cmd == "call":
        t = int(sys.argv[3], 16)
        for s in rel32_sites(exe, t, [b"\xe8", b"\xe9"]):
            print(f"{s:#x} func~{find_func_start(exe, s):#x}")
    elif cmd == "dis":
        n = int(sys.argv[4]) if len(sys.argv) > 4 else 40
        print("\n".join(dis(exe, int(sys.argv[3], 16), n)))
    elif cmd == "ptr":
        v = struct.pack("<Q", base + int(sys.argv[3], 16))
        j = 0
        while True:
            j = img.find(v, j)
            if j < 0:
                break
            print(f"{j:#x}")
            j += 8


if __name__ == "__main__":
    main()
