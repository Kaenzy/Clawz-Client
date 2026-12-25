import sys, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
# Find tiny functions that read two given float fields of rcx and multiply by xmm1 (partial tick lerp).
exe, f1, f2 = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16)
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)
p = 0
starts = []
# function starts: after a run of int3 padding
for i in range(2, len(t)):
    if t[i - 1] == 0xCC and t[i] != 0xCC:
        starts.append(i)
for s in starts:
    ins = []
    for x in md.disasm(t[s:s + 64], base + tva + s):
        ins.append(x)
        if x.mnemonic in ("ret", "int3", "jmp") or len(ins) > 10: break
    if not ins or ins[-1].mnemonic != "ret": continue
    txt = " ; ".join(f"{x.mnemonic} {x.op_str}" for x in ins)
    if f"rcx + {hex(f1)}]" in txt and f"rcx + {hex(f2)}]" in txt and "xmm1" in txt and "mulss" in txt:
        print(f"{base + tva + s:x}: {txt}")
