import sys, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
# Disassemble the whole function containing an address (start = after int3 padding, stop at padding).
exe, va = sys.argv[1], int(sys.argv[2], 16)
limit = int(sys.argv[3]) if len(sys.argv) > 3 else 400
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
r = va - base
while not (img[r - 1] == 0xCC and img[r - 2] == 0xCC): r -= 1
md = Cs(CS_ARCH_X86, CS_MODE_64)
n = 0
for ins in md.disasm(img[r:r + 0x4000], base + r):
    if ins.mnemonic == "int3": break
    mark = "  <==" if ins.address <= va < ins.address + ins.size else ""
    print(f"{ins.address:x}  {ins.mnemonic:7} {ins.op_str}{mark}")
    n += 1
    if n >= limit: break
