"""Prints an Unreal enum's values in declaration order.

Usage:
    py -3 -P tools/enum.py <exe> <EnumName> [<EnumName> ...]

Reflection stores enums as arrays of {const char* "Enum::Name", int64 value}.
"""

import re
import struct
import sys

import pefile


def main():
    path = sys.argv[1]
    pe = pefile.PE(path, fast_load=True)
    data = open(path, "rb").read()
    base = pe.OPTIONAL_HEADER.ImageBase
    size = pe.OPTIONAL_HEADER.SizeOfImage

    def string_at(va):
        if not base <= va < base + size:
            return None
        off = pe.get_offset_from_rva(va - base)
        m = re.match(rb"[\x20-\x7e]{1,120}\x00", data[off:off + 121]) if off is not None else None
        return m.group()[:-1].decode() if m else None

    for enum in sys.argv[2:]:
        prefix = enum + "::"
        m = re.search(re.escape(prefix.encode()), data)
        if not m:
            print(f"{enum}: not found")
            continue
        va = base + pe.get_rva_from_offset(m.start())
        h = re.search(re.escape(struct.pack("<Q", va)), data)
        off = h.start()
        while (string_at(struct.unpack_from("<Q", data, off - 16)[0]) or "").startswith(prefix):
            off -= 16
        print(f"=== {enum}")
        while True:
            pointer, value = struct.unpack_from("<Qq", data, off)
            name = string_at(pointer)
            if not name or not name.startswith(prefix):
                break
            print(f"  {value:3d}  {name[len(prefix):]}")
            off += 16


if __name__ == "__main__":
    main()
