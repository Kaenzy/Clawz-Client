import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe, disp = sys.argv[1], int(sys.argv[2], 16)
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
needle = struct.pack("<I", disp)
md = Cs(CS_ARCH_X86, CS_MODE_64)
seen = set()
p = t.find(needle)
while p != -1:
    for back in range(2, 9):
        s = p - back
        ins = next(md.disasm(t[s:s+15], base + tva + s), None)
        if ins and s + ins.size > p and hex(disp) in ins.op_str and "rip" not in ins.op_str and "[" in ins.op_str:
            if ins.address not in seen:
                seen.add(ins.address)
                print(f"{ins.address:x}  {ins.mnemonic} {ins.op_str}")
            break
    p = t.find(needle, p + 1)
