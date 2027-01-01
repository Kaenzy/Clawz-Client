#pragma once
// Offsets, vtable slots and addresses of Minecraft Bedrock 1.26.51.1.
// Everything gdk\Dll\src reads that can move between versions is here (code signatures: sigs.h, exact build: build.h).
#include <cstddef>
#include <cstdint>

#define CLAWZ_RAKNET 1        // the client can join over RakNet (Ping, Server Info read its peer)
#define CLAWZ_SWING_HAND 0    // Mob::getModifiedSwingDuration(Mob*[, hand])
#define CLAWZ_COLOR_FLOATS 0  // Tessellator::color(tess, const Color&) or (tess, r, g, b, a)
#define CLAWZ_STRING_VARIANT 0 // HashedString / Item name: std::string, or a variant with a string view
#define CLAWZ_PACK_SWITCH 1    // Resource Packs: the list in Settings can be changed in a world

namespace Off
{
    // ResourcePackRepository (MinecraftGame member): refreshPacks reads the pack folders again.
    constexpr uintptr_t kPackRepository = 0x768, kPackRepositoryVtable = 0xE7B7F90;
    constexpr uintptr_t kRefreshPacksSlot = 35, kRefreshPacks = 0x14D70B0;
    // Its list of packs (shared_ptr pairs, ResourcePack at +0x10 -> Pack -> manifest), and PackSourceFactory with one source per pack folder.
    constexpr uintptr_t kPackList = 0x38, kPackListStride = 0x20, kManifestId = 0x150;
    constexpr uintptr_t kPackFactory = 0x150, kGetDirectorySourceSlot = 8, kGetDirectorySource = 0xA42EA0, kDirectorySources = 0x80;
    constexpr uintptr_t kDirectorySourceVtable = 0xE77E960, kSourcePath = 0x30, kSourceLoaded = 0x52; // refreshPacks skips a loaded one
    // Resource Packs in a world: facts in RENDERING.md, checked by gdk\tools\verify.py.
    constexpr uintptr_t kLoadSavedPacks = 0x773030, kPackManager = 0x218;
    constexpr uintptr_t kPackManagerVtable = 0xE7B7F10, kMinecraftGameVtable = 0xE76E2D0;
    constexpr uintptr_t kPackDirty = 0xE9;
    // MinecraftGame terrain atlas callback.
    constexpr uintptr_t kGetPackLevel = 0x5DC2560, kLevelDataSlot = 173;
    constexpr uintptr_t kGetPackLevelData = 0x1179960, kLevelExperiments = 0x158;
    constexpr uintptr_t kReloadBlockTextures = 0x601CBA0, kRefreshClientTerrain = 0x88D370;
    constexpr uintptr_t kClearGraphicsCache = 0x5DC46C0, kPackRenderer = 0x1C0;
    constexpr uintptr_t kCameraDeviceLost = 0x4671C30, kCameraDeviceLostSlot = 5;
    // ClientBlockPipeline materials and the terrain atlas (see RENDERING.md).
    constexpr uintptr_t kTerrainAtlas = 0x1428, kAtlasItems = 0x18, kAtlasRows = 0x58;
    constexpr uintptr_t kSchematics = 0x238, kMaterials = 0x58, kBlockMaterialVtable = 0xE8E01A0;
    constexpr uintptr_t kBlockRegistry = 0x1B8, kRegistryType = 0x50, kBlockStates = 0x228, kTypeComponents = 0x30;
    constexpr uintptr_t kBlockModelId = 0x11E47D44, kBlockMaterialId = 0x11DB3FF0;
    constexpr uintptr_t kInstanceTexture = 0x40, kInstanceMaterial = 0x68, kMaterialUVs = 0x18;
    constexpr uintptr_t kTextureUVSize = 0x60, kTextureUVIndex = 0x5C;
    // Global Resources: two actions, move, up, down, available.
    constexpr uintptr_t kPackChecks[] = {0x5036712, 0x50BEEE3, 0x50C6421, 0x50C69A1, 0x50C6BC1, 0x50CA3E7};
    constexpr uintptr_t kPackOptionsCheck = 0x22C7424; // PackSettingsScreenController, #has_content_tiering: its jump to the same question
    constexpr uint8_t kPackOptionsGame[] = {0x48, 0xFF, 0xE2}, kPackOptionsOurs[] = {0xB0, 0x01, 0xC3}; // jmp rdx -> mov al,1; ret
    // The game's check for errors in packs: page asks for one, PackContentItem's state (1 = checking, 2 = done), its loads.
    constexpr uintptr_t kPackPageCheck = 0xE19, kPackItemCheck = 0x308;
    constexpr unsigned kPackCheckLoads[] = {0x11, 0x12};
    // ResourcePacksScreenController: tick, its two ContentViews (items: vector of shared_ptr<PackContentItem>).
    constexpr uintptr_t kPackPageTick = 0x5032DF0, kPackViewSelected = 0xD68, kPackViewAvailable = 0xD70, kPackViewItems = 0x28;
    // PackManagerContentSource: save(), its data (path std::string first); PackContentItem -> its source.
    constexpr uintptr_t kPackSourceVtable = 0xE7C6D50, kSavePackList = 0x18ADB70, kPackSourceData = 0x38, kPackItemSource = 0x88;
    constexpr uintptr_t kPackComposeReturn = 0x14C9051, kPackInvalid = 0x824200;
    constexpr uintptr_t kComposePacks = 0x14C9010; // _composeFullStack(manager)
    // ResourceLoadManager (MinecraftGame member) and its "all tasks of this kind are done" (manager, kind).
    constexpr uintptr_t kLoadManager = 0x690, kLoadsDone = 0x192FC80;
    // LevelRenderer: list of RenderChunkCoordinators (node +0x18); its map of RenderChunkShared: build state, mesh.
    constexpr uintptr_t kChunkCoordinators = 0x30, kChunkMap = 0x20, kChunkIdle = 0x4, kChunkMesh = 0x28;

    // Vtables and addresses (RVA)
    constexpr uintptr_t kClientInstanceVtable = 0xE9731B0; // 423 slots, slot 3 = ClientInstance::init
    // Called once per frame; its `this` is ClientInstance + kFrameThis. (Slot 25 of the vtable above.)
    constexpr uintptr_t kFrameVtable = kClientInstanceVtable, kFrameThis = 0;
    constexpr int kFrameSlot = 25;
    constexpr uintptr_t kLocalPlayerVtable = 0xE8E1BC0;    // stored by LocalPlayer::LocalPlayer (0x475A1D0)
    constexpr uintptr_t kWebRtcPeerVtable = 0xE7A43B0, kRakNetPeerVtable = 0xE7C0590;
    constexpr uintptr_t kSetupFogFirst = 0x46AAB50, kSetupFogLast = 0x46AB7C0; // LevelRendererPlayer::setupFog (this, ScreenContext&, float): calls the base class's, then limits start and end again

    // Vtable slots
    constexpr int kGetLocalPlayer = 31;       // ClientInstance: resolves the WeakEntityRef to the LocalPlayer
    constexpr int kOptionsKeyboards = 0x1AA0;    // Options: vector<shared_ptr<KeyboardRemappingLayout>>, [1] = full keyboard gameplay (getter near 0x21164C0)
    constexpr int kItemUseDuration = 0x93;    // Player: ItemInUseComponent::mDuration, ticks of use left
    constexpr int kItemMaxDamage = 0x24;      // Item::getMaxDamage
    constexpr int kGetRuntimeActorList = 0x145, kGetHitResult = 0x14F; // Level
    constexpr int kBlockOutline = 8;          // BlockType::getOutline
    constexpr int kUiDrawText = 5, kUiDrawImage = 7, kUiDrawNineslice = 8, kUiScissor = 20; // MinecraftUIRenderContext

    // ScreenView -> its ScreenController; ClientInstanceScreenController (HUD, chat...) -> its ClientInstanceScreenModel (shared_ptr)
    constexpr uintptr_t kViewController = 0x40, kControllerModel = 0xD48;
    // ClientInstance and what hangs off it
    constexpr uintptr_t kMinecraftGame = 0x1A8, kMinecraft = 0x1B0, kPacketSender = 0x1D0, kGuiData = 0x650;
    constexpr uintptr_t kRenderer = 0x12006060, kRendererDepth = 0x48, kRendererDsvHeap = 0x10; // bgfx RendererContextD3D12*; the swap chain's depth image, the depth views (postReset)
    constexpr uintptr_t kRendererFrames = 0xC97690, kRendererTextures = 0xBDE170; // frame buffers (0x68 each: count +0x33, texture handles +0x34 every 6), textures (0xB8 each: resource, state, desc)
    constexpr uintptr_t kRendererSwap = 0x2D8, kRendererWaitable = 0x2D0, kRendererSwapFlags = 0x19FB4, kRendererResolution = 0x19F70; // its swap chain, frame latency handle, flags for ResizeBuffers1, the size it compares each frame's with (updateResolution)
    constexpr uintptr_t kRenderer11 = 0x11FBCEB0, kRenderer11Swap = 0x228, kRenderer11Resolution = 0xD3E0, kRenderer11SwapFlags = 0xDF7EA2C; // RendererContextD3D11*, the same in it; the flags are a constant in submit's ResizeBuffers call (its address)
    constexpr uintptr_t kGameRenderer = 0x1440;                // MinecraftGame
    constexpr uintptr_t kViewMatrix = 0x388, kProjMatrix = 0x408; // GameRenderer: last world view / projection
    constexpr uintptr_t kTimer = 0xE0, kTimerAlpha = 0x8;      // Minecraft -> Timer -> partial tick

    // Actor, Mob, Player
    constexpr uintptr_t kDimension = 0x1C8;
    constexpr uintptr_t kStateVector = 0x218; // StateVectorComponent*: pos (eye) +0, prev pos +0xC, delta +0x18
    constexpr uintptr_t kAabbShape = 0x220;   // AABBShapeComponent*: min +0, max +0xC, width +0x18, height +0x1C
    constexpr uintptr_t kRotation = 0x228;    // ActorRotationComponent*: pitch +0, yaw +4, prev pitch +8, prev yaw +0xC
    constexpr uintptr_t kAttackAnim = 0x40C, kAttackAnimPrev = 0x450; // Mob attack progress, now / previous tick
    constexpr uintptr_t kHurtTimer = 0x428;   // Mob: MobHurtTimeComponent*
    constexpr uintptr_t kInventory = 0x5B8, kGameMode = 0xAA0, kSkin = 0xAB0, kPlayerName = 0xBC0;
    constexpr uintptr_t kItemName = 0xD8;     // Item: id without namespace

    // LevelRenderer -> LevelRendererPlayer
    constexpr uintptr_t kLevelRendererPlayer = 0x468;
    constexpr uintptr_t kRendererRegion = 0x980; // LevelRendererPlayer -> BlockSource*
    constexpr uintptr_t kRendererLevel = 0x978; // LevelRendererPlayer -> Level*
    constexpr uintptr_t kRendererWeather = 0x958; // LevelRendererPlayer -> weather renderer
    constexpr uintptr_t kWeatherMapDirty = 0x2DC; // its byte: 1 = build the map of the rain / snow heights around the camera again
    constexpr uintptr_t kLevelParticles = 0x510; // Level -> object with the ParticleSystemInterfaceProxy* at +8
    constexpr uintptr_t kParticleInstance = 0x20; // its vtable: instance(ParticleType, const Vec3& at, const Vec3& speed, int data, const CompoundTag*)
    constexpr uintptr_t kEmitterInterval = 0xD0; // ParticleEmitterActual: int, its particles move every n-th frame (1), drawn in between by interpolation
    namespace ParticleType { constexpr int kCherryLeaves = 0x57, kPaleOakLeaves = 0x5F, kOrangeLeaves = 0x66, kRedLeaves = 0x67, kYellowLeaves = 0x68; }
    constexpr uintptr_t kRenderOrigin = 0x660, kFovX = 0xF58, kFovY = 0xF6C, kOutlineMaterial = 0x10F0;
    constexpr uintptr_t kFogRenderDistance = 0x414, kFogColor = 0x42C, kFogStart = 0x43C, kFogEnd = 0x440;

    constexpr uintptr_t kScreenShaderColor = 0x30, kScreenTessellator = 0xB8; // ScreenContext

    // Player list entry and SerializedSkinImpl
    constexpr uintptr_t kEntrySkin = 0x80;
    constexpr uintptr_t kSkinPatch = 0x60, kSkinGeometryName = 0x80, kSkinWidth = 0xA4, kSkinHeight = 0xA8, kSkinData = 0xC0;
    constexpr uintptr_t kSkinAnimated = 0x100; // std::vector<AnimatedImageData>: a Character Creator skin's face
    constexpr uintptr_t kSkinGeometry = 0x118, kSkinGeometryMutable = 0x148;

    // ClientNetworkSystem, Social::GameConnectionInfo
    constexpr uintptr_t kConnections = 0xC0, kRemoteConnector = 0xF8;
    constexpr uintptr_t kHostIp = 0x8, kHostTyped = 0x28, kHostPort = 0x8C;
    constexpr uintptr_t kFeaturedName = 0x130; // ThirdPartyInfo +0xD0, creator name +0x60. 0 = not known

    constexpr size_t kCameraComponentSize = 0x120;

    // Option: its implementation (+8) -> the save callback, a std::function's target (IntOption::set)
    constexpr uintptr_t kOptionSave = 0x298;

    // UIAnimationComponent: its control; UIAnim: seconds played, id of the event that starts it, duration
    constexpr uintptr_t kAnimControl = 8, kAnimPlayed = 0xC, kAnimPlayEvent = 0x20, kAnimDuration = 0x28;

    constexpr uintptr_t kContainerManager = 0x5A0; // Player: the open container's ContainerManagerModel, 0 = none

    // Player: how its inventory, crafting table and furnaces open (int each): 0 = not chosen yet, 1 = recipe book closed,
    // 2 = open, 3 = the creative item list
    constexpr uintptr_t kInventoryLayout = 0x5CC, kCraftingLayout = 0x5D0, kFurnaceLayout = 0x5DC;
    constexpr uintptr_t kPlayerLevel = 0x1D8, kDefaultGameType = 0x460; // Player -> Level; Level's vtable: getDefaultGameType()

    // Patches: distances from the matches in sigs.h
    constexpr int kDeathTintJump = 8;
    constexpr int kFireDropDisp = 4, kFireDropLength = 8; // movss xmm4,[rip+0.5]
    constexpr bool kFireDropPacked = false;
}
