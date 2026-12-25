import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64

exe, needle = sys.argv[1], sys.argv[2].encode()
pe = pefile.PE(exe, fast_load=True)
data = pe.__data__
base = pe.OPTIONAL_HEADER.ImageBase

def off2rva(off):
    for s in pe.sections:
        if s.PointerToRawData <= off < s.PointerToRawData + s.SizeOfRawData:
            return off - s.PointerToRawData + s.VirtualAddress
targets = []
i = data.find(needle + b"\0")
while i != -1:
    if data[i-1] == 0:
        targets.append(off2rva(i))
    i = data.find(needle + b"\0", i + 1)
print("string RVAs:", [hex(t) for t in targets])

text = next(s for s in pe.sections if s.Name.startswith(b".text"))
tdata = text.get_data()
tva = text.VirtualAddress
# rip-relative disp32: instr_end + disp = target. Scan every 4-byte window.
tset = set(targets)
hits = []
for p in range(0, len(tdata) - 4):
    disp = struct.unpack_from("<i", tdata, p)[0]
    for ilen_after in (0, 1):  # disp at end of instr, or followed by imm8
        end = tva + p + 4 + ilen_after
        if end + disp in tset:
            hits.append(tva + p)
md = Cs(CS_ARCH_X86, CS_MODE_64)
for h in hits:
    for back in range(3, 8):
        start = h - back
        code = tdata[start - tva:start - tva + 16]
        ins = next(md.disasm(code, base + start), None)
        if ins and ins.size >= back + 4 and "rip" in ins.op_str:
            print(hex(base + start), ins.mnemonic, ins.op_str)
            break
