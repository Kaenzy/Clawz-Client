import sys, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe, va, before, after = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3]), int(sys.argv[4])
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
rva = va - base
start = rva - before
code = pe.get_data(start, before + after)
md = Cs(CS_ARCH_X86, CS_MODE_64)
# resync: disassemble from start, print only from a stable point
for ins in md.disasm(code, base + start):
    mark = "  <==" if ins.address == va else ""
    print(f"{ins.address:x}  {ins.mnemonic:6} {ins.op_str}{mark}")
