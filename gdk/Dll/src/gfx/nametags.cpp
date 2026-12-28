// The game's name tags: LevelRendererPlayer::extractNameTags calls ActorRenderDispatcher::extractRenderTextObjects for each actor with a
// tag, which ends in BaseActorRenderer::_extractRenderTextObject with everything about one tag: position, scale, half the width of each line.
// The game prepares a frame while an earlier one is still being drawn, so a tag counts from the moment it is drawn, with the camera it
// is drawn for: with the newest prepared ones the place was a frame off in fast turns.
#include "nametags.h"
#include "common.h"
#include "sigs.h"
#include <mutex>

namespace
{
    using NameTags::Tag;
    std::atomic<bool> s_want = false;
    std::mutex s_lock;
    std::vector<Tag> s_prepared[4], s_drawn; // the last prepared frames, the frame drawn last
    unsigned s_next = 0, s_drawnFrame = 0;
    // The game's thread, inside extractNameTags:
    thread_local bool t_collecting = false;
    thread_local uintptr_t t_actor = 0;
    std::vector<Tag> s_now;

    using ExtractAllFn = void*(__fastcall*)(void* self, void* result, void* screen);
    ExtractAllFn oExtractAll;
    void* __fastcall hkExtractAll(void* self, void* result, void* screen)
    {
        if (!s_want) return oExtractAll(self, result, screen);
        s_now.clear();
        t_collecting = true;
        void* r = oExtractAll(self, result, screen);
        t_collecting = false;
        std::lock_guard lock(s_lock);
        s_prepared[s_next++ % std::size(s_prepared)].swap(s_now);
        return r;
    }

    using ExtractActorFn = void*(__fastcall*)(void* self, void* result, void* font, void* tess, uintptr_t actor, const void* text, const void* camera, float partial, const void* color);
    ExtractActorFn oExtractActor;
    void* __fastcall hkExtractActor(void* self, void* result, void* font, void* tess, uintptr_t actor, const void* text, const void* camera, float partial, const void* color)
    {
        t_actor = t_collecting ? actor : 0;
        void* r = oExtractActor(self, result, font, tess, actor, text, camera, partial, color);
        t_actor = 0;
        return r;
    }

    using ExtractTextFn = void*(__fastcall*)(void* result, void* tess, const void* text, const std::vector<int>* halfWidths, const World::Vec3* at, const void* color,
                                             const void* material, const void* materialBack, const void* back, float scale, const void* rotation, float lineGap);
    ExtractTextFn oExtractText;
    void* __fastcall hkExtractText(void* result, void* tess, const void* text, const std::vector<int>* halfWidths, const World::Vec3* at, const void* color,
                                   const void* material, const void* materialBack, const void* back, float scale, const void* rotation, float lineGap)
    {
        if (t_actor && s_now.size() < 256)
        {
            int widths[2 * 8];
            uintptr_t range[2]{};
            Tag tag{};
            if (Game::Read(reinterpret_cast<uintptr_t>(halfWidths), range) && range[1] > range[0] && Game::Read(reinterpret_cast<uintptr_t>(at), tag.at))
            {
                tag.lines = static_cast<int>(std::min<size_t>((range[1] - range[0]) / sizeof(int), std::size(widths)));
                if (Game::Read(reinterpret_cast<const void*>(range[0]), widths, tag.lines * sizeof(int)))
                {
                    tag.halfWidth = static_cast<float>(*std::max_element(widths, widths + tag.lines));
                    tag.scale = scale, tag.lineHeight = 10.f + lineGap, tag.own = t_actor == Game::LocalPlayer();
                    s_now.push_back(tag);
                }
            }
        }
        return oExtractText(result, tess, text, halfWidths, at, color, material, materialBack, back, scale, rotation, lineGap);
    }

    using DrawFn = void*(__fastcall*)(void* screen, const World::Vec3* camera, uintptr_t object, void* font, void* a5);
    DrawFn oDraw;
    void* __fastcall hkDraw(void* screen, const World::Vec3* camera, uintptr_t object, void* font, void* a5) // render thread
    {
        World::Vec3 at, eye;
        if (s_want && Game::Read(object + 0x50, at) && Game::Read(reinterpret_cast<uintptr_t>(camera), eye))
        {
            const unsigned frame = World::CameraFrame();
            std::lock_guard lock(s_lock);
            if (frame != s_drawnFrame) s_drawn.clear(), s_drawnFrame = frame;
            const Tag* found = nullptr;
            for (const auto& prepared : s_prepared)
                for (const Tag& tag : prepared)
                    if (!memcmp(&tag.at, &at, sizeof at)) found = &tag;
            if (found && s_drawn.size() < 256) s_drawn.push_back(*found), s_drawn.back().camera = eye;
        }
        return oDraw(screen, camera, object, font, a5);
    }
}

namespace NameTags
{
    void Install()
    {
        using namespace ModuleUtil;
        const bool ok = Hook(Sigs::Resolve(Sigs::ExtractNameTags), &hkExtractAll, reinterpret_cast<void**>(&oExtractAll), "LevelRendererPlayer::extractNameTags") &&
                        Hook(Sigs::Resolve(Sigs::ExtractActorText), &hkExtractActor, reinterpret_cast<void**>(&oExtractActor), "ActorRenderDispatcher::extractRenderTextObjects") &&
                        Hook(Sigs::Resolve(Sigs::ExtractText), &hkExtractText, reinterpret_cast<void**>(&oExtractText), "BaseActorRenderer::_extractRenderTextObject") &&
                        Hook(Sigs::Resolve(Sigs::DrawNameTag), &hkDraw, reinterpret_cast<void**>(&oDraw), "name tag drawing");
        if (!ok) Log("nametags: not found, they blur with Motion Blur");
    }
    void Want(bool on)
    {
        if (s_want.exchange(on) == on || on) return;
        std::lock_guard lock(s_lock);
        s_drawn.clear();
        for (auto& prepared : s_prepared) prepared.clear();
    }
    std::vector<Tag> Last()
    {
        std::lock_guard lock(s_lock);
        return World::CameraFrame() - s_drawnFrame <= 1 ? s_drawn : std::vector<Tag>{}; // drawn before or after the camera counts on
    }

    // As the game draws it (BaseActorRenderer's text drawing, 26.51 0x1f125c0): turned to the camera, 1.6 / 60 blocks per font pixel,
    // 0.125 higher per further line, the box from 1 pixel above the text down.
    bool Corners(const Tag& tag, const float view[16], const float proj[16], float corners[8])
    {
        const float size = tag.scale * 1.6f / 60.f;
        World::Vec3 d = tag.at - tag.camera;
        const float flat = std::sqrt(d.x * d.x + d.z * d.z), length = std::sqrt(flat * flat + d.y * d.y);
        if (flat < 1e-4f) return false;
        const World::Vec3 right = {-d.z / flat, 0.f, d.x / flat};
        const World::Vec3 up = {-d.x * d.y / (flat * length), flat / length, -d.z * d.y / (flat * length)};
        d.y += (tag.lines - 1) * 0.125f;
        const float half = (tag.halfWidth + 1.f) * size, top = size, bottom = -(tag.lines * tag.lineHeight - 1.f) * size;
        const float at[4][2] = {{-half, top}, {half, top}, {half, bottom}, {-half, bottom}};
        float lo[2] = {1.f, 1.f}, hi[2] = {0.f, 0.f};
        for (int i = 0; i < 4; ++i)
        {
            const World::Vec3 p = d + right * at[i][0] + up * at[i][1];
            const auto along = [&](int k) { return view[k] * p.x + view[4 + k] * p.y + view[8 + k] * p.z; };
            const float z = -along(2);
            if (z < 0.05f) return false;
            corners[i * 2] = 0.5f + along(0) * std::fabs(proj[0]) * 0.5f / z, corners[i * 2 + 1] = 0.5f - along(1) * std::fabs(proj[5]) * 0.5f / z;
            // Two pixels of room: the outermost pixels would leave a faint streak beside the tag.
            corners[i * 2] += i == 0 || i == 3 ? -0.0012f : 0.0012f, corners[i * 2 + 1] += i < 2 ? -0.0021f : 0.0021f;
            for (int k = 0; k < 2; ++k) lo[k] = std::min(lo[k], corners[i * 2 + k]), hi[k] = std::max(hi[k], corners[i * 2 + k]);
        }
        return hi[0] > 0.f && lo[0] < 1.f && hi[1] > 0.f && lo[1] < 1.f;
    }
}
