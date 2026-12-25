import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe, ident = sys.argv[1], int(sys.argv[2], 16)
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)
# mov edx, imm32  (BA xx xx xx xx)  -- OptionID passed as 2nd arg
needle = b"\xBA" + struct.pack("<I", ident)
p = t.find(needle)
while p != -1:
    code = t[p:p + 40]
    ins = list(md.disasm(code, base + tva + p))[:5]
    if ins and ins[0].mnemonic == "mov" and any(i.mnemonic == "call" for i in ins[1:4]):
        print(" | ".join(f"{i.address:x} {i.mnemonic} {i.op_str}" for i in ins[:4]))
    p = t.find(needle, p + 1)
