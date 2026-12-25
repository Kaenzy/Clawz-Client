import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
# Find instructions with a given 32-bit immediate operand.
exe, imm = sys.argv[1], int(sys.argv[2], 16)
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)
needle = struct.pack("<I", imm)
seen = set()
p = t.find(needle)
while p != -1:
    for back in range(1, 8):
        s = p - back
        ins = next(md.disasm(t[s:s + 15], base + tva + s), None)
        if ins and s + ins.size == p + 4 and hex(imm) in ins.op_str and ins.address not in seen:
            seen.add(ins.address)
            print(f"{ins.address:x}  {ins.mnemonic} {ins.op_str}")
            break
    p = t.find(needle, p + 1)
