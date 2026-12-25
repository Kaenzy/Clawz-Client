import sys, struct
from minidump.minidumpfile import MinidumpFile
mf = MinidumpFile.parse(sys.argv[1])
mods = [(m.baseaddress, m.baseaddress + m.size, m.name.split('\\')[-1]) for m in mf.modules.modules]
def where(a):
    for b, e, n in mods:
        if b <= a < e: return f"{n}+0x{a-b:x}"
    return None
ex = mf.exception.exception_records[0]
rec = ex.ExceptionRecord
print("exception", hex(rec.ExceptionCode_raw if hasattr(rec,'ExceptionCode_raw') else 0), "addr", where(rec.ExceptionAddress), "info", [hex(x) for x in rec.ExceptionInformation[:rec.NumberParameters]], "thread", ex.ThreadId)
reader = mf.get_reader()
th = next(t for t in mf.threads.threads if t.ThreadId == ex.ThreadId)
ctx = th.ContextObject
print("rip", where(ctx.Rip), "rsp", hex(ctx.Rsp))
for r in ("Rax","Rbx","Rcx","Rdx","Rsi","Rdi","R8","R9"): print(r, hex(getattr(ctx, r)), where(getattr(ctx, r)) or "")
sp = ctx.Rsp
data = reader.read(sp, 0x1300 + int(sys.argv[2]))
seen = 0
for i in range(0, len(data) - 8, 8):
    v = struct.unpack_from("<Q", data, i)[0]
    w = where(v)
    if w and not w.lower().startswith(("ntdll","kernelbase")):
        print(f"  [rsp+0x{i:x}] {w}"); seen += 1
        if seen > 400: break
for b, e, n in mods:
    if 'lawz' in n: print("module", n, hex(b))
