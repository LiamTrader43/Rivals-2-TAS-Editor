"""Finds a C++ class's vtable(s) through MSVC RTTI and lists its slots.

Usage:
    py -3 -P tools/vtable.py <exe> <ClassName> [slots]

Type descriptor name ".?AV<ClassName>@@" -> complete object locators that
reference it -> vtables (the qword after a pointer to a locator).
"""

import re
import struct
import sys

import pefile


def main():
    path, cls = sys.argv[1], sys.argv[2]
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 64
    pe = pefile.PE(path, fast_load=True)
    data = open(path, "rb").read()
    base = pe.OPTIONAL_HEADER.ImageBase
    name = f".?AV{cls}@@".encode() + b"\0"
    for m in re.finditer(re.escape(name), data):
        td_rva = pe.get_rva_from_offset(m.start()) - 0x10  # TypeDescriptor: vfptr, spare, name
        for c in re.finditer(re.escape(struct.pack("<I", td_rva)), data):
            col_off = c.start() - 0xC
            sig, offset, cd_offset, td, chd = struct.unpack_from("<IIIII", data, col_off)
            if sig != 1 or td != td_rva:
                continue
            col_va = base + pe.get_rva_from_offset(col_off)
            for v in re.finditer(re.escape(struct.pack("<Q", col_va)), data):
                vt = base + pe.get_rva_from_offset(v.start()) + 8
                print(f"vtable {vt:x} (object offset {offset:#x})")
                for i in range(count):
                    entry = struct.unpack_from("<Q", data, v.start() + 8 + 8 * i)[0]
                    print(f"  [{i:3d}] +{8 * i:#05x}  {entry:x}")


if __name__ == "__main__":
    main()
