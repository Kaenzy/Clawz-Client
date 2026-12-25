# Which class's vtable contains the given slot address(es)? Walks back to the vtable start (the slot
# after a CompleteObjectLocator pointer) and prints the RTTI name and slot index.
# usage: python -E -P tools/re/vtowner.py <exe> 0x1413ff238 [...]
import sys, struct, pefile

exe = sys.argv[1]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()


def q(rva): return struct.unpack_from("<Q", img, rva)[0]
def d(rva): return struct.unpack_from("<I", img, rva)[0]


def col_name(ptr):
    # x64 COL: signature 1, ..., typeDescriptor rva +0xC, selfRva +0x14
    rva = ptr - base
    if rva <= 0 or rva + 0x18 > len(img) or d(rva) != 1 or d(rva + 0x14) != rva:
        return None
    td = d(rva + 0xC)
    name = img[td + 0x10: td + 0x10 + 200].split(b"\0")[0]
    return name.decode(errors="replace")


for a in sys.argv[2:]:
    slot = int(a, 16) - base
    for back in range(0, 0x2000, 8):
        r = slot - back
        name = col_name(q(r - 8))
        if name:
            print(f"{a}: {name} slot {back // 8} (vtable 0x{r + base:x})")
            break
    else:
        print(f"{a}: no vtable found")
