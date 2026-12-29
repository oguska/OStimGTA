// src/vsu_undress.h — VSU (Various States of Undress) staged undressing state machine.
//
// Inspired by Skyrim OStim's VSU / progressive undressing:
//   - VsuMode::Off        (0): Classic v5.0.0 behavior (instant full or partial strip on action)
//   - VsuMode::Staged     (1): 3-stage escalation (Outerwear -> Main/Underwear -> Nude + Anatomy)
//                              driven by scene phase (Idle/Foreplay/Oral/Main) & excitement
//   - VsuMode::BottomOnly (2): "Quickie / Pulled-down" mode — keeps torso/outer top clothes on
//                              and strips only lower layers + applies lower anatomy
//   - Optional undress intro delay/cue before stripping each stage (enableUndressAnim)
//
// Standalone unit-testable (zero Windows / RAGE dependencies).
#pragma once

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace ostim::vsu {

enum class VsuMode : uint8_t {
    Off        = 0,  // Classic v5.0.0 (partialUndressing / full strip)
    Staged     = 1,  // Progressive: Stage 1 Outerwear -> Stage 2 Underwear -> Stage 3 Nude
    BottomOnly = 2,  // Quickie: keep top/outerwear, strip lower layers only
};

enum class UndressStage : uint8_t {
    Dressed   = 0,  // Everything worn
    Outerwear = 1,  // Jackets, coats, hoodies, vests, hats, glasses, gloves, belts/holsters removed
    Underwear = 2,  // Shirts, pants, shorts, skirts, dresses, shoes removed (bra & panties remain!)
    Nude      = 3,  // Underwear, lingerie, swimwear removed + matched anatomy equipped
};

struct StageCategoryFlags {
    bool stripHeadgear     = false;  // hats, helmets, masks, glasses
    bool stripHands        = false;  // gloves, arm armor
    bool stripBodyGear     = false;  // belts, holsters, bags, pouches
    bool stripOuterUpper   = false;  // jackets, coats, hoodies, sweatshirts, vests, gilets, armor
    bool stripMidUpper     = false;  // shirts, t-shirts, tanktops, dresses, costumes, basetops
    bool stripUnderUpper   = false;  // bras, bodice, tapes, lingerie, swimsuit
    bool stripMidLower     = false;  // pants, shorts, skirts, leg armor, dresses, costumes, basebottoms
    bool stripUnderLower   = false;  // panties/undies, lingerie, swimsuit
    bool stripShoes        = false;  // shoes, boots
    bool stripSocks        = false;  // socks
    bool stripFeet         = false;  // shoes, boots, socks (legacy/combined flag)
    bool equipUpperAnatomy = false;  // female nipples/areolas
    bool equipLowerAnatomy = false;  // female/male genitals + pubic hair
};

// Maps a VSU stage + bottomOnly flag into the exact garment layer groups to strip and anatomy to equip.
inline StageCategoryFlags computeStageFlags(UndressStage stage, bool bottomOnly) {
    StageCategoryFlags f{};
    const uint8_t s = static_cast<uint8_t>(stage);
    if (s == 0u) return f;

    if (bottomOnly) {
        // Quickie / Pulled-down mode: preserve upper garments, hats, gloves & shoes; strip lower only.
        if (s >= 1u) {
            f.stripBodyGear = true;  // belts, waist holsters, pouches
        }
        if (s >= 2u) {
            f.stripMidLower = true;  // pants, shorts, skirts, basebottoms (dresses handled safely)
        }
        if (s >= 3u) {
            f.stripUnderLower   = true;  // panties / undies / lower swimwear
            f.equipLowerAnatomy = true;
        }
        return f;
    }

    // Full progressive staged undressing
    if (s >= 1u) {
        f.stripHeadgear   = true;
        f.stripHands      = true;
        f.stripBodyGear   = true;
        f.stripOuterUpper = true;
    }
    if (s >= 2u) {
        f.stripMidUpper = true;
        f.stripMidLower = true;
        f.stripShoes    = true;
        f.stripSocks    = true;
        f.stripFeet     = true;  // shoes/boots/socks off on Stage 2 (main clothing layer), not with glasses/hats
    }
    if (s >= 3u) {
        f.stripUnderUpper   = true;
        f.stripUnderLower   = true;
        f.equipUpperAnatomy = true;
        f.equipLowerAnatomy = true;
    }
    return f;
}

struct VsuSceneSignals {
    bool     autoUndress      = true;
    bool     undressAtStart   = false;
    bool     noStrip          = false;
    bool     isIdlePose       = false;
    bool     isKissing        = false;
    bool     isForeplay       = false;  // non-penetrative intimate touch / cuddling / fondling
    bool     isOral           = false;  // giving or receiving oral
    bool     isSexualAction   = false;  // vaginal / anal / handjob / boobjob / etc.
    bool     wantsTorsoStrip  = false;  // explicit action/slot requires bare torso
    bool     wantsLowerStrip  = false;  // explicit action/slot requires bare lower/genitals
    bool     wantsFullStrip   = false;  // explicit OStimUndress or fullStrip action
    float    excitement       = 0.0f;   // 0..100
    uint8_t  currentStage     = 0;      // current UndressStage (never automatically re-dresses mid-scene)
};

// Computes the target UndressStage for an actor given the current scene signals and VsuMode.
// Monotonic within a scene (never automatically puts clothes back on unless user/annotation redresses).
inline UndressStage computeDesiredStage(VsuMode mode, const VsuSceneSignals& sig) {
    const uint8_t cur = std::min<uint8_t>(sig.currentStage, 3u);
    if (!sig.autoUndress || sig.noStrip || mode == VsuMode::Off) {
        return static_cast<UndressStage>(cur);
    }

    uint8_t target = cur;

    if (mode == VsuMode::BottomOnly) {
        // Quickie mode: stay dressed in idle; strip waist/outer on foreplay; strip pants+undies for oral/sex
        if (sig.undressAtStart) {
            target = std::max<uint8_t>(target, 2u);
        }
        if (sig.isKissing || sig.isForeplay || sig.excitement >= 12.0f) {
            target = std::max<uint8_t>(target, 1u);
        }
        if (sig.excitement >= 28.0f || sig.wantsLowerStrip) {
            target = std::max<uint8_t>(target, 2u);
        }
        if (sig.isOral || sig.isSexualAction || sig.wantsLowerStrip || sig.wantsFullStrip || sig.excitement >= 48.0f) {
            target = std::max<uint8_t>(target, 3u);
        }
        return static_cast<UndressStage>(std::min<uint8_t>(target, 3u));
    }

    // VsuMode::Staged — progressive Outerwear -> Underwear -> Nude
    if (sig.undressAtStart) {
        // With VSU enabled, undressAtStart removes outerwear immediately so the scene starts relaxed,
        // rather than snapping straight to fully naked on frame 0.
        target = std::max<uint8_t>(target, 1u);
    }

    // Stage 1 (Outerwear): any non-idle interaction, kissing, foreplay, or mild arousal (>= 8%)
    if (sig.isKissing || sig.isForeplay || !sig.isIdlePose || sig.excitement >= 8.0f) {
        target = std::max<uint8_t>(target, 1u);
    }

    // Stage 2 (Underwear): escalated foreplay, torso exposure request, or excitement >= 26%
    if (sig.isForeplay || sig.wantsTorsoStrip || sig.excitement >= 26.0f) {
        target = std::max<uint8_t>(target, 2u);
    }

    // Stage 3 (Nude + Anatomy): oral, penetrative/sexual action, lower strip requirement, full strip, or excitement >= 52%
    if (sig.isOral || sig.isSexualAction || sig.wantsLowerStrip || sig.wantsFullStrip || sig.excitement >= 52.0f) {
        target = std::max<uint8_t>(target, 3u);
    }

    return static_cast<UndressStage>(std::min<uint8_t>(target, 3u));
}

// Per-actor staged undress timer controller (handles optional undress intro cue delay between stages).
struct ActorVsuController {
    uint8_t currentStage  = 0;
    uint8_t pendingStage  = 0;
    float   stepDelaySec  = 0.0f;
    bool    introCueFired = false;

    void reset() {
        currentStage  = 0;
        pendingStage  = 0;
        stepDelaySec  = 0.0f;
        introCueFired = false;
    }

    // Schedules escalation to desiredStage.
    // Returns true if an immediate intro cue should be played (when enableUndressAnim is on).
    bool requestStage(UndressStage desired, bool enableUndressAnim, bool urgentImmediate) {
        const uint8_t d = static_cast<uint8_t>(desired);
        if (d <= currentStage) return false;
        if (d <= pendingStage) return false;

        pendingStage = d;
        if (!enableUndressAnim || urgentImmediate) {
            stepDelaySec  = 0.0f;
            introCueFired = false;
            return false;
        }
        // Gentle 0.40s undress intro beat before clothing pops off (gives space for cue/motion)
        stepDelaySec  = 0.40f;
        introCueFired = true;
        return true;
    }

    // Advances timer by dtSec. When ready to strip a stage, writes outStageToApply and returns true.
    // If jumping multiple stages with enableUndressAnim, steps one layer at a time (0.45s cadence)
    // unless immediate jump is needed.
    bool tick(float dtSec, bool enableUndressAnim, UndressStage& outStageToApply) {
        if (pendingStage <= currentStage) return false;
        if (stepDelaySec > 0.0f) {
            stepDelaySec = std::max(0.0f, stepDelaySec - std::max(0.0f, dtSec));
            if (stepDelaySec > 0.0f) return false;
        }
        if (enableUndressAnim && (pendingStage > currentStage + 1u)) {
            currentStage = static_cast<uint8_t>(currentStage + 1u);
            stepDelaySec = 0.45f;
        } else {
            currentStage = pendingStage;
            stepDelaySec = 0.0f;
        }
        outStageToApply = static_cast<UndressStage>(currentStage);
        return true;
    }
};

// Maps a VSU stage to equivalent Skyrim slot bitmask bits so downstream checks
// (e.g. skeleton_engine lowerUndressed erection gate) stay 100% consistent.
inline uint32_t stageToEquivalentMask(UndressStage stage, bool bottomOnly) {
    constexpr uint32_t kHeadBit  = (1u << (30 - 30)) | (1u << (31 - 30));
    constexpr uint32_t kTorsoBit = (1u << (32 - 30)) | (1u << (56 - 30));
    constexpr uint32_t kHandsBit = (1u << (33 - 30)) | (1u << (34 - 30));
    constexpr uint32_t kFeetBit  = (1u << (37 - 30)) | (1u << (38 - 30));
    constexpr uint32_t kLowerBit = (1u << (52 - 30)) | (1u << (53 - 30)) | (1u << (54 - 30));

    const uint8_t s = static_cast<uint8_t>(stage);
    if (s == 0u) return 0u;
    if (bottomOnly) {
        return (s >= 3u) ? kLowerBit : 0u;
    }
    uint32_t mask = 0u;
    if (s >= 1u) mask |= (kHeadBit | kHandsBit);
    if (s >= 2u) mask |= kFeetBit;
    if (s >= 3u) mask |= (kTorsoBit | kLowerBit);
    return mask;
}

inline const char* vsuStageShortName(UndressStage s, bool russian) {
    switch (s) {
        case UndressStage::Dressed:   return russian ? "Одет"      : "Dressed";
        case UndressStage::Outerwear: return russian ? "Без верха" : "No Outer";
        case UndressStage::Underwear: return russian ? "В белье"   : "Underwear";
        case UndressStage::Nude:      return russian ? "Раздет"    : "Nude";
        default:                      return russian ? "Одет"      : "Dressed";
    }
}

inline VsuMode clampVsuMode(int raw) {
    if (raw <= 0) return VsuMode::Off;
    if (raw == 1) return VsuMode::Staged;
    return VsuMode::BottomOnly;
}

// ============================================================================
//  Per-Slot Manual Undressing & Type-Based Saveable Presets
// ============================================================================
enum class ClothSlot : uint8_t {
    Headgear   = 0,  // Hats, helmets, masks, glasses
    OuterUpper = 1,  // Jackets, coats, hoodies, vests, armor
    Hands      = 2,  // Gloves, arm armor
    BodyGear   = 3,  // Belts, holsters, bags, pouches
    MidUpper   = 4,  // Shirts, t-shirts, tanktops, dresses
    MidLower   = 5,  // Pants, shorts, skirts
    Shoes      = 6,  // Shoes, boots
    Socks      = 7,  // Socks
    UnderUpper = 8,  // Bras, bodice, lingerie, swimwear top
    UnderLower = 9,  // Panties/undies, lingerie, swimwear bottom
    COUNT      = 10,
};

constexpr int kClothSlotCount = static_cast<int>(ClothSlot::COUNT);
constexpr uint16_t kAllClothSlotsMask = static_cast<uint16_t>((1u << kClothSlotCount) - 1u);

inline constexpr uint16_t slotBit(ClothSlot s) {
    return static_cast<uint16_t>(1u << static_cast<uint8_t>(s));
}

inline const char* clothSlotToken(ClothSlot s) {
    switch (s) {
        case ClothSlot::Headgear:   return "headgear";
        case ClothSlot::OuterUpper: return "outer_upper";
        case ClothSlot::Hands:      return "hands";
        case ClothSlot::BodyGear:   return "body_gear";
        case ClothSlot::MidUpper:   return "mid_upper";
        case ClothSlot::MidLower:   return "mid_lower";
        case ClothSlot::Shoes:      return "shoes";
        case ClothSlot::Socks:      return "socks";
        case ClothSlot::UnderUpper: return "under_upper";
        case ClothSlot::UnderLower: return "under_lower";
        default:                    return "";
    }
}

inline bool parseClothSlotToken(const std::string& tok, ClothSlot& out) {
    for (int i = 0; i < kClothSlotCount; ++i) {
        const auto s = static_cast<ClothSlot>(i);
        if (tok == clothSlotToken(s)) {
            out = s;
            return true;
        }
    }
    return false;
}

inline const char* clothSlotDisplayName(ClothSlot s, bool russian) {
    switch (s) {
        case ClothSlot::Headgear:   return russian ? "Голова / Очки"       : "Headgear / Glasses";
        case ClothSlot::OuterUpper: return russian ? "Верхняя одежда"      : "Outerwear (Jacket/Vest)";
        case ClothSlot::Hands:      return russian ? "Перчатки"            : "Gloves / Hands";
        case ClothSlot::BodyGear:   return russian ? "Ремни / Снаряжение"  : "Belts / Holsters";
        case ClothSlot::MidUpper:   return russian ? "Футболка / Рубашка"  : "Shirt / Top";
        case ClothSlot::MidLower:   return russian ? "Штаны / Шорты"       : "Pants / Shorts";
        case ClothSlot::Shoes:      return russian ? "Обувь"               : "Shoes / Boots";
        case ClothSlot::Socks:      return russian ? "Носки"               : "Socks";
        case ClothSlot::UnderUpper: return russian ? "Бельё (верх)"        : "Bra / Upper Underwear";
        case ClothSlot::UnderLower: return russian ? "Бельё (низ)"         : "Panties / Lower Underwear";
        default:                    return "";
    }
}

inline StageCategoryFlags slotMaskToStageFlags(uint16_t stripMask, bool allowAnatomy = true) {
    StageCategoryFlags f{};
    f.stripHeadgear   = (stripMask & slotBit(ClothSlot::Headgear))   != 0;
    f.stripOuterUpper = (stripMask & slotBit(ClothSlot::OuterUpper)) != 0;
    f.stripHands      = (stripMask & slotBit(ClothSlot::Hands))      != 0;
    f.stripBodyGear   = (stripMask & slotBit(ClothSlot::BodyGear))   != 0;
    f.stripMidUpper   = (stripMask & slotBit(ClothSlot::MidUpper))   != 0;
    f.stripMidLower   = (stripMask & slotBit(ClothSlot::MidLower))   != 0;
    f.stripShoes      = (stripMask & slotBit(ClothSlot::Shoes))      != 0;
    f.stripSocks      = (stripMask & slotBit(ClothSlot::Socks))      != 0;
    f.stripFeet       = f.stripShoes && f.stripSocks;
    f.stripUnderUpper = (stripMask & slotBit(ClothSlot::UnderUpper)) != 0;
    f.stripUnderLower = (stripMask & slotBit(ClothSlot::UnderLower)) != 0;
    if (allowAnatomy) {
        f.equipUpperAnatomy = f.stripMidUpper && f.stripUnderUpper;
        f.equipLowerAnatomy = f.stripMidLower && f.stripUnderLower;
    }
    return f;
}

inline std::string serializeSlotMask(uint16_t mask) {
    std::string out;
    for (int i = 0; i < kClothSlotCount; ++i) {
        const auto s = static_cast<ClothSlot>(i);
        if (mask & slotBit(s)) {
            if (!out.empty()) out += ',';
            out += clothSlotToken(s);
        }
    }
    return out;
}

inline uint16_t deserializeSlotMask(const std::string& csv) {
    uint16_t mask = 0;
    size_t pos = 0;
    while (pos < csv.size()) {
        size_t comma = csv.find(',', pos);
        if (comma == std::string::npos) comma = csv.size();
        std::string tok = csv.substr(pos, comma - pos);
        // trim ASCII whitespace
        size_t a = 0;
        while (a < tok.size() && (tok[a] == ' ' || tok[a] == '\t' || tok[a] == '\r' || tok[a] == '\n')) ++a;
        size_t b = tok.size();
        while (b > a && (tok[b - 1] == ' ' || tok[b - 1] == '\t' || tok[b - 1] == '\r' || tok[b - 1] == '\n')) --b;
        tok = tok.substr(a, b - a);
        // Backward compatibility: legacy "feet" token maps to both Shoes and Socks.
        if (tok == "feet") {
            mask |= slotBit(ClothSlot::Shoes) | slotBit(ClothSlot::Socks);
        } else {
            ClothSlot s{};
            if (parseClothSlotToken(tok, s)) {
                mask |= slotBit(s);
            }
        }
        pos = (comma < csv.size()) ? (comma + 1) : csv.size();
    }
    return mask;
}

struct UndressPreset {
    std::string name;
    uint16_t    stripMask = 0;
    bool        builtin   = false;
};

inline std::vector<UndressPreset> builtinUndressPresets(bool russian) {
    const uint16_t mOuter = slotBit(ClothSlot::Headgear) | slotBit(ClothSlot::OuterUpper) |
                            slotBit(ClothSlot::Hands)    | slotBit(ClothSlot::BodyGear);
    const uint16_t mUnder = mOuter | slotBit(ClothSlot::MidUpper) | slotBit(ClothSlot::MidLower) |
                            slotBit(ClothSlot::Shoes) | slotBit(ClothSlot::Socks);
    const uint16_t mTopOnly = slotBit(ClothSlot::Headgear) | slotBit(ClothSlot::OuterUpper) |
                              slotBit(ClothSlot::Hands)    | slotBit(ClothSlot::MidUpper) |
                              slotBit(ClothSlot::UnderUpper);
    const uint16_t mBottomOnly = slotBit(ClothSlot::BodyGear) | slotBit(ClothSlot::MidLower) |
                                 slotBit(ClothSlot::UnderLower);
    const uint16_t mShirtShoes = mOuter | slotBit(ClothSlot::MidUpper) | slotBit(ClothSlot::Shoes);
    return {
        {russian ? "Полностью одет (вернуть всё)" : "Fully Dressed (Restore All)", 0u,             true},
        {russian ? "Верхняя и аксессуары"         : "Outerwear & Accessories",     mOuter,         true},
        {russian ? "Без верха и обуви"            : "No Top & Shoes",              mShirtShoes,    true},
        {russian ? "Только верх (топлес)"         : "Top Only (Topless)",          mTopOnly,       true},
        {russian ? "Только низ (быстрый)"         : "Bottom Only (Quickie)",       mBottomOnly,    true},
        {russian ? "В белье"                      : "Underwear",                   mUnder,         true},
        {russian ? "Полностью раздет"             : "Full Nude",                   kAllClothSlotsMask, true},
    };
}

inline std::vector<UndressPreset> loadUserUndressPresets(const std::string& iniPath) {
    std::vector<UndressPreset> out;
    std::ifstream f(iniPath);
    if (!f.is_open()) return out;
    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string name = line.substr(0, eq);
        std::string val  = line.substr(eq + 1);
        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
        if (name.empty()) continue;
        const uint16_t mask = deserializeSlotMask(val);
        out.push_back(UndressPreset{std::move(name), mask, false});
    }
    return out;
}

inline bool saveUserUndressPresets(const std::string& iniPath, const std::vector<UndressPreset>& presets) {
    std::ofstream f(iniPath, std::ios::trunc);
    if (!f.is_open()) return false;
    f << "; OStimGTA saved undressing presets (by clothing slot type, NOT item ID)\n";
    f << "; Valid slot tokens: headgear, outer_upper, hands, body_gear, mid_upper, mid_lower, shoes, socks, under_upper, under_lower\n";
    f << "[Presets]\n";
    for (const auto& p : presets) {
        if (p.builtin || p.name.empty()) continue;
        f << p.name << "=" << serializeSlotMask(p.stripMask) << "\n";
    }
    return f.good();
}

}  // namespace ostim::vsu
