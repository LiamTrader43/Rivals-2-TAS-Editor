"""Lists Unreal property reflection records in the game exe, grouped by class.

Usage:
    py -3 -P tools/props.py <exe> <regex> [--all]

UHT emits one params record per property, starting
{const char* name, const char* rep_notify, uint64 property_flags,
 uint8 gen_flags (type), ..., setter, getter, uint16 array_dim, uint16 offset}
and a class's records sit next to each other. Records closer than 0x100
bytes are grouped; groups with a name matching <regex> are printed (all
groups with --all).
"""

import re
import struct
import sys

import pefile

# EPropertyGenFlags type values (low 6 bits), UE 5.x
TYPES = {0: "byte", 1: "int8", 2: "int16", 3: "int", 4: "int64", 5: "uint16", 6: "uint32", 7: "uint64",
         8: "uint (unsized)", 9: "int (unsized)", 10: "float", 11: "double", 12: "bool", 13: "softclass",
         14: "weakobject", 15: "lazyobject", 16: "softobject", 17: "class", 18: "object", 19: "interface",
         20: "name", 21: "str", 22: "array", 23: "map", 24: "set", 25: "struct", 26: "delegate",
         27: "inlinemulticastdelegate", 28: "sparsemulticastdelegate", 29: "text", 30: "enum",
         31: "fieldpath", 32: "largeworldcoordinatesreal", 33: "optional", 34: "verseValue"}


def main():
    path, pattern = sys.argv[1], re.compile(sys.argv[2])
    show_all = "--all" in sys.argv
    pe = pefile.PE(path, fast_load=True)
    data = open(path, "rb").read()
    base = pe.OPTIONAL_HEADER.ImageBase
    size = pe.OPTIONAL_HEADER.SizeOfImage
    rdata = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".rdata")
    start, end = rdata.PointerToRawData, rdata.PointerToRawData + rdata.SizeOfRawData

    def ident(va):
        if not base <= va < base + size:
            return None
        off = pe.get_offset_from_rva(va - base)
        if off is None:
            return None
        m = re.match(rb"[A-Za-z_][A-Za-z0-9_]{0,80}\x00", data[off:off + 82])
        return m.group()[:-1].decode() if m else None

    records = []
    for off in range(start, end - 0x40, 8):
        q0, q1, q2, q3 = struct.unpack_from("<QQQQ", data, off)
        if q1 != 0 or q3 > 0xffffffffffff or not (base <= q0 < base + size):
            continue
        name = ident(q0)
        if not name:
            continue
        gen = q3 & 0xff
        if gen & 0x3f not in TYPES:
            continue
        array_dim, offset = struct.unpack_from("<HH", data, off + 0x30)
        va = base + pe.get_rva_from_offset(off)
        records.append((va, name, TYPES[gen & 0x3f], q2, array_dim, offset))

    groups, current = [], []
    for record in records:
        if current and record[0] - current[-1][0] > 0x100:
            groups.append(current)
            current = []
        current.append(record)
    if current:
        groups.append(current)

    for group in groups:
        if show_all or any(pattern.search(r[1]) for r in group):
            print(f"--- group at {group[0][0]:x} ({len(group)} records)")
            for va, name, kind, flags, dim, offset in group:
                print(f"  {va:x}  {name:40s} {kind:10s} flags={flags:016x} dim={dim} off/size={offset:#x}")


if __name__ == "__main__":
    main()
