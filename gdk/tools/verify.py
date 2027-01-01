"""Checks a version's facts against its exe image alone, offline: signatures (one match each), the exact
build, ECS component hashes, option ids, vtables. Exit code 1 when anything is wrong. The first thing to run for a new version;
gdk/tools/enginetest.bat then runs the game's own functions.
  python -E gdk/tools/verify.py <version> <image.bin>      (image.bin: gdk/tools/image.py)"""
import glob, json, os, re, struct, sys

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

# ---- Third Person Nametag writes over this jump
jump = int(re.search(r"kNameTagOwnPlayerJump = (\d+)", read(FACTS, "sigs.h"))[1])
at = [m.start() for m in re.finditer(re.escape(bytes.fromhex(next(p for n, p, _ in defs if n == "NameTagOwnPlayer"))), code)]
check(len(at) == 1 and code[at[0] + jump:at[0] + jump + 2] == b"\x74\xDA", "kNameTagOwnPlayerJump is the je")

# ---- offsets.h: vtables point into code, the fog range is one function that gets called
off = {n: int(v, 0) for n, v in re.findall(r"(k\w+) = (0x[0-9A-Fa-f]+|\d+)", read(FACTS, "offsets.h"))}
for name in [n for n in off if n.endswith("Vtable")]:
    slot = {"kFrameVtable": off["kFrameSlot"], "kClientInstanceVtable": off["kGetLocalPlayer"]}.get(name, 1)
    check(all(pointers(off[name], s) for s in ((0,) if name == "kBlockMaterialVtable" else (0, slot))), f"{name} {off[name]:#x}: slot {slot} is code")
first, last = off["kSetupFogFirst"], off["kSetupFogLast"]
data = memoryview(code)
def calls(target):  # is there a direct call to it?
    at = code.find(b"\xE8", max(text[0], target - (1 << 24)))
    while 0 <= at < min(target + (1 << 24), text[1] - 5):
        if at + 5 + struct.unpack_from("<i", data, at + 1)[0] == target: return True
        at = code.find(b"\xE8", at + 1)
    return False
check(calls(first) and 0x200 < last - first < 0x4000, "kSetupFogFirst is a function that gets called, kSetupFogLast its end")
# Fog writes after it: it has to be the one with the last word, which limits start (+0x43C) to the vanilla one (+0x418: minss xmm,[reg+0x418])
check(re.search(rb"\xF3\x0F\x5D[\x80-\xBF]\x18\x04\x00\x00", code[first:last]) is not None, "kSetupFogFirst limits the fog's start")

# ---- the drawText the hook sits on is the one the game's text controls call (mov rax,[rax+slot*8] or mov r10,[rcx+slot*8] in TextComponent::render)
pattern = next(p for n, p, _ in defs if n == "TextComponentRender")
at = re.search(b"".join(b"." if t[0] == "?" else re.escape(bytes([int(t, 16)])) for t in pattern.split()), code, re.S).start()
slots = {m[1][0] // 8 for m in re.finditer(rb"(?:\x48\x8b\x40|\x4c\x8b\x51)([\x18-\x78])", code[at:code.find(b"\xCC\xCC\xCC", at)])}
check(off["kUiDrawText"] in slots, f"text controls draw through slot {off['kUiDrawText']} (they call {sorted(slots)})")

# ---- the renderer's depth image: postReset makes its view (CreateDepthStencilView = device slot 21), then loads it again for a barrier to
# DEPTH_WRITE; the functions around read the renderer from the global
d = off["kRendererDepth"]
reset = [m.start() for m in re.finditer(rb"\x48\x8B\x80\xA8\x00\x00\x00.{3,24}?\x48\x8B\x46" + bytes([d]) + rb"\x48\x85\xC0\x74.\x48\x8B\x8E.{0,72}?\x10\x00\x00\x00", code, re.S)]
near = code[reset[0] - 0x10000:reset[0] + 0x10000] if reset else b""
uses = sum(reset[0] - 0x10000 + m.start() + 7 + struct.unpack("<i", m[1])[0] == off["kRenderer"] for m in re.finditer(rb"\x48\x8B[\x05\x0D](.{4})", near, re.S))
check(len(reset) == 1 and uses > 10, f"kRenderer {off['kRenderer']:#x}: {uses} uses around postReset, depth image at +{d:#x} ({len(reset)} match)")

# ---- client.json: where the game's rendererCreate gives Direct3D 11 (1) and 12 (2) their points (shared/Launcher/DirectX.cs)
at = int(json.loads(read(os.path.join(ROOT, sys.argv[1]), "client.json"))["rendererChoice"], 16)
points = lambda kind: b"\x83\x38" + bytes([kind]) + b"\xB8\xE9\x03\x00\x00\xBF\x01\x00\x00\x00"
found = [img.find(points(kind)) for kind in (1, 2)]
check(found == [at, at + 0xE1] and all(img.count(points(kind)) == 1 for kind in (1, 2)), f"rendererChoice {at:#x}: Direct3D 11, and 12 at +0xe1")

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
# IntOption::set and the others: after the listeners, the save callback (+8 -> it) is called with a bool that is false
saves = re.findall(rb"\x48\x8B[\x46\x47\x43]\x08\x48\x8B\x88(....)\x48\x85\xC9\x74.\xC6\x44\x24.\x00\x48\x8B\x01\x48\x8B\x40\x10", code, re.S)
check(len(saves) > 20 and set(saves) == {struct.pack("<I", off["kOptionSave"])}, f"kOptionSave {off['kOptionSave']:#x} in {len(saves)} option setters {[s.hex() for s in set(saves)]}")
around = code[reset[0] - 0x800:reset[0] + 0x400] if reset else b""
check(b"\x48\x8D\xBE" + struct.pack("<I", off["kRendererFrames"]) in around and b"\x48\x83\xC3\x68" in around, f"kRendererFrames {off['kRendererFrames']:#x}, 0x68 each, in postReset")
check(b"\x48\x8B\x4E" + bytes([off["kRendererDsvHeap"]]) in around, "kRendererDsvHeap in postReset")
check(len(re.findall(rb"\x4C\x8D\xA1" + re.escape(struct.pack("<I", off["kRendererTextures"])) + rb".{0,60}?\x69.\xB8\x00\x00\x00", code, re.S)) > 0, f"kRendererTextures {off['kRendererTextures']:#x}, 0xb8 each, in createTexture")
resize = re.findall(rb"\x48\x8B\x8E(....)\x44\x8B\x96(....)\x44\x8B\x9E....\x44\x8B\x8E....\x44\x8B\x86....\x8B\x96....\x48\x8B\x01\x48\x8B\x80\x38\x01\x00\x00", code, re.S)
check(resize == [(struct.pack("<I", off["kRendererSwap"]), struct.pack("<I", off["kRendererSwapFlags"]))], f"kRendererSwap {off['kRendererSwap']:#x}, kRendererSwapFlags {off['kRendererSwapFlags']:#x} in updateResolution's ResizeBuffers1 call")
check(len(re.findall(rb"\x8B\x8E" + re.escape(struct.pack("<I", off["kRendererResolution"])) + rb"\x33\x0F\x8B\x57\x04\x33\x96" + re.escape(struct.pack("<I", off["kRendererResolution"] + 4)), code)) == 1, f"kRendererResolution {off['kRendererResolution']:#x} compared in updateResolution")
# The same in the D3D11 renderer (submit): swap chain, a constant for the flags, the size it compares with, the global.
at = [m for m in re.finditer(rb"[\x49\x48]\x8B(?:\x8C\x24|\x8F)(....)(?:(?!\x48\x8B\x40\x68).){0,40}\x48\x8B\x40\x68\x44\x89\x54\x24\x20\xC7\x44\x24\x28(\x02\x00\x00\x00)", code, re.S)]
sub = code[at[0].start() - 0x500:at[0].start() + 0x600] if at else b""
globs = {at[0].start() - 0x500 + m.start() + 7 + struct.unpack("<i", m[1])[0] for m in re.finditer(rb"\x48\x8B\x05(....)\x4C\x8B[\xB0-\xBF]\x50\x03\x00\x00", sub, re.S)}
check(len(at) == 1 and at[0][1] == struct.pack("<I", off["kRenderer11Swap"]) and at[0].start(2) == off["kRenderer11SwapFlags"], f"kRenderer11Swap {off['kRenderer11Swap']:#x}, kRenderer11SwapFlags {off['kRenderer11SwapFlags']:#x} in the D3D11 renderer's ResizeBuffers call ({len(at)} match)")
check(globs == {off["kRenderer11"]}, f"kRenderer11 {off['kRenderer11']:#x} read in the same function {[hex(g) for g in globs]}")
res = struct.pack("<I", off["kRenderer11Resolution"])
check(re.search(rb"\x8B(?:\x87|\x84\x24)" + re.escape(res) + rb"[\x41-\x45]?\x3B", sub, re.S) is not None, f"kRenderer11Resolution {off['kRenderer11Resolution']:#x} compared there")
# The pack query behind the name: registered as std::function (its vtable first, slot 2 = the call), then the name. The neighbours look alike.
name = img.find(b"\0query.item_is_charged\0") + 1
lea = lambda at: at + 7 + struct.unpack_from("<i", img, at + 3)[0]
uses = [m.start() for m in re.finditer(rb"\x48\x8D\x05", code) if lea(m.start()) == name]
calls = [lea(m.start() + uses[0] - 0x60) for m in re.finditer(rb"\x48\x8D\x05", img[uses[0] - 0x60:uses[0]])] if uses else []
fn = [struct.unpack_from("<Q", img, t + 16)[0] - BASE for t in calls]
rx = b"".join(b"." if t[0] == "?" else re.escape(bytes([int(t, 16)])) for t in dict((n, p) for n, p, _ in defs)["ItemIsCharged"].split())
check(bool(fn) and [m.start() for m in re.finditer(rx, code, re.S)] == [fn[-1]], f"ItemIsCharged is the function registered as query.item_is_charged ({fn[-1]:#x})" if fn else "query.item_is_charged not found")
# Resource Packs: the UI checks, including the handlers registered under Minecraft's FNV-1a hashes for moving,
# sorting and configuring packs.
def resource_packs():
    def slot_target(vt, slot):
        return struct.unpack_from("<Q", img, vt + slot * 8)[0] - BASE

    checks = [int(x, 16) for x in re.findall(r"0x[\da-fA-F]+", re.search(
        r"kPackChecks\[\] = \{([^}]+)", read(FACTS, "offsets.h"))[1])]
    check(len(set(checks)) == 6, "six distinct pack UI checks")
    for site in checks:
        check(img[site-15:site-12] == b"\x48\x8b\x80" and img[site-8:site-6] == b"\xff\x15"
              and img[site-2:site] == b"\x84\xc0" and (img[site] == 0x74 or img[site:site+2] == b"\x0f\x84"),
              f"pack screen virtual call and test at {site:#x}")
    for key, site in zip(("#can_move", "#can_sort_up", "#can_sort_down", "#has_pack_settings"), checks[2:]):
        h = 0x811c9dc5
        for ch in key.encode():
            h = ((h ^ ch) * 16777619) & 0xffffffff
        found = False
        for match in re.finditer(re.escape(struct.pack("<I", h)), img):
            pos = match.start()
            at = img.rfind(b"\x48\x8d\x05", pos - 38, pos)
            if at < 0: continue
            vt = at + 7 + struct.unpack_from("<i", img, at + 3)[0]
            if 0 < vt < len(img) - 24 and 0 < site - slot_target(vt, 2) < 0x200:
                found = True
                break
        check(found, f"resource pack binding {key} at {site:#x}")
    at = off["kPackPageTick"]
    near = img[at:at + 0x7D0]
    check(all(re.search(rb"\x48\x8B[\x80-\xBF]" + re.escape(struct.pack("<I", off[k])), near, re.S) for k in ("kPackViewSelected", "kPackViewAvailable")),
          "pack page tick reads its two views")
    check(slot_target(off["kPackSourceVtable"], 3) == off["kSavePackList"] and img[off["kSavePackList"]:off["kSavePackList"]+3] == b"\x31\xD2\xE9",
          "the pack list's save()")
    at = off["kPackOptionsCheck"]
    game = bytes(int(x, 16) for x in re.search(r"kPackOptionsGame\[\] = \{([^}]+)", read(FACTS, "offsets.h"))[1].split(","))
    question = img[checks[0]-15:checks[0]-8]  # the lists' virtual call: "outside a world?"
    if len(game) == 3:  # jmp rdx, the frame is gone already; no answer for a pack without subpacks comes after it
        ok = question in img[at-0x18:at] and img[at-1:at] == b"\x5E" and img[at+3:at+5] == b"\x31\xC0"
    else:
        ok = img[at-2:at] == b"\x74\x3A" and question in img[at:at+0x40]
    check(ok and img[at:at+len(game)] == game, "pack settings window: slider only outside a world")
    flag = struct.pack("<I", off["kPackPageCheck"])
    check(b"\x80\xB8" + flag + b"\x01" in img[off["kPackPageTick"]:off["kPackPageTick"] + 0x7D0], "pack page tick reads its check flag")
    ret = off["kPackComposeReturn"]
    check(img[ret-10:ret-6] == b"\x48\x8b\x40\x10" and img[ret:ret+3] == b"\x41\x20\xc6",
          "pack composition consults the listener")
    check(img[off["kPackInvalid"]:off["kPackInvalid"]+8] == bytes.fromhex("55 41 57 41 56 41 55 41"),
          "MinecraftGame pack listener prologue")
    check(img[off["kLoadSavedPacks"]:off["kLoadSavedPacks"]+10] == bytes.fromhex("55 41 57 41 56 41 54 56 57 53"),
          "saved global pack loader prologue")
    check(off["kGetPackLevel"] in [slot_target(off["kClientInstanceVtable"], s) for s in range(0x478 // 8, 0x550 // 8)],
          "pack level getter")
    # The game's own terrain atlas callback: BlockGraphics::reloadBlockTextures(manager, experiments), then a refresh per client.
    sites = [m.start() for m in re.finditer(rb"\xE8", code, re.S) if m.start() + 5 + struct.unpack_from("<i", code, m.start() + 1)[0] == off["kReloadBlockTextures"]] if code[:1] else []
    ok = False
    for at in sites:
        near = code[at - 0x20:at]
        if (struct.pack("<I", 8 * off["kLevelDataSlot"]) in near and struct.pack("<I", off["kLevelExperiments"]) in near and
                struct.pack("<I", off["kPackManager"]) in near):
            vt = code.index(b"\x48\x8D\x05", at)  # the callback's vtable
            ok = vt - at < 0x10 and slot_target(vt + 7 + struct.unpack_from("<i", code, vt + 3)[0], 2) == off["kRefreshClientTerrain"]
    check(ok, "atlas reload arguments and terrain callback")
    reset = struct.pack("<Q", BASE + off["kCameraDeviceLost"])
    check(any(slot_target(m.start() - 8 * off["kCameraDeviceLostSlot"], 0) > 0 for m in re.finditer(re.escape(reset), img)), "terrain camera mesh reset slot")
    at = off["kPackComposeReturn"]
    check(0 < at - off["kComposePacks"] < 0x80 and img[off["kComposePacks"]:off["kComposePacks"]+2] == b"\x55\x41", "kComposePacks asks the listeners")
    near = img[off["kPackInvalid"]:off["kPackInvalid"] + 0x300]
    check(b"\x48\x8B\x86" + struct.pack("<I", off["kLoadManager"] - 0xC0) + b"\x80\x78\x48\x01" in near, "kLoadManager flushed before a reload")
    check(img[off["kLoadsDone"]:off["kLoadsDone"]+18] == bytes.fromhex("41 56 56 57 53 48 83 EC 28 89 D6 48 89 CF 4C 8B 71 70"), "kLoadsDone(manager, kind)")
    near = img[off["kRefreshClientTerrain"]:off["kRefreshClientTerrain"] + 0x90]
    check(b"\x48\x8B\x70" + bytes([off["kChunkCoordinators"]]) in near, "kChunkCoordinators walked by the terrain refresh")
if "kPackOptionsCheck" in off:
    resource_packs()
check(struct.unpack_from("<Q", img, off["kPackRepositoryVtable"] + 8 * off["kRefreshPacksSlot"])[0] - BASE == off["kRefreshPacks"], "refreshPacks in its slot")
check(re.search(rb"\x48\x8B[\x88-\x8F]" + re.escape(struct.pack("<I", off["kPackRepository"])) + rb"\x48\x8B\x01\x48\x8B\x80" +
                re.escape(struct.pack("<I", 8 * off["kRefreshPacksSlot"])), img) is not None, "kPackRepository: the game calls refreshPacks on it")
def pack_folders():
    u32 = lambda x: struct.pack("<I", x)
    slot = lambda vt, n: struct.unpack_from("<Q", img, vt + 8 * n)[0] - BASE
    near = img[slot(off["kPackRepositoryVtable"], 5):][:0xC0] # getResourcePacksByUUID walks the list
    check(b"\x48\x8B\x41" + bytes([off["kPackList"]]) in near and b"\x48\x83\xC3" + bytes([off["kPackListStride"]]) in near and
          b"\x48\x8B\x43\x10\x48\x8B\x08\x48\x8B\x49\x08\x48\x8B\x09\x48\x8B\x91" + u32(off["kManifestId"]) in near, "pack list and manifest id")
    near = img[slot(off["kPackRepositoryVtable"], 17):][:0x200] # addCachedResourcePacks hands the factory to the sources
    check(re.search(rb"\x48\x8B[\x96\xBE]" + re.escape(u32(off["kPackFactory"])), near) is not None, "kPackFactory")
    check(img.find(struct.pack("<Q", BASE + off["kGetDirectorySource"])) > 0, "kGetDirectorySource in a table")
    near = img[off["kGetDirectorySource"]:][:0x1C0]
    check(b"\x4C\x8B\xA6" + u32(off["kDirectorySources"]) in near and b"\x48\x8B\x48" + bytes([off["kSourcePath"]]) in near, "folder sources and their path")
    ctor = [m.start() for m in re.finditer(rb"\x41\xC6\x46" + bytes([off["kSourceLoaded"]]) + rb"\x00\x0F\xB6\x43\x2A", img)]
    check(len(ctor) == 1 and any(ctor[0] - 0x180 + m.start() + 7 + struct.unpack("<i", m[1])[0] == off["kDirectorySourceVtable"]
          for m in re.finditer(rb"\x48\x8D[\x05\x0D](....)", img[ctor[0] - 0x180:ctor[0]], re.S)), "a new folder source is not loaded yet")
    flag = bytes([off["kSourceLoaded"]])
    check(re.search(rb"\x80\x7F" + re.escape(flag) + rb"\x01(?:\x75.|\x0F\x85....)\x22[\x47\x57]" + bytes([flag[0] + 1]), img, re.S) is not None,
          "kSourceLoaded: a loaded folder is skipped")
pack_folders()
print("ALL OK" if not bad else f"{bad} WRONG")
sys.exit(bool(bad))
