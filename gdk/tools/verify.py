"""Checks a version's facts against its exe image alone (no PDB needed), offline: signatures (one match each), the exact
build, ECS component hashes, option ids, vtables. Exit code 1 when anything is wrong. The first thing to run for a new version;
gdk/tools/enginetest.bat then runs the game's own functions.
  python -E gdk/tools/verify.py <version> <image.bin>      (image.bin: gdk/tools/image.py)"""
import glob, os, re, struct, sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SRC, FACTS = os.path.join(ROOT, "gdk", "Dll", "src"), os.path.join(ROOT, sys.argv[1], "Dll", "src")
BASE = 0x140000000
img = open(sys.argv[2], "rb").read()
bad = 0

def check(ok, what):
    global bad
    bad += not ok
    print(("ok    " if ok else "WRONG ") + what)

def read(folder, path):
    return open(os.path.join(folder, path), encoding="utf-8-sig").read()

text = (0x1000, 0xE5A6C00)  # 1.26.51's image comes from an IDA database, without the exe's headers
if img[:2] == b"MZ":
    pe = struct.unpack_from("<I", img, 0x3C)[0]
    count, header = struct.unpack_from("<H", img, pe + 6)[0], pe + 24 + struct.unpack_from("<H", img, pe + 20)[0]
    text = next((va, va + size) for name, size, va in (struct.unpack_from("<8sII", img, header + 40 * i) for i in range(count)) if name.startswith(b".text"))
code = img[:text[1]]

def pointers(vtable, slot):
    return text[0] <= struct.unpack_from("<Q", img, vtable + 8 * slot)[0] - BASE < text[1]

# ---- the exact build
build = read(FACTS, "build.h")
rva = int(re.search(r"kDebugId = (0x[0-9A-Fa-f]+)", build)[1], 16)
guid = bytes(int(x, 16) for x in re.search(r"kDebugGuid\[16\] = \{([^}]+)\}", build)[1].split(","))
check(img[rva:rva + 4] == b"RSDS" and img[rva + 4:rva + 20] == guid, f"debug GUID {guid.hex()} at {rva:#x}")

# ---- signatures: in code, one match (a call site may match more often if all lead to the same function)
DATA = {"MaterialGroup"}  # leads to a global, not a function
def report(name, pattern, rel):
    rx = b"".join(b"." if t[0] == "?" else re.escape(bytes([int(t, 16)])) for t in pattern.split())
    hits = [m.start() for m in re.finditer(rx, code, re.S)]
    targets = set(hits) if rel is None else {h + int(rel) + 4 + struct.unpack_from("<i", img, h + int(rel))[0] for h in hits}
    ok = len(targets) == 1 and (len(hits) == 1 or rel is not None) and (text[0] <= min(targets) < text[1] or name in DATA)
    check(ok, f"sig {name}: {len(hits)} match(es) -> {[hex(t) for t in sorted(targets)][:3]}")

sources = {p: open(p, encoding="utf-8-sig").read() for p in glob.glob(SRC + "/**/*.cpp", recursive=True) + glob.glob(SRC + "/**/*.h", recursive=True)}
defs = re.findall(r'Def\s+(\w+)\{"[^"]+",\s*"([^"]+)"(?:,\s*(\d+))?\}', read(FACTS, "sigs.h"))
for name, pattern, rel in defs:
    if any("Sigs::" + name in s for s in sources.values()): report(name, pattern, rel or None)
    else: print("unused sig", name)
for p, s in sources.items():  # patterns outside sigs.h would be one version's
    for m in re.finditer(r'"((?:[0-9A-F?]{1,2} ){6,}[0-9A-F?]{1,2})"', s): check(False, f"signature in shared code: {os.path.basename(p)} {m[1][:40]}")

# ---- offsets.h: vtables point into code, the fog range is one function that gets called
off = {n: int(v, 0) for n, v in re.findall(r"(k\w+) = (0x[0-9A-Fa-f]+|\d+)", read(FACTS, "offsets.h"))}
for name in [n for n in off if n.endswith("Vtable")]:
    slot = {"kFrameVtable": off["kFrameSlot"], "kClientInstanceVtable": off["kGetLocalPlayer"]}.get(name, 1)
    check(all(pointers(off[name], s) for s in (0, slot)), f"{name} {off[name]:#x}: slot {slot} is code")
first, last = off["kSetupFogFirst"], off["kSetupFogLast"]
data = memoryview(code)
def calls(target):  # is there a direct call to it?
    at = code.find(b"\xE8", max(text[0], target - (1 << 24)))
    while 0 <= at < min(target + (1 << 24), text[1] - 5):
        if at + 5 + struct.unpack_from("<i", data, at + 1)[0] == target: return True
        at = code.find(b"\xE8", at + 1)
    return False
check(calls(first) and 0x200 < last - first < 0x4000, "kSetupFogFirst is a function that gets called, kSetupFogLast its end")

# ---- ECS hashes (FNV-1a of the component's full name) and the ids of options
def fnv(s):
    h = 0x811C9DC5
    for c in s.encode(): h = ((h ^ c) * 0x1000193) & 0xFFFFFFFF
    return h

for m in re.finditer(r"struct (\w+) : IEntityComponent\s*\{\s*static constexpr uint32_t type_hash = (0x[0-9A-Fa-f]+)", read(SRC, "game/ecs.h")):
    want = int(m[2], 16)
    check(want in (fnv(m[1]), fnv("MinecraftCamera::" + m[1])) and struct.pack("<I", want) in code, f"component {m[1]} {m[2]}")
facts = read(os.path.join(ROOT, sys.argv[1], "facts"), "optionids.txt")
table, wrong = int(re.search(r"at rva (0x[0-9a-f]+)", facts)[1], 16), []  # magic_enum names of OptionID: {ptr, length}
ids = dict((n, int(i, 16)) for i, n in re.findall(r"^(0x[0-9a-f]+) (\S+)", facts, re.M))
for name, i in ids.items():
    p, n = struct.unpack_from("<QQ", img, table + i * 16)
    if n > 99 or img[p - BASE:p - BASE + n].decode("latin1") != name: wrong.append(name)
check(len(ids) > 500 and not wrong, f"{len(ids)} option ids in facts/optionids.txt {wrong[:5]}")
for name, i in (("GAMMA", "kGamma"), ("THIRD_PERSON", "kPerspective"), ("HIDE_HAND", "kHideHand"), ("FIELD_OF_VIEW", "kFov"), ("DAMAGE_BOBBING", "kDamageBobbing"), ("FIELD_OF_VIEW_TOGGLE", "kFovToggle")):
    used = int(re.search(i + r" = (0x[0-9A-F]+|\d+)", read(SRC, "game/options.h"))[1], 0)
    check(ids[name] == used, f"option {name} = {used:#x}")
print("ALL OK" if not bad else f"{bad} WRONG")
sys.exit(bool(bad))
