// Armor HUD: armor icons (game textures via icons.cpp) with durability bars.
#include "hudstyle.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;

    // ------------------------------------------------------------ Armor
    // Armor pieces as the game's own item icons (Icons: resource pack textures), each with a small
    // durability bar under it. Vertical (optional value to the right) or horizontal (value below).
    class ArmorHud : public StyledHud
    {
    public:
        enum
        {
            kDurability, kEmpty, kLayout, kBackground, kIconSize, kBar, kBarColor, kBarCustom, kBarHeight, kTextSize, kTextColor, kTextCustom, kTextShadow,
            kSide, kGapSize, kHeld, kWarn, kWarnAt
        };
        ArmorHud() : StyledHud("Armor HUD", "Your armor pieces and their durability", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeChoice("Durability", 2, {"Remaining", "Percent", "Bar only", "Left / max"}));
            settings.push_back(Setting::MakeToggle("Show empty slots", false));
            settings.push_back(Setting::MakeChoice("Layout", 0, {"Vertical", "Horizontal"}));
            settings.push_back(Setting::MakeToggle("Background", true));
            settings.push_back(Setting::MakeChoice("Icon size", 1, {"Small", "Normal", "Large"}));
            settings.push_back(Setting::MakeToggle("Durability bar", true).In("BAR"));
            settings.push_back(Setting::MakeChoice("Bar fill", 0, {"By durability", "Accent", "Custom"}).In("BAR").Under(kBar).Label("Color"));
            settings.push_back(Setting::MakeColor("Bar fill color", IM_COL32(110, 220, 130, 255)).In("BAR").Under(kBarColor, 2).Label("Color"));
            settings.push_back(Setting::MakeSlider("Bar height", 3.f, 2.f, 8.f, "%.0f px").In("BAR").Under(kBar));
            settings.push_back(Setting::MakeSlider("Text size", 12.f, 9.f, 22.f, "%.0f px").In("TEXT", "Size"));
            settings.push_back(Setting::MakeChoice("Text color", 0, {"Custom", "By durability", "Accent"}).In("TEXT"));
            settings.push_back(Setting::MakeColor("Custom text color", Theme::kText).In("TEXT").Under(kTextColor, 0).Label("Color"));
            settings.push_back(Setting::MakeToggle("Text shadow", false).In("TEXT"));
            settings.push_back(Setting::MakeChoice("Text side", 0, {"Right", "Left"}).In("TEXT").Desc("Vertical layout: which side of the icons"));
            settings.push_back(Setting::MakeSlider("Spacing", 6.f, 0.f, 20.f, "%.0f px").In("EXTRAS", "Spacing"));
            settings.push_back(Setting::MakeToggle("Show held item", false).In("EXTRAS").Desc("The tool or sword in your hand, when it has durability"));
            settings.push_back(Setting::MakeToggle("Low durability warning", true).In("EXTRAS").Desc("A piece about to break blinks red"));
            settings.push_back(Setting::MakeSlider("Warn below", 10.f, 2.f, 40.f, "%.0f%%").In("EXTRAS").Under(kWarn));
            card.Add(this, kBackground);
        }
        bool SettingVisible(int i) const override
        {
            if (i == kSide) return settings[kLayout].choice == 0 && settings[kDurability].choice != 2;
            if (i == kTextSize || i == kTextColor || i == kTextShadow) return settings[kDurability].choice != 2;
            return true;
        }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            Game::ArmorPiece armor[5];
            bool live = Game::PlayerArmor(armor);
            int present = 0;
            if (live) for (int i = 0; i < 4; ++i) present += armor[i].present;
            armor[4] = {};
            if (S(kHeld).on) HeldPiece(armor[4]);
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
                if (S(kHeld).on && !armor[4].present)
                {
                    armor[4].present = true, armor[4].damage = 300, armor[4].maxDamage = 1561;
                    strcpy_s(armor[4].name, "Diamond Sword");
                    strcpy_s(armor[4].id, "diamond_sword");
                }
                live = true;
            }
            if (!live) return {0, 0};

            static const char* kEmptyIcons[] = {"empty_armor_slot_helmet", "empty_armor_slot_chestplate", "empty_armor_slot_leggings",
                                           "empty_armor_slot_boots"};
            const bool horizontal = S(kLayout).choice == 1, text = S(kDurability).choice != 2, bar = S(kBar).on;
            const float icon = S(kIconSize).choice == 0 ? 24.f : S(kIconSize).choice == 1 ? 32.f : 48.f;
            const float barGap = bar ? 3.f : 0.f, barH = bar ? std::round(S(kBarHeight).value) : 0.f, pad = S(kBackground).on ? 8.f : 0.f;
            const float gap = std::round(S(kGapSize).value) + (horizontal ? 2.f : 0.f), fontSize = std::round(S(kTextSize).value);
            ImFont* font = Theme::Semi();

            struct Cell { int slot; char value[24]; float textW; };
            Cell cells[5];
            int n = 0;
            float maxTextW = 0.f;
            for (int i = 0; i < 5; ++i)
            {
                const auto& a = armor[i];
                if (!a.present && (i == 4 || !S(kEmpty).on)) continue;
                Cell& c = cells[n++];
                c = {i, "", 0.f};
                if (a.present && a.maxDamage > 0 && text)
                {
                    const int left = std::max(a.maxDamage - a.damage, 0);
                    if (S(kDurability).choice == 0) snprintf(c.value, sizeof c.value, "%d", left);
                    else if (S(kDurability).choice == 3) snprintf(c.value, sizeof c.value, "%d/%d", left, a.maxDamage);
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
            if (S(kBackground).on) card.Draw(dl, pos, pos + size);
            const bool textLeft = !horizontal && S(kSide).choice == 1 && maxTextW > 0.f;

            Icons::PixelArt(dl);
            for (int k = 0; k < n; ++k)
            {
                const Cell& c = cells[k];
                const auto& a = armor[c.slot];
                const ImVec2 cell = horizontal ? ImVec2{pos.x + pad + k * (cellW + gap), pos.y + pad}
                                               : ImVec2{pos.x + pad, pos.y + pad + k * (cellH + gap)};
                const ImVec2 ip = {std::round(horizontal ? cell.x + (cellW - icon) * 0.5f : textLeft ? cell.x + cellW - icon : cell.x), std::round(cell.y)};
                if (!a.present)
                {
                    if (ImTextureID tex = Icons::Item(kEmptyIcons[c.slot]))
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
                const float frac = a.maxDamage > 0 ? std::clamp(static_cast<float>(a.maxDamage - a.damage) / a.maxDamage, 0.f, 1.f) : 1.f;
                // green -> yellow -> red
                const ImU32 rated = frac > 0.5f ? IM_COL32(int(255 * (1 - frac) * 2), 210, 90, 255) : IM_COL32(240, int(210 * frac * 2), 70, 255);
                const bool warn = S(kWarn).on && a.maxDamage > 0 && frac * 100.f <= S(kWarnAt).value;
                if (warn) // blinks about once a second
                    dl->AddRectFilled(ip - ImVec2{2.f, 2.f}, ip + ImVec2{icon + 2.f, icon + 2.f}, IM_COL32(255, 60, 60, int(60.f + 55.f * std::sin(Now() * 7.f))), 5.f);
                if (warn && tex) dl->AddImage(tex, ip, ip + ImVec2{icon, icon}, {0, 0}, {1, 1}, tint); // over the red
                if (a.maxDamage > 0 && bar)
                {
                    const int fill = S(kBarColor).choice;
                    const ImU32 col = fill == 0 ? rated : fill == 1 ? Theme::Accent() : S(kBarCustom).color;
                    const float by = ip.y + icon + barGap, x0 = ip.x + 1.f, x1 = ip.x + icon - 1.f, r = barH * 0.5f;
                    dl->AddRectFilled({x0, by}, {x1, by + barH}, IM_COL32(255, 255, 255, 22), r);
                    dl->AddRectFilled({x0, by}, {x0 + std::max((x1 - x0) * frac, std::min(barH, x1 - x0)), by + barH}, col, r);
                }
                if (c.value[0])
                {
                    ImVec2 tp = horizontal ? ImVec2{cell.x + (cellW - c.textW) * 0.5f, ip.y + iconBlockH + 4.f}
                                : textLeft ? ImVec2{ip.x - 8.f - c.textW, ip.y + (iconBlockH - fontSize) * 0.5f}
                                           : ImVec2{ip.x + icon + 8.f, ip.y + (iconBlockH - fontSize) * 0.5f};
                    tp = {std::round(tp.x), std::round(tp.y)};
                    const int mode = S(kTextColor).choice;
                    const ImU32 col = mode == 0 ? S(kTextCustom).color : mode == 1 ? rated : Theme::Accent();
                    if (S(kTextShadow).on) dl->AddText(font, fontSize, tp + ImVec2{1.f, 1.f}, IM_COL32(0, 0, 0, 170), c.value);
                    dl->AddText(font, fontSize, tp, col, c.value);
                }
            }
            Icons::Smooth(dl);
            return size;
        }

    private:
        static void HeldPiece(Game::ArmorPiece& out)
        {
            Game::Stack held{};
            if (!Game::HeldStack(held) || held.maxDamage <= 0) return;
            out.present = true, out.damage = held.damage, out.maxDamage = held.maxDamage;
            snprintf(out.id, sizeof out.id, "%s", held.name);
            snprintf(out.name, sizeof out.name, "%s", held.name);
        }
    };
}

Module* CreateArmorHud() { return new ArmorHud(); }
