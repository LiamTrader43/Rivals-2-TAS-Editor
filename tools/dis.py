"""Disassembles the function containing an address in a PE file.

Usage:
    py -3 -P tools/dis.py <exe> <hex address> [<hex address> ...]

Uses the .pdata unwind table for function bounds and annotates
RIP-relative loads of strings (ASCII or UTF-16) and call targets.
"""

import bisect
import re
import sys

import capstone
import pefile


def main():
    path = sys.argv[1]
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"],
                                           pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"],
                                           pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT"]])
    imports = {}
    for attr in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
        for entry in getattr(pe, attr, []):
            for imp in entry.imports:
                if imp.name:
                    imports[imp.address] = imp.name.decode()
    data = open(path, "rb").read()
    base = pe.OPTIONAL_HEADER.ImageBase
    entries = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
    starts = [s for s, _ in entries]
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    md.detail = True

    def string_at(va):
        off = pe.get_offset_from_rva(va - base) if base <= va < base + pe.OPTIONAL_HEADER.SizeOfImage else None
        if off is None or off >= len(data):
            return None
        m = re.match(rb"[\x20-\x7e]{4,100}\x00", data[off:off + 101])
        if m:
            return '"' + m.group()[:-1].decode() + '"'
        m = re.match(rb"(?:[\x20-\x7e]\x00){4,100}\x00\x00", data[off:off + 204])
        if m:
            return 'L"' + m.group()[:-2].decode("utf-16le") + '"'
        return None

    for arg in sys.argv[2:]:
        rva = int(arg, 16) - base
        i = bisect.bisect_right(starts, rva) - 1
        begin, end = entries[i]
        if not begin <= rva < end:
            # Leaf functions have no unwind entry: show a fixed window.
            begin, end = rva, rva + 0x60
            print(f"{arg}: no .pdata entry, showing 0x60 bytes")
        print(f"=== function {base + begin:x}-{base + end:x}")
        off = pe.get_offset_from_rva(begin)
        for insn in md.disasm(data[off:off + (end - begin)], base + begin):
            note = ""
            for op in insn.operands:
                if op.type == capstone.x86.X86_OP_MEM and op.mem.base == capstone.x86.X86_REG_RIP:
                    target = insn.address + insn.size + op.mem.disp
                    s = imports.get(target) or string_at(target)
                    note = f"  ; [{target:x}]" + (f" {s}" if s else "")
            print(f"  {insn.address:x}  {insn.mnemonic} {insn.op_str}{note}")


if __name__ == "__main__":
    main()
