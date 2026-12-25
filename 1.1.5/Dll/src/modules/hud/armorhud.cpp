// Armor HUD: armor icons (game textures via icons.cpp) with durability bars.
#include "common.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Armor
    // Armor pieces as the game's own item icons (Icons: resource pack textures), each with a small
    // durability bar under it. Vertical (optional value to the right) or horizontal (value below).
    class ArmorHud : public Module
    {
    public:
        ArmorHud() : Module("Armor HUD", "Your armor pieces and their durability", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Durability", 2, {"Remaining", "Percent", "Bar only"}));
            settings.push_back(Setting::MakeToggle("Show empty slots", false));
            settings.push_back(Setting::MakeChoice("Layout", 0, {"Vertical", "Horizontal"}));
            settings.push_back(Setting::MakeToggle("Background", true));
            settings.push_back(Setting::MakeChoice("Icon size", 1, {"Small", "Normal", "Large"}));
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            Game::ArmorPiece armor[4];
            bool live = Game::PlayerArmor(armor);
            int present = 0;
            if (live) for (auto& a : armor) present += a.present;
            if (preview && (!live || !present))
            {
                // Sample set for the HUD editor.
                const struct { const char *name, *id; int damage, max; } sample[4] = {
                    {"Diamond Helmet", "diamond_helmet", 40, 363}, {"Diamond Chestplate", "diamond_chestplate", 120, 528},
                    {"Iron Leggings", "iron_leggings", 150, 225}, {"Iron Boots", "iron_boots", 160, 195}};
                for (int i = 0; i < 4; ++i)
                {
                    armor[i] = {};
                    armor[i].present = true;
                    armor[i].damage = sample[i].damage;
                    armor[i].maxDamage = sample[i].max;
                    strcpy_s(armor[i].name, sample[i].name);
                    strcpy_s(armor[i].id, sample[i].id);
                }
                live = true;
            }
            if (!live) return {0, 0};

            static const char* kEmpty[] = {"empty_armor_slot_helmet", "empty_armor_slot_chestplate", "empty_armor_slot_leggings",
                                           "empty_armor_slot_boots"};
            const bool horizontal = S(2).choice == 1, text = S(0).choice != 2;
            const float icon = S(4).choice == 0 ? 24.f : S(4).choice == 1 ? 32.f : 48.f;
            const float barGap = 3.f, barH = 3.f, pad = S(3).on ? 8.f : 0.f, gap = horizontal ? 8.f : 6.f, fontSize = 12.f;
            ImFont* font = Theme::Semi();

            struct Cell { int slot; char value[24]; float textW; };
            Cell cells[4];
            int n = 0;
            float maxTextW = 0.f;
            for (int i = 0; i < 4; ++i)
            {
                const auto& a = armor[i];
                if (!a.present && !S(1).on) continue;
                Cell& c = cells[n++];
                c = {i, "", 0.f};
                if (a.present && a.maxDamage > 0 && text)
                {
                    const int left = std::max(a.maxDamage - a.damage, 0);
                    if (S(0).choice == 0) snprintf(c.value, sizeof c.value, "%d", left);
                    else snprintf(c.value, sizeof c.value, "%d%%", static_cast<int>(100.f * left / a.maxDamage + 0.5f));
                    c.textW = font->CalcTextSizeA(fontSize, FLT_MAX, 0, c.value).x;
                    maxTextW = std::max(maxTextW, c.textW);
                }
            }
            if (!n) return {0, 0};

            const float iconBlockH = icon + barGap + barH;
            float cellW, cellH;
            if (horizontal)
            {
                cellW = std::max(icon, maxTextW);
                cellH = iconBlockH + (maxTextW > 0.f ? 4.f + fontSize : 0.f);
            }
            else
            {
                cellW = icon + (maxTextW > 0.f ? 8.f + maxTextW : 0.f);
                cellH = iconBlockH;
            }
            const ImVec2 size = horizontal ? ImVec2{pad * 2 + n * cellW + (n - 1) * gap, pad * 2 + cellH}
                                           : ImVec2{pad * 2 + cellW, pad * 2 + n * cellH + (n - 1) * gap};
            if (S(3).on)
            {
                dl->AddRectFilled(pos, pos + size, Theme::kHudBg, 8.f);
                dl->AddRect(pos, pos + size, Theme::kHudBorder, 8.f);
            }

            Icons::PixelArt(dl);
            for (int k = 0; k < n; ++k)
            {
                const Cell& c = cells[k];
                const auto& a = armor[c.slot];
                const ImVec2 cell = horizontal ? ImVec2{pos.x + pad + k * (cellW + gap), pos.y + pad}
                                               : ImVec2{pos.x + pad, pos.y + pad + k * (cellH + gap)};
                const ImVec2 ip = {std::round(horizontal ? cell.x + (cellW - icon) * 0.5f : cell.x), std::round(cell.y)};
                if (!a.present)
                {
                    if (ImTextureID tex = Icons::Item(kEmpty[c.slot]))
                        dl->AddImage(tex, ip, ip + ImVec2{icon, icon}, {0, 0}, {1, 1}, IM_COL32(255, 255, 255, 90));
                    continue;
                }
                ImTextureID tex = Icons::Item(a.id);
                if (!tex && !strncmp(a.id, "golden_", 7)) // item ids say golden_, the files gold_
                {
                    char alt[48];
                    snprintf(alt, sizeof alt, "gold_%s", a.id + 7);
                    tex = Icons::Item(alt);
                }
                // Leather icons are greyscale: the game tints them (undyed brown).
                const ImU32 tint = !strncmp(a.id, "leather_", 8) ? IM_COL32(160, 101, 64, 255) : IM_COL32_WHITE;
                if (tex) dl->AddImage(tex, ip, ip + ImVec2{icon, icon}, {0, 0}, {1, 1}, tint);
                else
                {
                    // No icon (e.g. a pumpkin): initials on a tile.
                    dl->AddRectFilled(ip, ip + ImVec2{icon, icon}, IM_COL32(255, 255, 255, 18), 4.f);
                    char initials[3] = {a.name[0], 0, 0};
                    const char* space = strchr(a.name, ' ');
                    if (space && space[1]) initials[1] = space[1];
                    const ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0, initials);
                    dl->AddText(font, fontSize, ip + ImVec2{(icon - ts.x) * 0.5f, (icon - ts.y) * 0.5f}, Theme::kTextDim, initials);
                }
                if (a.maxDamage > 0)
                {
                    const float frac = std::clamp(static_cast<float>(a.maxDamage - a.damage) / a.maxDamage, 0.f, 1.f);
                    // green -> yellow -> red
                    const ImU32 col = frac > 0.5f ? IM_COL32(int(255 * (1 - frac) * 2), 210, 90, 255) : IM_COL32(240, int(210 * frac * 2), 70, 255);
                    const float by = ip.y + icon + barGap, x0 = ip.x + 1.f, x1 = ip.x + icon - 1.f;
                    dl->AddRectFilled({x0, by}, {x1, by + barH}, IM_COL32(255, 255, 255, 22), 1.5f);
                    dl->AddRectFilled({x0, by}, {x0 + std::max((x1 - x0) * frac, barH), by + barH}, col, 1.5f);
                }
                if (c.value[0])
                {
                    const ImVec2 tp = horizontal ? ImVec2{cell.x + (cellW - c.textW) * 0.5f, ip.y + iconBlockH + 4.f}
                                                 : ImVec2{ip.x + icon + 8.f, ip.y + (iconBlockH - fontSize) * 0.5f};
                    dl->AddText(font, fontSize, tp, Theme::kText, c.value);
                }
            }
            Icons::Smooth(dl);
            return size;
        }
    };
}

Module* CreateArmorHud() { return new ArmorHud(); }
