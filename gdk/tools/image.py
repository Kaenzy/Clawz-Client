"""An exe from disk -> the flat image verify.py and enginetest.bat read (file offset = RVA). Only reads the exe.
  python -E gdk/tools/image.py Minecraft.Windows.exe image.bin"""
import struct, sys

exe, out = sys.argv[1:3]
data = open(exe, "rb").read()
pe = struct.unpack_from("<I", data, 0x3C)[0]
count, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
image = bytearray(struct.unpack_from("<I", data, pe + 80)[0])
headers = struct.unpack_from("<I", data, pe + 84)[0]
image[:headers] = data[:headers]
for i in range(count):
    size, rva, raw, at = struct.unpack_from("<4I", data, pe + 24 + optional + 40 * i + 8)
    n = min(raw, size)
    image[rva:rva + n] = data[at:at + n]
open(out, "wb").write(image)
