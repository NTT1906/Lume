#include "pch.h"
#include "Keyboard.h"
#include "client/event/events/CharEvent.h"
#include "mc/common/client/input/ClientInputHandler.h"
#include <client/script/PluginManager.h>
#include <chrono>
#include <client/Latite.h>

Keyboard::Keyboard() {
    Eventing::get().listen<KeyUpdateEvent>(this, (EventListenerFunc)&Keyboard::onKey, 4);
}

// TODO: better method
void Keyboard::findTextInput() {
    // While a Latite TextBox is focused, text comes from WM_CHAR/WM_IME_CHAR instead of raw
    // key polling + ToUnicode. That path preserves IME/Unicode composition (e.g. Vietnamese),
    // which raw ToUnicode synthesis drops.
    if (Latite::get().hasSelectedTextBox()) {
        memcpy(keyMapOld, keyMapAdjusted, 0x100 * sizeof(int));
        return;
    }

    constexpr long long kBackspaceInitialDelayMs = 350;
    constexpr long long kBackspaceRepeatIntervalMs = 40;

    bool backspaceHeld = keyMapAdjusted['\b'];
    auto timeNow = std::chrono::high_resolution_clock::now();
    static auto backspaceStart = timeNow;
    static auto lastBackspaceRepeat = timeNow;
    if (!backspaceHeld) {
        backspaceStart = timeNow;
        lastBackspaceRepeat = timeNow;
    }

    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(timeNow - backspaceStart).count();
    auto repeatMs = std::chrono::duration_cast<std::chrono::milliseconds>(timeNow - lastBackspaceRepeat).count();

    bool keyMapPrepared = false;
    auto prepareWinKeyMap = [&]() {
        if (keyMapPrepared) return;
        for (int k = 0; k < 256; k++) {
            winKeyMap[k] = keyMapAdjusted[k] ? 0x80 : 0x0;
        }
        winKeyMap[VK_CAPITAL] = static_cast<BYTE>(GetKeyState(VK_CAPITAL));
        keyMapPrepared = true;
    };

    for (int i = 0; i < 256; i++) {
        bool isDown = keyMapAdjusted[i];
        bool oldIsDown = keyMapOld[i];

        if (isDown && !oldIsDown && i != VK_ESCAPE) {
            if (i == VK_RETURN) {
                onChar((char)2, false);
                continue;
            }
            if (keyMapAdjusted[VK_CONTROL]) {
                if (i == 'V') {
                    std::wstring str = util::GetClipboardText();
                    for (wchar_t ch : str) {
                        onChar(ch);
                    }
                } else if (i == 'C') {
                    onChar((wchar_t)1, false);
                } else if (i == 'A') {
                    onChar(wchar_t(3), false);
                }
            } else {
                prepareWinKeyMap();
                wchar_t chars[4] = {};
                UINT scanCode = MapVirtualKeyW(static_cast<UINT>(i), MAPVK_VK_TO_VSC);
                int res = ToUnicode(i, scanCode, winKeyMap, chars, 4, 0);
                if (res > 0) {
                    onChar(chars[0]);

                    if (res == 2) { // If there's an extra character
                        onChar(chars[1]);
                    }
                }
            }
        }
    }

    if (backspaceHeld && ms > kBackspaceInitialDelayMs && repeatMs >= kBackspaceRepeatIntervalMs) {
        onChar('\b');
        lastBackspaceRepeat = timeNow;
    }

    memcpy(keyMapOld, keyMapAdjusted, 0x100 * sizeof(int));
}

bool Keyboard::isKeyDown(int vKey) {
    if (vKey < 0 || vKey >= 0x100) return false;
    return keyMapAdjusted[vKey];
}

int Keyboard::getMappedKey(std::string const& name) {
    return SDK::ClientInstance::get()->inputHandler->mappingFactory->defaultKeyboardLayout->findValue(name);
}


void Keyboard::onChar(wchar_t ch, bool isChar) {
    bool cancel = false;
    if (isChar && Latite::getPluginManager().hasListeners(PluginManager::EventType::TextInput)) {
        PluginManager::Event::Value val { L"characters" };
        val.val = std::wstring(1, ch);
        PluginManager::Event sEv { PluginManager::EventType::TextInput, { val }, true };
        cancel = Latite::getPluginManager().dispatchEvent(sEv);
    }

    if (!cancel) {
        CharEvent ev { ch, isChar };
        Eventing::get().dispatch(ev);
    }
}

void Keyboard::onKey(Event& evGeneric) {
    auto& ev = reinterpret_cast<KeyUpdateEvent&>(evGeneric);
    if (ev.getKey() < 0 || ev.getKey() >= 0x100) return;
    this->keyMapAdjusted[ev.getKey()] = ev.isDown();
}
