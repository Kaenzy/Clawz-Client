import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe = sys.argv[1]
vals = [float(v) for v in sys.argv[2:]]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
data = pe.__data__
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)

def off2rva(off):
    for s in pe.sections:
        if s.PointerToRawData <= off < s.PointerToRawData + s.SizeOfRawData and not s.Name.startswith(b".text"):
            return off - s.PointerToRawData + s.VirtualAddress

for v in vals:
    needle = struct.pack("<f", v)
    locs = set()
    i = data.find(needle)
    while i != -1:
        if i % 4 == 0:
            r = off2rva(i)
            if r: locs.add(r)
        i = data.find(needle, i + 1)
    print(f"== {v} ({needle.hex()}) at {len(locs)} data locations")
    hits = []
    for p in range(len(t) - 4):
        d = struct.unpack_from("<i", t, p)[0]
        for extra in (0, 1):
            if tva + p + 4 + extra + d in locs:
                for back in range(3, 9):
                    s = p - back
                    ins = next(md.disasm(t[s:s + 15], base + tva + s), None)
                    if ins and s + ins.size == p + 4 + extra and "rip" in ins.op_str:
                        hits.append(f"  {ins.address:x}  {ins.mnemonic} {ins.op_str}")
                        break
    for h in hits[:40]: print(h)
