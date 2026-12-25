// Item Counter: how many blocks, arrows, pearls, golden apples, potions... are in your inventory
// (Game::Inventory = the player's 36 slots). Items are matched by their id name ("ender_pearl"); blocks =
// block items minus the small non-full ones. Icons are the game's own textures (Icons reads the packed
// 1.26 archives).
#include "hudstyle.h"
#include "icons.h"

namespace
{
    using namespace ModuleUtil;

    constexpr int kHealing = 21, kStrongHealing = 22; // potion aux

    bool Is(const Game::Stack& s, const char* name) { return !strcmp(s.name, name); }

    // Block items you'd bridge / build with: every block item except the small non-full ones (torches,
    // plants, rails, buttons, ladders...).
    bool BuildingBlock(const Game::Stack& s)
    {
        if (!s.block) return false;
        static const char* kSkip[] = {"torch", "rail", "button", "pressure_plate", "sapling", "flower", "door", "sign", "ladder", "lever",
                                      "carpet", "banner", "vine", "fence", "wall", "pane", "bars", "slab", "stairs", "lantern", "chain",
                                      "candle", "flower_pot", "head", "skull", "bed", "redstone", "repeater", "comparator", "hopper", "cake",
                                      "web", "short_grass", "tall_grass", "fern", "mushroom", "bush", "kelp", "seagrass", "coral", "snow_layer",
                                      "tripwire", "string", "dandelion", "poppy", "tulip", "orchid", "allium", "azure", "daisy", "lily",
                                      "cornflower", "rose", "peony", "lilac", "sunflower", "dripleaf", "spore", "roots", "sprouts", "pickle",
                                      "frame", "anvil", "bell", "brewing", "cauldron", "campfire", "end_rod", "lightning_rod", "scaffolding",
                                      "amethyst_bud", "amethyst_cluster", "pointed_dripstone", "glow_lichen", "moss_carpet", "hanging_roots"};
        for (const char* k : kSkip)
            if (strstr(s.name, k)) return false;
        return true;
    }

    class ItemCounter : public StyledHud
    {
    public:
        enum
        {
            kBlocks, kBlockMode, kArrows, kPearls, kApples, kPotions, kPotionMode, kSnow, kTotems, kXp, kHeld,
            kLayout, kStyle, kIconSize, kHideZero, kBackground, kShadow, kTextColor, kLow, kLowAt, kLowColor, kTextSize, kSpacing, kFont
        };
        ItemCounter() : StyledHud("Item Counter", "Blocks, arrows, pearls, potions and more left in your inventory", Category::Hud)
        {
            hud = true;
            settings.push_back(Setting::MakeToggle("Blocks", true).In("ITEMS"));
            settings.push_back(Setting::MakeChoice("Count blocks", 0, {"All blocks", "Held block"})
                                   .Under(kBlocks)
                                   .Descs({"Every placeable block you carry", "Only the kind of block in your hand (e.g. white wool)"}));
            settings.push_back(Setting::MakeToggle("Arrows", true).In("ITEMS"));
            settings.push_back(Setting::MakeToggle("Ender pearls", true).In("ITEMS"));
            settings.push_back(Setting::MakeToggle("Golden apples", true).In("ITEMS").Desc("Enchanted ones included"));
            settings.push_back(Setting::MakeToggle("Potions", false).In("ITEMS"));
            settings.push_back(Setting::MakeChoice("Count potions", 0, {"Healing splash", "All splash", "All potions"}).Under(kPotions));
            settings.push_back(Setting::MakeToggle("Snowballs and eggs", false).In("ITEMS"));
            settings.push_back(Setting::MakeToggle("Totems", false).In("ITEMS"));
            settings.push_back(Setting::MakeToggle("XP bottles", false).In("ITEMS"));
            settings.push_back(Setting::MakeToggle("Held item", false).In("ITEMS").Desc("How many of the item in your hand you have in total"));

            settings.push_back(Setting::MakeChoice("Layout", 0, {"Vertical", "Horizontal"}).In("LOOK"));
            settings.push_back(Setting::MakeChoice("Style", 0, {"Icon", "Icon + name", "Name only"}).In("LOOK"));
            settings.push_back(Setting::MakeChoice("Icon size", 1, {"Small", "Normal", "Large"}).In("LOOK"));
            settings.push_back(Setting::MakeToggle("Hide when zero", true).In("LOOK").Desc("Items you don't carry aren't shown"));
            settings.push_back(Setting::MakeToggle("Background", true).In("LOOK"));
            settings.push_back(Setting::MakeToggle("Text shadow", false).In("LOOK"));
            settings.push_back(Setting::MakeColor("Text color", IM_COL32(236, 236, 244, 255)).In("LOOK"));
            settings.push_back(Setting::MakeToggle("Low warning", true).In("LOOK").Desc("The count changes color when you're running out"));
            settings.push_back(Setting::MakeSlider("Low at", 8.f, 1.f, 64.f, "%.0f or less").Under(kLow));
            settings.push_back(Setting::MakeColor("Warning color", IM_COL32(255, 96, 96, 255)).Under(kLow));
            settings.push_back(Setting::MakeSlider("Text size", 13.f, 10.f, 24.f, "%.0f px").In("SIZE", "Text"));
            settings.push_back(Setting::MakeSlider("Spacing", 5.f, 0.f, 20.f, "%.0f px").In("SIZE", "Spacing"));
            settings.push_back(Setting::MakeChoice("Number font", 0, {"Semibold", "Regular", "Mono"}).In("SIZE"));
            card.Add(this, kBackground);
        }
        bool SettingVisible(int index) const override { return index != kIconSize || settings[kStyle].choice != 2; }

        ImVec2 OnHud(ImDrawList* dl, ImVec2 pos, bool preview) override
        {
            const ULONGLONG now = GetTickCount64();
            if (now - lastPoll >= 200) lastPoll = now, Poll();
            Entry shown[16];
            int n = 0;
            for (int i = 0; i < count; ++i)
                if (entries[i].count > 0 || !S(kHideZero).on) shown[n++] = entries[i];
            if (!live && preview)
            {
                // Sample set for the HUD editor.
                n = 0;
                const Entry sample[] = {{"Blocks", "", "wool_colored_white", 128}, {"Arrows", "arrow", "", 37}, {"Ender pearls", "ender_pearl", "", 5},
                                        {"Golden apples", "apple_golden", "", 3}};
                for (const Entry& e : sample) shown[n++] = e;
            }
            if (!n) return {0, 0};

            const bool horizontal = S(kLayout).choice == 1, icons = S(kStyle).choice != 2, names = S(kStyle).choice != 0;
            const float icon = !icons ? 0.f : S(kIconSize).choice == 0 ? 16.f : S(kIconSize).choice == 1 ? 24.f : 32.f;
            const float fontSize = std::round(S(kTextSize).value), pad = S(kBackground).on ? 8.f : 0.f, gap = std::round(S(kSpacing).value) + (horizontal ? 7.f : 0.f);
            const float rowH = std::max(icon, fontSize + 2.f);
            ImFont* font = S(kFont).choice == 1 ? Theme::Regular() : S(kFont).choice == 2 ? Theme::Mono() : Theme::Semi();
            ImFont* nameFont = Theme::Regular();

            // Column widths (vertical: names line up, counts right-aligned after them).
            char counts[16][12];
            float nameW[16], countW[16], maxName = 0.f, maxCount = 0.f;
            for (int i = 0; i < n; ++i)
            {
                snprintf(counts[i], sizeof counts[i], "%d", shown[i].count);
                countW[i] = font->CalcTextSizeA(fontSize, FLT_MAX, 0, counts[i]).x;
                nameW[i] = names ? nameFont->CalcTextSizeA(fontSize, FLT_MAX, 0, shown[i].label).x : 0.f;
                maxName = std::max(maxName, nameW[i]);
                maxCount = std::max(maxCount, countW[i]);
            }
            auto cellWidth = [&](int i) {
                const float iw = icon > 0.f ? icon + 6.f : 0.f;
                if (horizontal) return iw + (names ? nameW[i] + 6.f : 0.f) + countW[i];
                return iw + (names ? maxName + 10.f : 0.f) + maxCount;
            };
            ImVec2 size{0.f, 0.f};
            if (horizontal)
            {
                for (int i = 0; i < n; ++i) size.x += cellWidth(i) + (i ? gap : 0.f);
                size.y = rowH;
            }
            else
            {
                size.x = cellWidth(0);
                size.y = n * rowH + (n - 1) * gap;
            }
            size = {size.x + pad * 2.f, size.y + pad * 2.f};
            if (S(kBackground).on) card.Draw(dl, pos, pos + size);

            const ImU32 text = S(kTextColor).color, low = S(kLowColor).color;
            auto drawText = [&](ImFont* f, ImVec2 p, ImU32 col, const char* s) {
                p = {std::round(p.x), std::round(p.y)};
                if (S(kShadow).on) dl->AddText(f, fontSize, p + ImVec2{1.f, 1.f}, IM_COL32(0, 0, 0, 160), s);
                dl->AddText(f, fontSize, p, col, s);
            };
            float x = pos.x + pad, y = pos.y + pad;
            for (int i = 0; i < n; ++i)
            {
                const Entry& e = shown[i];
                float cx = x;
                const float ty = y + (rowH - fontSize) * 0.5f - 1.f;
                if (icon > 0.f)
                {
                    const ImVec2 ip = {std::round(cx), std::round(y + (rowH - icon) * 0.5f)};
                    if (ImTextureID tex = Icon(e))
                    {
                        Icons::PixelArt(dl);
                        dl->AddImage(tex, ip, ip + ImVec2{icon, icon});
                        Icons::Smooth(dl);
                    }
                    else
                    {
                        // No texture (e.g. most blocks by name): first letter on a tile.
                        dl->AddRectFilled(ip, ip + ImVec2{icon, icon}, IM_COL32(255, 255, 255, 22), 4.f);
                        const char initial[2] = {e.label[0], 0};
                        DrawCentered(dl, font, std::min(fontSize, icon * 0.7f), ip + ImVec2{icon * 0.5f, icon * 0.5f}, Theme::kTextDim, initial);
                    }
                    cx += icon + 6.f;
                }
                if (names)
                {
                    drawText(nameFont, {cx, ty}, WithAlpha(text, 0.75f), e.label);
                    cx += horizontal ? nameW[i] + 6.f : maxName + 10.f;
                }
                const bool warn = S(kLow).on && e.count <= static_cast<int>(S(kLowAt).value);
                const float countX = horizontal ? cx : cx + maxCount - countW[i];
                drawText(font, {countX, ty}, warn ? low : text, counts[i]);
                if (horizontal) x += cellWidth(i) + gap;
                else y += rowH + gap;
            }
            return size;
        }

    private:
        struct Entry
        {
            const char* label;
            const char* item;  // item texture ("arrow"), "" = none
            const char* block; // block texture ("wool_colored_white"), "" = none
            int count;
            char held[48] = ""; // Held item: its internal name (icon file)
        };

        static ImTextureID Icon(const Entry& e)
        {
            if (e.held[0])
            {
                if (ImTextureID t = Icons::Item(e.held)) return t;
                char path[96];
                snprintf(path, sizeof path, "vanilla/textures/blocks/%s", e.held); // some blocks are named like their file
                return Icons::Texture(path);
            }
            if (e.item[0]) return Icons::Item(e.item);
            if (e.block[0])
            {
                char path[96];
                snprintf(path, sizeof path, "vanilla/textures/blocks/%s", e.block);
                return Icons::Texture(path);
            }
            return 0;
        }

        // Counts the enabled items (render thread, a few times a second).
        void Poll()
        {
            Game::Stack stacks[128];
            const int ns = Game::Inventory(stacks, 128);
            live = Game::LocalPlayer() != 0;
            count = 0;
            if (!live) return;
            Game::Stack held{};
            const bool hasHeld = Game::HeldStack(held);
            if (!logged && ns > 0) // ids for checking the table above
            {
                logged = true;
                for (int i = 0; i < ns; ++i) Log("itemcounter: slot item %s:%d x%d block %d", stacks[i].name, stacks[i].aux, stacks[i].count, int(stacks[i].block));
            }
            auto sum = [&](auto&& match) {
                int c = 0;
                for (int i = 0; i < ns; ++i)
                    if (match(stacks[i])) c += stacks[i].count;
                return c;
            };
            auto add = [&](const char* label, const char* item, const char* block, int c) {
                if (count < 16) entries[count++] = {label, item, block, c};
            };
            if (S(kBlocks).on)
            {
                const bool heldBlock = S(kBlockMode).choice == 1;
                if (!heldBlock) add("Blocks", "", "wool_colored_white", sum([](const Game::Stack& s) { return BuildingBlock(s); }));
                else if (hasHeld && BuildingBlock(held))
                {
                    add("Blocks", "", "wool_colored_white",
                        sum([&](const Game::Stack& s) { return Is(s, held.name) && s.aux == held.aux; }));
                    strcpy_s(entries[count - 1].held, held.name);
                }
                else add("Blocks", "", "wool_colored_white", 0);
            }
            if (S(kArrows).on) add("Arrows", "arrow", "", sum([](const Game::Stack& s) { return Is(s, "arrow"); }));
            if (S(kPearls).on) add("Ender pearls", "ender_pearl", "", sum([](const Game::Stack& s) { return Is(s, "ender_pearl"); }));
            if (S(kApples).on)
                add("Golden apples", "apple_golden", "", sum([](const Game::Stack& s) { return Is(s, "golden_apple") || Is(s, "enchanted_golden_apple"); }));
            if (S(kPotions).on)
            {
                const int mode = S(kPotionMode).choice;
                add(mode == 0 ? "Healing" : "Potions", mode == 2 ? "potion_bottle_drinkable" : "potion_bottle_splash_heal", "",
                    sum([mode](const Game::Stack& s) {
                        if (mode == 0) return Is(s, "splash_potion") && (s.aux == kHealing || s.aux == kStrongHealing);
                        if (mode == 1) return Is(s, "splash_potion");
                        return Is(s, "potion") || Is(s, "splash_potion") || Is(s, "lingering_potion");
                    }));
            }
            if (S(kSnow).on) add("Snowballs", "snowball", "", sum([](const Game::Stack& s) { return Is(s, "snowball") || Is(s, "egg"); }));
            if (S(kTotems).on) add("Totems", "totem", "", sum([](const Game::Stack& s) { return Is(s, "totem_of_undying"); }));
            if (S(kXp).on) add("XP bottles", "experience_bottle", "", sum([](const Game::Stack& s) { return Is(s, "experience_bottle"); }));
            if (S(kHeld).on && hasHeld && count < 16)
            {
                add("Held", "", "", sum([&](const Game::Stack& s) { return Is(s, held.name) && s.aux == held.aux; }));
                strcpy_s(entries[count - 1].held, held.name);
            }
        }

        Entry entries[16];
        int count = 0;
        bool live = false, logged = false;
        ULONGLONG lastPoll = 0;
    };
}

Module* CreateItemCounter() { return new ItemCounter(); }
