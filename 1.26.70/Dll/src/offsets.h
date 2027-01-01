#pragma once
// Offsets, vtable slots and addresses of Minecraft Bedrock 1.26.70.3. Found by pairing its functions with those of 1.26.71.1
// (RENDERING.md, last section); gdk\tools\verify.py checks what an image alone can prove.
// Everything gdk\Dll\src reads that can move between versions is here (code signatures: sigs.h, exact build: build.h).
#include <cstddef>
#include <cstdint>

#define CLAWZ_RAKNET 0        // the client's RakNet peer is gone: servers are joined over NetherNet (WebRTC) only
#define CLAWZ_SWING_HAND 1    // Mob::getModifiedSwingDuration(Mob*[, hand])
#define CLAWZ_COLOR_FLOATS 1  // Tessellator::color(tess, const Color&) or (tess, r, g, b, a)
#define CLAWZ_STRING_VARIANT 1 // HashedString / Item name: std::string, or a variant with a string view
#define CLAWZ_PACK_SWITCH 1    // Resource Packs: the list in Settings can be changed in a world

namespace Off
{
    // ResourcePackRepository (MinecraftGame member): refreshPacks reads the pack folders again.
    constexpr uintptr_t kPackRepository = 0x7A8, kPackRepositoryVtable = 0x103643E0;
    constexpr uintptr_t kRefreshPacksSlot = 35, kRefreshPacks = 0x19EF0D0;
    // Its list of packs (shared_ptr pairs, ResourcePack at +0x10 -> Pack -> manifest), and PackSourceFactory with one source per pack folder.
    constexpr uintptr_t kPackList = 0x38, kPackListStride = 0x20, kManifestId = 0x150;
    constexpr uintptr_t kPackFactory = 0x148, kGetDirectorySourceSlot = 8, kGetDirectorySource = 0x19CDB40, kDirectorySources = 0x80;
    constexpr uintptr_t kDirectorySourceVtable = 0x10364140, kSourcePath = 0x30, kSourceLoaded = 0x52; // refreshPacks skips a loaded one
    constexpr uintptr_t kLoadSavedPacks = 0x119AF40, kPackManager = 0x230;
    constexpr uintptr_t kPackManagerVtable = 0x10364390, kMinecraftGameVtable = 0x1031ED90;
    constexpr uintptr_t kPackDirty = 0x189;
    // MinecraftGame terrain atlas callback.
    constexpr uintptr_t kGetPackLevel = 0x7967010, kLevelDataSlot = 174;
    constexpr uintptr_t kGetPackLevelData = 0x2B227E0, kLevelExperiments = 0x160;
    constexpr uintptr_t kReloadBlockTextures = 0x5F875E0, kRefreshClientTerrain = 0x12A0180;
    constexpr uintptr_t kClearGraphicsCache = 0x7968420, kPackRenderer = 0x1F0;
    constexpr uintptr_t kCameraDeviceLost = 0x5CEF280, kCameraDeviceLostSlot = 5;
    // ClientBlockPipeline materials and the terrain atlas (see RENDERING.md).
    constexpr uintptr_t kTerrainAtlas = 0x14D0, kAtlasItems = 0x18, kAtlasRows = 0x58;
    constexpr uintptr_t kSchematics = 0x250, kMaterials = 0x58, kBlockMaterialVtable = 0x104F46D0;
    constexpr uintptr_t kBlockRegistry = 0x1B8, kRegistryType = 0x58, kBlockStates = 0x228, kTypeComponents = 0x30;
    constexpr uintptr_t kBlockModelId = 0x13A4807C, kBlockMaterialId = 0x13A3B698;
    constexpr uintptr_t kInstanceTexture = 0x48, kInstanceMaterial = 0x70, kMaterialUVs = 0x18;
    constexpr uintptr_t kTextureUVSize = 0x60, kTextureUVIndex = 0x5C;
    // Global Resources: two actions, move, up, down, available.
    constexpr uintptr_t kPackChecks[] = {0x687222B, 0x690871C, 0x690F6F9, 0x690FB5A, 0x690FD3A, 0x69131C5};
    constexpr uintptr_t kPackOptionsCheck = 0x3A5BC04; // PackSettingsScreenController, #has_content_tiering: after its "no subpacks" jump
    constexpr uint8_t kPackOptionsGame[] = {0x48, 0x8B, 0x80, 0xF0, 0x0B, 0x00, 0x00}, kPackOptionsOurs[] = {0xB0, 0x01, 0xC3, 0x90, 0x90, 0x90, 0x90}; // mov rax,[rax+...] -> mov al,1; ret
    // The game's check for errors in packs: page asks for one, PackContentItem's state (1 = checking, 2 = done), its loads.
    constexpr uintptr_t kPackPageCheck = 0xE29, kPackItemCheck = 0x308;
    constexpr unsigned kPackCheckLoads[] = {0x11, 0x12};
    // ResourcePacksScreenController: tick, its two ContentViews (items: vector of shared_ptr<PackContentItem>).
    constexpr uintptr_t kPackPageTick = 0x686E9A0, kPackViewSelected = 0xD78, kPackViewAvailable = 0xD80, kPackViewItems = 0x28;
    // PackManagerContentSource: save(), its data (path std::string first); PackContentItem -> its source.
    constexpr uintptr_t kPackSourceVtable = 0x103C60C0, kSavePackList = 0x2DBD730, kPackSourceData = 0x38, kPackItemSource = 0x88;
    constexpr uintptr_t kPackComposeReturn = 0x19E3AC1, kPackInvalid = 0x1225880;
    constexpr uintptr_t kComposePacks = 0x19E3A80; // _composeFullStack(manager)
    // ResourceLoadManager (MinecraftGame member) and its "all tasks of this kind are done" (manager, kind).
    constexpr uintptr_t kLoadManager = 0x6A8, kLoadsDone = 0x1B52910;
    // LevelRenderer: list of RenderChunkCoordinators (node +0x18); its map of RenderChunkShared: build state, mesh.
    constexpr uintptr_t kChunkCoordinators = 0x30, kChunkMap = 0x20, kChunkIdle = 0x4, kChunkMesh = 0x28;

    // Vtables and addresses (RVA)
    constexpr uintptr_t kClientInstanceVtable = 0x105B31B0;
    // ClientInstance::frameUpdate, once per frame; its `this` is ClientInstance + kFrameThis (vtable of a base class).
    constexpr uintptr_t kFrameVtable = 0x105B3E50, kFrameThis = 0xA0;
    constexpr int kFrameSlot = 34;
    constexpr uintptr_t kLocalPlayerVtable = 0x10428D40;
    constexpr uintptr_t kWebRtcPeerVtable = 0x10487D60;
    constexpr uintptr_t kSetupFogFirst = 0x5D263C0, kSetupFogLast = 0x5D26EE4; // LevelRendererPlayer::setupFog (this, ScreenContext&, float): calls the base class's, then limits start and end again

    // Vtable slots
    constexpr int kGetLocalPlayer = 13;       // ClientInstance: resolves the WeakEntityRef to the LocalPlayer
    constexpr int kOptionsKeyboards = 0x1B30;    // Options: vector<shared_ptr<KeyboardRemappingLayout>>, [1] = full keyboard gameplay (getter near 0x3818C00)
    constexpr int kItemUseDuration = 0x95;    // Player: ItemInUseComponent::mDuration, ticks of use left
    constexpr int kItemMaxDamage = 0x23;      // Item::getMaxDamage
    constexpr int kGetRuntimeActorList = 0x145, kGetHitResult = 0x14F; // Level
    constexpr int kBlockOutline = 8;          // BlockType::getOutline
    constexpr int kUiDrawText = 5, kUiDrawImage = 8, kUiDrawNineslice = 9, kUiScissor = 21; // MinecraftUIRenderContext; text: 5 takes a string view (all UI controls), 6 a std::string

    // ScreenView -> its ScreenController; ClientInstanceScreenController (HUD, chat...) -> its ClientInstanceScreenModel (shared_ptr)
    constexpr uintptr_t kViewController = 0x40, kControllerModel = 0xD48;
    // ClientInstance and what hangs off it
    constexpr uintptr_t kMinecraftGame = 0x1D0, kMinecraft = 0x1E0, kPacketSender = 0x200, kGuiData = 0x678;
    constexpr uintptr_t kRenderer = 0x13BD99B0, kRendererDepth = 0x48, kRendererDsvHeap = 0x10; // bgfx RendererContextD3D12*; the swap chain's depth image, the depth views (postReset)
    constexpr uintptr_t kRendererFrames = 0xC97698, kRendererTextures = 0xBDE178; // frame buffers (0x68 each: count +0x33, texture handles +0x34 every 6), textures (0xB8 each: resource, state, desc)
    constexpr uintptr_t kRendererSwap = 0x2D8, kRendererWaitable = 0x2D0, kRendererSwapFlags = 0x19FBC, kRendererResolution = 0x19F78; // its swap chain, frame latency handle, flags for ResizeBuffers1, the size it compares each frame's with (updateResolution)
    constexpr uintptr_t kRenderer11 = 0x13B9C818, kRenderer11Swap = 0x228, kRenderer11Resolution = 0xD3E0, kRenderer11SwapFlags = 0xCB468F8; // RendererContextD3D11*, the same in it; the flags are a constant in submit's ResizeBuffers call (its address)
    constexpr uintptr_t kGameRenderer = 0x1680;                // MinecraftGame
    constexpr uintptr_t kViewMatrix = 0x3C0, kProjMatrix = 0x440; // GameRenderer: last world view / projection
    constexpr uintptr_t kTimer = 0xF8, kTimerAlpha = 0x8;      // Minecraft -> Timer -> partial tick

    // Actor, Mob, Player
    constexpr uintptr_t kDimension = 0x1F0;
    constexpr uintptr_t kStateVector = 0x248; // StateVectorComponent*: pos (eye) +0, prev pos +0xC, delta +0x18
    constexpr uintptr_t kAabbShape = 0x250;   // AABBShapeComponent*: min +0, max +0xC, width +0x18, height +0x1C
    constexpr uintptr_t kRotation = 0x258;    // ActorRotationComponent*: pitch +0, yaw +4, prev pitch +8, prev yaw +0xC
    constexpr uintptr_t kAttackAnim = 0x444, kAttackAnimPrev = 0x490; // Mob attack progress, now / previous tick
    constexpr uintptr_t kHurtTimer = 0x460;   // Mob: MobHurtTimeComponent*
    constexpr uintptr_t kInventory = 0x5F8, kGameMode = 0xAE0, kSkin = 0xAF0, kPlayerName = 0xC00;
    constexpr uintptr_t kItemName = 0xD8;     // Item: id without namespace; variant kind +0x20

    // LevelRenderer -> LevelRendererPlayer
    constexpr uintptr_t kLevelRendererPlayer = 0x488;
    constexpr uintptr_t kRendererRegion = 0x980; // LevelRendererPlayer -> BlockSource*
    constexpr uintptr_t kRendererLevel = 0x978; // LevelRendererPlayer -> Level*
    constexpr uintptr_t kRendererWeather = 0x958; // LevelRendererPlayer -> weather renderer
    constexpr uintptr_t kWeatherMapDirty = 0x2DC; // its byte: 1 = build the map of the rain / snow heights around the camera again
    constexpr uintptr_t kLevelParticles = 0x510; // Level -> object with the ParticleSystemInterfaceProxy* at +8
    constexpr uintptr_t kParticleInstance = 0x20; // its vtable: instance(ParticleType, const Vec3& at, const Vec3& speed, int data, const CompoundTag*)
    constexpr uintptr_t kEmitterInterval = 0xD8; // ParticleEmitterActual: int, its particles move every n-th frame (1), drawn in between by interpolation
    namespace ParticleType { constexpr int kCherryLeaves = 0x57, kPaleOakLeaves = 0x5F, kOrangeLeaves = 0x66, kRedLeaves = 0x67, kYellowLeaves = 0x68; }
    constexpr uintptr_t kRenderOrigin = 0x660, kFovX = 0xF58, kFovY = 0xF6C, kOutlineMaterial = 0x10F0;
    constexpr uintptr_t kFogRenderDistance = 0x414, kFogColor = 0x42C, kFogStart = 0x43C, kFogEnd = 0x440;

    constexpr uintptr_t kScreenShaderColor = 0x30, kScreenTessellator = 0xB0; // ScreenContext

    // Player list entry and SerializedSkinImpl
    constexpr uintptr_t kEntrySkin = 0xA0;
    constexpr uintptr_t kSkinPatch = 0x40, kSkinGeometryName = 0x60, kSkinWidth = 0x84, kSkinHeight = 0x88, kSkinData = 0xA0;
    constexpr uintptr_t kSkinAnimated = 0xE0; // std::vector<AnimatedImageData>: a Character Creator skin's face
    constexpr uintptr_t kSkinGeometry = 0xF8, kSkinGeometryMutable = 0x128;

    // ClientNetworkSystem, Social::GameConnectionInfo
    constexpr uintptr_t kConnections = 0xE0, kRemoteConnector = 0x120;
    constexpr uintptr_t kHostIp = 0x20, kHostTyped = 0x40, kHostPort = 0xA4;
    constexpr uintptr_t kFeaturedName = 0; // TODO-VERIFY: ThirdPartyInfo (+0xE8) lost one string, creator name is +0x60 or gone. 0 = not known

    constexpr size_t kCameraComponentSize = 0x128;

    // Option: its implementation (+8) -> the save callback, a std::function's target (IntOption::set)
    constexpr uintptr_t kOptionSave = 0x298;

    // UIAnimationComponent: its control; UIAnim: seconds played, id of the event that starts it, duration
    constexpr uintptr_t kAnimControl = 8, kAnimPlayed = 0xC, kAnimPlayEvent = 0x20, kAnimDuration = 0x28;

    constexpr uintptr_t kContainerManager = 0x5E0; // Player: the open container's ContainerManagerModel, 0 = none

    // Player: how its inventory, crafting table and furnaces open (int each): 0 = not chosen yet, 1 = recipe book closed,
    // 2 = open, 3 = the creative item list
    constexpr uintptr_t kInventoryLayout = 0x60C, kCraftingLayout = 0x610, kFurnaceLayout = 0x61C;
    constexpr uintptr_t kPlayerLevel = 0x200, kDefaultGameType = 0x468; // Player -> Level; Level's vtable: getDefaultGameType()

    // Patches: distances from the matches in sigs.h
    constexpr int kDeathTintJump = 9;
    constexpr int kFireDropDisp = 3, kFireDropLength = 7; // mulps xmm2,[rip+{-0.5 x4}]
    constexpr bool kFireDropPacked = true;
}
