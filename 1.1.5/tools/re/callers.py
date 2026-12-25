import sys, struct, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe = sys.argv[1]
targets = [int(a, 16) for a in sys.argv[2:]]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress
md = Cs(CS_ARCH_X86, CS_MODE_64)
for tgt in targets:
    print(f"== callers of {tgt:x}")
    for p in range(len(t) - 5):
        if t[p] == 0xE8:
            d = struct.unpack_from("<i", t, p + 1)[0]
            if base + tva + p + 5 + d == tgt:
                site = base + tva + p
                # show the 8 instructions before the call
                code = t[p - 48:p + 5]
                ins = list(md.disasm(code, site - 48))
                ins = [i for i in ins if i.address <= site][-9:]
                print(f"  call at {site:x}")
                for i in ins: print(f"     {i.address:x}  {i.mnemonic} {i.op_str}")
