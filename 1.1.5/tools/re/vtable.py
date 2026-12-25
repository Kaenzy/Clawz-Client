import sys, struct, pefile
# Print the vtable address (and first slots) of classes by exact RTTI type name, e.g. .?AVItem@@
exe = sys.argv[1]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()
def d(r): return struct.unpack_from("<I", img, r)[0]
def q(r): return struct.unpack_from("<Q", img, r)[0]
for name in sys.argv[2:]:
    needle = name.encode() + b"\0"
    s = img.find(needle)
    if s < 0:
        print(name, "not found"); continue
    td = s - 16
    found = False
    for c in range(0, len(img) - 24, 4):
        if d(c) == 1 and d(c + 12) == td and d(c + 20) == c and d(c + 4) == 0:  # offset 0 = primary vtable
            colva = struct.pack("<Q", base + c)
            v = img.find(colva)
            while v != -1:
                vt = v + 8
                slots = " ".join(f"{q(vt + 8*k):x}" for k in range(4))
                print(f"{name}: vtable {base+vt:x}  [{slots} ...]")
                found = True
                v = img.find(colva, v + 1)
    if not found: print(name, "no primary vtable")
