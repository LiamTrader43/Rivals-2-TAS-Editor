"""Finds code that references a string in a PE file and disassembles it.

Usage:
    py -3 tools/xref.py <exe> "<string>" [--dis] [--max N]

The string is searched as both ASCII and UTF-16 (Unreal's TEXT() strings).
For each RIP-relative LEA that loads it, prints the containing function
(from the .pdata unwind table) and, with --dis, that function's disassembly.
"""

import bisect
import re
import struct
import sys

import pefile


def load(path):
    pe = pefile.PE(path, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"]])
    data = open(path, "rb").read()
    return pe, data


def functions(pe):
    starts, ends = [], []
    for entry in getattr(pe, "DIRECTORY_ENTRY_EXCEPTION", []):
        starts.append(entry.struct.BeginAddress)
        ends.append(entry.struct.EndAddress)
    order = sorted(range(len(starts)), key=starts.__getitem__)
    return [starts[i] for i in order], [ends[i] for i in order]


def containing(starts, ends, rva):
    i = bisect.bisect_right(starts, rva) - 1
    if i >= 0 and starts[i] <= rva < ends[i]:
        return starts[i], ends[i]
    return None


def string_rvas(pe, data, text):
    rvas = []
    for needle in (text.encode() + b"\0", text.encode("utf-16le") + b"\0\0"):
        for m in re.finditer(re.escape(needle), data):
            rva = pe.get_rva_from_offset(m.start())
            if rva is not None:
                rvas.append(rva)
    return rvas


def lea_refs(pe, data, targets):
    targets = set(targets)
    text = next(s for s in pe.sections if s.Name.rstrip(b"\0") == b".text")
    start = text.PointerToRawData
    blob = data[start:start + text.SizeOfRawData]
    base_rva = text.VirtualAddress
    hits = []
    for m in re.finditer(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", blob):
        i = m.start()
        disp = struct.unpack_from("<i", blob, i + 3)[0]
        rva = base_rva + i + 7 + disp
        if rva in targets:
            hits.append(base_rva + i)
    return hits


def disassemble(pe, data, begin, end):
    import capstone

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    offset = pe.get_offset_from_rva(begin)
    image_base = pe.OPTIONAL_HEADER.ImageBase
    for insn in md.disasm(data[offset:offset + (end - begin)], image_base + begin):
        print(f"  {insn.address:x}  {insn.mnemonic} {insn.op_str}")


def main():
    path, text = sys.argv[1], sys.argv[2]
    show = "--dis" in sys.argv
    pe, data = load(path)
    starts, ends = functions(pe)
    image_base = pe.OPTIONAL_HEADER.ImageBase
    rvas = string_rvas(pe, data, text)
    print(f"string at: {[hex(image_base + r) for r in rvas]}")
    # UE_LOG and reflection tables point at strings from static records, so
    # also accept code that loads a record holding a pointer to the string.
    holders = []
    for r in rvas:
        for m in re.finditer(re.escape(struct.pack("<Q", image_base + r)), data):
            if m.start() % 8 == 0:
                rva = pe.get_rva_from_offset(m.start())
                if rva is not None:
                    holders.append(rva)
    if holders:
        print(f"pointers to it at: {[hex(image_base + h) for h in holders]}")
    for ref in lea_refs(pe, data, rvas + holders):
        fn = containing(starts, ends, ref)
        where = f"function {image_base + fn[0]:x}-{image_base + fn[1]:x}" if fn else "no .pdata entry"
        print(f"ref at {image_base + ref:x} in {where}")
        if show and fn:
            disassemble(pe, data, *fn)


if __name__ == "__main__":
    main()
