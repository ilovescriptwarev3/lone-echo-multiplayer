"""Find vtables for RTTI class names in loneecho.exe.

usage: python -I rtti.py <exe> <substring> [<substring> ...]
Prints the vtable RVA(s) and first few virtual function RVAs for each class
whose mangled name contains one of the substrings.
"""
import struct
import sys

import pefile


def main():
    exe = sys.argv[1]
    pats = [p.encode() for p in sys.argv[2:]]
    pe = pefile.PE(exe, fast_load=True)
    base = pe.OPTIONAL_HEADER.ImageBase
    data = pe.get_memory_mapped_image()

    # type descriptors: name string is at TD+0x10
    tds = {}
    i = 0
    while True:
        i = data.find(b".?AV", i)
        if i < 0:
            break
        end = data.find(b"\0", i)
        name = data[i:end]
        if any(p in name for p in pats):
            tds[i - 0x10] = name.decode()
        i = end

    rdata = [s for s in pe.sections if s.Name.startswith(b".rdata")][0]
    lo = rdata.VirtualAddress
    hi = lo + rdata.Misc_VirtualSize
    # complete object locators: sig=1, off, cdoff, td_rva, chd_rva, self_rva
    for off in range(lo, hi - 24, 4):
        sig, o, cd, td, chd, selfrva = struct.unpack_from("<IIIIII", data, off)
        if sig == 1 and selfrva == off and td in tds:
            col_va = base + off
            # vtable[-1] == col_va
            packed = struct.pack("<Q", col_va)
            j = lo
            while True:
                j = data.find(packed, j, hi)
                if j < 0:
                    break
                vt = j + 8
                fns = struct.unpack_from("<8Q", data, vt)
                print(f"{tds[td]:60s} objoff={o:#x} vtable_rva={vt:#x} "
                      f"fns={[hex(f - base) for f in fns[:6]]}")
                j += 8


if __name__ == "__main__":
    main()
