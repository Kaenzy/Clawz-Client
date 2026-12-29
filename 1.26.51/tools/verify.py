"""Checks what the client assumes about the game against the real 1.26.51.1 exe image and its PDB, offline:
signatures (one match each, and the function they lead to), class offsets, vtable slots, ECS component
hashes, option ids, the build's debug GUID. Exit code 1 when anything is wrong.
  python -E tools/verify.py <symbols.pdb> image.bin      (image.bin: tools/image.py)"""
import glob, os, re, struct, sys
import gamepdb

HERE = os.path.dirname(os.path.abspath(__file__))
SRC, FACTS = os.path.join(HERE, "..", "..", "gdk", "Dll", "src"), os.path.join(HERE, "..", "Dll", "src")
BASE, TEXT_END, RDATA, RDATA_END = 0x140000000, 0xE5A6C00, 0xE5A7000, 0x117D9B5C
img = open(sys.argv[2], "rb").read()
pub = gamepdb.publics()
bad = 0

def check(ok, what):
    global bad
    bad += not ok
    print(("ok    " if ok else "WRONG ") + what)

def read(path):
    return open(os.path.join(SRC if "/" in path else FACTS, path), encoding="utf-8-sig").read()

# ---- signatures. Expected function by signature name; None = the PDB has no name for it (static / internal).
EXPECT = {
    "OptionsGetGamma": None, "OptionsGetPerspective": None, "OptionsGetHideHand": None,
    "LevelRendererRenderLevel": "?renderLevel@LevelRenderer@@", "LocalPlayerApplyTurnDelta": "?_applyTurnDelta@LocalPlayer@@",
    "UpdatePlayerFromCamera": None, "DimensionGetTimeOfDay": "?getTimeOfDay@Dimension@@", "DimensionTick": "?tick@Dimension@@",
    "ActorGetEffect": None, "FogUpdate": "?setupFog@LevelRendererCamera@@", "GetOverlayColor": None, "BatchedHurtTint": None,
    "SkyDescriptionInsert": None, "ActorDither": "?isDitheringEnabled@ActorRenderer@@", "RenderPlayerModelGate": None,
    "RenderOutlineSelection": "?_renderOutlineSelection@LevelRendererPlayer@@", "PlayerAttack": "?attack@Player@@",
    "ClientLevelSubTick": "?_subTick@ClientLevel@@", "HudCursorRender": "?render@HudCursorRenderer@@",
    "ScreenViewRender": "?render@ScreenView@@", "ScreenViewResized": None, "TextComponentRender": "?render@TextComponent@@", "SpriteComponentRender": "?render@SpriteComponent@@", "ItemInHandRender": "?renderFirstPerson@ItemInHandRenderer@@",
    "ItemInHandRenderItem": "?renderItem@ItemInHandRenderer@@", "MobSwingDuration": "?getModifiedSwingDuration@Mob@@",
    "DamageBobParameters": "?tryGetDamageBobParameters@VanillaCameraAPI@@", "RakPeerGetStatistics": None, "BatchedDeathTint": None, "FirstPersonFire": None, "FirstPersonFireDrop": None,
    "LightBuildImage": "?buildImage@BaseLightTextureImageBuilder@@", "LightBuildImageSplit": "?buildImageSplit@BaseLightTextureImageBuilder@@",
    "BobHurt": "?bobHurt@LevelRendererPlayer@@",
    "HandleText": "?handle@ClientNetworkHandler@@UEAAXAEBVNetworkIdentifier@@AEBVTextPacket@@", "HandleTitle": "?handle@ClientNetworkHandler@@UEAAXAEBVNetworkIdentifier@@AEBVSetTitlePacket@@",
    "HandleChangeDimension": "?handle@LegacyClientNetworkHandler@@UEAAXAEBVNetworkIdentifier@@AEBVChangeDimensionPacket@@", "TypedCommand": None, "PlayerSkinPacketCtor": "??0PlayerSkinPacket@@QEAA@XZ", "HandlePlayerSkin": "?handle@LegacyClientNetworkHandler@@UEAAXAEBVNetworkIdentifier@@AEBVPlayerSkinPacket@@", "PlayerUpdateSkin": "?updateSkin@Player@@", "FillPersonaJson": "?_fillPersonaJson@BaseConnectionRequest@@", "OffhandPush": None,
}

def find(pattern, rel):
    rx = b"".join(b"." if t[0] == "?" else re.escape(bytes([int(t, 16)])) for t in pattern.split())
    hits = [m.start() for m in re.finditer(rx, img, re.S)]
    if rel is None: return hits, set(hits)
    return hits, {h + int(rel) + 4 + struct.unpack_from("<i", img, h + int(rel))[0] for h in hits}

def report(name, pattern, rel, expect=None):
    hits, targets = find(pattern, rel)
    names = pub.get(next(iter(targets)), []) if len(targets) == 1 else []
    ok = len(targets) == 1 and (len(hits) == 1 or rel is not None) and (not expect or any(n.startswith(expect) for n in names))
    check(ok, f"sig {name}: {len(hits)} match(es) -> {[hex(t) for t in targets][:3]} {(names or ['(no name in the PDB)'])[0][:90]}")

sigs = read("sigs.h")
used = "".join(open(p, encoding="utf-8-sig").read() for p in glob.glob(SRC + "/**/*.cpp", recursive=True))
for m in re.finditer(r'Def\s+(\w+)\{"[^"]+",\s*"([^"]+)"(?:,\s*(\d+))?\}', sigs):
    if "Sigs::" + m[1] in used: report(m[1], m[2], m[3], EXPECT.get(m[1]))
    else: print("unused sig", m[1])
for p in glob.glob(SRC + "/**/*.cpp", recursive=True):
    for m in re.finditer(r'"([^"]{3,60})",\s*"((?:[0-9A-F?]{1,2} ){6,}[0-9A-F?]{1,2})"(?:,\s*(\d+))?', open(p, encoding="utf-8-sig").read()):
        report(m[1], m[2], m[3])

# ---- class offsets the client uses
FIELDS = """Actor 1c8 mDimension|Actor 1d8 mLevel|Mob 40c mAttackAnim|Mob 450 mOAttackAnim|Player 5b8 mInventory|Player aa0 mGameMode
Player ab0 mSkin|Player bc0 mName|PlayerInventory 10 mSelected|PlayerInventory b8 mInventory|GameMode 24 mDestroyProgress
ItemStackBase 8 mItem|ItemStackBase 18 mBlock|ItemStackBase 20 mAuxValue|ItemStackBase 22 mCount|Item d0 mRawNameId
ActorEquipmentComponent 8 mArmor|Block 68 mBlockType|HitResult 18 mType|HitResult 1c mFacing|Dimension 1a0 mId|Dimension 1e8 mWeather
LevelRendererPlayer 42c mCurrentDistanceFog|LevelRendererPlayer 10f0 mOutlineSelectionMaterial
LevelRendererPlayer f18 mRenderingParameters|PlayerRenderingParameters 40 mProjection|LevelRendererPlayer 660 mCameraTargetPos|LevelRendererPlayer 654 mCameraPos|ScreenContext 30 currentShaderColor|ScreenContext b8 tessellator
Tessellator 1cc mPostTransformOffset|Minecraft e0 mSimTimer|Timer 8 mAlpha|ScreenView 50 mVisualTree|ScreenView 40 mController|ClientInstanceScreenController d48 mClientInstanceScreenModel|PlayerListEntry 18 mName|PlayerListEntry 80 mSkin
SerializedSkinImpl a0 mSkinImage|Level 4d8 mPlayerListManager|IVanillaCameraAPI::DamageBobParameters 8 mDamageCountdownRemaining
MinecraftCamera::CameraDirectLookComponent 0 mYaw|MinecraftCamera::CameraDirectLookComponent 4 mPitch
MinecraftCamera::CameraOrbitComponent 24 mCurrentSpherical|MinecraftCamera::CameraOrbitComponent 30 mIdealSpherical
MinecraftCamera::CameraOrbitComponent 3c mAzimuthVelocity|MinecraftCamera::CameraComponent 30 mOrientation
FogDistanceSetting 10 mStart|FogDistanceSetting 14 mEnd|LevelRendererPlayer 414 mBaseFogEnd|RenderParams 38 mActor|EntityRegistry 30 mRegistry
mce::MeshContext 8 camera|mce::Camera 40 worldMatrixStack|MatrixStack 38 _isDirty|GuiData 40 mScreenSizeData
ScreenSizeData 10 clientUIScreenSize|GuiData 5c mGuiScale|UIControl 10 mCachedPosition|UIControl 40 mParentRelativePosition|UIControl 48 mSize
MinecraftUIRenderContext 10 mScreenContext|BaseActorRenderContext 28 mScreenContext|ItemActor 3b0 mItem|LevelRenderer 468 mLevelRendererPlayer
Weather 34 mOldRainLevel|Weather 38 mRainLevel|Weather 40 mOldLightningLevel|Weather 44 mLightningLevel|FloatOption 18 mValue|IntOption 18 mValue
Option 8 mImpl|Option::Impl 238 mOverrideSource|Social::GameConnectionInfo 8 mHostIpAddress|Social::GameConnectionInfo 28 mUnresolvedUrl
Social::GameConnectionInfo 8c mPort|Social::GameConnectionInfo d0 mThirdPartyServerInfo|ClientNetworkSystem 20 NetworkSystem
Mob 418 mBuiltInMobComponents|BuiltInMobComponents 10 mMobHurtTimeComponent|WebRTCNetworkPeer 58 mNetherNetNetworkStatus|NetworkPeer::NetworkStatus 8 mCurrentPing|NetworkPeer::NetworkStatus 1c mCurrentPacketLoss|NetworkSystem d8 mRemoteConnector|NetworkSystem a0 mConnections|NetworkConnection 118 mPeer|BaseLightData 24 mNightvisionActive|BaseLightData 28 mNightvisionScale|ItemInUseComponent 8 mDuration|MovementInterpolatorComponent 18 mPositionSteps
SerializedSkinImpl 0 mId|SerializedSkinImpl 60 mResourcePatch|SerializedSkinImpl 80 mDefaultGeometryName|SerializedSkinImpl 118 mGeometryData
SerializedSkinImpl 148 mGeometryDataMutable|TextPacketPayload 70 mBody|TextPacketPayload::MessageOnly 8 mMessage|TextPacketPayload::AuthorAndMessage 28 mMessage|TextPacketPayload::MessageAndParams 8 mMessage|SetTitlePacketPayload 8 mTitleText|ChangeDimensionPacketPayload 0 mDimensionId|mce::Image 4 mWidth|mce::Image 8 mHeight|mce::Image 18 mImageBytes|Json::Value 8 type_"""
rows = [r.split() for r in FIELDS.replace("\n", "|").split("|")]
layout = gamepdb.layouts({r[0] for r in rows} | {"LevelRendererCamera", "LevelRendererPlayer", "Actor"})
def all_fields(cls, base=0, depth=0):
    for o, ty, nm in layout.get(cls, (0, []))[1]:
        yield base + o, ty, nm
        if ty == "BASE":
            if nm not in layout: layout.update(gamepdb.layouts([nm]))
            if depth < 5: yield from all_fields(nm, base + o, depth + 1)
for cls, offset, name in rows:
    at = [o for o, _, n in all_fields(cls) if n == name]
    check(int(offset, 16) in at, f"field {cls} +0x{offset} {name}" + ("" if int(offset, 16) in at else f" (PDB: {[hex(a) for a in at]})"))

def fnv(s):
    h = 0x811C9DC5
    for c in s.encode(): h = ((h ^ c) * 0x1000193) & 0xFFFFFFFF
    return h

# ---- vtable slots: a named function sits in that slot of some vtable
def slots(prefix):
    out = set()
    for rva, names in pub.items():
        if not any(n.startswith(prefix) for n in names): continue
        ref = struct.pack("<Q", BASE + rva)
        i = img.find(ref, RDATA, RDATA_END)
        while i >= 0:
            s = i
            while BASE + 0x1000 <= struct.unpack_from("<Q", img, s - 8)[0] < BASE + TEXT_END: s -= 8
            if i % 8 == 0: out.add((i - s) // 8)
            i = img.find(ref, i + 1, RDATA_END)
    return out
for prefix, slot in (("?getRuntimeActorList@", 0x145), ("?getOutline@BlockType@@", 8), ("?getMaxDamage@Item@@", 0x24),
                     ("?getItem@SimpleContainer@@", 7), ("?drawImage@MinecraftUIRenderContext@@", 7), ("?drawText@MinecraftUIRenderContext@@", 5),
                     ("?beginSharedMeshBatch@MinecraftUIRenderContext@@", 10), ("?getConnectedGameInfo@RakNetConnector@@", 3)):
    got = slots(prefix)
    check(slot in got, f"slot {slot:#x} {prefix} (found {[hex(g) for g in sorted(got)][:6]})")
check(struct.pack("<I", fnv("ItemInUseComponent")) in img[0x1EDE80:0x1EDEE0] and img[0x1EDF58:0x1EDF5D] == bytes.fromhex("428b440108"),
      "slot 0x93 Player: ItemInUseComponent mDuration (+8)")
check(img[0x117D5C0:0x117D5C0 + 8] == bytes.fromhex("488b81e8010000c3"), "slot 0x14f Level::getHitResult returns *(this + 0x1e8)")

# ---- ECS hashes (FNV-1a of the component's full name) and the ids of options
for m in re.finditer(r"struct (\w+) : IEntityComponent\s*\{\s*static constexpr uint32_t type_hash = (0x[0-9A-Fa-f]+)", read("game/ecs.h")):
    want = int(m[2], 16)
    check(want in (fnv(m[1]), fnv("MinecraftCamera::" + m[1])) and struct.pack("<I", want) in img, f"component {m[1]} {m[2]}")
TABLE = 0xE95FA30  # magic_enum names of OptionID: {ptr, length}
wrong = []
for line in open(os.path.join(HERE, "..", "facts", "optionids.txt"), encoding="utf-8"):
    m = re.match(r"(0x[0-9a-f]+) (\S+)", line)
    if m:
        p, n = struct.unpack_from("<QQ", img, TABLE + int(m[1], 16) * 16)
        if n > 99 or img[p - BASE:p - BASE + n].decode("latin1") != m[2]: wrong.append(m[0])
check(not wrong, f"option ids in facts/optionids.txt {wrong[:5]}")

# ---- the build check in game/build.h
m = re.search(r"kDebugId = (0x[0-9A-Fa-f]+).*?kDebugGuid\[16\] = \{([^}]+)\}", read("build.h"), re.S)
guid = bytes(int(x, 16) for x in m[2].split(","))
rva = int(m[1], 16)
check(img[rva:rva + 4] == b"RSDS" and img[rva + 4:rva + 20] == guid == gamepdb.guid, f"debug GUID {guid.hex()} at {rva:#x}")
print("ALL OK" if not bad else f"{bad} WRONG")
sys.exit(bool(bad))
