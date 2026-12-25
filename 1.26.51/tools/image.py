"""IDA database (.i64, v910 uncompressed) -> flat memory image of the exe (file offset = RVA). No IDA needed.
The id1 part keeps one u32 per address: the byte, plus 0x100 when it has a value.
  python -E -P tools/image.py Minecraft.Windows.exe.i64 image.bin"""
import struct, sys
import numpy as np

BASE = 0x140000000
src, out = sys.argv[1:3]
with open(src, "rb") as f:
    id0 = struct.unpack_from("<Q", f.read(0x6D), 0x21)[0]
    start = 0xED + id0
    f.seek(start)
    head = f.read(0x2000)
count = struct.unpack_from("<I", head, 8)[0]
segs = [struct.unpack_from("<2Q", head, 0x14 + 16 * i) for i in range(count)]
image = np.zeros((segs[-1][1] - BASE + 0xFFF) & ~0xFFF, np.uint8)
pos = start + 0x2000
for lo, hi in segs:
    flags = np.memmap(src, np.uint32, "r", pos, (hi - lo,))
    for i in range(0, hi - lo, 1 << 24):
        c = np.asarray(flags[i:i + (1 << 24)])
        image[lo - BASE + i:lo - BASE + i + len(c)] = np.where(c & 0x100, c & 0xFF, 0)
    pos += (hi - lo) * 4
image.tofile(out)
print("image", hex(image.size))
