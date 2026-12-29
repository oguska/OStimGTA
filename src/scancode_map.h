#pragma once
// src/scancode_map.h — Layout-independent physical Set-1 scancode <-> US-QWERTY VK mapping.
//
// Ensures hotkeys (e.g. ';', '[', ']', '/', FreeCam WASD, menu binds) trigger by physical key
// position on non-US keyboard layouts (AZERTY, QWERTZ, ABNT2, Cyrillic, etc.), while leaving
// active text-input fields on the user's native OS keyboard layout.

#include <cstdint>
#ifndef OSTIM_PENGVIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace scancode {

// Maps a Windows Set-1 hardware make code (+ extended flag) to its canonical US-QWERTY VK code.
// Returns `fallbackVk` for synthetic keys (sc == 0), non-extended numpad keys (respecting NumLock),
// gamepad VKs, or keys without a layout-remappable US equivalent.
inline DWORD usVkFromScanCode(uint8_t sc, bool isExt, DWORD fallbackVk) {
    if (sc == 0) return fallbackVk;

    if (isExt) {
        switch (sc) {
        case 0x1C: return VK_RETURN;
        case 0x35: return VK_DIVIDE;
        case 0x37: return VK_SNAPSHOT;
        case 0x47: return VK_HOME;
        case 0x48: return VK_UP;
        case 0x49: return VK_PRIOR;
        case 0x4B: return VK_LEFT;
        case 0x4D: return VK_RIGHT;
        case 0x4F: return VK_END;
        case 0x50: return VK_DOWN;
        case 0x51: return VK_NEXT;
        case 0x52: return VK_INSERT;
        case 0x53: return VK_DELETE;
        default:   return fallbackVk;
        }
    }

    switch (sc) {
    case 0x01: return VK_ESCAPE;
    case 0x02: return '1';
    case 0x03: return '2';
    case 0x04: return '3';
    case 0x05: return '4';
    case 0x06: return '5';
    case 0x07: return '6';
    case 0x08: return '7';
    case 0x09: return '8';
    case 0x0A: return '9';
    case 0x0B: return '0';
    case 0x0C: return VK_OEM_MINUS;
    case 0x0D: return VK_OEM_PLUS;
    case 0x0E: return VK_BACK;
    case 0x0F: return VK_TAB;
    case 0x10: return 'Q';
    case 0x11: return 'W';
    case 0x12: return 'E';
    case 0x13: return 'R';
    case 0x14: return 'T';
    case 0x15: return 'Y';
    case 0x16: return 'U';
    case 0x17: return 'I';
    case 0x18: return 'O';
    case 0x19: return 'P';
    case 0x1A: return VK_OEM_4;      // '['
    case 0x1B: return VK_OEM_6;      // ']'
    case 0x1C: return VK_RETURN;
    case 0x1E: return 'A';
    case 0x1F: return 'S';
    case 0x20: return 'D';
    case 0x21: return 'F';
    case 0x22: return 'G';
    case 0x23: return 'H';
    case 0x24: return 'J';
    case 0x25: return 'K';
    case 0x26: return 'L';
    case 0x27: return VK_OEM_1;      // ';'
    case 0x28: return VK_OEM_7;      // '\''
    case 0x29: return VK_OEM_3;      // '`'
    case 0x2B: return VK_OEM_5;      // '\\'
    case 0x2C: return 'Z';
    case 0x2D: return 'X';
    case 0x2E: return 'C';
    case 0x2F: return 'V';
    case 0x30: return 'B';
    case 0x31: return 'N';
    case 0x32: return 'M';
    case 0x33: return VK_OEM_COMMA;  // ','
    case 0x34: return VK_OEM_PERIOD; // '.'
    case 0x35: return VK_OEM_2;      // '/'
    case 0x37: return VK_MULTIPLY;
    case 0x39: return VK_SPACE;
    case 0x3B: return VK_F1;
    case 0x3C: return VK_F2;
    case 0x3D: return VK_F3;
    case 0x3E: return VK_F4;
    case 0x3F: return VK_F5;
    case 0x40: return VK_F6;
    case 0x41: return VK_F7;
    case 0x42: return VK_F8;
    case 0x43: return VK_F9;
    case 0x44: return VK_F10;
    case 0x4A: return VK_SUBTRACT;
    case 0x4E: return VK_ADD;
    case 0x57: return VK_F11;
    case 0x58: return VK_F12;
    default:   return fallbackVk;
    }
}

// Reverse lookup: canonical US-QWERTY VK -> Set-1 hardware make code (0 if not a main-block key).
inline uint8_t usScanCodeFromVk(DWORD usVk) {
    switch (usVk) {
    case '1': return 0x02;
    case '2': return 0x03;
    case '3': return 0x04;
    case '4': return 0x05;
    case '5': return 0x06;
    case '6': return 0x07;
    case '7': return 0x08;
    case '8': return 0x09;
    case '9': return 0x0A;
    case '0': return 0x0B;
    case VK_OEM_MINUS:  return 0x0C;
    case VK_OEM_PLUS:   return 0x0D;
    case 'Q': return 0x10;
    case 'W': return 0x11;
    case 'E': return 0x12;
    case 'R': return 0x13;
    case 'T': return 0x14;
    case 'Y': return 0x15;
    case 'U': return 0x16;
    case 'I': return 0x17;
    case 'O': return 0x18;
    case 'P': return 0x19;
    case VK_OEM_4:      return 0x1A;
    case VK_OEM_6:      return 0x1B;
    case 'A': return 0x1E;
    case 'S': return 0x1F;
    case 'D': return 0x20;
    case 'F': return 0x21;
    case 'G': return 0x22;
    case 'H': return 0x23;
    case 'J': return 0x24;
    case 'K': return 0x25;
    case 'L': return 0x26;
    case VK_OEM_1:      return 0x27;
    case VK_OEM_7:      return 0x28;
    case VK_OEM_3:      return 0x29;
    case VK_OEM_5:      return 0x2B;
    case 'Z': return 0x2C;
    case 'X': return 0x2D;
    case 'C': return 0x2E;
    case 'V': return 0x2F;
    case 'B': return 0x30;
    case 'N': return 0x31;
    case 'M': return 0x32;
    case VK_OEM_COMMA:  return 0x33;
    case VK_OEM_PERIOD: return 0x34;
    case VK_OEM_2:      return 0x35;
    default:  return 0;
    }
}

// Converts a canonical US-QWERTY VK (e.g. 'W', VK_OEM_1) into the active Windows keyboard layout's
// VK for the same physical key (e.g. 'Z' or 'M' on French AZERTY), for GetAsyncKeyState polling.
inline int layoutVkFromUsVk(int usVk) {
#ifndef OSTIM_PENGVIN
    if (usVk > 0 && usVk < 256) {
        const uint8_t sc = usScanCodeFromVk(static_cast<DWORD>(usVk));
        if (sc != 0) {
            const UINT mapped = MapVirtualKeyA(sc, MAPVK_VSC_TO_VK);
            if (mapped > 0 && mapped < 256) return static_cast<int>(mapped);
        }
    }
#endif
    return usVk;
}

// Converts an active-layout VK (from GetAsyncKeyState / GetKeyboardState) back into its canonical
// US-QWERTY physical VK so kb_filter blocks the same physical key on any layout.
inline int usVkFromLayoutVk(int layoutVk) {
#ifndef OSTIM_PENGVIN
    if (layoutVk > 0 && layoutVk < 256) {
        const UINT sc = MapVirtualKeyA(static_cast<UINT>(layoutVk), MAPVK_VK_TO_VSC);
        if (sc > 0 && sc < 0x80) {
            return static_cast<int>(
                usVkFromScanCode(static_cast<uint8_t>(sc), false, static_cast<DWORD>(layoutVk)));
        }
    }
#endif
    return layoutVk;
}

}  // namespace scancode
