// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ui/computer_midi_keyboard.hpp"
#include "juce/ui_input_clock.hpp"
#include <cctype>

namespace adi::ui {
#if JUCE_WINDOWS
bool activeLayoutIsNonLatin() noexcept;
bool windowsMidiLetterDown(int letter) noexcept;
#endif

// Standard non-Latin keyboard layouts (Hebrew SI-1452, Russian JCUKEN, Greek ELOT 928, Arabic 101)
// mapped to their physical US QWERTY letter for shortcuts and Computer MIDI Keyboard.
inline int nonLatinPhysicalLetter(juce::juce_wchar ch) noexcept {
    if (ch >= juce::juce_wchar{0x0410} && ch <= juce::juce_wchar{0x042f})
        ch += juce::juce_wchar{0x20};
    else if (ch >= juce::juce_wchar{0x0391} && ch <= juce::juce_wchar{0x03a9} && ch != juce::juce_wchar{0x03a2})
        ch += juce::juce_wchar{0x20};
    switch (ch) {
    // Hebrew (SI-1452)
    case 0x05e9: return 'a'; case 0x05e0: return 'b'; case 0x05d1: return 'c'; case 0x05d2: return 'd';
    case 0x05e7: return 'e'; case 0x05db: return 'f'; case 0x05e2: return 'g'; case 0x05d9: return 'h';
    case 0x05df: return 'i'; case 0x05d7: return 'j'; case 0x05dc: return 'k'; case 0x05da: return 'l';
    case 0x05e6: return 'm'; case 0x05de: return 'n'; case 0x05dd: return 'o'; case 0x05e4: return 'p';
    case 0x05e8: return 'r'; case 0x05d3: return 's'; case 0x05d0: return 't'; case 0x05d5: return 'u';
    case 0x05d4: return 'v'; case 0x05e1: return 'x'; case 0x05d8: return 'y'; case 0x05d6: return 'z';
    // Russian Cyrillic (JCUKEN)
    case 0x0444: return 'a'; case 0x0438: return 'b'; case 0x0441: return 'c'; case 0x0432: return 'd';
    case 0x0443: return 'e'; case 0x0430: return 'f'; case 0x043f: return 'g'; case 0x0440: return 'h';
    case 0x0448: return 'i'; case 0x043e: return 'j'; case 0x043b: return 'k'; case 0x0434: return 'l';
    case 0x044c: return 'm'; case 0x0442: return 'n'; case 0x0449: return 'o'; case 0x0437: return 'p';
    case 0x0439: return 'q'; case 0x043a: return 'r'; case 0x044b: return 's'; case 0x0435: return 't';
    case 0x0433: return 'u'; case 0x043c: return 'v'; case 0x0446: return 'w'; case 0x0447: return 'x';
    case 0x043d: return 'y'; case 0x044f: return 'z';
    // Greek (ELOT 928)
    case 0x03b1: return 'a'; case 0x03b2: return 'b'; case 0x03c8: return 'c'; case 0x03b4: return 'd';
    case 0x03b5: return 'e'; case 0x03c6: return 'f'; case 0x03b3: return 'g'; case 0x03b7: return 'h';
    case 0x03b9: return 'i'; case 0x03be: return 'j'; case 0x03ba: return 'k'; case 0x03bb: return 'l';
    case 0x03bc: return 'm'; case 0x03bd: return 'n'; case 0x03bf: return 'o'; case 0x03c0: return 'p';
    case 0x03c1: return 'r'; case 0x03c3: return 's'; case 0x03c4: return 't'; case 0x03b8: return 'u';
    case 0x03c9: return 'v'; case 0x03c2: return 'w'; case 0x03c7: return 'x'; case 0x03c5: return 'y';
    case 0x03b6: return 'z';
    // Arabic (101)
    case 0x0634: return 'a'; case 0x0624: return 'c'; case 0x064a: return 'd'; case 0x062b: return 'e';
    case 0x0628: return 'f'; case 0x0644: return 'g'; case 0x0627: return 'h'; case 0x0647: return 'i';
    case 0x062a: return 'j'; case 0x0646: return 'k'; case 0x0645: return 'l'; case 0x0629: return 'm';
    case 0x0649: return 'n'; case 0x062e: return 'o'; case 0x062d: return 'p'; case 0x0636: return 'q';
    case 0x0642: return 'r'; case 0x0633: return 's'; case 0x0641: return 't'; case 0x0639: return 'u';
    case 0x0631: return 'v'; case 0x0635: return 'w'; case 0x0621: return 'x'; case 0x063a: return 'y';
    case 0x0626: return 'z';
    default: return 0;
    }
}

int computerMidiKeyCode(const juce::KeyPress &key) noexcept;

inline juce::KeyPress nonLatinShortcutFallback(const juce::KeyPress &key) noexcept {
    const auto code = key.getKeyCode();
    const auto text = key.getTextCharacter();
    bool tryTranslate = nonLatinPhysicalLetter(text) != 0 ||
                        (code > 127 && code <= 0xffff && nonLatinPhysicalLetter(static_cast<juce::juce_wchar>(code)) != 0);
#if JUCE_WINDOWS
    if (!tryTranslate && activeLayoutIsNonLatin())
        tryTranslate = true;
#endif
    if (!tryTranslate)
        return key;
    const int physical = computerMidiKeyCode(key);
    if (physical >= 'a' && physical <= 'z')
        return juce::KeyPress(physical, key.getModifiers(), 0);
    return key;
}

bool digitNeedsShiftOnActiveLayout(int code) noexcept;

// Layouts such as French/Belgian AZERTY, Czech, and Slovak produce top-row digits 0-9 with Shift held
// (textCharacter is '0'..'9', or textCharacter is 0 under Ctrl/Alt on Windows where WM_CHAR is suppressed).
inline bool isShiftedDigitKey(const juce::KeyPress &key, bool layoutShiftsDigit) noexcept {
    const auto mods = key.getModifiers();
    if (!mods.isShiftDown())
        return false;
    const auto ch = key.getTextCharacter();
    if (ch >= juce::juce_wchar{'0'} && ch <= juce::juce_wchar{'9'})
        return true;
    const auto code = key.getKeyCode();
    return ch == 0 && code >= '0' && code <= '9' &&
           (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown()) && layoutShiftsDigit;
}

inline bool isShiftedDigitKey(const juce::KeyPress &key) noexcept {
    return isShiftedDigitKey(key, digitNeedsShiftOnActiveLayout(key.getKeyCode()));
}

inline juce::KeyPress stripShiftForDigit(const juce::KeyPress &key, bool layoutShiftsDigit) noexcept {
    if (!isShiftedDigitKey(key, layoutShiftsDigit))
        return key;
    const auto ch = key.getTextCharacter();
    const bool hasDigitText = ch >= juce::juce_wchar{'0'} && ch <= juce::juce_wchar{'9'};
    const auto digit = hasDigitText ? ch : static_cast<juce::juce_wchar>(key.getKeyCode());
    return juce::KeyPress(static_cast<int>(digit),
                          juce::ModifierKeys(key.getModifiers().getRawFlags() &
                                             ~static_cast<int>(juce::ModifierKeys::shiftModifier)),
                          hasDigitText ? digit : juce::juce_wchar{0});
}

inline juce::KeyPress stripShiftForDigit(const juce::KeyPress &key) noexcept {
    return stripShiftForDigit(key, digitNeedsShiftOnActiveLayout(key.getKeyCode()));
}

// Honor an explicit mapping before trying the physical letter or a digit
// for which the active layout requires Shift.
inline juce::CommandID mappedEditorCommand(const juce::KeyPressMappingSet &mappings, const juce::KeyPress &key) {
    if (const auto direct = mappings.findCommandForKeyPress(key); direct != 0)
        return direct;
    const auto latin = nonLatinShortcutFallback(key);
    if (latin != key)
        if (const auto mapped = mappings.findCommandForKeyPress(latin); mapped != 0)
            return mapped;
    return isShiftedDigitKey(key) ? mappings.findCommandForKeyPress(stripShiftForDigit(key)) : 0;
}

inline int computerMidiToggleKey(int physical, int keyCode) noexcept {
    // The input clock reports the held letter in the original layout.
    // shortcutKeyDown also checks the corresponding physical key on Windows.
    if (keyCode > 127 && keyCode <= 0xffff && nonLatinPhysicalLetter(static_cast<juce::juce_wchar>(keyCode)))
        return keyCode;
    return physical != 0 ? physical : keyCode;
}

inline juce::KeyPress computerMidiShiftedKey(const juce::KeyPress &key, int physical) noexcept {
    const int code = key.getKeyCode();
    const int ascii = code > 0 && code < 128 ? std::tolower(static_cast<unsigned char>(code)) : 0;
    const int physAscii = physical > 0 && physical < 128 ? std::tolower(static_cast<unsigned char>(physical)) : 0;
    if (ComputerMidiKeyboard::recognizes(physical) || ascii == 'b' || ascii == 'p' || ascii == 'q' ||
        physAscii == 'b' || physAscii == 'p' || physAscii == 'q') {
        const int mapped = (code > 127 && physAscii >= 'a' && physAscii <= 'z') ? physAscii : code;
        return juce::KeyPress(mapped);
    }
    return key;
}

inline bool computerMidiKeyDown(const InputClock &input, int letter) {
#if JUCE_WINDOWS
    if (!input.keyDown && letter >= 'a' && letter <= 'z') {
        return windowsMidiLetterDown(letter);
    }
#endif
    return input.down(letter);
}

inline bool shortcutKeyDown(const InputClock &input, int code) {
    if (input.down(code))
        return true;
    if (code >= 'A' && code <= 'Z' && input.down(code + ('a' - 'A')))
        return true;
    if (code >= 'a' && code <= 'z' && input.down(code - ('a' - 'A')))
        return true;
    if (code >= 0x0410 && code <= 0x042f && input.down(code + 0x20))
        return true;
    if (code >= 0x0430 && code <= 0x044f && input.down(code - 0x20))
        return true;
    if (code >= 0x0391 && code <= 0x03a9 && code != 0x03a2 && input.down(code + 0x20))
        return true;
    if (code >= 0x03b1 && code <= 0x03c9 && code != 0x03c2 && input.down(code - 0x20))
        return true;
#if JUCE_WINDOWS
    if (!input.keyDown && activeLayoutIsNonLatin()) {
        int letter = 0;
        if (code >= 'A' && code <= 'Z')
            letter = code + ('a' - 'A');
        else if (code >= 'a' && code <= 'z')
            letter = code;
        else if (code > 127 && code <= 0xffff)
            letter = nonLatinPhysicalLetter(static_cast<juce::juce_wchar>(code));
        if (letter >= 'a' && letter <= 'z')
            return windowsMidiLetterDown(letter);
    }
#endif
    return false;
}
} // namespace adi::ui
