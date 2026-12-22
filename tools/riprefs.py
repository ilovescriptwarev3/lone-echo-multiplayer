"""Find code that references an address RIP-relatively.

python -I riprefs.py <exe> <rva-hex> [<rva-hex> ...]
Brute-force: any 4-byte displacement in .text that resolves to the target
when the instruction ends 0/1/2/4 bytes after it. Each hit is then verified by
disassembling a few candidate starting points.
"""
import sys

import capstone
import numpy as np
import pefile


def main():
    exe = sys.argv[1]
    targets = [int(t, 16) for t in sys.argv[2:]]
    pe = pefile.PE(exe, fast_load=True)
    img = pe.get_memory_mapped_image()
    base = pe.OPTIONAL_HEADER.ImageBase
    text = [s for s in pe.sections if s.Name.startswith(b".text")][0]
    lo, hi = text.VirtualAddress, text.VirtualAddress + text.Misc_VirtualSize
    buf = np.frombuffer(img[lo:hi], dtype=np.uint8)
    n = len(buf) - 4
    disp = (buf[0:n].astype(np.int64) | (buf[1:n + 1].astype(np.int64) << 8) |
            (buf[2:n + 2].astype(np.int64) << 16) | (buf[3:n + 3].astype(np.int64) << 24))
    disp = np.where(disp >= 2**31, disp - 2**32, disp)
    pos = np.arange(n, dtype=np.int64) + lo
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    for t in targets:
        seen = set()
        for tail in (0, 1, 2, 4):
            for p in np.nonzero(pos + 4 + tail + disp == t)[0]:
                dpos = int(pos[p])
                # try instruction starts up to 10 bytes before the displacement
                for back in range(10, 0, -1):
                    st = dpos - back
                    ins = next(md.disasm(img[st:st + 16], base + st), None)
                    if ins and st + ins.size == dpos + 4 + tail and "rip" in ins.op_str:
                        if st not in seen:
                            seen.add(st)
                            print(f"target {t:#x}: {st:#x}: {ins.mnemonic} {ins.op_str}")
                        break


if __name__ == "__main__":
    main()
