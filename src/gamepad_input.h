// src/gamepad_input.h — Dynamic XInput + ViceHook Pad + Synthetic Injection Controller Module.
//
// Design goals:
//   - ZERO hard import dependency on xinput*.lib (loads xinput1_4.dll -> xinput1_3.dll ->
//     xinput9_1_0.dll dynamically via LoadLibraryA + GetProcAddress("XInputGetState") for
//     Wine / Proton / PengVIn safety).
//   - Optional dynamic fallback to ViceHook 0.3.3+ getPadState() for SDL3 / PlayStation pads.
//   - Clean, zero-overhead synthetic XINPUT_STATE injection (both in-process API for unit tests
//     and file-drop JSON override for automated live VODKA testing without a physical gamepad),
//     always auto-expiring after duration_ms so inputs can never stick.
//   - Proper stick deadzones, trigger thresholds, hysteresis, button edge detection, chord
//     detection (with single-button suppression), and accelerated UI auto-repeat.
#pragma once

#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace ostim::gamepad {

// ============================================================================
//  XInput-Compatible Binary Layout & Constants (no <xinput.h> link dependency)
// ============================================================================
struct PadGamepad {
    uint16_t buttons      = 0;
    uint8_t  leftTrigger  = 0;
    uint8_t  rightTrigger = 0;
    int16_t  thumbLX      = 0;
    int16_t  thumbLY      = 0;
    int16_t  thumbRX      = 0;
    int16_t  thumbRY      = 0;
};
static_assert(sizeof(PadGamepad) == 12, "PadGamepad must match XINPUT_GAMEPAD layout");

struct PadState {
    uint32_t   packetNumber = 0;
    PadGamepad gamepad{};
};
static_assert(sizeof(PadState) == 16, "PadState must match XINPUT_STATE layout");

// XINPUT_GAMEPAD_* bitmasks
constexpr uint16_t kBtnDpadUp        = 0x0001u;
constexpr uint16_t kBtnDpadDown      = 0x0002u;
constexpr uint16_t kBtnDpadLeft      = 0x0004u;
constexpr uint16_t kBtnDpadRight     = 0x0008u;
constexpr uint16_t kBtnStart         = 0x0010u;
constexpr uint16_t kBtnBack          = 0x0020u;
constexpr uint16_t kBtnLeftThumb     = 0x0040u;
constexpr uint16_t kBtnRightThumb    = 0x0080u;
constexpr uint16_t kBtnLeftShoulder  = 0x0100u;
constexpr uint16_t kBtnRightShoulder = 0x0200u;
constexpr uint16_t kBtnA             = 0x1000u;
constexpr uint16_t kBtnB             = 0x2000u;
constexpr uint16_t kBtnX             = 0x4000u;
constexpr uint16_t kBtnY             = 0x8000u;

// Standard XInput thresholds
constexpr int   kLeftThumbDeadzone  = 7849;
constexpr int   kRightThumbDeadzone = 8689;
constexpr int   kTriggerThreshold   = 30;
constexpr int   kTriggerDigitalOn   = 110;
constexpr int   kTriggerDigitalOff  = 60;
constexpr float kStickDigitalOn     = 0.55f;
constexpr float kStickDigitalOff    = 0.35f;

// ============================================================================
//  Menu Open Chord Options (configurable via [Gamepad] gamepadMenuChord)
// ============================================================================
enum MenuChord : int {
    kChordLbRb       = 0,  // LB + RB (default: zero accidental triggers in GTA)
    kChordLbDpadDown = 1,  // LB + D-Pad Down
    kChordLbBack     = 2,  // LB + View/Back
    kChordL3R3       = 3,  // L3 + R3 (both stick clicks)
    kChordCount      = 4,
};

inline uint16_t menuChordMask(int chord) {
    switch (chord) {
        case kChordLbDpadDown: return static_cast<uint16_t>(kBtnLeftShoulder | kBtnDpadDown);
        case kChordLbBack:     return static_cast<uint16_t>(kBtnLeftShoulder | kBtnBack);
        case kChordL3R3:       return static_cast<uint16_t>(kBtnLeftThumb | kBtnRightThumb);
        case kChordLbRb:
        default:               return static_cast<uint16_t>(kBtnLeftShoulder | kBtnRightShoulder);
    }
}

inline const char* menuChordLabel(int chord) {
    switch (chord) {
        case kChordLbDpadDown: return "LB+D-Down";
        case kChordLbBack:     return "LB+View";
        case kChordL3R3:       return "L3+R3";
        case kChordLbRb:
        default:               return "LB+RB";
    }
}

inline const char* menuChordIniToken(int chord) {
    switch (chord) {
        case kChordLbDpadDown: return "LB+DPAD_DOWN";
        case kChordLbBack:     return "LB+BACK";
        case kChordL3R3:       return "L3+R3";
        case kChordLbRb:
        default:               return "LB+RB";
    }
}

inline int parseMenuChord(const std::string& raw, int fallback = kChordLbRb) {
    std::string u;
    u.reserve(raw.size());
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "0" || u == "LB+RB" || u == "LBRB") return kChordLbRb;
    if (u == "1" || u == "LB+DPAD_DOWN" || u == "LB+DOWN" || u == "LB+D-DOWN") return kChordLbDpadDown;
    if (u == "2" || u == "LB+BACK" || u == "LB+VIEW" || u == "LB+SELECT") return kChordLbBack;
    if (u == "3" || u == "L3+R3" || u == "LS+RS") return kChordL3R3;
    return fallback;
}

// ============================================================================
//  End-Scene Binding Presets (configurable via [Gamepad] gamepadEndSceneBind)
// ============================================================================
enum EndSceneBind : int {
    kEndLbBOrBackHold = 0,  // LB+B chord OR hold View/Back 0.8s (default)
    kEndLbB           = 1,  // LB+B chord only
    kEndRbB           = 2,  // RB+B chord only
    kEndBackHold      = 3,  // Hold View/Back 0.8s only
    kEndL3B           = 4,  // L3+B chord only
    kEndDisabled      = 5,  // Disabled (end via menu only)
    kEndBindCount     = 6,
};

inline uint16_t endSceneChordMask(int bind) {
    switch (bind) {
        case kEndLbBOrBackHold:
        case kEndLbB:      return static_cast<uint16_t>(kBtnLeftShoulder | kBtnB);
        case kEndRbB:      return static_cast<uint16_t>(kBtnRightShoulder | kBtnB);
        case kEndL3B:      return static_cast<uint16_t>(kBtnLeftThumb | kBtnB);
        default:           return 0u;
    }
}

inline bool endSceneUsesBackHold(int bind) {
    return bind == kEndLbBOrBackHold || bind == kEndBackHold;
}

inline const char* endSceneBindLabel(int bind) {
    switch (bind) {
        case kEndLbB:      return "LB+B";
        case kEndRbB:      return "RB+B";
        case kEndBackHold: return "Hold View";
        case kEndL3B:      return "L3+B";
        case kEndDisabled: return "Off";
        case kEndLbBOrBackHold:
        default:           return "LB+B / View";
    }
}

inline const char* endSceneBindIniToken(int bind) {
    switch (bind) {
        case kEndLbB:      return "LB+B";
        case kEndRbB:      return "RB+B";
        case kEndBackHold: return "HOLD_BACK";
        case kEndL3B:      return "L3+B";
        case kEndDisabled: return "NONE";
        case kEndLbBOrBackHold:
        default:           return "LB+B_OR_BACK";
    }
}

inline int parseEndSceneBind(const std::string& raw, int fallback = kEndLbBOrBackHold) {
    std::string u;
    u.reserve(raw.size());
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "0" || u == "LB+B_OR_BACK" || u == "DEFAULT") return kEndLbBOrBackHold;
    if (u == "1" || u == "LB+B" || u == "L1+CIRCLE")      return kEndLbB;
    if (u == "2" || u == "RB+B" || u == "R1+CIRCLE")      return kEndRbB;
    if (u == "3" || u == "HOLD_BACK" || u == "HOLD_VIEW" || u == "BACK") return kEndBackHold;
    if (u == "4" || u == "L3+B" || u == "LS+B")           return kEndL3B;
    if (u == "5" || u == "NONE" || u == "OFF" || u == "DISABLED") return kEndDisabled;
    return fallback;
}

// ============================================================================
//  Speed Down / Up Preset (configurable via [Gamepad] gamepadBindSpeed)
// ============================================================================
enum SpeedBindPreset : int {
    kSpeedDpadAndTriggers = 0,  // D-Left/Right + LT/RT (default)
    kSpeedTriggersOnly    = 1,  // LT / RT
    kSpeedDpadOnly        = 2,  // D-Left / D-Right
    kSpeedBumpersOnly     = 3,  // LB / RB
    kSpeedOff             = 4,  // Disabled
    kSpeedPresetCount     = 5,
};

inline const char* speedBindLabel(int preset) {
    switch (preset) {
        case kSpeedTriggersOnly: return "LT / RT";
        case kSpeedDpadOnly:     return "D-Left / Right";
        case kSpeedBumpersOnly:  return "LB / RB";
        case kSpeedOff:          return "Off";
        case kSpeedDpadAndTriggers:
        default:                 return "D-L/R + LT/RT";
    }
}

inline const char* speedBindIniToken(int preset) {
    switch (preset) {
        case kSpeedTriggersOnly: return "TRIGGERS";
        case kSpeedDpadOnly:     return "DPAD";
        case kSpeedBumpersOnly:  return "BUMPERS";
        case kSpeedOff:          return "NONE";
        case kSpeedDpadAndTriggers:
        default:                 return "DPAD+TRIGGERS";
    }
}

inline int parseSpeedBind(const std::string& raw, int fallback = kSpeedDpadAndTriggers) {
    std::string u;
    u.reserve(raw.size());
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "0" || u == "DPAD+TRIGGERS" || u == "BOTH" || u == "DEFAULT") return kSpeedDpadAndTriggers;
    if (u == "1" || u == "TRIGGERS" || u == "LT/RT" || u == "LT+RT")       return kSpeedTriggersOnly;
    if (u == "2" || u == "DPAD" || u == "D-LEFT/RIGHT")                    return kSpeedDpadOnly;
    if (u == "3" || u == "BUMPERS" || u == "LB/RB" || u == "LB+RB")        return kSpeedBumpersOnly;
    if (u == "4" || u == "NONE" || u == "OFF" || u == "DISABLED")          return kSpeedOff;
    return fallback;
}

// ============================================================================
//  Remappable Single-Button Scene Action Bindings ([Gamepad] gamepadBind*)
// ============================================================================
enum ActionBind : int {
    kBindNone      = 0,   // Off / Unbound
    kBindDpadUp    = 1,   // D-Up
    kBindDpadDown  = 2,   // D-Down
    kBindDpadLeft  = 3,   // D-Left
    kBindDpadRight = 4,   // D-Right
    kBindA         = 5,   // A / Cross
    kBindB         = 6,   // B / Circle
    kBindX         = 7,   // X / Square
    kBindY         = 8,   // Y / Triangle
    kBindLB        = 9,   // LB / L1
    kBindRB        = 10,  // RB / R1
    kBindLT        = 11,  // LT / L2
    kBindRT        = 12,  // RT / R2
    kBindL3        = 13,  // L3 / LS
    kBindR3        = 14,  // R3 / RS
    kBindBack      = 15,  // View / Back
    kBindCount     = 16,
};

inline const char* actionBindLabel(int bind) {
    switch (bind) {
        case kBindDpadUp:    return "D-Up";
        case kBindDpadDown:  return "D-Down";
        case kBindDpadLeft:  return "D-Left";
        case kBindDpadRight: return "D-Right";
        case kBindA:         return "A / Cross";
        case kBindB:         return "B / Circle";
        case kBindX:         return "X / Square";
        case kBindY:         return "Y / Triangle";
        case kBindLB:        return "LB / L1";
        case kBindRB:        return "RB / R1";
        case kBindLT:        return "LT / L2";
        case kBindRT:        return "RT / R2";
        case kBindL3:        return "L3";
        case kBindR3:        return "R3";
        case kBindBack:      return "View";
        case kBindNone:
        default:             return "Off";
    }
}

inline const char* actionBindIniToken(int bind) {
    switch (bind) {
        case kBindDpadUp:    return "DPAD_UP";
        case kBindDpadDown:  return "DPAD_DOWN";
        case kBindDpadLeft:  return "DPAD_LEFT";
        case kBindDpadRight: return "DPAD_RIGHT";
        case kBindA:         return "A";
        case kBindB:         return "B";
        case kBindX:         return "X";
        case kBindY:         return "Y";
        case kBindLB:        return "LB";
        case kBindRB:        return "RB";
        case kBindLT:        return "LT";
        case kBindRT:        return "RT";
        case kBindL3:        return "L3";
        case kBindR3:        return "R3";
        case kBindBack:      return "BACK";
        case kBindNone:
        default:             return "NONE";
    }
}

inline int parseActionBind(const std::string& raw, int fallback = kBindNone) {
    std::string u;
    u.reserve(raw.size());
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "0" || u == "NONE" || u == "OFF" || u == "DISABLED")  return kBindNone;
    if (u == "1" || u == "DPAD_UP" || u == "UP" || u == "D-UP")    return kBindDpadUp;
    if (u == "2" || u == "DPAD_DOWN" || u == "DOWN" || u == "D-DOWN") return kBindDpadDown;
    if (u == "3" || u == "DPAD_LEFT" || u == "LEFT" || u == "D-LEFT") return kBindDpadLeft;
    if (u == "4" || u == "DPAD_RIGHT" || u == "RIGHT" || u == "D-RIGHT") return kBindDpadRight;
    if (u == "5" || u == "A" || u == "CROSS")                      return kBindA;
    if (u == "6" || u == "B" || u == "CIRCLE")                     return kBindB;
    if (u == "7" || u == "X" || u == "SQUARE")                     return kBindX;
    if (u == "8" || u == "Y" || u == "TRIANGLE")                   return kBindY;
    if (u == "9" || u == "LB" || u == "L1")                        return kBindLB;
    if (u == "10" || u == "RB" || u == "R1")                       return kBindRB;
    if (u == "11" || u == "LT" || u == "L2")                       return kBindLT;
    if (u == "12" || u == "RT" || u == "R2")                       return kBindRT;
    if (u == "13" || u == "L3" || u == "LS" || u == "LEFT_THUMB")  return kBindL3;
    if (u == "14" || u == "R3" || u == "RS" || u == "RIGHT_THUMB") return kBindR3;
    if (u == "15" || u == "BACK" || u == "VIEW" || u == "SELECT")  return kBindBack;
    return fallback;
}

// ============================================================================
//  Quick-Alignment Mode While OSD Menu Is Closed ([Gamepad] gamepadQuickAlignMode)
// ============================================================================
enum QuickAlignMode : int {
    kQuickAlignOff    = 0,  // Disabled (use Alignment submenu only)
    kQuickAlignToggle = 1,  // Toggle with LB+R3 chord (default, VISF-style)
    kQuickAlignHold   = 2,  // Hold LB + sticks while menu is closed
    kQuickAlignCount  = 3,
};

inline const char* quickAlignModeLabel(int mode) {
    switch (mode) {
        case kQuickAlignOff:  return "Off";
        case kQuickAlignHold: return "Hold LB";
        case kQuickAlignToggle:
        default:              return "Toggle (LB+R3)";
    }
}

inline const char* quickAlignModeIniToken(int mode) {
    switch (mode) {
        case kQuickAlignOff:  return "OFF";
        case kQuickAlignHold: return "HOLD_LB";
        case kQuickAlignToggle:
        default:              return "TOGGLE";
    }
}

inline int parseQuickAlignMode(const std::string& raw, int fallback = kQuickAlignToggle) {
    std::string u;
    u.reserve(raw.size());
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "0" || u == "OFF" || u == "NONE" || u == "DISABLED") return kQuickAlignOff;
    if (u == "1" || u == "TOGGLE" || u == "LB+R3" || u == "DEFAULT") return kQuickAlignToggle;
    if (u == "2" || u == "HOLD" || u == "HOLD_LB" || u == "LB") return kQuickAlignHold;
    return fallback;
}

// ============================================================================
//  Pure Math Helpers (Deadzones & Normalization)
// ============================================================================
inline float applyStickDeadzone1D(int16_t rawVal, int deadzone) {
    const int dz = std::clamp(deadzone, 0, 30000);
    const int v  = (rawVal == -32768) ? -32767 : static_cast<int>(rawVal);
    const int av = std::abs(v);
    if (av <= dz) return 0.0f;
    const float norm = static_cast<float>(av - dz) / static_cast<float>(32767 - dz);
    return (v < 0 ? -1.0f : 1.0f) * std::clamp(norm, 0.0f, 1.0f);
}

// Radial deadzone with smooth rescaling from [dz, 32767] -> [0.0, 1.0]
inline void applyRadialDeadzone(int16_t rawX, int16_t rawY, int deadzone,
                                float& outX, float& outY) {
    const float fx = static_cast<float>(rawX == -32768 ? -32767 : static_cast<int>(rawX));
    const float fy = static_cast<float>(rawY == -32768 ? -32767 : static_cast<int>(rawY));
    const float dz = static_cast<float>(std::clamp(deadzone, 0, 30000));
    const float mag = std::sqrt(fx * fx + fy * fy);
    if (mag <= dz || mag < 1e-4f) {
        outX = 0.0f;
        outY = 0.0f;
        return;
    }
    const float clampedMag = std::min(mag, 32767.0f);
    const float scaled     = std::clamp((clampedMag - dz) / (32767.0f - dz), 0.0f, 1.0f);
    outX = (fx / mag) * scaled;
    outY = (fy / mag) * scaled;
}

inline float applyTriggerDeadzone(uint8_t rawTrigger, int threshold = kTriggerThreshold) {
    const int th = std::clamp(threshold, 0, 240);
    if (static_cast<int>(rawTrigger) <= th) return 0.0f;
    return std::clamp(static_cast<float>(static_cast<int>(rawTrigger) - th) /
                      static_cast<float>(255 - th), 0.0f, 1.0f);
}

// ============================================================================
//  Analog Axes Passed to FreeCam & CamPerFrameHook
// ============================================================================
struct GamepadCamAxes {
    float moveFwd  = 0.0f;  // -1..+1 (Left Stick Y)
    float moveSide = 0.0f;  // -1..+1 (Left Stick X)
    float moveUp   = 0.0f;  // -1..+1 (RT - LT)
    float lookX    = 0.0f;  // -1..+1 (Right Stick X, positive = right)
    float lookY    = 0.0f;  // -1..+1 (Right Stick Y, positive = up)
    float fovRate  = 0.0f;  // -1..+1 (LB+LT narrow / LB+RT widen)
    float sens     = 1.0f;  // Stick sensitivity multiplier
    bool  active   = false;
};

// ============================================================================
//  Per-Tick Processed Gamepad Output
// ============================================================================
struct GamepadFrame {
    bool     connected    = false;
    bool     synthetic    = false;
    uint16_t held         = 0;
    uint16_t justPressed  = 0;  // Single-button presses (suppressed on chord tick)
    uint16_t justReleased = 0;

    // Menu chord (tap & 1.0s hold)
    bool     menuChordHeld        = false;
    bool     menuChordJustPressed = false;
    bool     menuChordTap         = false;  // Released < 1.0s without firing hold
    bool     menuChordHoldFired   = false;  // Fired once at >= 1.0s hold

    // End-scene deliberate triggers (LB+B or View/Back hold >= 0.8s)
    bool     endSceneChordPressed = false;
    bool     backHoldFired        = false;

    // Quick-Align toggle chord (LB+R3) while OSD menu is closed
    bool     quickAlignChordPressed = false;

    // UI Navigation edges (includes D-Pad + Left Stick + accelerated auto-repeat)
    bool     navUp       = false;
    bool     navDown     = false;
    bool     navLeft     = false;
    bool     navRight    = false;
    bool     ltRepeat    = false;  // Digital LT press / repeat
    bool     rtRepeat    = false;  // Digital RT press / repeat
    bool     ltJustPress = false;
    bool     rtJustPress = false;

    // Normalized analog values
    float    lx = 0.0f;
    float    ly = 0.0f;
    float    rx = 0.0f;
    float    ry = 0.0f;
    float    lt = 0.0f;
    float    rt = 0.0f;
};

inline bool isActionBindPressed(const GamepadFrame& gf, int bind) {
    switch (bind) {
        case kBindDpadUp:    return (gf.justPressed & kBtnDpadUp) != 0;
        case kBindDpadDown:  return (gf.justPressed & kBtnDpadDown) != 0;
        case kBindDpadLeft:  return (gf.justPressed & kBtnDpadLeft) != 0;
        case kBindDpadRight: return (gf.justPressed & kBtnDpadRight) != 0;
        case kBindA:         return (gf.justPressed & kBtnA) != 0;
        case kBindB:         return (gf.justPressed & kBtnB) != 0;
        case kBindX:         return (gf.justPressed & kBtnX) != 0;
        case kBindY:         return (gf.justPressed & kBtnY) != 0;
        case kBindLB:        return (gf.justPressed & kBtnLeftShoulder) != 0;
        case kBindRB:        return (gf.justPressed & kBtnRightShoulder) != 0;
        case kBindLT:        return gf.ltJustPress;
        case kBindRT:        return gf.rtJustPress;
        case kBindL3:        return (gf.justPressed & kBtnLeftThumb) != 0;
        case kBindR3:        return (gf.justPressed & kBtnRightThumb) != 0;
        case kBindBack:      return (gf.justPressed & kBtnBack) != 0;
        case kBindNone:
        default:             return false;
    }
}

inline bool isSpeedDownPressed(const GamepadFrame& gf, int preset, bool inFreeCam) {
    switch (preset) {
        case kSpeedDpadAndTriggers:
            return ((gf.justPressed & kBtnDpadLeft) != 0) || (!inFreeCam && gf.ltJustPress);
        case kSpeedTriggersOnly:
            return !inFreeCam && gf.ltJustPress;
        case kSpeedDpadOnly:
            return (gf.justPressed & kBtnDpadLeft) != 0;
        case kSpeedBumpersOnly:
            return !inFreeCam && ((gf.justPressed & kBtnLeftShoulder) != 0);
        case kSpeedOff:
        default:
            return false;
    }
}

inline bool isSpeedUpPressed(const GamepadFrame& gf, int preset, bool inFreeCam) {
    switch (preset) {
        case kSpeedDpadAndTriggers:
            return ((gf.justPressed & kBtnDpadRight) != 0) || (!inFreeCam && gf.rtJustPress);
        case kSpeedTriggersOnly:
            return !inFreeCam && gf.rtJustPress;
        case kSpeedDpadOnly:
            return (gf.justPressed & kBtnDpadRight) != 0;
        case kSpeedBumpersOnly:
            return !inFreeCam && ((gf.justPressed & kBtnRightShoulder) != 0);
        case kSpeedOff:
        default:
            return false;
    }
}

// ============================================================================
//  Synthetic Injection JSON Parser (flat, zero-dependency, fail-safe)
// ============================================================================
struct SyntheticCommand {
    uint64_t   seq        = 0;
    PadGamepad gamepad{};
    uint64_t   durationMs = 250;
    bool       clear      = false;
    bool       valid      = false;
};

inline uint16_t parseButtonToken(const std::string& tok) {
    std::string u;
    u.reserve(tok.size());
    for (char c : tok) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u == "A" || u == "CROSS")                    return kBtnA;
    if (u == "B" || u == "CIRCLE")                   return kBtnB;
    if (u == "X" || u == "SQUARE")                   return kBtnX;
    if (u == "Y" || u == "TRIANGLE")                 return kBtnY;
    if (u == "LB" || u == "L1" || u == "LEFT_SHOULDER")  return kBtnLeftShoulder;
    if (u == "RB" || u == "R1" || u == "RIGHT_SHOULDER") return kBtnRightShoulder;
    if (u == "BACK" || u == "VIEW" || u == "SELECT") return kBtnBack;
    if (u == "START" || u == "MENU")                 return kBtnStart;
    if (u == "LS" || u == "L3" || u == "LEFT_THUMB") return kBtnLeftThumb;
    if (u == "RS" || u == "R3" || u == "RIGHT_THUMB")return kBtnRightThumb;
    if (u == "DPAD_UP" || u == "UP")                 return kBtnDpadUp;
    if (u == "DPAD_DOWN" || u == "DOWN")             return kBtnDpadDown;
    if (u == "DPAD_LEFT" || u == "LEFT")             return kBtnDpadLeft;
    if (u == "DPAD_RIGHT" || u == "RIGHT")           return kBtnDpadRight;
    return 0;
}

inline SyntheticCommand parseSyntheticJson(const std::string& text) {
    SyntheticCommand out{};
    if (text.empty() || text.find('{') == std::string::npos) return out;

    auto findKey = [&](const char* key) -> size_t {
        const std::string needle = std::string("\"") + key + "\"";
        const size_t pos = text.find(needle);
        if (pos == std::string::npos) return std::string::npos;
        const size_t colon = text.find(':', pos + needle.size());
        if (colon == std::string::npos) return std::string::npos;
        size_t v = colon + 1;
        while (v < text.size() && std::isspace(static_cast<unsigned char>(text[v]))) ++v;
        return (v < text.size()) ? v : std::string::npos;
    };

    auto readDouble = [&](const char* key, double fallback, bool& found) -> double {
        found = false;
        const size_t v = findKey(key);
        if (v == std::string::npos) return fallback;
        char* end = nullptr;
        const double val = std::strtod(text.c_str() + v, &end);
        if (end == text.c_str() + v || !std::isfinite(val)) return fallback;
        found = true;
        return val;
    };

    bool f = false;
    const double seqD = readDouble("seq", 0.0, f);
    if (f && seqD >= 0.0) out.seq = static_cast<uint64_t>(seqD);

    const double durD = readDouble("duration_ms", 250.0, f);
    if (f) out.durationMs = static_cast<uint64_t>(std::clamp(durD, 16.0, 5000.0));

    // Check "clear": true
    {
        const size_t cv = findKey("clear");
        if (cv != std::string::npos && text.compare(cv, 4, "true") == 0) {
            out.clear = true;
            out.valid = true;
            return out;
        }
    }

    // Parse "buttons_mask" (integer)
    const double maskD = readDouble("buttons_mask", 0.0, f);
    if (f && maskD >= 0.0) {
        out.gamepad.buttons |= static_cast<uint16_t>(static_cast<uint32_t>(maskD) & 0xFFFFu);
    }

    // Parse "buttons": ["LB", "RB", ...]
    {
        const size_t bv = findKey("buttons");
        if (bv != std::string::npos && text[bv] == '[') {
            const size_t bend = text.find(']', bv);
            if (bend != std::string::npos) {
                size_t p = bv + 1;
                while (p < bend) {
                    const size_t q1 = text.find('"', p);
                    if (q1 == std::string::npos || q1 >= bend) break;
                    const size_t q2 = text.find('"', q1 + 1);
                    if (q2 == std::string::npos || q2 >= bend) break;
                    out.gamepad.buttons |= parseButtonToken(text.substr(q1 + 1, q2 - q1 - 1));
                    p = q2 + 1;
                }
            }
        }
    }

    auto readStick = [&](const char* key) -> int16_t {
        bool ok = false;
        const double v = readDouble(key, 0.0, ok);
        if (!ok) return 0;
        // Accept normalized [-1.0, 1.0] or raw [-32767, 32767]
        if (std::fabs(v) <= 1.0001) {
            return static_cast<int16_t>(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0));
        }
        return static_cast<int16_t>(std::clamp(std::lround(v), -32767L, 32767L));
    };

    auto readTrigger = [&](const char* key) -> uint8_t {
        bool ok = false;
        const double v = readDouble(key, 0.0, ok);
        if (!ok || v <= 0.0) return 0;
        if (v <= 1.0001) {
            return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
        }
        return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
    };

    out.gamepad.thumbLX      = readStick("lx");
    out.gamepad.thumbLY      = readStick("ly");
    out.gamepad.thumbRX      = readStick("rx");
    out.gamepad.thumbRY      = readStick("ry");
    out.gamepad.leftTrigger  = readTrigger("lt");
    out.gamepad.rightTrigger = readTrigger("rt");
    out.valid                = true;
    return out;
}

// ============================================================================
//  GamepadController — Dynamic XInput + ViceHook + Synthetic Engine
// ============================================================================
class GamepadController {
public:
    using LogFn = void (*)(const char*);

    // Auto-repeat timings (ms)
    static constexpr uint64_t kRepeatInitialMs = 320ULL;
    static constexpr uint64_t kRepeatSlowMs    = 110ULL;
    static constexpr uint64_t kRepeatMedMs     = 65ULL;
    static constexpr uint64_t kRepeatFastMs    = 35ULL;
    static constexpr uint64_t kChordHoldMs     = 1000ULL;
    static constexpr uint64_t kBackHoldMs      = 800ULL;

    GamepadController() = default;
    ~GamepadController() { shutdown(); }

    GamepadController(const GamepadController&)            = delete;
    GamepadController& operator=(const GamepadController&) = delete;

    // Initializes dynamic XInput + optional ViceHook pad bindings + inject file path.
    bool init(const std::string& injectFilePath = {}, LogFn logCb = nullptr) {
        injectPath_ = injectFilePath;
        logCb_      = logCb;
        resetState();

#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
        // Load XInput dynamically: xinput1_4 -> xinput1_3 -> xinput9_1_0
        static const char* const kDlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
        for (const char* name : kDlls) {
            HMODULE m = LoadLibraryA(name);
            if (!m) continue;
            auto fn = reinterpret_cast<XInputGetStateFn>(GetProcAddress(m, "XInputGetState"));
            if (fn) {
                xinputMod_      = m;
                xinputGetState_ = fn;
                xinputDllName_  = name;
                break;
            }
            FreeLibrary(m);
        }

        // Optional ViceHook 0.3.3+ dynamic exports (SDL3/PlayStation pad + pad nav blocker)
        HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
        if (vh) {
            vhGetPadState_    = reinterpret_cast<VhGetPadStateFn>(GetProcAddress(vh, "getPadState"));
            vhBlockGameInput_ = reinterpret_cast<VhBlockGameInputFn>(GetProcAddress(vh, "blockGameInput"));
        }

        if (logCb_) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "Gamepad init: xinput=%s vhPad=%d vhBlock=%d inject='%s'",
                          xinputDllName_.empty() ? "none" : xinputDllName_.c_str(),
                          vhGetPadState_ ? 1 : 0,
                          vhBlockGameInput_ ? 1 : 0,
                          injectPath_.empty() ? "" : injectPath_.c_str());
            logCb_(buf);
        }
#endif
        return (xinputGetState_ != nullptr) || (vhGetPadState_ != nullptr) || !injectPath_.empty();
    }

    void shutdown() {
#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
        if (xinputMod_) {
            FreeLibrary(xinputMod_);
            xinputMod_ = nullptr;
        }
#endif
        xinputGetState_   = nullptr;
        vhGetPadState_    = nullptr;
        vhBlockGameInput_ = nullptr;
        xinputDllName_.clear();
        resetState();
    }

    void resetState() {
        prevButtons_       = 0;
        activeUser_        = -1;
        connected_         = false;
        syntheticActive_   = false;
        syntheticExpireMs_ = 0;
        syntheticGp_       = {};
        chordWasHeld_      = false;
        chordDownMs_       = 0;
        chordHoldFired_    = false;
        backWasHeld_       = false;
        backDownMs_        = 0;
        backHoldFired_     = false;
        ltDigital_         = false;
        rtDigital_         = false;
        stickDirMask_      = 0;
        for (int i = 0; i < kRepCount; ++i) {
            rep_[i] = RepeatSlot{};
        }
    }

    // Calls ViceHook's blockGameInput(mask) if available (1 = VH_BLOCK_KEYBOARD, 2 = VH_BLOCK_PAD_NAV).
    void blockViceHookInput(uint32_t mask) const {
#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
        if (vhBlockGameInput_ && mask != 0u) {
            vhBlockGameInput_(mask);
        }
#else
        (void)mask;
#endif
    }

    // Calls ViceHook's blockGameInput(VH_BLOCK_PAD_NAV) if available.
    void blockViceHookPadNav() const {
        blockViceHookInput(2u);  // VH_BLOCK_PAD_NAV
    }

    // ---- In-Process Synthetic Injection API (unit tests & programmatic control) ----
    void injectSynthetic(const PadGamepad& gp, uint64_t durationMs, uint64_t nowMs) {
        const uint64_t clamped = std::clamp<uint64_t>(durationMs, 16ULL, 5000ULL);
        syntheticGp_       = gp;
        syntheticExpireMs_ = nowMs + clamped;
        syntheticActive_   = true;
    }

    void clearSynthetic() {
        syntheticActive_   = false;
        syntheticExpireMs_ = 0;
        syntheticGp_       = {};
    }

    bool isSyntheticActive() const { return syntheticActive_; }
    bool isConnected() const { return connected_; }
    int  activeUserIndex() const { return activeUser_; }
    const std::string& loadedXInputDll() const { return xinputDllName_; }

    // ---- Per-Tick Poll (reads synthetic -> XInput 0..3 -> ViceHook getPadState) ----
    GamepadFrame poll(uint64_t nowMs, bool enabled, int menuChord,
                      float deadzoneScale = 1.0f, bool invertY = false,
                      int endSceneBind = kEndLbBOrBackHold) {
        if (!enabled) {
            if (connected_ || prevButtons_ != 0) resetState();
            return GamepadFrame{};
        }

        // 1. Check optional file-drop synthetic command (throttled for zero overhead when absent)
        pollInjectFile(nowMs);

        // 2. Expire synthetic state automatically so it can NEVER stick.
        // Emit one neutral release frame on expiry so release-edge gestures (like LB+RB tap)
        // fire cleanly even when no physical controller is attached.
        bool syntheticJustExpired = false;
        if (syntheticActive_ && nowMs >= syntheticExpireMs_) {
            syntheticActive_     = false;
            syntheticGp_         = {};
            syntheticJustExpired = true;
        }

        PadGamepad gp{};
        bool hasInput    = false;
        bool isSynthetic = false;

        if (syntheticActive_) {
            gp          = syntheticGp_;
            hasInput    = true;
            isSynthetic = true;
        } else if (syntheticJustExpired) {
            gp          = {};
            hasInput    = true;
            isSynthetic = true;
        } else {
            hasInput = pollHardware(gp);
        }

        return processSample(gp, hasInput, isSynthetic, nowMs, menuChord, deadzoneScale, invertY, endSceneBind);
    }

    // Pure deterministic processing step (also callable directly from offline unit tests).
    GamepadFrame processSample(const PadGamepad& gp, bool hasInput, bool isSynthetic,
                               uint64_t nowMs, int menuChord,
                               float deadzoneScale = 1.0f, bool invertY = false,
                               int endSceneBind = kEndLbBOrBackHold) {
        GamepadFrame out{};
        out.connected = hasInput;
        out.synthetic = isSynthetic;
        connected_    = hasInput;

        if (!hasInput) {
            prevButtons_   = 0;
            chordWasHeld_  = false;
            chordHoldFired_ = false;
            backWasHeld_   = false;
            backHoldFired_ = false;
            ltDigital_     = false;
            rtDigital_     = false;
            stickDirMask_  = 0;
            for (int i = 0; i < kRepCount; ++i) rep_[i] = RepeatSlot{};
            return out;
        }

        const float dzScale = std::clamp(deadzoneScale, 0.25f, 2.0f);
        const int   leftDz  = static_cast<int>(std::lround(kLeftThumbDeadzone * dzScale));
        const int   rightDz = static_cast<int>(std::lround(kRightThumbDeadzone * dzScale));

        applyRadialDeadzone(gp.thumbLX, gp.thumbLY, leftDz, out.lx, out.ly);
        applyRadialDeadzone(gp.thumbRX, gp.thumbRY, rightDz, out.rx, out.ry);
        if (invertY) out.ry = -out.ry;
        out.lt = applyTriggerDeadzone(gp.leftTrigger, kTriggerThreshold);
        out.rt = applyTriggerDeadzone(gp.rightTrigger, kTriggerThreshold);

        const uint16_t cur = gp.buttons;
        uint16_t pressed   = static_cast<uint16_t>(cur & ~prevButtons_);
        uint16_t released  = static_cast<uint16_t>(prevButtons_ & ~cur);

        // ---- Menu Chord Detection (with single-button suppression) ----
        const uint16_t cMask   = menuChordMask(menuChord);
        const bool     cHeld   = (cMask != 0) && ((cur & cMask) == cMask);
        out.menuChordHeld      = cHeld;
        if (cHeld && !chordWasHeld_) {
            out.menuChordJustPressed = true;
            chordDownMs_             = nowMs;
            chordHoldFired_          = false;
            // Suppress individual chord buttons on the rising tick so LB+RB never fires LB/RB alone
            pressed = static_cast<uint16_t>(pressed & ~cMask);
        } else if (cHeld && chordWasHeld_) {
            if (!chordHoldFired_ && (nowMs - chordDownMs_) >= kChordHoldMs) {
                chordHoldFired_        = true;
                out.menuChordHoldFired = true;
            }
            // While chord is held, also suppress chord buttons from firing individually
            pressed = static_cast<uint16_t>(pressed & ~cMask);
        } else if (!cHeld && chordWasHeld_) {
            if (!chordHoldFired_) {
                out.menuChordTap = true;
            }
            chordHoldFired_ = false;
        }
        chordWasHeld_ = cHeld;

        // ---- End-Scene Chord (configurable: LB+B, RB+B, L3+B, or disabled) ----
        const uint16_t endMask = endSceneChordMask(endSceneBind);
        if (endMask != 0u && (cur & endMask) == endMask && ((prevButtons_ & endMask) != endMask)) {
            out.endSceneChordPressed = true;
            pressed = static_cast<uint16_t>(pressed & ~endMask);
        }

        // ---- Quick-Align Chord (LB+R3) ----
        constexpr uint16_t kQaMask = static_cast<uint16_t>(kBtnLeftShoulder | kBtnRightThumb);
        if ((cur & kQaMask) == kQaMask && ((prevButtons_ & kQaMask) != kQaMask) && !cHeld) {
            out.quickAlignChordPressed = true;
            pressed = static_cast<uint16_t>(pressed & ~kQaMask);
        }

        // ---- View/Back Hold >= 0.8s (End Scene alternative when enabled) ----
        const bool backHeld = endSceneUsesBackHold(endSceneBind) && ((cur & kBtnBack) != 0) && !cHeld;
        if (backHeld && !backWasHeld_) {
            backDownMs_    = nowMs;
            backHoldFired_ = false;
        } else if (backHeld && backWasHeld_ && !backHoldFired_ && (nowMs - backDownMs_) >= kBackHoldMs) {
            backHoldFired_    = true;
            out.backHoldFired = true;
        } else if (!backHeld) {
            backHoldFired_ = false;
        }
        backWasHeld_ = backHeld;

        // ---- Digital Trigger Hysteresis ----
        const bool prevLtDig = ltDigital_;
        const bool prevRtDig = rtDigital_;
        if (!ltDigital_ && gp.leftTrigger >= kTriggerDigitalOn) ltDigital_ = true;
        else if (ltDigital_ && gp.leftTrigger <= kTriggerDigitalOff) ltDigital_ = false;
        if (!rtDigital_ && gp.rightTrigger >= kTriggerDigitalOn) rtDigital_ = true;
        else if (rtDigital_ && gp.rightTrigger <= kTriggerDigitalOff) rtDigital_ = false;
        out.ltJustPress = ltDigital_ && !prevLtDig;
        out.rtJustPress = rtDigital_ && !prevRtDig;

        // ---- Virtual Digital Left-Stick Directions (with hysteresis) ----
        auto updateStickDir = [&](bool isPos, float axisVal, uint8_t bit) {
            const bool was = (stickDirMask_ & bit) != 0;
            const float v  = isPos ? axisVal : -axisVal;
            if (!was && v >= kStickDigitalOn)       stickDirMask_ |= bit;
            else if (was && v <= kStickDigitalOff)  stickDirMask_ &= static_cast<uint8_t>(~bit);
        };
        updateStickDir(true,  out.ly, 0x01u);  // Up
        updateStickDir(false, out.ly, 0x02u);  // Down
        updateStickDir(false, out.lx, 0x04u);  // Left
        updateStickDir(true,  out.lx, 0x08u);  // Right

        // Combine D-Pad + Left Stick for UI navigation auto-repeat
        // (Suppress D-Pad Down when it is part of an active LB+D-Pad Down chord)
        const bool dpadUp    = (cur & kBtnDpadUp) != 0;
        const bool dpadDown  = ((cur & kBtnDpadDown) != 0) && !(cHeld && (cMask & kBtnDpadDown));
        const bool dpadLeft  = (cur & kBtnDpadLeft) != 0;
        const bool dpadRight = (cur & kBtnDpadRight) != 0;

        out.navUp    = tickRepeat(kRepUp,    dpadUp    || ((stickDirMask_ & 0x01u) != 0), nowMs);
        out.navDown  = tickRepeat(kRepDown,  dpadDown  || ((stickDirMask_ & 0x02u) != 0), nowMs);
        out.navLeft  = tickRepeat(kRepLeft,  dpadLeft  || ((stickDirMask_ & 0x04u) != 0), nowMs);
        out.navRight = tickRepeat(kRepRight, dpadRight || ((stickDirMask_ & 0x08u) != 0), nowMs);
        out.ltRepeat = tickRepeat(kRepLT,    ltDigital_, nowMs);
        out.rtRepeat = tickRepeat(kRepRT,    rtDigital_, nowMs);

        out.held         = cur;
        out.justPressed  = pressed;
        out.justReleased = released;
        prevButtons_     = cur;
        return out;
    }

private:
    enum RepeatId : int {
        kRepUp = 0,
        kRepDown,
        kRepLeft,
        kRepRight,
        kRepLT,
        kRepRT,
        kRepCount
    };

    struct RepeatSlot {
        bool     held    = false;
        uint64_t downMs  = 0;
        uint64_t nextMs  = 0;
    };

    bool tickRepeat(int id, bool isHeld, uint64_t nowMs) {
        RepeatSlot& r = rep_[id];
        if (!isHeld) {
            r.held   = false;
            r.downMs = 0;
            r.nextMs = 0;
            return false;
        }
        if (!r.held) {
            r.held   = true;
            r.downMs = nowMs;
            r.nextMs = nowMs + kRepeatInitialMs;
            return true;  // rising edge fires immediately
        }
        if (nowMs >= r.nextMs) {
            const uint64_t heldFor = nowMs - r.downMs;
            const uint64_t iv = (heldFor < 700ULL) ? kRepeatSlowMs
                                                   : ((heldFor < 1500ULL) ? kRepeatMedMs : kRepeatFastMs);
            r.nextMs = nowMs + iv;
            return true;
        }
        return false;
    }

    bool pollHardware(PadGamepad& outGp) {
#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
        // 1. Prefer ViceHook 0.3.3+ merged pad (XInput + SDL3/PlayStation pads under larp).
        //    CRITICAL: getPadState() is NEVER blocked by blockGameInput(VH_BLOCK_PAD_NAV),
        //    whereas calling XInputGetState() directly while VH_BLOCK_PAD_NAV is active gets
        //    A, B, and D-Pad stripped by ViceHook's own XInput hook (leaving only Left Stick
        //    and LB+RB working in OStim menus).
        if (vhGetPadState_) {
            PadGamepad vh{};
            if (vhGetPadState_(&vh) != 0) {
                outGp = vh;
                return true;
            }
        }

        // 2. Fallback: Dynamic XInput (VISE / older ViceHook <= 0.3.2 without getPadState)
        if (xinputGetState_) {
            PadState st{};
            if (activeUser_ >= 0 && activeUser_ < 4) {
                if (xinputGetState_(static_cast<uint32_t>(activeUser_), &st) == 0u) {
                    outGp = st.gamepad;
                    return true;
                }
                activeUser_ = -1;
            }
            for (uint32_t i = 0; i < 4; ++i) {
                if (xinputGetState_(i, &st) == 0u) {
                    activeUser_ = static_cast<int>(i);
                    outGp       = st.gamepad;
                    return true;
                }
            }
        }
#else
        (void)outGp;
#endif
        return false;
    }

    void pollInjectFile(uint64_t nowMs) {
        if (injectPath_.empty()) return;
        // Throttle filesystem stat to 50ms when idle, 16ms when active (near-zero overhead)
        const uint64_t interval = syntheticActive_ ? 16ULL : 50ULL;
        if (nowMs - lastFileCheckMs_ < interval) return;
        lastFileCheckMs_ = nowMs;

#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExA(injectPath_.c_str(), GetFileExInfoStandard, &fad)) {
            return;
        }
        const uint64_t mtime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                               static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
        const uint32_t fsize = fad.nFileSizeLow;
        if (mtime == lastInjectMtime_ && fsize == lastInjectSize_) {
            return;
        }
        lastInjectMtime_ = mtime;
        lastInjectSize_  = fsize;
#endif

        std::ifstream f(injectPath_);
        if (!f.is_open()) return;
        std::ostringstream ss;
        ss << f.rdbuf();
        const SyntheticCommand cmd = parseSyntheticJson(ss.str());
        if (!cmd.valid) return;
        if (cmd.seq != 0 && cmd.seq == lastInjectSeq_) return;
        lastInjectSeq_ = cmd.seq;

        if (cmd.clear) {
            clearSynthetic();
            if (logCb_) logCb_("Gamepad synthetic inject: CLEAR");
        } else {
            injectSynthetic(cmd.gamepad, cmd.durationMs, nowMs);
            if (logCb_) {
                char buf[200];
                std::snprintf(buf, sizeof(buf),
                              "Gamepad synthetic inject: seq=%llu btn=0x%04X lt=%u rt=%u lx=%d ly=%d rx=%d ry=%d dur=%llums",
                              static_cast<unsigned long long>(cmd.seq),
                              static_cast<unsigned>(cmd.gamepad.buttons),
                              static_cast<unsigned>(cmd.gamepad.leftTrigger),
                              static_cast<unsigned>(cmd.gamepad.rightTrigger),
                              static_cast<int>(cmd.gamepad.thumbLX),
                              static_cast<int>(cmd.gamepad.thumbLY),
                              static_cast<int>(cmd.gamepad.thumbRX),
                              static_cast<int>(cmd.gamepad.thumbRY),
                              static_cast<unsigned long long>(cmd.durationMs));
                logCb_(buf);
            }
        }
    }

#if !defined(OSTIM_GAMEPAD_TEST_ONLY) && !defined(OSTIM_PENGVIN)
    using XInputGetStateFn   = uint32_t(__stdcall*)(uint32_t, PadState*);
    using VhGetPadStateFn    = int(__cdecl*)(PadGamepad*);
    using VhBlockGameInputFn = void(__cdecl*)(uint32_t);

    HMODULE            xinputMod_        = nullptr;
    XInputGetStateFn   xinputGetState_   = nullptr;
    VhGetPadStateFn    vhGetPadState_    = nullptr;
    VhBlockGameInputFn vhBlockGameInput_ = nullptr;
    uint64_t           lastInjectMtime_  = 0;
    uint32_t           lastInjectSize_   = 0;
#else
    void*              xinputGetState_   = nullptr;
    void*              vhGetPadState_    = nullptr;
    void*              vhBlockGameInput_ = nullptr;
#endif

    std::string xinputDllName_;
    std::string injectPath_;
    LogFn       logCb_             = nullptr;
    uint64_t    lastFileCheckMs_   = 0;
    uint64_t    lastInjectSeq_     = 0;

    int         activeUser_        = -1;
    bool        connected_         = false;
    uint16_t    prevButtons_       = 0;

    bool        syntheticActive_   = false;
    uint64_t    syntheticExpireMs_ = 0;
    PadGamepad  syntheticGp_{};

    bool        chordWasHeld_      = false;
    uint64_t    chordDownMs_       = 0;
    bool        chordHoldFired_    = false;

    bool        backWasHeld_       = false;
    uint64_t    backDownMs_        = 0;
    bool        backHoldFired_     = false;

    bool        ltDigital_         = false;
    bool        rtDigital_         = false;
    uint8_t     stickDirMask_      = 0;
    RepeatSlot  rep_[kRepCount]{};
};

}  // namespace ostim::gamepad
