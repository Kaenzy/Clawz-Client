import sys, re, pefile
# Check that byte signatures (with ?? wildcards) are unique: python -E -P tools/re/patcheck.py exe "48 8B ?? .." ...
pe = pefile.PE(sys.argv[1], fast_load=True)
img = pe.get_memory_mapped_image()
base = pe.OPTIONAL_HEADER.ImageBase
for sig in sys.argv[2:]:
    rx = b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in sig.split())
    hits = [hex(m.start() + base) for m in re.finditer(rx, img, re.S)]
    print(len(hits), hits[:4], sig[:40])
