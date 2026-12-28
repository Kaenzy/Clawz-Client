// No Auto Offhand: shift-clicking an item never puts it into the left hand (offhand slot).
// For a shift-click the game walks a list of slot groups in order; from the hotbar it is armor, left hand, inventory. The module
// gives the game that list without the left hand, so it picks the next free place itself. Each version hooks the function that
// gets the list (its autooffhand.cpp). Same list in 1.1.5 and the GDK versions: std::vector<AutoPlaceItem>, 0x28 bytes each:
// the group's name (std::string) and a flag.
#pragma once
#include <cstdint>
#include <cstring>

namespace AutoPlace
{
    struct Item
    {
        union { char text[16]; const char* heap; };
        uint64_t size, capacity;
        uint64_t flag;
        bool Is(const char* name) const { return size == strlen(name) && !memcmp(capacity > 15 ? heap : text, name, size); }
    };
    static_assert(sizeof(Item) == 0x28);
    struct List { const Item *begin, *end, *capacity; };

    // The list to hand to the game: the original one, or a copy without the left hand. The names stay the game's: only for one call.
    class WithoutLeftHand
    {
    public:
        explicit WithoutLeftHand(const List* list) : m_list(list)
        {
            constexpr const char* kLeftHand = "offhand_items";
            if (!list || list->end - list->begin > kMax) return;
            int kept = 0;
            for (const Item* i = list->begin; i != list->end; ++i)
                if (!i->Is(kLeftHand)) memcpy(&m_items[kept++], i, sizeof(Item));
            if (kept == list->end - list->begin) return;
            m_copy = {m_items, m_items + kept, m_items + kept};
            m_list = &m_copy;
        }
        WithoutLeftHand(const WithoutLeftHand&) = delete;
        const List* Get() const { return m_list; }
        bool Changed() const { return m_list == &m_copy; }

    private:
        static constexpr int kMax = 32;
        Item m_items[kMax];
        List m_copy;
        const List* m_list;
    };
}
