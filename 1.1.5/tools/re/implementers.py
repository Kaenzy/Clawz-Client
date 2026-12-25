# Classes that derive from a given RTTI base (e.g. .?AVResourcePackListener@@), with the vtable of
# that base subobject and its first slots.  usage: python -E -P tools/re/implementers.py <exe> <base name> [slots]
import sys, struct, pefile

exe, base_name = sys.argv[1], sys.argv[2]
nslots = int(sys.argv[3]) if len(sys.argv) > 3 else 6
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
img = pe.get_memory_mapped_image()


def d(r): return struct.unpack_from("<I", img, r)[0]
def i32(r): return struct.unpack_from("<i", img, r)[0]
def q(r): return struct.unpack_from("<Q", img, r)[0]
def tdname(td): return img[td + 16: td + 16 + 300].split(b"\0")[0].decode(errors="replace")


target_td = img.find(base_name.encode() + b"\0") - 16
results = []
for c in range(0, len(img) - 24, 4):
    if d(c) != 1 or d(c + 20) != c:
        continue
    off, chd = d(c + 4), d(c + 16)
    if chd <= 0 or chd + 16 > len(img):
        continue
    n, arr = d(chd + 8), d(chd + 12)
    if n > 200 or arr <= 0:
        continue
    for k in range(n):
        bcd = d(arr + 4 * k)
        if d(bcd) == target_td and i32(bcd + 8) == off and k > 0:
            colva = struct.pack("<Q", base + c)
            v = img.find(colva)
            while v != -1:
                vt = v + 8
                slots = " ".join(f"{q(vt + 8 * s):x}" for s in range(nslots))
                results.append(f"{tdname(d(c + 12))} @+0x{off:x}: vtable {base + vt:x} [{slots}]")
                v = img.find(colva, v + 1)
for r in results:
    print(r)
