#pragma once
#include "client/event/Eventing.h"
#include "client/event/events/KeyUpdateEvent.h"

class Keyboard final : public Listener {
public:
    Keyboard();
    Keyboard(Keyboard&) = delete;
    Keyboard(Keyboard&&) = delete;

    ~Keyboard() = default;

    int keyMapAdjusted[0x100] = {};
    int keyMapOld[0x100] = {};
    BYTE winKeyMap[0x100] = {};

    void findTextInput();
    bool isKeyDown(int vKey);
    int getMappedKey(std::string const& name);

    void onKey(Event& ev);

    // Dispatches a text character to the active TextBox (and TextInput plugin listeners).
    void onChar(wchar_t ch, bool isChar = true);
};
