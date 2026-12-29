#pragma once
#include <vector>

// Small forms on a module's settings page (Module::OnSettingsPage), implemented in form.cpp.
namespace Theme
{
    void BeginCard(float width); // card around the widgets until EndCard; their width = CardInner(width)
    void EndCard(bool scrollTo = false); // scrollTo = the page scrolls until the whole card shows
    float CardInner(float width);
    // One-line text field; `label` = small text inside it on the left (or null), `digits` = whole or decimal numbers only,
    // `wrong` = red outline, `focus` = put the cursor in it now. true when Enter was pressed.
    bool TextField(const char* id, const char* label, const char* hint, char* buf, size_t size, float width, bool digits = false,
                   bool wrong = false, bool focus = false);
    void KeyField(const char* id, const char* title, int& key, float& hover, float width); // click, then the next key is bound
    const char* KeyText(int key); // "Left Shift"; until the next call
    int Choice(const char* id, const std::vector<const char*>& items, int selected, float width); // clicked index or -1
    int Buttons(const char* id, const char* primary, const char* secondary, float width); // side by side: 0 = nothing, 1 / 2 = clicked
}
