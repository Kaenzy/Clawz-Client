import sys, struct, uuid, pefile
exe, guid = sys.argv[1], sys.argv[2]
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
data = pe.__data__
needle = uuid.UUID(guid).bytes_le

def off2rva(off):
    for s in pe.sections:
        if s.PointerToRawData <= off < s.PointerToRawData + s.SizeOfRawData:
            return off - s.PointerToRawData + s.VirtualAddress
text = next(s for s in pe.sections if s.Name.startswith(b".text"))
t, tva = text.get_data(), text.VirtualAddress

hits = []
i = data.find(needle)
while i != -1:
    hits.append(off2rva(i)); i = data.find(needle, i + 1)
print("GUID at:", [hex(base + h) for h in hits])

def func_start(rva):
    p = rva - tva
    while p > 0 and not (t[p-1] == 0xCC and t[p-2] == 0xCC): p -= 1
    return tva + p

funcs = set()
for p in range(len(t) - 4):
    d = struct.unpack_from("<i", t, p)[0]
    for extra in (0, 1, 4):
        tgt = tva + p + 4 + extra + d
        for h in hits:
            if h <= tgt < h + 16 and tgt == h:
                funcs.add(func_start(tva + p))
print("referencing functions:", [hex(base + f) for f in sorted(funcs)])

# vtables: 8-byte pointers to those functions in data sections
for f in sorted(funcs):
    va = struct.pack("<Q", base + f)
    j = data.find(va)
    while j != -1:
        vt = base + off2rva(j)
        # QueryInterface is slot 0 of the delegate vtable
        entries = [struct.unpack_from("<Q", data, j + k * 8)[0] for k in range(6)]
        print(f"func {base+f:x} referenced at {vt:x}: " + " ".join(f"{e:x}" for e in entries))
        j = data.find(va, j + 1)
