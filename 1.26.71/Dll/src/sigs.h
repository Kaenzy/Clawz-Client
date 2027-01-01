#pragma once
// Code signatures for Minecraft Bedrock 1.26.71.1 (GDK). gdk\tools\verify.py checks that each one matches exactly once
// in the game's code. The functions were found by pairing them with those of 1.26.51.1, whose names are known.
// rel >= 0 = the address is the target of the rel32 at match + rel, else the match is the function itself.
// Use: Sigs::Resolve(Sigs::BobHurt).
#include "game.h"

namespace Sigs
{
    struct Def
    {
        const char* name;
        const char* pattern;
        int rel = -1;
    };

    inline uint8_t* Resolve(const Def& d) { return Game::Sig(d.name, d.pattern, d.rel); }

    // int Options::getPerspective(Options*) (0 first person, 1 third person back, 2 front)
    inline constexpr Def OptionsGetPerspective{"Options::getPerspective",
        "48 83 EC 38 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 30 48 8B 01 48 8B 40 08 48 8D 54 24 28 41 B8 03 00 00 00 FF 15"};
    // void LevelRenderer::renderLevel(LevelRenderer*, ScreenContext*, void*)
    inline constexpr Def LevelRendererRenderLevel{"LevelRenderer::renderLevel",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC E0 01 00 00 48 8D AC 24 80 00 00 00 44 0F 29 9D 50 01 00 00 44 0F 29 95 40 01 00 00"};
    // void LocalPlayer::applyTurnDelta(LocalPlayer*, const Vec2& delta)
    inline constexpr Def LocalPlayerApplyTurnDelta{"LocalPlayer::applyTurnDelta",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC E0 00 00 00 48 8D AC 24 80 00 00 00 44 0F 29 55 50 44 0F 29 4D 40"};
    // ECS system tick that turns the held keys into MoveInputComponent state (18 integer-sized arguments)
    inline constexpr Def TickUpdateClientInput{"ClientInputUpdateSystemInternal::tickUpdateClientInput",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC B8 00 00 00 4C 8B 94 24 60 01 00 00"};
    // void UpdatePlayerFromCameraSystemUtil::_updatePlayer(CameraComponent*, void*, void*); look quaternion at +0x30
    inline constexpr Def UpdatePlayerFromCamera{"UpdatePlayerFromCameraSystemUtil::_updatePlayer",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC D8 00 00 00 44 0F 29 94 24 C0 00 00 00 44 0F 29 8C 24 B0 00 00 00 44 0F 29 84 24 A0 00 00 00 0F 29 BC 24 90 00 00 00 0F 29 B4 24 80 00 00 00 4C 89 C6 49 8B 40 10 45 8B 60 18"};
    // float Dimension::getTimeOfDay(Dimension*, int time, float partial)
    inline constexpr Def DimensionGetTimeOfDay{"Dimension::getTimeOfDay",
        "48 63 C2 48 69 C8 F1 19 76 05 48 89 CA 48 C1 EA 3F 48 C1 F9 29 01 D1 69 C9 C0 5D 00 00 29 C8 F3 0F 2A C0 F3 0F 58 C2 F3 0F 5E 05"};
    // RainState LevelRendererCamera::doRainUpdate(this): once per client tick; how much rain and snow is drawn, splashes, rain sound
    inline constexpr Def RainUpdate{"LevelRendererCamera::doRainUpdate",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 68 0B 00 00 48 8D AC 24 80 00 00 00 44 0F 29 9D D0 0A 00 00 44 0F 29 95 C0 0A 00 00 44 0F 29 8D B0 0A 00 00"};
    // float Biome::getTemperature(this, const BlockSource&, const BlockPos&): up to 0.15 = snow instead of rain
    inline constexpr Def BiomeTemperature{"Biome::getTemperature",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 00 00 00 48 8D AC 24 80 00 00 00 44 0F 29 5D 00 44 0F 29 55 F0 44 0F 29 4D E0 44 0F 29 45 D0 0F 29 7D C0"};
    // BlockPos* LevelChunk::getTopRainBlockPos(this, BlockPos* out, const ChunkBlockPos&): where rain ends in a column
    inline constexpr Def TopRain{"LevelChunk::getTopRainBlockPos",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 28 48 89 D6 48 89 CF 41 0F B6 10 41 0F B6 48 01 41 89 CF 41 C1 E7 04 49 09 D7 42 0F B7 84 7F 88 12 00 00"};
    // BlockPos* WeatherHelpers::getTopSnowBlockPos(BlockPos* out, BlockSource&, const BlockPos&): where snow ends, never below the biome's snow line
    inline constexpr Def TopSnow{"WeatherHelpers::getTopSnowBlockPos",
        "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 4D 89 C6 48 89 D7 48 89 CE 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 28 48 89 D1 4C 89 C2 E8 ? ? ? ?"};
    // bool BlockSource::canSeeSky(this, const BlockPos&)
    inline constexpr Def CanSeeSky{"BlockSource::canSeeSky",
        "56 57 48 83 EC 38 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 30 44 8B 42 04 44 0F BF 49 38 B0 01 45 39 C8 7D 6C 0F BF 41 3A 41 39 C0 7D 04 31 C0"};
    // void ParticleEmitterActual::emitParticleManually(this, const Vec3& at, const Vec3& speed, float)
    inline constexpr Def EmitParticle{"ParticleEmitterActual::emitParticleManually",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 88 00 00 00 48 8D AC 24 80 00 00 00 0F 29 75 F0 48 C7 45 E8 FE FF FF FF F6 81 C4 00 00 00 10 0F 85 0E 01 00 00"};
    // void Dimension::tick(Dimension*); Weather* at +0x1E8
    inline constexpr Def DimensionTick{"Dimension::tick",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC F8 01 00 00 48 8D AC 24 80 00 00 00 0F 29 BD 60 01 00 00 0F 29 B5 50 01 00 00 48 C7 85 48 01 00 00 FE FF FF FF 48 89 CE 48 8B 81 B8 03 00 00 48 3B 81 C0 03 00 00 74 07"};
    // MobEffectInstance* getEffect(entity context, int effect id): the entity's MobEffectsComponent
    // (ECS type hash 0xE6A1B550) entry for that effect, nullptr if it doesn't have it. MobEffectInstance:
    // id +0, duration ticks +4 (-1 = infinite). Own sig.
    inline constexpr Def ActorGetEffect{"Actor::getEffect",
        "48 83 EC 28 4C 8B 41 10 8B 41 18 49 8B 48 48 4D 8B 48 50 49 29 C9 49 C1 E9 03 41 FF C9 41 81 E1 50 B5 A1 E6 4E 8D 14 C9 49 8B 48 68"};
    // RenderController::getOverlayColor (hit / fire tint of a rendered actor)
    // LevelRendererCamera::setupFog (LevelRendererPlayer*, void*, float): per frame, writes the resolved
    // fog color (+0x42C RGBA) and fog start / end in blocks (+0x43C / +0x440) into the LRP.
    inline constexpr Def FogUpdate{"LevelRendererCamera::setupFog",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 48 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 AD B0 01 00 00"};
    inline constexpr Def GetOverlayColor{"RenderController::getOverlayColor",
        "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 0F 29 74 24 20 4C 89 C7 48 89 D6 48 89 CB"};
    // Batched actor renderer: movaps xmm6,[rip+hurt tint {1,0,0,0.25}]; movaps xmm7,[rip+...] (Hit Color repoints the first)
    inline constexpr Def BatchedHurtTint{"Batched actor renderer hurt tint",
        "0F 28 35 ? ? ? ? 0F 28 3D ? ? ? ? EB 32 66 66 66 66 66 2E 0F 1F 84 00 00 00 00 00"};
    // Same renderer, tint of an actor: hurt || (getDeathTime() > 0 && not the ender dragon). At +9: jle over the death half.
    inline constexpr Def BatchedDeathTint{"Batched actor renderer death tint",
        "FF 15 ? ? ? ? 90 85 C0 7E 13 48 89 F1 E8 ? ? ? ? 3D 34 0B 01 00 41 0F 95 C2"};
    // The fire over your own view: isOnFire() of the local player, then jz past drawing the fire block around the camera (at +18)
    inline constexpr Def FirstPersonFire{"first-person fire", "48 8B 80 78 01 00 00 4C 89 E9 FF 15 ? ? ? ? 84 C0 0F 84 ? ? ? ? 4D 8B A5 58 02 00 00"};
    // There: mulps xmm2,[rip+{-0.5 x4}], how far the block is moved down
    inline constexpr Def FirstPersonFireDrop{"first-person fire drop",
        "0F 59 15 ? ? ? ? 0F 59 C8 0F 58 CA 0F 58 CB 0F 58 CC 0F 11 4B 30 41 C6 47 78 01 0F 28 05 ? ? ? ? 0F 10 0B 0F 10 53 10"};
    // bool BaseLightTextureImageBuilder::buildImage(this, const BaseLightData&, mce::Image*, uint, float, float, bool) and
    // buildImageSplit(..., uint, float, bool): draw the light map. BaseLightData: Night Vision on +0x24, its strength +0x28 (0..1)
    inline constexpr Def LightBuildImage{"BaseLightTextureImageBuilder::buildImage",
        "41 57 41 56 56 57 55 53 48 81 EC F8 00 00 00 44 0F 29 BC 24 E0 00 00 00 44 0F 29 B4 24 D0 00 00 00 44 0F 29 AC 24 C0 00 00 00"};
    inline constexpr Def LightBuildImageSplit{"BaseLightTextureImageBuilder::buildImageSplit",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 28 02 00 00 44 0F 29 BC 24 10 02 00 00"};
    // Core of lerpTo (EntityContext*, Vec3* pos, Vec2* rot, steps, bool flag): fills MovementInterpolatorComponent
    inline constexpr Def MovementLerpTo{"movement lerpTo",
        "41 57 41 56 56 57 55 53 48 83 EC 58 0F 29 74 24 40 4C 89 C6 48 89 CF 0F B6 84 24 B0 00 00 00 48 8B 49 08"};
    // Frame builder, sky pass (this, SkyDescription*): variant kind byte at +8, 6 stars, 7 sun and moon. Match - 0x77 = the function.
    inline constexpr Def SkyDescriptionInsert{"BgfxFrameBuilder sky insert", "0F B6 43 08 83 F8 0A 0F 87 ? ? ? ? 83 F8 07 0F 84"};
    // LevelRendererPlayer::_renderOutlineSelection (block selection box)
    inline constexpr Def RenderOutlineSelection{"LevelRendererPlayer::_renderOutlineSelection",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC 20 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 85 90 01 00 00 0F 29 BD 80 01 00 00 0F 29 B5 70 01 00 00 48 C7 85 68 01 00 00 FE FF FF FF 4C 89 CB 4D 89 C7 49 89 D6 48 89 CE"};
    // Player::attack(Player* self, void* ret, Actor* target, void* cause, void*)
    inline constexpr Def PlayerAttack{"Player::attack",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 08 02 00 00 48 8D AC 24 80 00 00 00 0F 29 BD 70 01 00 00 0F 29 B5 60 01 00 00 48 C7 85 58 01 00 00 FE FF FF FF 4D 89 CF 4D 89 C6 48 89 D6 48 89 CF 41 8B 80 40 02 00 00"};
    // ClientLevel::_subTick(Level*): once per client tick
    inline constexpr Def ClientLevelSubTick{"ClientLevel::_subTick",
        "55 56 57 53 48 81 EC D8 00 00 00 48 8D AC 24 80 00 00 00 44 0F 29 6D 40 44 0F 29 65 30"};
    // Actor::getNameTag / setNameTag
    inline constexpr Def ActorGetNameTag{"Actor::getNameTag",
        "56 48 83 EC 20 48 8B 81 50 01 00 00 48 85 C0 74 4A 8B 50 08 48 8B 08 29 CA 81 E2 F8 FF 07 00"};
    // HudCursorRenderer::render (vtable slot 16; loads textures/ui/cross_hair, material "ui_crosshair")
    inline constexpr Def HudCursorRender{"HudCursorRenderer::render",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC F8 04 00 00 48 8D AC 24 80 00 00 00 0F 29 B5 60 04 00 00 48 C7 85 58 04 00 00 FE FF FF FF 4D 89 CE 4C 89 C6 48 89 D3"};
    // ScreenView::render(view, MinecraftUIRenderContext*): renders one screen layer
    inline constexpr Def ScreenViewRender{"ScreenView::render",
        "55 41 57 41 56 41 55 41 54 56 57 53 B8 48 12 00 00 E8 ? ? ? ? 48 29 C4 48 8D AC 24 80 00 00 00 44 0F 29 8D B0 11 00 00 44 0F 29 85 A0 11 00 00"};
    // ScreenView's reaction to a new size (+0x18 / +0x1C, UI units): lays the whole screen out again. Called by UIScene.
    inline constexpr Def ScreenViewResized{"ScreenView size changed",
        "55 56 57 48 83 EC 40 48 8D 6C 24 40 48 C7 45 F8 FE FF FF FF 48 89 CF 48 8B 49 50 48 8B 01 48 8B 40 20"};
    // TextComponent::render / SpriteComponent::render(component, UIRenderContext&); component +8 = its UIControl
    inline constexpr Def TextComponentRender{"TextComponent::render",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 01 00 00 48 8D AC 24 80 00 00 00 44 0F 29 95 00 01 00 00 44 0F 29 8D F0 00 00 00 44 0F 29 85 E0 00 00 00 0F 29 BD D0 00 00 00 0F 29 B5 C0 00 00 00 48 C7 85 B8 00 00 00 FE FF FF FF 48 8B 41 08 0F B6 40 18 F6 D0 A8 0C 0F 85"};
    inline constexpr Def SpriteComponentRender{"SpriteComponent::render",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 04 00 00 48 8D AC 24 80 00 00 00 44 0F 29 BD C0 03 00 00 44 0F 29 B5 B0 03 00 00 44 0F 29 AD A0 03 00 00 44 0F 29 A5 90 03 00 00 44 0F 29 9D 80 03 00 00 44 0F 29 95 70 03 00 00 44 0F 29 8D 60 03 00 00 44 0F 29 85 50 03 00 00 0F 29 BD 40 03 00 00 0F 29 B5 30 03 00 00 48 C7 85 28 03 00 00 FE FF FF FF 48 89 D6 48 89 CF 80 B9 C4 01 00 00 00 74 17 F3 0F 10 87 DC 01 00 00 0F 2E 05 ? ? ? ? 75 06 0F 8B ? ? ? ? 4C 8D A7 18 01 00 00"};
    // ItemInHandRenderer::renderFirstPerson(this, BaseActorRenderContext*, r8, flags 0x21): first-person arm + item
    inline constexpr Def ItemInHandRender{"ItemInHandRenderer::renderFirstPerson",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 68 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 A5 D0 01 00 00 44 0F 29 9D C0 01 00 00 44 0F 29 95 B0 01 00 00 44 0F 29 8D A0 01 00 00 44 0F 29 85 90 01 00 00 0F 29 BD 80 01 00 00 0F 29 B5 70 01 00 00 48 C7 85 68 01 00 00 FE FF FF FF 44 88 8D FF 00 00 00 4C 89 C6 48 89 95 10 01 00 00 48 89 8D 08 01 00 00"};
    // The call in renderFirstPerson that pushes the world matrix for the off hand's item (MatrixStack::push)
    inline constexpr Def OffhandPush{"off hand's MatrixStack::push", "E8 ? ? ? ? 48 8B 47 60 48 8B 4F 58 48 01 C8 48 FF C8 48 8B 4F 48 48 8B 57 50 48 FF CA 48 21 C2 48 8B 04 D1 48 89 75 00 48 89 45 08 4C 8B 53 28 49 8B 4A 18 49 8B 92 88 00 00 00"};
    // DataDrivenModel::renderAttachableNoChecks(this, ItemStack const&, AttachableSlotIndex const&, RenderParams&, Actor&): shield, trident,
    // crossbow... in a hand (slot 5 main, 6 off), armor (0..4); RenderParams +0 = the BaseActorRenderContext
    inline constexpr Def RenderAttachable{"DataDrivenModel::renderAttachableNoChecks",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 01 00 00 48 8D AC 24 80 00 00 00 44 0F 29 95 C0 00 00 00 44 0F 29 8D B0 00 00 00 44 0F 29 85 A0 00 00 00 0F 29 BD 90 00 00 00 0F 29 B5 80 00 00 00 48 C7 45 78 FE FF FF FF 4C 89 CB 4C 89 45 30 48 89 D7 4C 8D 7D 40 4C 89 FA"};
    // int ContainerManagerController::_appendAutoPlaceOutputs(this, ItemTransferRequest&, ItemStackBase const&, int amount,
    // std::vector<AutoPlaceItem> const& groups, int): where a shift-clicked item goes
    inline constexpr Def AppendAutoPlace{"ContainerManagerController::_appendAutoPlaceOutputs",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 01 00 00 48 8D AC 24 80 00 00 00 0F 29 B5 A0 00 00 00 48 C7 85 98 00 00 00 FE FF FF FF 44 89 4D 54 45 85 C9 0F 8E ? ? ? ? 4C 89 C3 49 89 D7"};
    // query.item_is_charged of the resource packs (returns a MolangScriptArg*; rdx = RenderParams with the actor at +0x38, r8 = arguments)
    inline constexpr Def ItemIsCharged{"query.item_is_charged",
        "56 57 48 83 EC 28 48 8B 4A 38 48 8D 05 ? ? ? ? 48 85 C9 0F 84 ? ? 00 00 4D 8B 08 4D 3B 48 08 74 4A 45 0F B6 41 08 48 8D 05 ? ? ? ? 45 85 C0 0F 84 ? ? 00 00 41 83 F8 01 0F 85 ? ? 00 00 F3 41 0F 10 01 48 8D 82 90 01 00 00 C7 82 90 01 00 00 00 00 00 00 48 C7 82 98 01 00 00 00 00 00 00 F3 0F 11 82 98 01 00 00 EB 76 48 89 C7 48 8B 01 48 8B 80 68 02 00 00 FF 15 ? ? ? ? 48 8B 70 78 48 85 F6 74 7B 80 7E 23 01"};
    // ItemInHandRenderer::renderItem(this, BaseActorRenderContext*, Actor*, ItemStack*, 4 bools on the stack): one
    // item model for an actor (held items, dropped items, item frames...); the caller has set up the world matrix.
    inline constexpr Def ItemInHandRenderItem{"ItemInHandRenderer::renderItem",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 18 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 95 80 01 00 00 44 0F 29 8D 70 01 00 00 44 0F 29 85 60 01 00 00 0F 29 BD 50 01 00 00 0F 29 B5 40 01 00 00 48 C7 85 38 01 00 00 FE FF FF FF 4C 89 CE 4D 89 C6 48 89 D7 48 89 8D D0 00 00 00"};
    // int Mob::getModifiedSwingDuration(Mob*, hand)
    inline constexpr Def MobSwingDuration{"Mob::getModifiedSwingDuration",
        "56 57 53 48 83 EC 20 89 D3 48 89 CE BA 03 00 00 00 E8 ? ? ? ? 48 85 C0 74 07"};
    // optional<DamageBobParameters>* VanillaCameraAPI::tryGetDamageBobParameters(this, out, WeakRef<EntityContext>, float partial)
    inline constexpr Def DamageBobParameters{"VanillaCameraAPI::tryGetDamageBobParameters",
        "55 41 56 56 57 53 48 81 EC 80 00 00 00 48 8D AC 24 80 00 00 00 44 0F 29 45 F0 0F 29 7D E0 0F 29 75 D0 48 C7 45 C8 FE FF FF FF 0F 28 F3 4D 89 C6 48 89 D6 48 89 CF"};
    // void LevelRendererPlayer::bobHurt(LevelRendererPlayer*, Matrix&, float partial): tilts the first-person hand
    inline constexpr Def BobHurt{"LevelRendererPlayer::bobHurt",
        "56 57 55 53 48 81 EC C8 00 00 00 44 0F 29 8C 24 B0 00 00 00 44 0F 29 84 24 A0 00 00 00 0F 29 BC 24 90 00 00 00 0F 29 B4 24 80 00 00 00 0F 28 F2 48 89 D6 48 89 CB"};
    // Camera system that turns the player to where the active camera looks, once per frame (self): the cameras'
    // EntityRegistry* at self +0x10. Calls _updatePlayer.
    inline constexpr Def UpdatePlayerFromCameraTick{"UpdatePlayerFromCameraSystem tick",
        "56 57 48 83 EC 38 48 89 CE 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 30 80 B9 88 00 00 00 00 75 08 48 89 F1"};
    // void (EntityContext* camera entity, CameraComponent*, UpdatePlayerFromCameraComponent*, const Vec3* direction):
    // points a camera along a direction (orbit angles, direct-look angles, orientation). The game calls it with
    // the player's view vector when a camera becomes active.
    inline constexpr Def CameraSetDirection{"camera set direction",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC 98 00 00 00 44 0F 29 94 24 80 00 00 00 44 0F 29 4C 24 70 44 0F 29 44 24 60 0F 29 7C 24 50 0F 29 74 24 40 4C 8B 51 08 8B 41 10 49 8B 5A 48 4D 8B 72 50 49 29 DE 49 C1 EE 03"};
    // Publisher<void(const Option&)>::publish(publisher = Option::Impl, option): what IntOption::set calls after a change.
    inline constexpr Def OptionChanged{"option value changed publish",
        "55 41 56 56 57 53 48 81 EC 80 02 00 00 48 8D AC 24 80 00 00 00 0F 29 B5 F0 01 00 00 48 C7 85 E8 01 00 00 FE FF FF FF 48 89 D6 C6 85 C0 01 00 00 00 0F 57 C0 0F 29 45 A0 0F 29 45 B0 48 8D 55 A0 E8 ? ? ? ? 90 84 C0 74 1F 48 8B 4D A0 48 85 C9 74 7A 48 8B 41 40 48 83 C1 40"};
    // void Options::save(this): writes options.txt when it is marked as changed (IntOption::set's save callback only does that)
    inline constexpr Def OptionsSave{"Options::save",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 28 02 00 00 48 8D AC 24 80 00 00 00 0F 29 B5 90 01 00 00 48 C7 85 88 01 00 00 FE FF FF FF 80 B9 92 1A 00 00 01 0F 85 ? ? ? ? 48 89 CE 83 B9 94 1A 00 00 00"};
    // void ClientNetworkHandler::handle(this, const NetworkIdentifier&, const TextPacket&): a chat line from the server
    inline constexpr Def HandleText{"ClientNetworkHandler::handle(TextPacket)",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 78 01 00 00 48 8D AC 24 80 00 00 00 48 C7 85 F0 00 00 00 FE FF FF FF 41 0F B6 80 E8 00 00 00 3C FF 0F 84"};
    // void ClientNetworkHandler::handle(this, const NetworkIdentifier&, const SetTitlePacket&)
    inline constexpr Def HandleTitle{"ClientNetworkHandler::handle(SetTitlePacket)",
        "55 41 56 56 57 53 48 81 EC 30 01 00 00 48 8D AC 24 80 00 00 00 48 C7 85 A8 00 00 00 FE FF FF FF 4C 89 C6 48 89 CF 48 8B 49 60"};
    // void LegacyClientNetworkHandler::handle(this, const NetworkIdentifier&, const ChangeDimensionPacket&)
    inline constexpr Def HandleChangeDimension{"LegacyClientNetworkHandler::handle(ChangeDimensionPacket)",
        "56 57 48 83 EC 28 48 8B 81 D8 02 00 00 48 85 C0 74 6A 80 38 01 75 65 4C 89 C6"};
    // bool (const std::string& "/command", NonOwnerPointer<IClientInstance> by value): what the chat screen calls for a
    // typed command (ChatScreenController::_sendChatMessage).
    inline constexpr Def TypedCommand{"typed chat command",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 01 00 00 48 8D AC 24 80 00 00 00 48 C7 85 F8 00 00 00 FE FF FF FF 48 89 CE 48 8B 02 48 85 C0 0F 84 ? ? ? ? 80 38 00"};
    // ChatMessageRestrictions ClientInstanceScreenModel::sendChatMessage(this, const std::string&): the same for a message
    inline constexpr Def SendChatMessage{"ClientInstanceScreenModel::sendChatMessage",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 28 03 00 00 48 8D AC 24 80 00 00 00 48 C7 85 A0 02 00 00 FE FF FF FF 48 89 95 88 02 00 00 48 89 CE 48 8B 41 48 48 85 C0"};
    // PlayerSkinPacket::PlayerSkinPacket(this), 0x98 bytes: what the game sends when you change your skin
    inline constexpr Def PlayerSkinPacketCtor{"PlayerSkinPacket::PlayerSkinPacket",
        "55 56 57 53 48 81 EC 98 00 00 00 48 8D AC 24 80 00 00 00 48 C7 45 10 FE FF FF FF 48 89 CE 0F 57 C0 0F 29 45 F0 0F 29 45 E0"};
    // void LegacyClientNetworkHandler::handle(this, const NetworkIdentifier&, const PlayerSkinPacket&)
    inline constexpr Def HandlePlayerSkin{"LegacyClientNetworkHandler::handle(PlayerSkinPacket)",
        "41 57 41 56 41 55 41 54 56 57 53 48 83 EC 40 48 8B 81 D8 02 00 00"};
    // void Player::updateSkin(this, const SerializedSkinRef&, int clientSubId)
    inline constexpr Def PlayerUpdateSkin{"Player::updateSkin",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 18 01 00 00 48 8D AC 24 80 00 00 00 0F 29 B5 80 00 00 00 48 C7 45 78 FE FF FF FF 44 89 C3"};
    // void BaseConnectionRequest::_fillPersonaJson(Json::Value& out, const ConnectionSkinInfo&): the skin in the login
    inline constexpr Def FillPersonaJson{"BaseConnectionRequest::_fillPersonaJson",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC F8 00 00 00 48 8D AC 24 80 00 00 00 48 C7 45 70 FE FF FF FF 49 89 D6 48 89 CB 48 8B 12"};
    // void Tessellator::begin(tess, int, int primitive, int count, bool), color, vertex(tess, x, y, z)
    inline constexpr Def TessellatorBegin{"Tessellator::begin",
        "56 57 55 53 48 83 EC 38 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 30 80 B9 A0 02 00 00 00 0F 85"};
    inline constexpr Def TessellatorColor{"Tessellator::color",
        "80 B9 54 02 00 00 00 0F 85 ? ? ? ? F3 0F 10 05 ? ? ? ? F3 0F 59 C8 F3 0F 2C C1 45 31 C0 85 C0"};
    inline constexpr Def TessellatorVertex{"Tessellator::vertex",
        "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 78 44 0F 29 4C 24 60 44 0F 29 44 24 50 0F 29 7C 24 40 0F 29 74 24 30 8B 81 98 02 00 00 3B 81 9C 02 00 00 0F 84"};
    // void MeshHelpers::renderMeshImmediately(ScreenContext&, Tessellator&, const mce::MaterialPtr&, char zero58[])
    inline constexpr Def RenderMeshImmediately{"MeshHelpers::renderMeshImmediately",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC 40 04 00 00 48 8D AC 24 80 00 00 00 48 C7 85 B8 03 00 00 FE FF FF FF 80 BA 55 02 00 00 00 0F 85 ? ? ? ? 4C 89 CF 48 89 D6"};
    // The mce::RenderMaterialGroup::common object (lea rdx in BitmapFont::getMaterial)
    inline constexpr Def MaterialGroup{"mce::RenderMaterialGroup::common",
        "48 8D 0D ? ? ? ? 48 8D 15 ? ? ? ? 4C 8D 45 C8 E8 ? ? ? ? 90 48 8D 4D C8 E8 ? ? ? ? 48 8D 0D ? ? ? ? E8 ? ? ? ? 48 8D 0D ? ? ? ? E8 ? ? ? ? E9 ? ? ? ? 48 8D 0D ? ? ? ? E8", 10};
    // The game's operator delete(void*, size_t), from a std::vector / std::string release
    inline constexpr Def GameDelete{"operator delete",
        "72 A6 48 8B 4D E0 48 8D 50 01 48 81 FA 00 10 00 00 72 1B 4C 8B 41 F8 48 83 C1 F8 4C 29 C1 48 83 F9 20 73 14 48 83 C0 28 48 89 C2 4C 89 C1 E8 ? ? ? ? E9", 47};
    // short ItemStackBase::getDamageValue(this)
    inline constexpr Def ItemDamageValue{"ItemStackBase::getDamageValue",
        "56 57 48 83 EC 38 48 8B 05 ? ? ? ? 48 31 E0 48 89 44 24 30 48 8B 41 08 48 85 C0 74 5C 48 83 38 00 74 56 48 8B 71 10 48 85 F6"};
    // NameTagRenderObjectCollection* LevelRendererPlayer::extractNameTags(this, out, ScreenContext&)
    inline constexpr Def ExtractNameTags{"LevelRendererPlayer::extractNameTags",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 02 00 00 48 8D AC 24 80 00 00 00 0F 29 BD C0 01 00 00 0F 29 B5 B0 01 00 00 48 C7 85 A8 01 00 00 FE FF FF FF 48 89 CE 4C 89 85 A0 01 00 00 49 8B 88 00 01 00 00 48 8B 41 08"};
    // vector<NameTagRenderObject>* ActorRenderDispatcher::extractRenderTextObjects(this, out, Font&, Tessellator&, Actor&, const string&, Vec3 camera, float, Color)
    inline constexpr Def ExtractActorText{"ActorRenderDispatcher::extractRenderTextObjects",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 02 00 00 48 8D AC 24 80 00 00 00 44 0F 29 95 A0 01 00 00 44 0F 29 8D 90 01 00 00 44 0F 29 85 80 01 00 00 0F 29 BD 70 01 00 00 0F 29 B5 60 01 00 00 48 C7 85 58 01 00 00 FE FF FF FF"};
    // static NameTagRenderObject* BaseActorRenderer::_extractRenderTextObject(out, Tessellator&, const string&, const vector<int>& half widths, const Vec3&, const Color&,
    // const MaterialPtr*, const MaterialPtr*, const Color&, float scale, const optional<Quaternion>&, float line gap)
    inline constexpr Def ExtractText{"BaseActorRenderer::_extractRenderTextObject",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 03 00 00 48 8D AC 24 80 00 00 00 44 0F 29 9D A0 02 00 00 44 0F 29 95 90 02 00 00 44 0F 29 8D 80 02 00 00 44 0F 29 85 70 02 00 00 0F 29 BD 60 02 00 00 0F 29 B5 50 02 00 00"};
    // Draws one name tag: (ScreenContext&, ViewRenderObject& (camera position first), NameTagRenderObject&, Font&, ...); called by
    // LevelRendererPlayer::callRenderNameTags for each
    inline constexpr Def DrawNameTag{"name tag drawing",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 03 00 00 48 8D AC 24 80 00 00 00 44 0F 29 BD C0 02 00 00 44 0F 29 B5 B0 02 00 00 44 0F 29 AD A0 02 00 00 44 0F 29 A5 90 02 00 00 44 0F 29 9D 80 02 00 00 44 0F 29 95 70 02 00 00"};
    // LevelRendererPlayer::extractNameTags, its loop over the actors: mov rbx,[actor]; cmp rbx,local player; je next (kNameTagOwnPlayerJump
    // bytes in: 74 DA); mov rax,[rbx]; mov rax,[rax+0F8h]; mov rcx,rbx; call
    inline constexpr Def NameTagOwnPlayer{"extractNameTags skips the local player",
        "49 8B 1C 24 48 3B 9D B8 00 00 00 74 DA 48 8B 03 48 8B 80 F8 00 00 00 48 89 D9 FF 15"};
    inline constexpr int kNameTagOwnPlayerJump = 11;
    // HudScreenController's "#slot_selected" binding: cmp ebx,[rbp+selected slot]; sete al; ... (Hotbar Animations patches the compare)
    inline constexpr Def HotbarSelected{"hotbar selected slot", "3B 9D A4 03 00 00 0F 94 C0 80 BD A0 03 00 00 00 0F 94 C1 20 C1 88 8D F0 03 00 00"};
    // UIAnimationComponent::_tickUIAnim(component, UIAnim*, new animations, seconds)
    inline constexpr Def TickUiAnim{"UIAnimationComponent::_tickUIAnim",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC E8 00 00 00 48 8D AC 24 80 00 00 00 44 0F 29 45 50 0F 29 7D 40 0F 29 75 30 48 C7 45 28 FE FF FF FF 0F 28 D3 4D 89 C5"};
    // void LegacyClientNetworkHandler::handle(this, const NetworkIdentifier&, const ContainerOpenPacket& / ContainerClosePacket&)
    inline constexpr Def HandleContainerOpen{"LegacyClientNetworkHandler::handle(ContainerOpenPacket)",
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC E8 00 00 00 48 8D AC 24 80 00 00 00 48 C7 45 60 FE FF FF FF 4C 89 C6 48 89 D7 48 89 CB 48 8B 49 60"};
    inline constexpr Def HandleContainerClose{"LegacyClientNetworkHandler::handle(ContainerClosePacket)",
        "55 41 57 41 56 41 54 56 57 53 48 81 EC A0 00 00 00 48 8D AC 24 80 00 00 00 48 C7 45 18 FE FF FF FF 4C 89 C6 48 89 CB 48 8B 49 60"};
    // void LoopbackPacketSender::sendToServer(this, Packet&)
    inline constexpr Def SendToServer{"LoopbackPacketSender::sendToServer",
        "41 57 41 56 41 54 56 57 55 53 48 81 EC 90 01 00 00 48 89 D6 48 8B 05 ? ? ? ?"};
    inline constexpr uint8_t kHotbarSelectedCompare[6] = {0x3B, 0x9D, 0xA4, 0x03, 0x00, 0x00};
}
