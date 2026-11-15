"""Finds Unreal reflection data for a name in the game exe.

Usage:
    py -3 -P tools/reflect.py <exe> <Name> [<Name> ...]

For each pointer to the name string, prints the qwords around it, marking
code pointers (.text) and string pointers. Native function tables are
{const char* name, exec thunk} pairs, so a code pointer right after the name
is that UFunction's exec thunk. Property params start with the name pointer.
"""

import re
import struct
import sys

import pefile


def main():
    path, names = sys.argv[1], sys.argv[2:]
    pe = pefile.PE(path, fast_load=True)
    data = open(path, "rb").read()
    base = pe.OPTIONAL_HEADER.ImageBase
    text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
    text_lo, text_hi = base + text.VirtualAddress, base + text.VirtualAddress + text.Misc_VirtualSize

    def describe(value):
        if text_lo <= value < text_hi:
            return "code"
        if base <= value < base + pe.OPTIONAL_HEADER.SizeOfImage:
            off = pe.get_offset_from_rva(value - base)
            if off is not None and off < len(data):
                m = re.match(rb"[\x20-\x7e]{3,80}", data[off:off + 80])
                if m and data[off + len(m.group())] == 0:
                    return f'"{m.group().decode()}"'
            return "data"
        return ""

    for name in names:
        print(f"=== {name}")
        for m in re.finditer(re.escape(name.encode()) + b"\0", data):
            if m.start() > 0 and data[m.start() - 1] != 0:
                continue  # part of a longer string
            rva = pe.get_rva_from_offset(m.start())
            if rva is None:
                continue
            ptr = struct.pack("<Q", base + rva)
            for h in re.finditer(re.escape(ptr), data):
                if h.start() % 8:
                    continue
                print(f"  pointer at {base + pe.get_rva_from_offset(h.start()):x}:")
                for k in range(-2, 6):
                    off = h.start() + 8 * k
                    value = struct.unpack_from("<Q", data, off)[0]
                    va = base + pe.get_rva_from_offset(off)
                    print(f"    {'>' if k == 0 else ' '} {va:x}: {value:016x} {describe(value)}")


if __name__ == "__main__":
    main()
