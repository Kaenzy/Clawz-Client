import sys, struct, re, pefile
from capstone import Cs, CS_ARCH_X86, CS_MODE_64
exe = sys.argv[1]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
md = Cs(CS_ARCH_X86, CS_MODE_64)

def q(rva): return struct.unpack_from("<Q", img, rva)[0]
def d(rva): return struct.unpack_from("<I", img, rva)[0]

pat = re.compile(rb"\.\?AU__abi_PointerToMemberWeakRefCapture[\x21-\x7e]*?(PointerEventArgs|KeyEventArgs|CharacterReceivedEventArgs)[\x21-\x7e]*")
for m in pat.finditer(img):
    name = m.group(0).decode()
    td = m.start() - 16
    # COL: signature(4)=1, offset, cdOffset, pTypeDescriptor rva, pClassDescriptor rva, pSelf rva
    for c in range(0, len(img) - 24, 4):
        if d(c) == 1 and d(c + 12) == td and d(c + 20) == c:
            col_va = struct.pack("<Q", base + c)
            v = img.find(col_va)
            while v != -1:
                vt = v + 8
                short = name.split("@?$TypedEventHandler")[0][-90:]
                print(f"\n{short}\n  vtable {base+vt:x}")
                for k in range(4):
                    f = q(vt + k * 8)
                    code = img[f - base:f - base + 40]
                    ins = [f"{i.mnemonic} {i.op_str}" for i in md.disasm(code, f)][:5]
                    print(f"  [{k}] {f:x}: " + " ; ".join(ins))
                v = img.find(col_va, v + 1)
