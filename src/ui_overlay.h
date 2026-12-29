// src/ui_overlay.h — Decoupled OStimGTA ViceHook 2D Overlay UI (Russian + English).
//
// Threading & Architecture Contract:
//   - scriptMain fiber produces `UiViewState` snapshots via `UiOverlay::setViewState(...)`
//     and consumes `UiCommand` items via `UiOverlay::drainCommands(...)`.
//   - uiScriptMain fiber ONLY calls `UiOverlay::renderFrame()` (reads `UiViewState` under a
//     short mutex lock and invokes ViceHook 2D draw calls: drawRect / drawText / drawImage).
//     ZERO game native calls ever occur on the UI fiber!
//   - keyboardHandler forwards key transitions into `UiOverlay::handleMenuKey(...)` which
//     updates local panel navigation and pushes `UiCommand`s for scriptMain.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "appearance_config.h"
#include "config.h"
#include "i18n.h"
#include "main.h"
#include "ostim_graph.h"  // scene_search (SEARCH_MENU word matching)
#include "saved_characters.h"
#include "vsu_undress.h"

namespace ostim::ui {

// ============================================================================
//  Color Palette — Dark Translucent Glass + OStim Accents (0xRRGGBBAA)
// ============================================================================
namespace col {
constexpr uint32_t kPanelBg        = 0x0D1117D8u;  // Dark glass panel
constexpr uint32_t kHeaderBg       = 0x161B22EEu;  // Darker glass header
constexpr uint32_t kFooterBg       = 0x11161DE8u;  // Subtle footer strip
constexpr uint32_t kBorder         = 0x30363DD8u;  // Crisp hairline border
constexpr uint32_t kAccentPink     = 0xEC4899FFu;  // OStim signature magenta/pink
constexpr uint32_t kAccentPinkSoft = 0xEC489938u;  // Selected row fill
constexpr uint32_t kAccentBlue     = 0x3B82F6FFu;  // Actor 0 / Blue accent
constexpr uint32_t kAccentPurple   = 0xA855F7FFu;  // Actor 2 / Purple accent
constexpr uint32_t kAccentTeal     = 0x14B8A6FFu;  // Actor 3+ / Active badge
constexpr uint32_t kAccentAmber    = 0xF59E0BFFu;  // Warning / Furniture badge
constexpr uint32_t kAccentGreen    = 0x22C55EFFu;  // Active / ON state
constexpr uint32_t kAccentRed      = 0xEF4444FFu;  // Stop / Danger
constexpr uint32_t kTextPrimary    = 0xF3F4F6FFu;  // Primary white-gray
constexpr uint32_t kTextSecondary  = 0x9CA3AFFFu;  // Muted label
constexpr uint32_t kTextDim        = 0x6B7280FFu;  // Subtle hint
constexpr uint32_t kRowHoverBg     = 0x1F2937CCu;  // Selected/hovered row
constexpr uint32_t kBarTrackBg     = 0x1F2937E0u;  // Progress bar background
constexpr uint32_t kSeparator      = 0x374151AAu;  // Horizontal divider
constexpr uint32_t kTabActiveBg    = 0xEC489955u;  // Active tab pill
constexpr uint32_t kTabInactiveBg  = 0x1F293788u;  // Inactive tab pill
constexpr uint32_t kBadgeBg        = 0x1F2937DDu;  // Status badge pill
}  // namespace col

// ============================================================================
//  UI Panel Modes & Search Categories
// ============================================================================
// Body areas offered by FLUIDS_MENU. `zone` is the numeric phys::CumZone value.
struct FluidAreaDef { int zone; const char* en; const char* ru; };
inline constexpr FluidAreaDef kFluidAreas[] = {
    {0,  "Face",            "Лицо"},
    {9,  "Hair",            "Волосы"},
    {6,  "Neck",            "Шея"},
    {1,  "Chest",           "Грудь"},
    {2,  "Belly",           "Живот"},
    {5,  "Lower belly",     "Низ живота"},
    {3,  "Back",            "Спина"},
    {13, "Buttocks",        "Ягодицы"},
    {7,  "Left shoulder",   "Левое плечо"},
    {8,  "Right shoulder",  "Правое плечо"},
    {18, "Left arm",        "Левая рука"},
    {19, "Right arm",       "Правая рука"},
    {14, "Left thigh",      "Левое бедро"},
    {15, "Right thigh",     "Правое бедро"},
    {16, "Left calf",       "Левая голень"},
    {17, "Right calf",      "Правая голень"},
};
inline constexpr int kFluidAreaCount = static_cast<int>(sizeof(kFluidAreas) / sizeof(kFluidAreas[0]));
// Rows: person, amount, clear person, clear everyone, then the areas.
inline constexpr int kFluidFirstAreaRow = 4;
inline constexpr int kFluidRowCount     = kFluidFirstAreaRow + kFluidAreaCount;

enum class UiPanel : uint8_t {
    NONE = 0,
    HUD_ONLY,
    START_MENU,
    SCENE_MENU,
    ALIGN_MENU,
    SEARCH_MENU,
    FURNITURE_MENU,
    SETTINGS_MENU,
    KEYBINDS_MENU,
    APPEARANCE_MENU,
    BODY_MORPH_MENU,
    ACTORS_MENU,
    PHOTO_STUDIO_MENU,
    WARDROBE_MENU,
    FLUIDS_MENU,
    SEQUENCES_MENU,
};

enum class SceneCategory : uint8_t {
    ALL = 0,
    SEX,
    ORAL,
    FURNITURE,
    SOLO,
    FOREPLAY,
    IDLE,
    COUNT,
};

inline const char* categoryLabel(SceneCategory c) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (c) {
        case SceneCategory::ALL:       return tr(Str::CatAll);
        case SceneCategory::IDLE:      return tr(Str::CatIdle);
        case SceneCategory::FOREPLAY:  return tr(Str::CatForeplay);
        case SceneCategory::ORAL:      return tr(Str::CatOral);
        case SceneCategory::SEX:       return tr(Str::CatSex);
        case SceneCategory::FURNITURE: return tr(Str::CatFurniture);
        case SceneCategory::SOLO:      return tr(Str::CatSolo);
        default:                       return tr(Str::CatAll);
    }
}

// Position of a scene in its pack's linear "Next" sequence (SceneNode::seqPos). As a SEARCH_MENU filter ALL shows
// everything; as a per-scene value (SceneEntryView::stage) ALL means "not part of an ordered sequence".
enum class SceneStage : uint8_t {
    ALL = 0,
    LAST,
    FIRST,
    MIDDLE,
    COUNT,
};

inline const char* stageLabel(SceneStage s) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (s) {
        case SceneStage::FIRST:  return tr(Str::SearchStageFirst);
        case SceneStage::MIDDLE: return tr(Str::SearchStageMiddle);
        case SceneStage::LAST:   return tr(Str::SearchStageLast);
        default:                 return tr(Str::SearchStageAll);
    }
}

enum class SettingsTab : uint8_t {
    GENERAL = 0,
    UNDRESSING,
    ORGASM,
    AUTOMODE,
    AUDIO_FACIAL,
    CAMERA_HUD,
    GAMEPAD,
    COUNT,
};

inline const char* settingsTabLabel(SettingsTab t) {
    using ostim::i18n::Str;
    using ostim::i18n::tr;
    switch (t) {
        case SettingsTab::GENERAL:      return tr(Str::TabGeneral);
        case SettingsTab::UNDRESSING:   return tr(Str::TabUndressing);
        case SettingsTab::ORGASM:       return tr(Str::TabOrgasm);
        case SettingsTab::AUTOMODE:     return tr(Str::TabAutoMode);
        case SettingsTab::AUDIO_FACIAL: return tr(Str::TabAudioFacial);
        case SettingsTab::CAMERA_HUD:   return tr(Str::TabCameraHud);
        case SettingsTab::GAMEPAD:      return tr(Str::TabGamepad);
        default:                        return tr(Str::TabGeneral);
    }
}

// ============================================================================
//  Decoupled View State (Written by scriptMain, Read by uiScriptMain)
// ============================================================================
struct ActorHudView {
    int              slotIndex   = 0;
    std::string      label;                  // e.g. "Актёр 0 (М)" / "Игрок"
    bool             isPlayer    = false;
    bool             isFemale    = false;
    float            excitement  = 0.0f;     // 0.0 .. 100.0
    bool             isClimaxing = false;
    bool             isAfterglow = false;
    bool             isUndressed         = false;
    float            voiceVolumeOverride = -1.0f;  // <0 = Default (global gender volume), 0..1 = manual per-actor override
    int8_t           erectionOverride    = 0;      // 0=Auto (PPA), 1=Force Erect, 2=Force Flaccid
    uint16_t         wornSlotMask     = 0;
    uint16_t         strippedSlotMask = 0;
    FemaleAppearance femaleApp{};
    MaleAppearance   maleApp{};
    float            bodyMorphs[kBodyMorphChannelCount] = {};
};

struct NavItemView {
    std::string destinationId;          // Target OStim scene ID
    std::string label;                  // Translated description
    std::string iconPath;               // e.g. "OStim/symbols/gender_mf"
    bool        isTransition = false;
};

struct SceneEntryView {
    std::string   sceneId;
    std::string   name;                 // Translated display name
    std::string   modpack;              // Pack display name (e.g. "OStim", "OARE")
    int           packIndex    = 0;     // Index in UiViewState::availablePacks (1..N; 0 = unknown)
    std::string   iconPath;
    int           actorCount   = 2;
    std::string   furnitureType;        // Empty if ground scene
    uint32_t      categoryMask = 0;     // Bitmask of (1u << static_cast<uint8_t>(SceneCategory))
    std::string   searchKey;            // scene_search::buildKey(name, file id, pack): lowercase words
    SceneStage    stage        = SceneStage::ALL;  // FIRST/MIDDLE/LAST in an ordered sequence, ALL = unordered
    int           seqPos       = 0;     // 1-based position in the sequence (0 = none)
    int           seqLen       = 0;     // scenes in the sequence
    int           seqHeadIdx   = -1;    // index in UiViewState::allScenes of the sequence's first scene
    int           seqNextIdx   = -1;    // index in UiViewState::allScenes of the next scene (-1 = last)
};

struct PackOptionView {
    std::string   name;                 // Empty for "Все", else exact modpack name
    std::string   label;                // Display label ("Все", "OStim", "OARE", ...)
    int           sceneCount   = 0;
};

struct FurnitureSpotView {
    int         spotIndex = 0;
    std::string type;                   // e.g. "bed", "chair", "bench", "wall"
    std::string label;                  // e.g. "Кровать", "Диван", "Стул"
    float       distanceMeters = 0.0f;
};

// SEQUENCES_MENU rows before the list of sequences
inline constexpr int kSeqFirstRow     = 8;
inline constexpr int kSeqEditFirstRow = 4;
inline constexpr int kSeqEditNone     = -2;
inline constexpr int kSeqEditDraft    = -1;

struct SequenceStepView {
    std::string sceneName;
    float       durationSec = 0.0f;
    int         speed       = -1;
    bool        untilClimax = false;
    bool        hasClimaxEv = false;
    int         eventCount  = 0;
    bool        playable    = false;
};

struct SequenceEntryView {
    std::string                   name;
    std::string                   pack;
    std::string                   furniture;
    int                           actorCount = 0;
    int                           steps      = 0;
    int                           playable   = 0;
    int                           totalSec   = 0;
    int                           eventCount = 0;
    bool                          loop       = false;
    bool                          editable   = false;
    std::vector<SequenceStepView> stepViews;
};

struct AlignSlotView {
    std::string label;                  // e.g. "Актёр 0 (Игрок)"
    float       offsetX   = 0.0f;       // meters
    float       offsetY   = 0.0f;       // meters
    float       offsetZ   = 0.0f;       // meters
    float       rotation  = 0.0f;       // degrees (-180..180)
    float       tiltFwd   = 0.0f;       // degrees (-90..90)
    float       tiltSide  = 0.0f;       // degrees (-90..90)
    float       scale     = 1.0f;       // 0.70..1.30
    int         sosBend   = 0;          // -10 (flaccid) .. +9
};

struct KeyHintLabels {
    std::string menuStart  = ";";
    std::string endScene   = "End";
    std::string freeCam    = "'";
    std::string speedDown  = ",";
    std::string speedUp    = ".";
    std::string alignMenu  = "/";
    std::string searchMenu = "K";
    std::string autoMode   = "L";
    std::string pullout      = "P";
    std::string toggleHud    = "-";
    std::string cinematicCam = "C";
    std::string hideAllUi    = "H";
    std::string photoMode    = "J";
    std::string autoLight    = "U";

    static KeyHintLabels fromConfig(const OStimConfig& cfg) {
        KeyHintLabels k;
        k.menuStart    = OStimConfig::vkToShortLabel(cfg.keyMenuStart);
        k.endScene     = OStimConfig::vkToShortLabel(cfg.keyEndScene);
        k.freeCam      = OStimConfig::vkToShortLabel(cfg.keyFreeCam);
        k.speedDown    = OStimConfig::vkToShortLabel(cfg.keySpeedDown);
        k.speedUp      = OStimConfig::vkToShortLabel(cfg.keySpeedUp);
        k.alignMenu    = OStimConfig::vkToShortLabel(cfg.keyAlignMenu);
        k.searchMenu   = OStimConfig::vkToShortLabel(cfg.keySearchMenu);
        k.autoMode     = OStimConfig::vkToShortLabel(cfg.keyAutoMode);
        k.pullout      = OStimConfig::vkToShortLabel(cfg.keyPullout);
        k.toggleHud    = OStimConfig::vkToShortLabel(cfg.keyToggleHud);
        k.cinematicCam = OStimConfig::vkToShortLabel(cfg.keyCinematicCam);
        k.hideAllUi    = OStimConfig::vkToShortLabel(cfg.keyHideAllUi);
        k.photoMode    = OStimConfig::vkToShortLabel(cfg.keyPhotoMode);
        k.autoLight    = OStimConfig::vkToShortLabel(cfg.keyAutoLight);
        return k;
    }
};

struct UiViewState {
    // Asset root for IconCache
    std::string dataDir;

    // Engine health
    bool        engineReady      = false;
    bool        poseHookActive   = false;
    int         loadedSceneCount = 0;

    // Active scene state
    bool        sceneActive      = false;
    std::string sceneId;
    std::string sceneTitle;             // Translated scene title
    std::string furnitureLabel;         // Empty if on ground
    int         actorCount       = 0;
    int         speedIndex       = 0;   // 0-based (displays as S1..SN)
    int         speedCount       = 1;
    int         rolePermIndex    = 0;
    int         rolePermTotal    = 1;
    float       speedMultiplier  = 1.0f;
    bool        autoModeActive   = false;
    bool        freeCamActive    = false;
    int         cinematicCamMode = 0;   // 0=Off, 1=Director, 2=FirstPersonPOV
    int         cinematicPovIdx  = 0;
    std::string cinematicShotTag;
    bool        edgingActive     = false;
    bool        actorsUndressed        = false;
    bool        actorsPartialUndressed = false;
    bool        hudVisible             = true;

    // Block 2: PhotoMode (Freeze-Frame / Roll / DoF / Facial) & Studio Lighting live state
    bool        photoFrozen          = false;
    float       cameraRollDeg        = 0.0f;
    bool        dofEnabled           = false;
    bool        dofAutoFocus         = true;
    float       dofFocusDist         = 1.6f;
    float       dofManualDist        = 1.6f;
    float       dofStrength          = 0.65f;
    bool        dofDirectorEnabled   = false;
    int         actorFacialPreset[8] = {};
    int         autoLightMode        = 1;     // 0=Off, 1=Auto, 2=AlwaysOn
    int         autoLightPreset      = 0;     // 0..4
    float       autoLightIntensity   = 1.35f;
    float       autoLightRange       = 4.5f;
    float       autoLightRimStrength = 0.75f;
    bool        autoLightCrotchFill  = true;
    float       autoLightDarkness    = 0.0f;
    bool        autoLightInterior    = false;
    int         autoLightHour        = 12;
    int         activeLightCount     = 0;
    struct CustomLightView {
        bool  enabled   = false;
        int   preset    = 0;
        float intensity = 1.60f;
        float range     = 5.0f;
    };
    CustomLightView customLights[3]{};

    // Nearest adult NPC info (for START_MENU)
    bool        hasNearestNpc       = false;
    float       nearestNpcDist      = 0.0f;
    bool        nearestNpcFemale    = false;
    std::string nearestNpcName;
    int         nearbyAdultNpcCount = 0;

    // Actors (excitement bars & alignment)
    std::vector<ActorHudView>      actors;
    std::vector<AlignSlotView>     alignSlots;
    float                          sceneShiftX   = 0.0f;  // whole-scene shift (Left/Right, meters)
    float                          sceneShiftY   = 0.0f;  // whole-scene shift (Forward/Back, meters)
    float                          sceneShiftZ   = 0.0f;  // whole-scene shift (Up/Down, meters)
    float                          sceneShiftRot = 0.0f;  // whole-scene yaw offset (degrees)

    // Outbound navigation items for current scene
    std::vector<NavItemView>       navItems;

    // Sequence packs & Queue Builder (SEQUENCES_MENU / SEARCH_MENU)
    std::shared_ptr<const std::vector<SequenceEntryView>> sequences;
    SequenceEntryView              seqDraft{};
    int                            seqPlayingIdx      = -1;  // -1 = nothing is playing
    int                            seqStep            = 0;   // 1-based
    int                            seqStepCount       = 0;
    bool                           seqPaused          = false;
    bool                           seqLoop            = false;
    float                          seqStepElapsedSec  = 0.0f;
    float                          seqStepDurationSec = 0.0f;
    bool                           seqStepUntilClimax = false;
    bool                           seqRecording       = false;
    bool                           seqRecArmed        = false;
    int                            seqRecSteps        = 0;
    int                            seqRecEvents       = 0;
    int                            seqRecSec          = 0;
    float                          seqDurationScale   = 1.0f;

    // Live animation clip loop progress (HUD indicator for recording & playback)
    float                          clipElapsedRealSec  = 0.0f;
    float                          clipDurationRealSec = 0.0f;
    float                          clipProgress        = 0.0f;
    int                            clipLoopCount       = 0;

    // Discovered voice packs for Settings UI ("default", custom folders, optional "random")
    std::vector<std::string>       voicePacksFemale;
    std::vector<std::string>       voicePacksMale;

    // Scene browser catalog & pack list (shared immutable pointers — zero per-frame deep copies/allocs!)
    std::shared_ptr<const std::vector<SceneEntryView>> allScenes;
    std::shared_ptr<const std::vector<PackOptionView>> availablePacks;

    // Scanned nearby furniture
    std::vector<FurnitureSpotView> nearbyFurniture;

    // Live editable settings mirror
    OStimConfig   settings;
    KeyHintLabels keyHints;

    // Gamepad live indicator & chord label
    bool        gamepadConnected   = false;
    std::string gamepadChordLabel  = "LB+RB";

    // Appearance / Anatomy state & presets
    bool                          rememberAppearance = false;
    FemaleAppearance              defaultFemale{};
    MaleAppearance                defaultMale{};
    float                         playerBodyMorphs[kBodyMorphChannelCount] = {};
    std::vector<AppearancePreset> appearancePresets;

    // Scene Characters & Saved 1:1 Characters state
    bool playerHiddenForScene = false;
    struct SavedCharSummary {
        std::string name;
        bool        isFemale    = true;
        bool        isVicePeds  = false;
        int         pieceCount  = 0;
        int         pubicStyle  = -1;
        int         areolaStyle = -1;
    };
    std::vector<SavedCharSummary> savedChars;

    struct CastPresetSummary {
        std::string name;
        int         actorCount = 0;
        std::string actorsDesc;  // e.g. "Jason (M), Niger (Ж)"
    };
    std::vector<CastPresetSummary> castPresets;

    struct UndressPresetView {
        std::string name;
        uint16_t    stripMask = 0;
        bool        builtin   = false;
    };
    std::vector<UndressPresetView> undressPresets;
    // Transient status banner (e.g. "Скелет сохранён в skeleton_dump.json")
    std::string statusBanner;
    ULONGLONG   statusBannerUntilMs = 0;
};

struct HeadMarkerView {
    bool        visible  = false;
    float       sx       = 0.5f;
    float       sy       = 0.5f;
    bool        isFemale = true;
    std::string label;
};

// ============================================================================
//  UI -> scriptMain Commands
// ============================================================================
enum class UiCommandType : uint8_t {
    NONE = 0,
    START_2P_SCENE,
    START_3P_SCENE,
    START_1P_SOLO,
    START_CAST_PRESET,          // intValue = castPresetIdx (starts scene directly from saved cast preset)
    END_SCENE,
    NAVIGATE_SCENE,         // strArg = destination sceneId
    JUMP_TO_SCENE,          // strArg = sceneId
    SPEED_DELTA,            // intArg = -1 or +1
    TOGGLE_UNDRESS,
    CLEAN_ACTORS,           // manual wash: cum stains, sweat, blush, belly inflation, dirt & blood
    SWAP_ROLES,
    TOGGLE_FREECAM,
    TOGGLE_CINEMATIC_CAM,
    TOGGLE_AUTOMODE,
    TRIGGER_PULLOUT,
    SCAN_FURNITURE,
    SELECT_FURNITURE,       // intArg = spotIndex (-1 = ground)
    ALIGN_ADJUST,           // intArg = actorSlot, subArg = axis(0=X,1=Y,2=Z,3=Rot,4=Scale,5=SoS,6=TiltFwd,7=TiltSide), floatArg = delta
    ALIGN_COPY_STAGES,      // intArg = actorSlot (-1 = all): copy this stage's alignment to the other stages
    ALIGN_RESET,            // intArg = actorSlot (-1 = all)
    ALIGN_SAVE,
    SCENE_SHIFT,            // subArg = axis(0=Left/Right,1=Fwd/Back,2=Up/Down,3=Rot), floatArg = delta
    SCENE_SHIFT_RESET,      // resets whole-scene anchor position/rotation back to start
    APPLY_SETTINGS,         // configPayload = updated OStimConfig
    SAVE_CONFIG,            // configPayload = updated OStimConfig
    DUMP_SKELETON,
    SET_ACTOR_APPEARANCE,       // intValue = slot (0..N-1) or -1 (def F) / -2 (def M); femApp, maleApp
    APPLY_APPEARANCE_TO_GENDER, // boolValue = isFemale; femApp, maleApp
    SET_REMEMBER_APPEARANCE,    // boolValue = remember
    APPLY_APPEARANCE_PRESET,    // intValue = presetIdx, intValue2 = targetSlot / -1 / -2
    SAVE_NEW_APPEARANCE_PRESET, // femApp, maleApp
    OVERWRITE_APPEARANCE_PRESET,// intValue = presetIdx; femApp, maleApp
    DELETE_APPEARANCE_PRESET,   // intValue = presetIdx
    SAVE_ACTOR_CHARACTER,       // intValue = actorSlot (or -1 for player outside scene)
    REPLACE_SCENE_ACTOR,        // intValue = actorSlot, intValue2 = savedCharIdx
    ADD_SAVED_ACTOR_TO_SCENE,   // intValue = savedCharIdx
    REMOVE_SCENE_ACTOR,         // intValue = actorSlot
    RESTORE_PLAYER_TO_SCENE,
    RENAME_SAVED_CHARACTER,     // intValue = savedCharIdx, strArg = new name
    DELETE_SAVED_CHARACTER,     // intValue = savedCharIdx
    TOGGLE_SAVED_CHAR_GENDER,   // intValue = savedCharIdx (persists VicePeds override or saved char gender)
    SET_ACTOR_BODY_MORPH,       // intValue = actorSlot, subArg = channelIdx (0..11 or -1 reset), floatArg = val
    SET_ACTOR_VOICE_VOLUME,     // intValue = actorSlot, floatArg = -1.0 (default/global) or 0.0..1.0 (manual override)
    SET_ACTOR_ERECTION,         // intValue = actorSlot, intValue2 = 0 (Auto), 1 (Force Erect), 2 (Force Flaccid)
    SAVE_CAST_PRESET,           // captures all current scene actors 1:1 into a cast preset
    APPLY_CAST_PRESET,          // intValue = castPresetIdx
    RENAME_CAST_PRESET,         // intValue = castPresetIdx, strArg = new name
    DELETE_CAST_PRESET,         // intValue = castPresetIdx
    // Block 2: PhotoMode & Studio Lighting commands
    TOGGLE_PHOTOMODE,           // instant Freeze-Frame PhotoMode toggle
    PHOTO_STEP_FRAME,           // floatArg = deltaSec (±0.05s) while frozen
    PHOTO_ADJUST_ROLL,          // floatArg = deltaDeg, boolValue = true resets roll to 0
    PHOTO_SET_DOF,              // subArg: 0=toggle, 1=autoFocus, 2=manualDist delta, 3=strength delta, 4=directorDof
    PHOTO_SET_FACIAL,           // intArg = actorSlot, subArg = deltaPreset (-1/+1) or -99 clear all
    PHOTO_RESET_ALL,            // reset roll + clear all manual facial overrides
    LIGHT_SET_AUTO,             // subArg: 0=mode delta, 1=preset delta, 2=intensity delta, 3=range delta, 4=rim delta, 5=toggle crotchFill
    LIGHT_CUSTOM_OP,            // intArg = slot (0..2), subArg: 0=toggle, 1=placeCam, 2=snapFace, 3=snapCenter, 4=preset delta, 5=intensity delta, 6=range delta, 7=resetAll
    // Per-slot undressing & saveable type-based presets
    SEQ_PLAY,                   // intArg = index into UiViewState::sequences
    SEQ_PAUSE,                  // pause / resume
    SEQ_SKIP,                   // intArg = +1 next step, -1 previous step
    SEQ_STOP,
    SEQ_LOOP,                   // toggle repeat for the running sequence
    SEQ_DURATION_SCALE,         // floatArg = delta (±0.25f) for live playback duration multiplier
    SEQ_RECORD,                 // start / stop and save
    SEQ_RELOAD,                 // read the files again
    SEQ_DELETE,                 // intArg = sequence index (deletes editable file)
    SEQ_EDIT_LOOP,              // intArg = sequence index (toggles & saves loop)
    SEQ_EDIT_SCALE_ALL,         // intArg = sequence index, floatArg = multiplier (0.9 / 1.1)
    SEQ_EDIT_STEP_DUR,          // intArg = sequence index (-1=draft), subArg = step index, floatArg = deltaSec
    SEQ_EDIT_STEP_CLIMAX,       // intArg = sequence index (-1=draft), subArg = step index (toggle until:climax)
    SEQ_EDIT_STEP_DEL,          // intArg = sequence index (-1=draft), subArg = step index (delete step)
    SEQ_QUEUE_ADD,              // intArg = target (-1=draft, >=0=seq idx), strArg = sceneId, intValue = 1 for whole chain
    SEQ_QUEUE_UNDO,             // intArg = target (-1=draft, >=0=seq idx) — remove last step
    SEQ_QUEUE_MOVE,             // intArg = target (-1=draft, >=0=seq idx), subArg = stepIdx, intValue = -1 up / +1 down
    SEQ_QUEUE_CLEAR,            // clear draft queue
    SEQ_QUEUE_SAVE,             // intValue = 1 save & play, 0 save only
    TOGGLE_CLOTH_SLOT,          // intArg = actorSlot, intValue = ClothSlot (0..9)
    APPLY_UNDRESS_PRESET,       // intArg = actorSlot, intValue = presetIdx
    SAVE_UNDRESS_PRESET,        // intArg = actorSlot
    DELETE_UNDRESS_PRESET,      // intValue = presetIdx
    FLUID_APPLY,                // intArg = actorSlot, intValue = CumZone, subArg = amount (0..2)
    FLUID_CLEAR,                // intArg = actorSlot (-1 = everyone + ground), intValue = CumZone (-1 = all)
};

struct UiCommand {
    UiCommandType    type       = UiCommandType::NONE;
    int              intArg     = 0;
    int              subArg     = 0;
    float            floatArg   = 0.0f;
    std::string      strArg;
    OStimConfig      configPayload;
    bool             boolValue  = false;
    int              intValue   = 0;
    int              intValue2  = 0;
    FemaleAppearance femApp{};
    MaleAppearance   maleApp{};
};

// ============================================================================
//  IconCache — Safe ViceHook Texture Loader with Core Priority & Graceful Fallback
//
//  ViceHook Texture API Note (verified against sdk/main.h & ViceHook overlay.cpp):
//    - ViceHook only exports `createTexture(utf8Path)` and `drawImage(...)`; there is
//      NO `destroyTexture` / unload API.
//    - Newer ViceHook deduplicates texture IDs by path and LRU-evicts decoded D2D bitmaps
//      at kDecodedMax = 64; older builds keep registered textures resident.
//    - To stay leak-free and safely under 64 textures across all ViceHook builds even with
//      10 animation packs (500+ distinct icons), we cap total registered textures at
//      kMaxTextures = 60 and reserve kCoreReserve = 12 slots strictly for core UI icons
//      ("logo" and "OStim/symbols/*"). Once the dynamic slot budget fills, non-core icons
//      return -1 immediately (zero disk stats, zero createTexture calls, zero log spam)
//      and menus draw crisp category/pack glyph badges instead.
// ============================================================================
class IconCache {
public:
    static constexpr size_t kMaxTextures   = 60;
    static constexpr size_t kCoreReserve   = 12;
    static constexpr size_t kMaxDynamic    = kMaxTextures - kCoreReserve;
    static constexpr size_t kMaxFailedKeys = 2048;

    void setDataDir(const std::string& dir) {
        if (dir == dataDir_) return;
        dataDir_ = dir;
        failed_.clear();
    }

    // Call once per renderFrame() to cap synchronous disk/PNG decodes per frame (zero UI stutter on scene switch).
    void beginFrame(size_t maxNewLoadsPerFrame = 2) {
        frameLoadsRemaining_ = maxNewLoadsPerFrame;
    }

    // Must ONLY be called from uiScriptMain fiber!
    // Returns valid texture id (>= 0) or -1 if unavailable / budget reached.
    int get(const std::string& iconRelPath) {
        if (iconRelPath.empty() || dataDir_.empty()) return -1;

        auto it = cache_.find(iconRelPath);
        if (it != cache_.end()) return it->second;

        if (failed_.count(iconRelPath) != 0) return -1;

        const bool core = isCoreIcon(iconRelPath);
        if (cache_.size() >= kMaxTextures) return -1;
        if (!core && dynamicLoadedCount_ >= kMaxDynamic) return -1;
        if (frameLoadsRemaining_ == 0) return -1;  // Defer disk/PNG decode to next frame so text renders on Frame 0
        --frameLoadsRemaining_;

        const std::string resolved = resolvePath(iconRelPath);
        if (resolved.empty()) {
            rememberFailed(iconRelPath);
            return -1;
        }

        const int tex = createTexture(resolved.c_str());
        if (tex < 0) {
            rememberFailed(iconRelPath);
            return -1;
        }

        cache_.emplace(iconRelPath, tex);
        if (!core) ++dynamicLoadedCount_;
        return tex;
    }

    int getLogo() {
        return get("logo");
    }

    size_t loadedCount() const { return cache_.size(); }

private:
    static bool isCoreIcon(const std::string& path) {
        if (path == "logo") return true;
        if (path.size() >= 14 && _strnicmp(path.c_str(), "OStim/symbols/", 14) == 0) return true;
        if (path.size() >= 14 && _strnicmp(path.c_str(), "OStim\\symbols\\", 14) == 0) return true;
        return false;
    }

    void rememberFailed(const std::string& key) {
        if (failed_.size() >= kMaxFailedKeys) {
            failed_.clear();
        }
        failed_.insert(key);
    }

    static bool fileExists(const std::string& p) {
        const DWORD a = GetFileAttributesA(p.c_str());
        return (a != INVALID_FILE_ATTRIBUTES) && ((a & FILE_ATTRIBUTE_DIRECTORY) == 0);
    }

    std::string resolvePath(const std::string& raw) const {
#ifdef OSTIM_PENGVIN
        const char sep = '/';
#else
        const char sep = '\\';
#endif
        std::string norm = raw;
        for (char& c : norm) {
            if (c == '/' || c == '\\') c = sep;
        }
        while (!norm.empty() && norm.front() == sep) norm.erase(norm.begin());

        const bool hasPng = (norm.size() >= 4 &&
                             _stricmp(norm.c_str() + norm.size() - 4, ".png") == 0);
        const std::string withExt = hasPng ? norm : (norm + ".png");

        // Check standard layout (<dataDir>/icons/<path>.png), then converted OStim tree
        // (<dataDir>/icons/icons/<path>.png), then direct (<dataDir>/<path>.png).
        const std::string c1 = dataDir_ + sep + "icons" + sep + withExt;
        if (fileExists(c1)) return c1;
        const std::string c2 = dataDir_ + sep + "icons" + sep + "icons" + sep + withExt;
        if (fileExists(c2)) return c2;
        const std::string c3 = dataDir_ + sep + withExt;
        if (fileExists(c3)) return c3;

        return {};
    }

    std::string                          dataDir_;
    std::unordered_map<std::string, int> cache_;
    std::unordered_set<std::string>      failed_;
    size_t                               dynamicLoadedCount_  = 0;
    size_t                               frameLoadsRemaining_ = 2;
};

// ============================================================================
//  UiOverlay — Complete OStimGTA 2D UI State Machine & Renderer
// ============================================================================
class UiOverlay {
public:
    static constexpr int kMaxVisibleRows = 12;

    // ---- scriptMain-side API (thread-safe) ----
    void setViewState(UiViewState st) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        const bool wasActive = view_.sceneActive;
        const std::string prevSceneId = view_.sceneId;
        const size_t prevPresetCount     = view_.appearancePresets.size();
        const size_t prevSavedCount      = view_.savedChars.size();
        const size_t prevCastPresetCount = view_.castPresets.size();
        view_ = std::move(st);
        // Auto-transition panels cleanly when a scene starts or ends
        if (!wasActive && view_.sceneActive) {
            if (!view_.autoModeActive) {
                // Auto-Mode is OFF: open/keep SCENE_MENU immediately so user can pick transitions right away
                // (setPanelLocked calls leaveSearchPanelLocked to preserve SEARCH_MENU pack/query/scroll state).
                setPanelLocked(UiPanel::SCENE_MENU);
            } else {
                // Auto-Mode is ON: close menu so user watches unobstructed
                if (panel_ == UiPanel::START_MENU || panel_ == UiPanel::FURNITURE_MENU ||
                    panel_ == UiPanel::SEARCH_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                    panel_ == UiPanel::BODY_MORPH_MENU || panel_ == UiPanel::ACTORS_MENU ||
                    panel_ == UiPanel::SEQUENCES_MENU) {
                    leaveSearchPanelLocked();
                    setRenamingSavedLocked(false);
                    panel_ = view_.hudVisible ? UiPanel::HUD_ONLY : UiPanel::NONE;
                } else if (panel_ == UiPanel::NONE) {
                    panel_ = view_.hudVisible ? UiPanel::HUD_ONLY : UiPanel::NONE;
                }
            }
        } else if (wasActive && !view_.sceneActive) {
            if (panel_ == UiPanel::SCENE_MENU || panel_ == UiPanel::ALIGN_MENU ||
                panel_ == UiPanel::SEARCH_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                panel_ == UiPanel::BODY_MORPH_MENU || panel_ == UiPanel::ACTORS_MENU ||
                panel_ == UiPanel::PHOTO_STUDIO_MENU || panel_ == UiPanel::WARDROBE_MENU ||
                panel_ == UiPanel::FLUIDS_MENU || panel_ == UiPanel::HUD_ONLY) {
                leaveSearchPanelLocked();
                setRenamingSavedLocked(false);
                panel_ = UiPanel::NONE;
            }
        } else if (wasActive && view_.sceneActive && panel_ == UiPanel::SCENE_MENU &&
                   prevSceneId != view_.sceneId) {
            // If user navigated via a "Back" transition, keep cursor on "Back" in the new scene;
            // otherwise reset cursor/scroll cleanly to top.
            cursor_ = 0;
            scroll_ = 0;
            if (preferBackNavOnNextScene_) {
                int matchIdx = -1;
                for (int i = 0; i < static_cast<int>(view_.navItems.size()); ++i) {
                    const auto& nav = view_.navItems[static_cast<size_t>(i)];
                    if (isBackNavItem(nav)) {
                        if (!lastBackNavIcon_.empty() && nav.iconPath == lastBackNavIcon_) {
                            matchIdx = i;
                            break;
                        }
                        if (matchIdx < 0) matchIdx = i;
                    }
                }
                if (matchIdx >= 0) {
                    const int navCount = static_cast<int>(view_.navItems.size());
                    const int total = (sceneMenuCompact_ && navCount > 0) ? navCount : (navCount + kSceneQuickActionCount);
                    cursor_ = matchIdx;
                    clampScroll(cursor_, scroll_, total);
                }
                preferBackNavOnNextScene_ = false;
                lastBackNavIcon_.clear();
            }
        }
        const int nPacks = view_.availablePacks ? static_cast<int>(view_.availablePacks->size()) : 0;
        if (searchPackIdx_ < 0 || (nPacks > 0 && searchPackIdx_ >= nPacks)) {
            searchPackIdx_ = 0;
        }
        const int nPresets = static_cast<int>(view_.appearancePresets.size());
        if (appSelectNewestPreset_ && view_.appearancePresets.size() > prevPresetCount) {
            selectedPresetIdx_ = nPresets - 1;
            appSelectNewestPreset_ = false;
        }
        if (nPresets <= 0) {
            selectedPresetIdx_ = 0;
        } else {
            selectedPresetIdx_ = std::clamp(selectedPresetIdx_, 0, nPresets - 1);
        }
        const int appTargetCount = (view_.sceneActive && !view_.actors.empty())
                                       ? static_cast<int>(view_.actors.size())
                                       : 2;
        appTargetIdx_ = std::clamp(appTargetIdx_, 0, std::max(0, appTargetCount - 1));

        const int nSaved = static_cast<int>(view_.savedChars.size());
        if (actorsSelectNewestSaved_ && view_.savedChars.size() > prevSavedCount) {
            selectedSavedIdx_ = nSaved - 1;
            actorsSelectNewestSaved_ = false;
        }
        if (nSaved <= 0) {
            selectedSavedIdx_ = 0;
            if (!renamingCastPreset_) setRenamingSavedLocked(false);
        } else {
            selectedSavedIdx_ = std::clamp(selectedSavedIdx_, 0, nSaved - 1);
        }
        const int nCastPresets = static_cast<int>(view_.castPresets.size());
        if (actorsSelectNewestCastPreset_ && view_.castPresets.size() > prevCastPresetCount) {
            selectedCastPresetIdx_ = nCastPresets - 1;
            actorsSelectNewestCastPreset_ = false;
        }
        if (nCastPresets <= 0) {
            selectedCastPresetIdx_ = 0;
            if (renamingCastPreset_) setRenamingSavedLocked(false);
        } else {
            selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, nCastPresets - 1);
        }
        const int actorCnt = static_cast<int>(view_.actors.size());
        if (actorCnt <= 0) {
            actorsMenuTargetIdx_ = 0;
            alignActorIdx_       = 0;
        } else {
            actorsMenuTargetIdx_ = std::clamp(actorsMenuTargetIdx_, 0, actorCnt - 1);
            // alignActorIdx_: 0 = All Actors (Whole Scene), 1..actorCnt = individual actor slot 0..actorCnt-1
            alignActorIdx_       = std::clamp(alignActorIdx_, 0, actorCnt);
        }
        updateHighlightedActorLocked();
    }

    void setHeadMarker(const HeadMarkerView& hm) {
        std::lock_guard<std::mutex> lk(headMarkerMtx_);
        headMarker_ = hm;
    }

    int getHighlightedActorIndex() const {
        return highlightedActorIdx_.load(std::memory_order_relaxed);
    }

    void drainCommands(std::vector<UiCommand>& out) {
        std::lock_guard<std::mutex> lk(cmdMtx_);
        while (!cmdQueue_.empty()) {
            out.push_back(std::move(cmdQueue_.front()));
            cmdQueue_.pop_front();
        }
    }

    void pushCommand(UiCommand cmd) {
        std::lock_guard<std::mutex> lk(cmdMtx_);
        if (cmdQueue_.size() < 64) {
            cmdQueue_.push_back(std::move(cmd));
        }
    }

    // ---- Panel Control (callable from keyboardHandler or scriptMain) ----
    UiPanel currentPanel() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return panel_;
    }

    bool isMenuOpen() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return !allUiHidden_ && panel_ != UiPanel::NONE && panel_ != UiPanel::HUD_ONLY;
    }

    bool isAllUiHidden() const {
        return allUiHiddenAtomic_.load(std::memory_order_relaxed);
    }

    bool isBlindSceneNavActive() const {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return allUiHidden_ && view_.sceneActive;
    }

    bool toggleAllUiHidden() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        allUiHidden_ = !allUiHidden_;
        allUiHiddenAtomic_.store(allUiHidden_, std::memory_order_relaxed);
        return allUiHidden_;
    }

    void setAllUiHidden(bool hidden) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        allUiHidden_ = hidden;
        allUiHiddenAtomic_.store(hidden, std::memory_order_relaxed);
    }

    bool wantsKeyboardBlock() const {
        return isMenuOpen();
    }

    // Lock-free queries for onKey / kb_filter
    bool isSearchTyping() const {
        return searchTypingAtomic_.load(std::memory_order_relaxed);
    }

    bool isRenamingSaved() const {
        return renamingSavedAtomic_.load(std::memory_order_relaxed);
    }

    bool isTextInputActive() const {
        return isSearchTyping() || isRenamingSaved();
    }

    void openPanel(UiPanel p) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        searchQueueTarget_ = kSeqEditNone;
        setPanelLocked(p);
    }

    void togglePhotoStudio(int tab = -1) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ == UiPanel::PHOTO_STUDIO_MENU && (tab < 0 || photoStudioTab_ == tab)) {
            panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
            updateHighlightedActorLocked();
        } else {
            if (tab >= 0 && tab <= 1) {
                photoStudioTab_ = tab;
            }
            setPanelLocked(UiPanel::PHOTO_STUDIO_MENU);
        }
    }

    void closeMenu() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        rebindCapture_     = -1;
        searchQueueTarget_ = kSeqEditNone;
        leaveSearchPanelLocked();
        setRenamingSavedLocked(false);
        panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
        updateHighlightedActorLocked();
    }

    void closeMenuOnSceneEnd() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        view_.sceneActive = false;
        allUiHidden_ = false;
        allUiHiddenAtomic_.store(false, std::memory_order_relaxed);
        rebindCapture_     = -1;
        searchQueueTarget_ = kSeqEditNone;
        leaveSearchPanelLocked();
        setRenamingSavedLocked(false);
        panel_ = UiPanel::NONE;
        updateHighlightedActorLocked();
    }

    void toggleMainMenu() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        searchQueueTarget_ = kSeqEditNone;
        if (panel_ != UiPanel::NONE && panel_ != UiPanel::HUD_ONLY) {
            leaveSearchPanelLocked();
            setRenamingSavedLocked(false);
            panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
            updateHighlightedActorLocked();
        } else {
            setPanelLocked(view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::START_MENU);
        }
    }

    void toggleHud() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        view_.hudVisible = !view_.hudVisible;
        if (panel_ == UiPanel::HUD_ONLY && !view_.hudVisible) {
            panel_ = UiPanel::NONE;
        } else if (panel_ == UiPanel::NONE && view_.sceneActive && view_.hudVisible) {
            panel_ = UiPanel::HUD_ONLY;
        }
    }

    // Blind scene-transition navigation while Master Hide-All-UI is active during a scene.
    // Walks strictly over view_.navItems (Up/Down/Enter/Space/Gamepad) so the user can switch
    // scenes blindly without ever hitting quick-actions (Settings / End Scene) by mistake.
    bool handleBlindSceneKey(DWORD vk, bool isUp) {
        if (isUp) return false;
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (!allUiHidden_ || !view_.sceneActive) return false;

        const bool isNavUp   = (vk == VK_UP     || vk == VK_GAMEPAD_DPAD_UP);
        const bool isNavDown = (vk == VK_DOWN   || vk == VK_GAMEPAD_DPAD_DOWN);
        const bool isSelect  = (vk == VK_RETURN || vk == VK_SPACE || vk == VK_GAMEPAD_A);
        if (!isNavUp && !isNavDown && !isSelect) return false;

        const int navCount = static_cast<int>(view_.navItems.size());
        if (navCount <= 0) return true;

        if (cursor_ < 0 || cursor_ >= navCount) {
            cursor_ = 0;
            scroll_ = 0;
        }
        stepCursor(cursor_, scroll_, navCount, isNavUp, isNavDown);
        if (isSelect && cursor_ >= 0 && cursor_ < navCount) {
            const NavItemView& nav = view_.navItems[static_cast<size_t>(cursor_)];
            if (isBackNavItem(nav)) {
                preferBackNavOnNextScene_ = true;
                lastBackNavIcon_          = nav.iconPath;
            } else {
                preferBackNavOnNextScene_ = false;
                lastBackNavIcon_.clear();
            }
            UiCommand cmd;
            cmd.type   = UiCommandType::NAVIGATE_SCENE;
            cmd.strArg = nav.destinationId;
            pushCommand(std::move(cmd));
        }
        return true;
    }

    // Handles navigation keys when a menu panel is open (Up/Down/Left/Right/Enter/Backspace/Esc).
    // Returns true if the key was consumed by the active menu.
    bool handleMenuKey(DWORD vk, bool isUp) {
        if (isUp) return false;

        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ == UiPanel::NONE || panel_ == UiPanel::HUD_ONLY) return false;

        // ---- Active text-typing mode inside SEARCH_MENU ----
        if (panel_ == UiPanel::SEARCH_MENU && searchTyping_) {
            handleSearchTypingKeyLocked(vk);
            return true;  // Always swallow all keys while typing
        }

        // ---- Active inline rename mode inside ACTORS_MENU ----
        if (panel_ == UiPanel::ACTORS_MENU && renamingSaved_) {
            handleActorsRenameKeyLocked(vk);
            return true;  // Always swallow all keys while renaming
        }

        const bool isNavUp    = (vk == VK_UP    || vk == VK_GAMEPAD_DPAD_UP);
        const bool isNavDown  = (vk == VK_DOWN  || vk == VK_GAMEPAD_DPAD_DOWN);
        const bool isNavLeft  = (vk == VK_LEFT  || vk == VK_GAMEPAD_DPAD_LEFT);
        const bool isNavRight = (vk == VK_RIGHT || vk == VK_GAMEPAD_DPAD_RIGHT);
        const bool isSelect   = (vk == VK_RETURN || vk == VK_SPACE || vk == VK_GAMEPAD_A);
        const bool isBack     = (vk == VK_ESCAPE || vk == VK_BACK || vk == VK_GAMEPAD_B);
        const bool shiftDown  = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;

        // SCENE_MENU compact mode toggle (Tab): keeps only the scene transitions list
        if (panel_ == UiPanel::SCENE_MENU && vk == VK_TAB) {
            sceneMenuCompact_ = !sceneMenuCompact_;
            const int navCount = static_cast<int>(view_.navItems.size());
            const int total = (sceneMenuCompact_ && navCount > 0) ? navCount : (navCount + kSceneQuickActionCount);
            clampScroll(cursor_, scroll_, total);
            return true;
        }

        // SEARCH_MENU-only controls: text search (/ / F / Tab), quick clear (Del),
        // fast pack switching (Q/E) & fast paging (PgUp/PgDn/Home/End)
        const bool isSearchPanel = (panel_ == UiPanel::SEARCH_MENU);
        if (isSearchPanel && (vk == VK_OEM_2 || vk == 'F' || vk == VK_TAB)) {
            setSearchTypingLocked(true);
            return true;
        }
        if (isSearchPanel && vk == VK_DELETE) {
            if (searchQueryLen_ > 0) {
                clearSearchQueryLocked();
            } else if (searchQueueTarget_ != kSeqEditNone) {
                UiCommand cmd{};
                cmd.type   = UiCommandType::SEQ_QUEUE_UNDO;
                cmd.intArg = searchQueueTarget_;
                pushCommand(std::move(cmd));
            }
            return true;
        }
        if (isSearchPanel && (vk == 'R' || vk == VK_GAMEPAD_Y)) {  // stage filter (Shift+R = back)
            cycleSearchStageLocked(shiftDown ? -1 : +1);
            return true;
        }
        if (isSearchPanel && (vk == 'X' || vk == VK_GAMEPAD_X)) {  // expand / fold a sequence
            toggleSearchExpandLocked();
            return true;
        }
        const bool isSearchQuickAdd  = isSearchPanel && (vk == VK_OEM_PLUS || vk == VK_ADD || vk == VK_INSERT);
        const bool isSearchQueueUndo = isSearchPanel && (searchQueueTarget_ != kSeqEditNone) && (vk == 'Z');
        const bool isSearchPreview   = isSearchPanel && (searchQueueTarget_ != kSeqEditNone) && (vk == 'P');

        const bool isSettingsPanel = (panel_ == UiPanel::SETTINGS_MENU);
        const bool isTabPrev       = isSettingsPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isTabNext       = isSettingsPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isAppearancePanel = (panel_ == UiPanel::APPEARANCE_MENU || panel_ == UiPanel::BODY_MORPH_MENU);
        const bool isAppPrev         = isAppearancePanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isAppNext         = isAppearancePanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isActorsPanel     = (panel_ == UiPanel::ACTORS_MENU);
        const bool isActorsPrev      = isActorsPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isActorsNext      = isActorsPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isPhotoPanel      = (panel_ == UiPanel::PHOTO_STUDIO_MENU);
        const bool isPhotoPrev       = isPhotoPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isPhotoNext       = isPhotoPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isWardrobePanel   = (panel_ == UiPanel::WARDROBE_MENU);
        const bool isWardrobePrev    = isWardrobePanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isWardrobeNext    = isWardrobePanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);
        const bool isWardrobeDel     = isWardrobePanel && (vk == VK_DELETE);
        const bool isFluidDel        = (panel_ == UiPanel::FLUIDS_MENU) && (vk == VK_DELETE);
        const bool isSeqDel          = (panel_ == UiPanel::SEQUENCES_MENU) && (vk == VK_DELETE);
        const bool isSeqMoveUp       = (panel_ == UiPanel::SEQUENCES_MENU) && (seqEditIdx_ != kSeqEditNone) &&
                                       (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isSeqMoveDown     = (panel_ == UiPanel::SEQUENCES_MENU) && (seqEditIdx_ != kSeqEditNone) &&
                                       (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);

        const bool isPackPrev    = isSearchPanel && (vk == 'Q' || vk == VK_GAMEPAD_LEFT_SHOULDER);
        const bool isPackNext    = isSearchPanel && (vk == 'E' || vk == VK_GAMEPAD_RIGHT_SHOULDER);
        const bool isPageUp      = isSearchPanel && (vk == VK_PRIOR || vk == VK_GAMEPAD_LEFT_TRIGGER);
        const bool isPageDown    = isSearchPanel && (vk == VK_NEXT  || vk == VK_GAMEPAD_RIGHT_TRIGGER);
        const bool isJumpHome    = isSearchPanel && (vk == VK_HOME);
        const bool isJumpEnd     = isSearchPanel && (vk == VK_END);

        if (!isNavUp && !isNavDown && !isNavLeft && !isNavRight && !isSelect && !isBack &&
            !isPackPrev && !isPackNext && !isPageUp && !isPageDown && !isJumpHome && !isJumpEnd &&
            !isSearchQuickAdd && !isSearchQueueUndo && !isSearchPreview &&
            !isTabPrev && !isTabNext && !isAppPrev && !isAppNext && !isActorsPrev && !isActorsNext &&
            !isPhotoPrev && !isPhotoNext &&
            !isWardrobePrev && !isWardrobeNext && !isWardrobeDel && !isFluidDel && !isSeqDel &&
            !isSeqMoveUp && !isSeqMoveDown) {
            return false;
        }

        if (isBack) {
            if (panel_ == UiPanel::BODY_MORPH_MENU) {
                setPanelLocked(UiPanel::APPEARANCE_MENU);
            } else if (panel_ == UiPanel::SEARCH_MENU && searchQueueTarget_ != kSeqEditNone) {
                const int retTarget = searchQueueTarget_;
                setPanelLocked(UiPanel::SEQUENCES_MENU);
                seqEditIdx_ = retTarget;
                cursor_     = 0;
                scroll_     = 0;
            } else if (panel_ == UiPanel::SEQUENCES_MENU && seqEditIdx_ != kSeqEditNone) {
                seqEditIdx_ = kSeqEditNone;
                cursor_     = seqSavedCursor_;
                scroll_     = seqSavedScroll_;
            } else if (panel_ == UiPanel::ALIGN_MENU || panel_ == UiPanel::SEARCH_MENU ||
                       panel_ == UiPanel::FURNITURE_MENU || panel_ == UiPanel::SETTINGS_MENU ||
                       panel_ == UiPanel::KEYBINDS_MENU || panel_ == UiPanel::APPEARANCE_MENU ||
                       panel_ == UiPanel::ACTORS_MENU || panel_ == UiPanel::PHOTO_STUDIO_MENU ||
                       panel_ == UiPanel::WARDROBE_MENU || panel_ == UiPanel::FLUIDS_MENU ||
                       panel_ == UiPanel::SEQUENCES_MENU) {
                setPanelLocked(view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::START_MENU);
            } else {
                panel_ = (view_.sceneActive && view_.hudVisible) ? UiPanel::HUD_ONLY : UiPanel::NONE;
                updateHighlightedActorLocked();
            }
            return true;
        }

        switch (panel_) {
            case UiPanel::START_MENU:
                handleStartMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect);
                break;
            case UiPanel::SCENE_MENU:
                handleSceneMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, shiftDown);
                break;
            case UiPanel::ALIGN_MENU:
                handleAlignMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, shiftDown);
                break;
            case UiPanel::SEARCH_MENU:
                handleSearchMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                            isPackPrev, isPackNext, isPageUp, isPageDown, isJumpHome, isJumpEnd,
                                            shiftDown, isSearchQuickAdd, isSearchQueueUndo, isSearchPreview);
                break;
            case UiPanel::FURNITURE_MENU:
                handleFurnitureMenuInputLocked(isNavUp, isNavDown, isSelect);
                break;
            case UiPanel::SETTINGS_MENU:
                handleSettingsMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                              isTabPrev, isTabNext, shiftDown);
                break;
            case UiPanel::KEYBINDS_MENU:
                handleKeybindsMenuInputLocked(isNavUp, isNavDown, isSelect, shiftDown);
                break;
            case UiPanel::APPEARANCE_MENU:
                handleAppearanceMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                                isAppPrev, isAppNext, shiftDown);
                break;
            case UiPanel::BODY_MORPH_MENU:
                handleBodyMorphMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                               isAppPrev, isAppNext, shiftDown);
                break;
            case UiPanel::ACTORS_MENU:
                handleActorsMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                            isActorsPrev, isActorsNext, shiftDown);
                break;
            case UiPanel::PHOTO_STUDIO_MENU:
                handlePhotoStudioMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                                 isPhotoPrev, isPhotoNext, shiftDown);
                break;
            case UiPanel::SEQUENCES_MENU:
                handleSequencesMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, isSeqDel,
                                               shiftDown, isSeqMoveUp, isSeqMoveDown);
                break;
            case UiPanel::WARDROBE_MENU:
                handleWardrobeMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect,
                                              isWardrobePrev, isWardrobeNext, isWardrobeDel);
                break;
            case UiPanel::FLUIDS_MENU:
                handleFluidsMenuInputLocked(isNavUp, isNavDown, isNavLeft, isNavRight, isSelect, isFluidDel, shiftDown);
                break;
            default:
                break;
        }
        return true;
    }

    // ---- Smooth Analog Gamepad Stick Control for Sliders & Alignment (VISF-style) ----
    // Called every tick from tickGamepad() while a menu is open.
    //   - ALIGN_MENU: Right Stick X/Y smoothly move X/Y, LT/RT move Z (or Rot while RB is held),
    //     and Left Stick X smoothly adjusts the currently highlighted axis row (2..6).
    //   - Slider/Value menus (BODY_MORPH_MENU, PHOTO_STUDIO_MENU, SETTINGS_MENU, APPEARANCE_MENU,
    //     ACTORS_MENU): Right Stick X drives proportional smooth stepping (2..26 steps/sec, zero
    //     initial repeat delay) while D-Pad Left/Right keeps crisp 1-step precision.
    bool handleGamepadAnalogMenu(float lx, float ly, float rx, float ry,
                                 float lt, float rt, bool lbHeld, bool rbHeld, float dtSec) {
        if (dtSec <= 0.0f || dtSec > 0.25f) dtSec = 0.016f;
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (panel_ == UiPanel::NONE) return false;
        if (rebindCapture_ >= 0) return false;

        auto curve = [](float v) -> float {
            const float a = std::fabs(v);
            if (a < 0.08f) return 0.0f;
            return (v >= 0.0f ? 1.0f : -1.0f) * a * a;
        };

        bool consumed = false;

        if (panel_ == UiPanel::ALIGN_MENU) {
            const int actorCount  = std::max(1, static_cast<int>(view_.alignSlots.size()));
            const int targetCount = actorCount + 1;
            alignActorIdx_ = std::clamp(alignActorIdx_, 0, targetCount - 1);
            alignStepIdx_  = std::clamp(alignStepIdx_, 0, kAlignStepCount - 1);
            const bool wholeScene = (alignActorIdx_ == 0);
            const int  slot       = alignActorIdx_ - 1;
            const float fineMul   = lbHeld ? 0.30f : 1.0f;
            // Base continuous speed scales with selected Align Step (10 steps/sec at full stick tilt)
            const float posRate   = kAlignPosSteps[alignStepIdx_] * 10.0f * fineMul;
            const float rotRate   = kAlignRotSteps[alignStepIdx_] * 10.0f * fineMul;
            const float sclRate   = kAlignSclSteps[alignStepIdx_] * 10.0f * fineMul;

            auto emitAxis = [&](int axis, float delta) {
                if (std::fabs(delta) < 1e-6f) return;
                UiCommand cmd{};
                cmd.type     = wholeScene ? UiCommandType::SCENE_SHIFT : UiCommandType::ALIGN_ADJUST;
                cmd.intArg   = wholeScene ? 0 : slot;
                cmd.subArg   = axis;
                cmd.floatArg = delta;
                pushCommand(std::move(cmd));
                consumed = true;
            };

            const float crx = curve(rx);
            const float cry = curve(ry);
            if (crx != 0.0f) emitAxis(0, crx * posRate * dtSec);  // X (Left/Right)
            if (cry != 0.0f) emitAxis(1, cry * posRate * dtSec);  // Y (Fwd/Back)

            const float trig = rt - lt;
            if (std::fabs(trig) > 0.06f) {
                if (rbHeld) emitAxis(3, trig * rotRate * dtSec);  // Rotation
                else        emitAxis(2, trig * posRate * dtSec);  // Z (Up/Down)
            }

            // Left Stick X smoothly adjusts highlighted axis row (2=X,3=Y,4=Z,5=Rot,6=Tilt Fwd,7=Tilt Side,8=Scale)
            if (cursor_ >= 2 && cursor_ <= (wholeScene ? 5 : 8) &&
                std::fabs(lx) > 0.15f && std::fabs(lx) > std::fabs(ly) * 1.15f) {
                const int axis = kAlignRowAxis[cursor_ - 2];
                const float rate = (axis == 3 || axis == 6 || axis == 7) ? rotRate : ((axis == 4) ? sclRate : posRate);
                emitAxis(axis, curve(lx) * rate * dtSec);
            }
            return consumed;
        }

        // Smooth proportional analog scrolling on slider/value menus via Right Stick X
        const bool isSliderPanel =
            (panel_ == UiPanel::BODY_MORPH_MENU   ||
             panel_ == UiPanel::PHOTO_STUDIO_MENU ||
             panel_ == UiPanel::SETTINGS_MENU     ||
             panel_ == UiPanel::APPEARANCE_MENU   ||
             panel_ == UiPanel::ACTORS_MENU);
        static float s_sliderAccum = 0.0f;
        if (!isSliderPanel) {
            s_sliderAccum = 0.0f;
            return false;
        }

        if (std::fabs(rx) > 0.14f && std::fabs(rx) >= std::fabs(ry) * 0.7f) {
            const float speedMul = lbHeld ? 0.35f : (rbHeld ? 1.8f : 1.0f);
            const float sign     = (rx >= 0.0f) ? 1.0f : -1.0f;
            const float mag      = std::pow(std::fabs(rx), 1.6f);
            // Smooth continuous rate: ~1.5 steps/sec at light tilt up to ~24 steps/sec at full tilt
            const float stepsPerSec = (1.5f + mag * 22.5f) * speedMul;
            if ((s_sliderAccum > 0.0f && sign < 0.0f) || (s_sliderAccum < 0.0f && sign > 0.0f)) {
                s_sliderAccum = 0.0f;
            }
            s_sliderAccum += sign * stepsPerSec * dtSec;

            int steps = static_cast<int>(s_sliderAccum);
            if (steps != 0) {
                s_sliderAccum -= static_cast<float>(steps);
                const bool goRight = (steps > 0);
                const int  n       = std::min(std::abs(steps), 4);
                for (int i = 0; i < n; ++i) {
                    switch (panel_) {
                        case UiPanel::BODY_MORPH_MENU:
                            handleBodyMorphMenuInputLocked(false, false, !goRight, goRight, false, false, false, false);
                            break;
                        case UiPanel::PHOTO_STUDIO_MENU:
                            handlePhotoStudioMenuInputLocked(false, false, !goRight, goRight, false, false, false, false);
                            break;
                        case UiPanel::SETTINGS_MENU:
                            handleSettingsMenuInputLocked(false, false, !goRight, goRight, false, false, false, false);
                            break;
                        case UiPanel::APPEARANCE_MENU:
                            handleAppearanceMenuInputLocked(false, false, !goRight, goRight, false, false, false, false);
                            break;
                        case UiPanel::ACTORS_MENU:
                            handleActorsMenuInputLocked(false, false, !goRight, goRight, false, false, false, false);
                            break;
                        default:
                            break;
                    }
                }
                consumed = true;
            }
        } else {
            s_sliderAccum = 0.0f;
        }
        return consumed;
    }

    // ---- VISF-Style Quick-Alignment While OSD Menu Is Closed (Gamepad) ----
    // holdMode == false (Toggle LB+R3): LS X/Y -> X/Y, LT/RT -> Z, RS X -> Rot, RS Y -> Tilt Fwd (single actor),
    //   D-Pad L/R -> cycle target (All Actors / Actor N), D-Pad U/D -> cycle step, A -> Save, Y -> Reset.
    // holdMode == true (Hold LB): RS X/Y -> X/Y, LT/RT -> Z (RB+LT/RT -> Rot), D-Pad L/R -> cycle target.
    bool handleGamepadQuickAlign(float lx, float ly, float rx, float ry,
                                 float lt, float rt, bool rbHeld, bool holdMode,
                                 bool dpadLeft, bool dpadRight, bool dpadUp, bool dpadDown,
                                 bool btnA, bool btnY, float dtSec,
                                 std::string& outStatus) {
        if (dtSec <= 0.0f || dtSec > 0.25f) dtSec = 0.016f;
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (!view_.sceneActive) return false;

        const int actorCount  = std::max(1, static_cast<int>(view_.alignSlots.size()));
        const int targetCount = actorCount + 1;  // 0 = All Actors (Scene), 1..N = individual actor
        alignActorIdx_ = std::clamp(alignActorIdx_, 0, targetCount - 1);
        alignStepIdx_  = std::clamp(alignStepIdx_, 0, kAlignStepCount - 1);

        bool changed = false;
        if (dpadLeft || dpadRight) {
            alignActorIdx_ = (alignActorIdx_ + (dpadRight ? +1 : -1) + targetCount) % targetCount;
            changed = true;
        }
        if (!holdMode && (dpadUp || dpadDown)) {
            alignStepIdx_ = (alignStepIdx_ + (dpadUp ? +1 : -1) + kAlignStepCount) % kAlignStepCount;
            changed = true;
        }

        const bool wholeScene = (alignActorIdx_ == 0);
        const int  slot       = alignActorIdx_ - 1;
        const float posRate   = kAlignPosSteps[alignStepIdx_] * 10.0f;
        const float rotRate   = kAlignRotSteps[alignStepIdx_] * 10.0f;

        auto curve = [](float v) -> float {
            const float a = std::fabs(v);
            if (a < 0.08f) return 0.0f;
            return (v >= 0.0f ? 1.0f : -1.0f) * a * a;
        };
        auto emitAxis = [&](int axis, float delta) {
            if (std::fabs(delta) < 1e-6f) return;
            UiCommand cmd{};
            cmd.type     = wholeScene ? UiCommandType::SCENE_SHIFT : UiCommandType::ALIGN_ADJUST;
            cmd.intArg   = wholeScene ? 0 : slot;
            cmd.subArg   = axis;
            cmd.floatArg = delta;
            pushCommand(std::move(cmd));
            changed = true;
        };

        if (holdMode) {
            const float crx = curve(rx);
            const float cry = curve(ry);
            if (crx != 0.0f) emitAxis(0, crx * posRate * dtSec);
            if (cry != 0.0f) emitAxis(1, cry * posRate * dtSec);
            const float trig = rt - lt;
            if (std::fabs(trig) > 0.06f) {
                if (rbHeld) emitAxis(3, trig * rotRate * dtSec);
                else        emitAxis(2, trig * posRate * dtSec);
            }
        } else {
            const float clx = curve(lx);
            const float cly = curve(ly);
            const float crx = curve(rx);
            const float cry = curve(ry);
            if (clx != 0.0f) emitAxis(0, clx * posRate * dtSec);
            if (cly != 0.0f) emitAxis(1, cly * posRate * dtSec);
            const float trig = rt - lt;
            if (std::fabs(trig) > 0.06f) emitAxis(2, trig * posRate * dtSec);
            if (crx != 0.0f) emitAxis(3, crx * rotRate * dtSec);
            if (!wholeScene && cry != 0.0f) emitAxis(6, cry * rotRate * dtSec);  // Pitch / Tilt Fwd
            if (btnA) {
                pushCommand({UiCommandType::ALIGN_SAVE});
                changed = true;
            }
            if (btnY) {
                if (wholeScene) pushCommand({UiCommandType::SCENE_SHIFT_RESET});
                else            pushCommand({UiCommandType::ALIGN_RESET, slot});
                changed = true;
            }
        }

        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        std::string targetNm;
        if (wholeScene) {
            targetNm = ru ? "Вся сцена" : "All Actors";
        } else if (slot >= 0 && slot < static_cast<int>(view_.actors.size()) &&
                   !view_.actors[static_cast<size_t>(slot)].label.empty()) {
            targetNm = view_.actors[static_cast<size_t>(slot)].label;
        } else {
            targetNm = (ru ? "Актёр " : "Actor ") + std::to_string(slot + 1);
        }
        char buf[220];
        if (holdMode) {
            std::snprintf(buf, sizeof(buf),
                          ru ? "Выравнивание (LB): %s | RS: X/Y | LT/RT: Z | RB+LT/RT: Поворот | D-L/R: Цель"
                             : "Quick Align (LB): %s | RS: X/Y | LT/RT: Z | RB+LT/RT: Rot | D-L/R: Target",
                          targetNm.c_str());
        } else {
            std::snprintf(buf, sizeof(buf),
                          ru ? "Выравнивание: %s | LS: X/Y | LT/RT: Z | RS: Поворот | D-L/R: Цель | A: Сохр | LB+R3/B: Выход"
                             : "Quick Align: %s | LS: X/Y | LT/RT: Z | RS: Rot | D-L/R: Target | A: Save | LB+R3/B: Exit",
                          targetNm.c_str());
        }
        outStatus = buf;
        return changed;
    }

    // ---- Keybind capture bridge (called from the keyboard-handler thread) ----
    // While capturing, the next key press from onKey replaces the selected bind.
    int rebindCaptureIndex() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        return rebindCapture_;
    }
    void cancelRebindCapture() {
        std::lock_guard<std::mutex> lk(stateMtx_);
        rebindCapture_ = -1;
    }
    bool applyRebindCapture(DWORD vk) {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (rebindCapture_ < 0 || rebindCapture_ >= kKeybindCount) { rebindCapture_ = -1; return false; }
        // Guard against accidental menu-navigation / modifier / system key rebinds (e.g. VK_DOWN = 0x28!)
        switch (vk) {
            case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT:
            case VK_RETURN: case VK_BACK: case VK_TAB:
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
            case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
            case VK_MENU: case VK_LMENU: case VK_RMENU:
            case VK_LWIN: case VK_RWIN: case VK_SNAPSHOT: case VK_CAPITAL:
                return false;
            default:
                break;
        }
        view_.settings.*(keybindRows()[rebindCapture_].field) = vk;
        rebindCapture_ = -1;
        pushSaveConfigLocked();
        return true;
    }

    // ---- uiScriptMain-side Renderer (ZERO native calls!) ----
    // Returns true while any menu, active scene HUD, or status banner needs per-frame rendering;
    // returns false when completely idle so uiScriptMain can sleep cooperatively (WAIT(25)).
    bool renderFrame() {
        const ULONGLONG nowMs = GetTickCount64();

        UiViewState st;
        UiPanel     curPanel = UiPanel::NONE;
        int         cursor   = 0;
        int         scroll   = 0;
        int         alignActor = 0;
        int         alignStep  = 1;
        SceneCategory searchCat = SceneCategory::ALL;
        int         searchPack  = 0;
        SceneStage  searchStg   = SceneStage::ALL;
        int         searchExp   = -1;
        char        searchQ[kSearchQueryCap] = {};
        int         searchQLen  = 0;
        bool        searchType  = false;
        SettingsTab settingsTab = SettingsTab::GENERAL;
        int         rebindCap   = -1;
        int         appTarget   = 0;
        int         appPreset   = 0;
        int         actorsTarget = 0;
        int         savedIdx     = 0;
        int         castPresetIdx = 0;
        bool        renaming     = false;
        bool        renamingCast = false;
        bool        sceneCompact = false;
        int         photoTab     = 0;
        int         photoActor   = 0;
        int         customLight  = 0;
        int         wardrobeTab  = 0;
        int         wardrobeAct  = 0;
        int         fluidAct     = 0;
        int         fluidAmt     = 0;
        int         seqEdit      = kSeqEditNone;
        int         seqDelIdx    = -1;
        ULONGLONG   seqDelMs     = 0;
        int         searchQueueT = kSeqEditNone;
        char        renameBuf[kRenameBufCap] = {};

        {
            std::lock_guard<std::mutex> lk(stateMtx_);
            if (allUiHidden_) {
                return view_.sceneActive;  // Master Hide-All-UI active: render nothing
            }
            const bool hasBanner = (!view_.statusBanner.empty() && nowMs < view_.statusBannerUntilMs);
            if (panel_ == UiPanel::NONE && !hasBanner) {
                return view_.sceneActive;  // Zero allocations & zero copies while idle!
            }
            st            = view_;
            curPanel      = panel_;
            cursor        = cursor_;
            scroll        = scroll_;
            alignActor    = alignActorIdx_;
            alignStep     = alignStepIdx_;
            searchCat     = searchCategory_;
            searchPack    = searchPackIdx_;
            searchStg     = searchStage_;
            searchExp     = searchExpandedIdx_;
            std::memcpy(searchQ, searchQuery_, sizeof(searchQ));
            searchQLen    = searchQueryLen_;
            searchType    = searchTyping_;
            settingsTab   = settingsTab_;
            rebindCap     = rebindCapture_;
            appTarget     = appTargetIdx_;
            appPreset     = selectedPresetIdx_;
            actorsTarget  = actorsMenuTargetIdx_;
            savedIdx      = selectedSavedIdx_;
            castPresetIdx = selectedCastPresetIdx_;
            renaming      = renamingSaved_;
            renamingCast  = renamingCastPreset_;
            sceneCompact  = sceneMenuCompact_;
            photoTab      = photoStudioTab_;
            photoActor    = photoActorIdx_;
            customLight   = photoLightSlot_;
            wardrobeTab   = wardrobeTab_;
            wardrobeAct   = wardrobeActorIdx_;
            fluidAct      = fluidActorIdx_;
            fluidAmt      = fluidAmount_;
            seqEdit       = seqEditIdx_;
            seqDelIdx     = seqDelConfirmIdx_;
            seqDelMs      = seqDelConfirmMs_;
            searchQueueT  = searchQueueTarget_;
            std::memcpy(renameBuf, renameBuf_, sizeof(renameBuf));
        }

        HeadMarkerView hm{};
        if (st.sceneActive &&
            (curPanel == UiPanel::APPEARANCE_MENU ||
             curPanel == UiPanel::BODY_MORPH_MENU ||
             curPanel == UiPanel::ACTORS_MENU ||
             curPanel == UiPanel::ALIGN_MENU ||
             curPanel == UiPanel::WARDROBE_MENU ||
             curPanel == UiPanel::FLUIDS_MENU ||
             (curPanel == UiPanel::PHOTO_STUDIO_MENU && photoTab == 0))) {
            std::lock_guard<std::mutex> lk(headMarkerMtx_);
            hm = headMarker_;
        }

        if (!st.dataDir.empty()) {
            iconCache_.setDataDir(st.dataDir);
        }
        iconCache_.beginFrame(2);

        // 3D -> 2D head pointer over currently highlighted actor (drawn behind menu panels)
        if (hm.visible) {
            drawHeadMarker(hm);
        }

        // Always draw OStim Excitement HUD & hotkey strip while scene is active and HUD visible
        if (st.sceneActive && st.hudVisible && curPanel != UiPanel::NONE) {
            if (st.settings.showExcitementBars) {
                drawExcitementHud(st, nowMs, sceneCompact && curPanel == UiPanel::SCENE_MENU);
            }
            if (st.settings.showKeyHints) {
                drawHotkeyStrip(st);
            }
        }

        // Draw active interactive panel
        switch (curPanel) {
            case UiPanel::START_MENU:
                drawStartMenu(st, cursor, castPresetIdx);
                break;
            case UiPanel::SCENE_MENU:
                drawSceneMenu(st, cursor, scroll, sceneCompact);
                break;
            case UiPanel::ALIGN_MENU:
                drawAlignMenu(st, cursor, alignActor, alignStep);
                break;
            case UiPanel::SEARCH_MENU:
                drawSearchMenu(st, cursor, scroll, searchCat, searchPack, searchQ, searchQLen, searchType, nowMs,
                               searchStg, searchExp, searchQueueT);
                break;
            case UiPanel::FURNITURE_MENU:
                drawFurnitureMenu(st, cursor, scroll);
                break;
            case UiPanel::SETTINGS_MENU:
                drawSettingsMenu(st, cursor, scroll, settingsTab);
                break;
            case UiPanel::KEYBINDS_MENU:
                drawKeybindsMenu(st, cursor, scroll, rebindCap);
                break;
            case UiPanel::APPEARANCE_MENU:
                drawAppearanceMenu(st, cursor, scroll, appTarget, appPreset);
                break;
            case UiPanel::BODY_MORPH_MENU:
                drawBodyMorphMenu(st, cursor, scroll, appTarget);
                break;
            case UiPanel::ACTORS_MENU:
                drawActorsMenu(st, cursor, scroll, actorsTarget, savedIdx, castPresetIdx,
                               renaming, renamingCast, renameBuf, nowMs);
                break;
            case UiPanel::PHOTO_STUDIO_MENU:
                drawPhotoStudioMenu(st, cursor, scroll, photoTab, photoActor, customLight);
                break;
            case UiPanel::SEQUENCES_MENU:
                drawSequencesMenu(st, cursor, scroll, seqEdit, seqDelIdx, seqDelMs, nowMs);
                break;
            case UiPanel::WARDROBE_MENU:
                drawWardrobeMenu(st, cursor, scroll, wardrobeTab, wardrobeAct);
                break;
            case UiPanel::FLUIDS_MENU:
                drawFluidsMenu(st, cursor, scroll, fluidAct, fluidAmt);
                break;
            default:
                break;
        }

        // Transient status banner at top-center
        if (!st.statusBanner.empty() && nowMs < st.statusBannerUntilMs) {
            drawStatusBanner(st.statusBanner);
        }
        return true;
    }

private:
    static constexpr int   kAlignStepCount = 6;
    static constexpr float kAlignPosSteps[kAlignStepCount] = {0.005f, 0.01f, 0.05f, 0.10f, 0.25f, 0.50f};
    // ALIGN_MENU rows 2..8 (one actor) -> ALIGN_ADJUST axis: X, Y, Z, Rot, Tilt Fwd, Tilt Side, Scale
    static constexpr int   kAlignRowAxis[7] = {0, 1, 2, 3, 6, 7, 4};
    static constexpr float kAlignRotSteps[kAlignStepCount] = {1.0f,   5.0f,  15.0f, 30.0f, 45.0f, 90.0f};
    static constexpr float kAlignSclSteps[kAlignStepCount] = {0.005f, 0.01f, 0.02f, 0.05f, 0.05f, 0.10f};
    static constexpr int   kSceneQuickActionCount = 17;
    static constexpr int   kSearchQueryCap        = 64;
    static constexpr int   kSearchQueryMaxLen     = kSearchQueryCap - 1;
    static constexpr int   kRenameBufCap          = 48;
    static constexpr int   kRenameBufMaxLen       = kRenameBufCap - 1;

    // ---- Categorized OStim MCM-style Settings Descriptors (7 tabs) ----
    enum class SettingKind : uint8_t {
        Bool = 0,
        Language,     // Auto (GTA) + 12 languages, live-applied & saved immediately
        VsuMode,      // 0=Off, 1=Staged, 2=BottomOnly
        FloatPct,     // 0.0..1.5 stored as ratio, shown as %
        FloatMult,    // e.g. 1.0x
        FloatSec,     // e.g. 5.0s
        FloatMeters,  // e.g. 12m
        FloatSpeed,   // e.g. 3.0 m/s
        FloatDeg,     // e.g. 55°
        FloatRate,    // e.g. 0.35/s
        FloatRawPct,  // 0..100 stored as %, shown as %
        IntAutoCount, // 0 = Auto, 1..N = explicit integer count
        VoicePackFemale,
        VoicePackMale,
        GamepadMenuChord,
        GamepadEndScene,
        GamepadSpeedBind,
        GamepadActionBind,
        GamepadQuickAlign,
    };

    struct SettingItemDesc {
        i18n::Str            labelId;
        SettingKind          kind;
        bool  OStimConfig::* bField;
        float OStimConfig::* fField;
        float                minVal;
        float                maxVal;
        float                step;
        int   OStimConfig::* iField = nullptr;
    };

    static const SettingItemDesc* settingsTabItems(SettingsTab tab, int& outCount) {
        using i18n::Str;
        static const SettingItemDesc kGeneral[] = {
            {Str::SetLanguage,         SettingKind::Language,    nullptr,                               nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoSpeedControl, SettingKind::Bool,        &OStimConfig::autoSpeedControl,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetResetPosOnEnd,    SettingKind::Bool,        &OStimConfig::resetPositionOnEnd,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoScaleActors,  SettingKind::Bool,        &OStimConfig::autoScaleActors,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetContactIK,        SettingKind::Bool,        &OStimConfig::enableContactIK,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetHeadIK,           SettingKind::Bool,        &OStimConfig::enableHeadIK,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetLegIK,            SettingKind::Bool,        &OStimConfig::enableLegIK,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBodyPhysics,      SettingKind::Bool,        &OStimConfig::enableBodyPhysics,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBodyPhysStrength, SettingKind::FloatMult,   nullptr, &OStimConfig::bodyPhysicsStrength,     0.0f,  2.0f, 0.1f},
            {Str::SetPPA,              SettingKind::Bool,        &OStimConfig::enablePPA,               nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPPAStrength,      SettingKind::FloatMult,   nullptr, &OStimConfig::ppaStrength,             0.0f,  2.0f, 0.1f},
            {Str::SetBreathingSpasms,  SettingKind::Bool,        &OStimConfig::enableBreathingAndSpasms,nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetNpcSearchRadius,  SettingKind::FloatMeters, nullptr, &OStimConfig::npcSearchRadius,         4.0f, 40.0f, 2.0f},
            {Str::SetFurnSearchRadius, SettingKind::FloatMeters, nullptr, &OStimConfig::furnitureSearchRadius,   2.0f, 20.0f, 1.0f},
            {Str::SetAutoUseFurniture, SettingKind::Bool,        &OStimConfig::autoUseFurniture,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetSuppressWanted,   SettingKind::Bool,        &OStimConfig::suppressWantedInScene,   nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPenetrationAim,   SettingKind::Bool,        &OStimConfig::enablePenetrationAim,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetMaxPartnerScale,  SettingKind::FloatPct,    nullptr, &OStimConfig::maxPartnerScaleChange,   0.0f, 0.25f, 0.01f},
        };
        static const SettingItemDesc kUndressing[] = {
            {Str::SetAutoUndress,      SettingKind::Bool,        &OStimConfig::autoUndress,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetVsuMode,          SettingKind::VsuMode,     nullptr,                               nullptr, 0.0f, 2.0f, 1.0f, &OStimConfig::vsuMode},
            {Str::SetUndressAnim,      SettingKind::Bool,        &OStimConfig::enableUndressAnim,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetUndressAtStart,   SettingKind::Bool,        &OStimConfig::undressAtStart,          nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetPartialUndress,   SettingKind::Bool,        &OStimConfig::partialUndressing,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetApplyAnatomy,     SettingKind::Bool,        &OStimConfig::applyAnatomy,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetRedressOnEnd,     SettingKind::Bool,        &OStimConfig::redressOnEnd,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetNoDirt,           SettingKind::Bool,        &OStimConfig::noDirt,                  nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetSweat,            SettingKind::Bool,        &OStimConfig::enableSweat,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetSweatStrength,    SettingKind::FloatMult,   nullptr, &OStimConfig::sweatStrength,           0.0f,  2.0f, 0.1f},
            {Str::SetBlush,            SettingKind::Bool,        &OStimConfig::enableBlush,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetBlushStrength,    SettingKind::FloatMult,   nullptr, &OStimConfig::blushStrength,           0.0f,  2.0f, 0.1f},
        };
        static const SettingItemDesc kOrgasm[] = {
            {Str::SetMaleExcMult,      SettingKind::FloatMult,   nullptr, &OStimConfig::maleExcitementMult,      0.0f,  5.0f, 0.1f},
            {Str::SetFemaleExcMult,    SettingKind::FloatMult,   nullptr, &OStimConfig::femaleExcitementMult,    0.0f,  5.0f, 0.1f},
            {Str::SetExcDecayRate,     SettingKind::FloatRate,   nullptr, &OStimConfig::excitementDecayRate,     0.0f,  5.0f, 0.05f},
            {Str::SetPostOrgasmExc,    SettingKind::FloatRawPct, nullptr, &OStimConfig::postOrgasmExcitement,    0.0f, 80.0f, 5.0f},
            {Str::SetClimaxDuration,   SettingKind::FloatSec,    nullptr, &OStimConfig::climaxDurationSec,       1.0f, 20.0f, 0.5f},
            {Str::SetAutoClimaxAnims,  SettingKind::Bool,        &OStimConfig::useAutoClimaxAnims,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAfterglow,        SettingKind::Bool,        &OStimConfig::enableAfterglow,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetClimaxAhegao,     SettingKind::Bool,        &OStimConfig::enableClimaxAhegao,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetEdging,           SettingKind::Bool,        &OStimConfig::enableEdging,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetClimaxSlowMo,     SettingKind::Bool,        &OStimConfig::enableClimaxSlowMo,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumEffects,       SettingKind::Bool,        &OStimConfig::enableCumEffects,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumDecals,        SettingKind::Bool,        &OStimConfig::enableCumDecals,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCumStrength,      SettingKind::FloatMult,   nullptr, &OStimConfig::cumStrength,             0.0f,  2.0f, 0.1f},
            {Str::SetCumJetIntensity,  SettingKind::FloatMult,   nullptr, &OStimConfig::cumJetIntensity,         0.2f,  2.5f, 0.1f},
            {Str::SetCumSprayHeight,   SettingKind::FloatDeg,    nullptr, &OStimConfig::cumSprayHeightDeg,     -60.0f, 60.0f, 5.0f},
            {Str::SetCumSpraySide,     SettingKind::FloatDeg,    nullptr, &OStimConfig::cumSpraySideDeg,       -60.0f, 60.0f, 5.0f},
            {Str::SetCumSprayWidth,    SettingKind::FloatDeg,    nullptr, &OStimConfig::cumSprayWidthDeg,        0.0f, 45.0f, 5.0f},
            {Str::SetCumColorRed, SettingKind::FloatPct, nullptr, &OStimConfig::cumColorRed, 0.0f, 1.5f, 0.05f},
            {Str::SetCumColorGreen, SettingKind::FloatPct, nullptr, &OStimConfig::cumColorGreen, 0.0f, 1.5f, 0.05f},
            {Str::SetCumColorBlue, SettingKind::FloatPct, nullptr, &OStimConfig::cumColorBlue, 0.0f, 1.5f, 0.05f},
            {Str::SetCumOpacity, SettingKind::FloatPct, nullptr, &OStimConfig::cumOpacity, 0.1f, 3.0f, 0.1f},
            {Str::SetCumThickness, SettingKind::FloatPct, nullptr, &OStimConfig::cumThickness, 0.2f, 3.0f, 0.1f},
            {Str::SetCumViscosity, SettingKind::FloatPct, nullptr, &OStimConfig::cumViscosity, 0.25f, 4.0f, 0.25f},
            {Str::SetCumSpurtCount,    SettingKind::IntAutoCount,nullptr, nullptr,                               0.0f, 15.0f, 1.0f, &OStimConfig::cumSpurtCount},
            {Str::SetCumDuration,      SettingKind::FloatSec,    nullptr, &OStimConfig::cumDurationSec,         30.0f,600.0f,15.0f},
            {Str::SetInflation,        SettingKind::Bool,        &OStimConfig::enableInflation,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetInflationStrength,SettingKind::FloatMult,   nullptr, &OStimConfig::inflationStrength,       0.0f,  2.0f, 0.1f},
            {Str::SetInflationDuration,SettingKind::FloatSec,    nullptr, &OStimConfig::inflationDurationSec,   20.0f,600.0f,15.0f},
            {Str::SetEndOnPlayerOrgasm,SettingKind::Bool,        &OStimConfig::endOnPlayerOrgasm,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetEndOnAllOrgasm,   SettingKind::Bool,        &OStimConfig::endOnAllOrgasm,          nullptr, 0.0f, 0.0f, 0.0f},
        };
        static const SettingItemDesc kAutoMode[] = {
            {Str::SetAutoModeDefault,  SettingKind::Bool,        &OStimConfig::enableAutoModeDefault,   nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoSpeedControl, SettingKind::Bool,        &OStimConfig::autoSpeedControl,        nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoNextStage,    SettingKind::Bool,        &OStimConfig::autoNextStage,           nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoNextLoops,    SettingKind::IntAutoCount,nullptr, nullptr,                               1.0f, 10.0f, 1.0f, &OStimConfig::autoNextLoops},
            {Str::SetTransitionBlend,  SettingKind::FloatSec,    nullptr, &OStimConfig::transitionBlendSec,      0.0f,  1.5f, 0.1f},
            {Str::SetAutoAnimDur,      SettingKind::FloatSec,    nullptr, &OStimConfig::autoModeAnimDurationSec,     5.0f, 90.0f, 2.0f},
            {Str::SetAutoForeplayThresh,SettingKind::FloatRawPct,nullptr, &OStimConfig::autoModeForeplayThreshold,  10.0f, 90.0f, 5.0f},
            {Str::SetAutoForeplayDur,  SettingKind::FloatSec,    nullptr, &OStimConfig::autoModeForeplayDurationSec, 4.0f, 90.0f, 2.0f},
            {Str::SetAutoPullout,      SettingKind::Bool,        &OStimConfig::autoModePullout,         nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAutoPulloutThresh,SettingKind::FloatRawPct, nullptr, &OStimConfig::autoModePulloutThreshold,   50.0f, 98.0f, 2.0f},
        };
        static const SettingItemDesc kAudioFacial[] = {
            {Str::SetEnableAudio,      SettingKind::Bool,            &OStimConfig::enableAudio,             nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAudioVolume,      SettingKind::FloatPct,        nullptr, &OStimConfig::audioVolume,             0.0f,  1.0f, 0.05f},
            {Str::SetMoanVolume,         SettingKind::FloatPct,        nullptr, &OStimConfig::moanVolume,              0.0f,  1.0f, 0.05f},
            {Str::SetFemaleVoiceVolume,  SettingKind::FloatPct,        nullptr, &OStimConfig::femaleVoiceVolume,       0.0f,  1.0f, 0.05f},
            {Str::SetMaleVoiceVolume,    SettingKind::FloatPct,        nullptr, &OStimConfig::maleVoiceVolume,         0.0f,  1.0f, 0.05f},
            {Str::SetSfxVolume,          SettingKind::FloatPct,        nullptr, &OStimConfig::sfxVolume,               0.0f,  1.0f, 0.05f},
            {Str::SetMoanInterval,     SettingKind::FloatMult,       nullptr, &OStimConfig::moanIntervalScale,       0.3f,  3.0f, 0.1f},
            {Str::SetStrokeFoley,      SettingKind::Bool,            &OStimConfig::enableStrokeFoley,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetVoicePackFemale,  SettingKind::VoicePackFemale, nullptr, nullptr,                               0.0f, 0.0f, 0.0f},
            {Str::SetVoicePackMale,    SettingKind::VoicePackMale,   nullptr, nullptr,                               0.0f, 0.0f, 0.0f},
            {Str::SetEnableFacial,     SettingKind::Bool,            &OStimConfig::enableFacial,            nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetUseNativeMood,    SettingKind::Bool,            &OStimConfig::useNativeMood,           nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFacialIntensity,  SettingKind::FloatPct,        nullptr, &OStimConfig::facialIntensity,         0.2f,  1.5f, 0.1f},
            {Str::SetAutoEyeContact,   SettingKind::Bool,            &OStimConfig::enableAutoEyeContact,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetAudioLipSync,     SettingKind::Bool,            &OStimConfig::enableAudioLipSync,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetLipSyncStrength,  SettingKind::FloatMult,       nullptr, &OStimConfig::lipSyncStrength,         0.2f,  2.0f, 0.1f},
        };
        static const SettingItemDesc kCameraHud[] = {
            {Str::SetFreeCamAutoStart, SettingKind::Bool,        &OStimConfig::freeCamAutoOnStart,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFreeCamOrbit,     SettingKind::Bool,        &OStimConfig::freeCamStartOrbit,       nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetFreeCamSpeed,     SettingKind::FloatSpeed,  nullptr, &OStimConfig::freeCamSpeed,            0.5f, 15.0f, 0.5f},
            {Str::SetFreeCamFov,       SettingKind::FloatDeg,    nullptr, &OStimConfig::freeCamFov,             25.0f,100.0f, 5.0f},
            {Str::SetCineAutoStart,    SettingKind::Bool,        &OStimConfig::cinematicAutoOnStart,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCineCutInterval,  SettingKind::FloatSec,    nullptr, &OStimConfig::cinematicCutIntervalSec, 3.0f, 30.0f, 1.0f},
            {Str::SetCineClimaxFocus,  SettingKind::Bool,        &OStimConfig::cinematicClimaxFocus,    nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetCineHandheld,     SettingKind::FloatPct,    nullptr, &OStimConfig::cinematicHandheld,       0.0f,  1.5f, 0.1f},
            {Str::SetCineWallAvoid,    SettingKind::Bool,        &OStimConfig::cinematicWallAvoid,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetShowExcBars,      SettingKind::Bool,        &OStimConfig::showExcitementBars,      nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetMatchBarColor,    SettingKind::Bool,        &OStimConfig::matchBarColorToGender,   nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetShowKeyHints,     SettingKind::Bool,        &OStimConfig::showKeyHints,            nullptr, 0.0f, 0.0f, 0.0f},
        };
        static const SettingItemDesc kGamepad[] = {
            {Str::SetGamepadEnabled,        SettingKind::Bool,              &OStimConfig::gamepadEnabled,          nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetGamepadStickSens,      SettingKind::FloatMult,         nullptr, &OStimConfig::gamepadStickSensitivity, 0.25f, 3.0f, 0.1f},
            {Str::SetGamepadDeadzone,       SettingKind::FloatMult,         nullptr, &OStimConfig::gamepadDeadzone,         0.25f, 2.0f, 0.1f},
            {Str::SetGamepadInvertY,        SettingKind::Bool,              &OStimConfig::gamepadInvertY,          nullptr, 0.0f, 0.0f, 0.0f},
            {Str::SetGamepadMenuChord,      SettingKind::GamepadMenuChord,  nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadMenuChord},
            {Str::SetGamepadEndScene,       SettingKind::GamepadEndScene,   nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadEndSceneBind},
            {Str::SetGamepadBindSpeed,      SettingKind::GamepadSpeedBind,  nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindSpeed},
            {Str::SetGamepadBindAutoMode,   SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindAutoMode},
            {Str::SetGamepadBindPullout,    SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindPullout},
            {Str::SetGamepadBindFreeCam,    SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindFreeCam},
            {Str::SetGamepadBindCineCam,    SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindCineCam},
            {Str::SetGamepadBindSwapRoles,  SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindSwapRoles},
            {Str::SetGamepadBindSearchMenu, SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindSearchMenu},
            {Str::SetGamepadBindToggleHud,  SettingKind::GamepadActionBind, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadBindToggleHud},
            {Str::SetGamepadQuickAlign,     SettingKind::GamepadQuickAlign, nullptr, nullptr, 0.0f, 0.0f, 1.0f, &OStimConfig::gamepadQuickAlignMode},
        };

        switch (tab) {
            case SettingsTab::GENERAL:      outCount = static_cast<int>(sizeof(kGeneral) / sizeof(kGeneral[0]));           return kGeneral;
            case SettingsTab::UNDRESSING:   outCount = static_cast<int>(sizeof(kUndressing) / sizeof(kUndressing[0]));     return kUndressing;
            case SettingsTab::ORGASM:       outCount = static_cast<int>(sizeof(kOrgasm) / sizeof(kOrgasm[0]));             return kOrgasm;
            case SettingsTab::AUTOMODE:     outCount = static_cast<int>(sizeof(kAutoMode) / sizeof(kAutoMode[0]));         return kAutoMode;
            case SettingsTab::AUDIO_FACIAL: outCount = static_cast<int>(sizeof(kAudioFacial) / sizeof(kAudioFacial[0]));   return kAudioFacial;
            case SettingsTab::CAMERA_HUD:   outCount = static_cast<int>(sizeof(kCameraHud) / sizeof(kCameraHud[0]));       return kCameraHud;
            case SettingsTab::GAMEPAD:      outCount = static_cast<int>(sizeof(kGamepad) / sizeof(kGamepad[0]));           return kGamepad;
            default:                        outCount = static_cast<int>(sizeof(kGeneral) / sizeof(kGeneral[0]));           return kGeneral;
        }
    }

    // ---- Rebindable keys (KEYBINDS_MENU) ----
    static constexpr int kKeybindCount = 14;
    struct KeybindRow {
        i18n::Str            labelId;
        DWORD OStimConfig::* field;
        const char*          customRu;
        const char*          customEn;
    };
    static const KeybindRow* keybindRows() {
        using i18n::Str;
        static const KeybindRow rows[kKeybindCount] = {
            {Str::KbMenuStart,    &OStimConfig::keyMenuStart,    nullptr, nullptr},
            {Str::KbEndScene,     &OStimConfig::keyEndScene,     nullptr, nullptr},
            {Str::KbFreeCam,      &OStimConfig::keyFreeCam,      nullptr, nullptr},
            {Str::KbCinematicCam, &OStimConfig::keyCinematicCam, nullptr, nullptr},
            {Str::KbSpeedDown,    &OStimConfig::keySpeedDown,    nullptr, nullptr},
            {Str::KbSpeedUp,      &OStimConfig::keySpeedUp,      nullptr, nullptr},
            {Str::KbAlignMenu,    &OStimConfig::keyAlignMenu,    nullptr, nullptr},
            {Str::KbSearchMenu,   &OStimConfig::keySearchMenu,   nullptr, nullptr},
            {Str::KbAutoMode,     &OStimConfig::keyAutoMode,     nullptr, nullptr},
            {Str::KbPullout,      &OStimConfig::keyPullout,      nullptr, nullptr},
            {Str::KbToggleHud,    &OStimConfig::keyToggleHud,    nullptr, nullptr},
            {Str::KbToggleHud,    &OStimConfig::keyHideAllUi,    "Скрыть весь UI",          "Hide All UI"},
            {Str::KbFreeCam,      &OStimConfig::keyPhotoMode,    "Фоторежим (Стоп-кадр)",   "PhotoMode (Freeze-Frame)"},
            {Str::KbFreeCam,      &OStimConfig::keyAutoLight,    "Авто-свет / Студия",      "AutoLight / Studio"},
        };
        return rows;
    }

    static uint32_t actorAccentColor(int slot) {
        switch (slot) {
            case 0:  return col::kAccentBlue;
            case 1:  return col::kAccentPink;
            case 2:  return col::kAccentPurple;
            case 3:  return col::kAccentTeal;
            case 4:  return col::kAccentAmber;
            default: return col::kAccentGreen;
        }
    }

    static size_t utf8Codepoints(const char* s) {
        size_t n = 0;
        for (; s && *s; ++s) n += (static_cast<unsigned char>(*s) & 0xC0u) != 0x80u;
        return n;
    }

    static std::string truncateUtf8(const std::string& s, size_t maxCodepoints) {
        if (s.empty() || maxCodepoints == 0) return {};
        size_t cp = 0;
        size_t i  = 0;
        size_t cutByte = 0;
        const size_t ellipsisAt = (maxCodepoints > 3) ? (maxCodepoints - 3) : maxCodepoints;
        while (i < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            size_t adv = 1;
            if ((c & 0x80u) == 0u)         adv = 1;
            else if ((c & 0xE0u) == 0xC0u) adv = 2;
            else if ((c & 0xF0u) == 0xE0u) adv = 3;
            else if ((c & 0xF8u) == 0xF0u) adv = 4;
            if (i + adv > s.size()) adv = s.size() - i;
            if (cp == ellipsisAt) cutByte = i;
            ++cp;
            i += adv;
            if (cp > maxCodepoints) {
                return s.substr(0, cutByte) + "...";
            }
        }
        return s;
    }

    // Returns the game window's actual client aspect ratio (so icons & logo stay 1:1 square
    // even when the game runs at 16:9 on a 21:9/32:9 monitor).
    static float getViewportAspect() {
#ifndef OSTIM_PENGVIN
        static HWND s_cachedHwnd = nullptr;
        static DWORD s_lastCheckTick = 0;
        const DWORD now = GetTickCount();
        if (!s_cachedHwnd || !IsWindow(s_cachedHwnd) || (now - s_lastCheckTick) > 2000) {
            s_lastCheckTick = now;
            const DWORD myPid = GetCurrentProcessId();
            HWND fg = GetForegroundWindow();
            DWORD fgPid = 0;
            if (fg && GetWindowThreadProcessId(fg, &fgPid) && fgPid == myPid) {
                RECT r{};
                if (GetClientRect(fg, &r) && (r.right - r.left) >= 320 && (r.bottom - r.top) >= 200) {
                    s_cachedHwnd = fg;
                }
            }
            if (!s_cachedHwnd || !IsWindow(s_cachedHwnd)) {
                struct FindCtx { DWORD pid; HWND best; long bestArea; };
                FindCtx ctx{ myPid, nullptr, 0 };
                EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<FindCtx*>(lp);
                    if (!IsWindowVisible(h)) return TRUE;
                    DWORD p = 0;
                    GetWindowThreadProcessId(h, &p);
                    if (p != c->pid) return TRUE;
                    RECT r{};
                    if (GetClientRect(h, &r)) {
                        const long w = r.right - r.left;
                        const long ht = r.bottom - r.top;
                        if (w >= 320 && ht >= 200 && (w * ht) > c->bestArea) {
                            c->best = h;
                            c->bestArea = w * ht;
                        }
                    }
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&ctx));
                if (ctx.best) s_cachedHwnd = ctx.best;
            }
        }
        if (s_cachedHwnd && IsWindow(s_cachedHwnd)) {
            RECT r{};
            if (GetClientRect(s_cachedHwnd, &r)) {
                const int w = r.right - r.left;
                const int h = r.bottom - r.top;
                if (w >= 320 && h >= 200) {
                    return static_cast<float>(w) / static_cast<float>(h);
                }
            }
        }
#endif
        const int cx = GetSystemMetrics(SM_CXSCREEN);
        const int cy = GetSystemMetrics(SM_CYSCREEN);
        return (cx > 0 && cy > 0) ? (static_cast<float>(cx) / static_cast<float>(cy)) : (16.0f / 9.0f);
    }

    // Computes aspect-correct width for a square icon of fixed normalized height (prevents squishing on 16:9 / 21:9 / 32:9).
    static float iconWidthForHeight(float targetH) {
        return targetH / std::clamp(getViewportAspect(), 1.0f, 4.0f);
    }

    // Estimates how many UTF-8 codepoints fit in `availW` (normalized X) at `fontSize` (normalized Y).
    static size_t maxCharsForWidth(float availW, float fontSize, size_t minChars = 8) {
        const float charW = iconWidthForHeight(fontSize) * 0.52f;
        if (charW <= 1e-5f || availW <= 0.0f) return minChars;
        const int n = static_cast<int>(availW / charW);
        return static_cast<size_t>(std::clamp(n, static_cast<int>(minChars), 200));
    }

    // Converts a 16:9-reference normalized X width to the current screen's aspect ratio
    // so menus & HUD stay compact and never stretch across 21:9 / 32:9 ultrawide screens.
    static float panelWidth(float w16x9) {
        const int cx = GetSystemMetrics(SM_CXSCREEN);
        const int cy = GetSystemMetrics(SM_CYSCREEN);
        const float aspect = (cx > 0 && cy > 0) ? (static_cast<float>(cx) / static_cast<float>(cy)) : (16.0f / 9.0f);
        constexpr float kRefAspect = 16.0f / 9.0f;
        return w16x9 * (kRefAspect / std::clamp(aspect, 1.25f, 4.0f));
    }

    static void drawFrameBox(float x, float y, float w, float h, uint32_t bg, uint32_t border = col::kBorder) {
        drawRect(x, y, w, h, bg);
        const float bx = panelWidth(0.0012f);
        constexpr float by = 0.0020f;
        drawRect(x, y, w, by, border);
        drawRect(x, y + h - by, w, by, border);
        drawRect(x, y, bx, h, border);
        drawRect(x + w - bx, y, bx, h, border);
    }

    static void clampScroll(int& cursor, int& scroll, int total) {
        if (total <= 0) {
            cursor = 0;
            scroll = 0;
            return;
        }
        cursor = std::clamp(cursor, 0, total - 1);
        if (cursor < scroll) scroll = cursor;
        if (cursor >= scroll + kMaxVisibleRows) scroll = cursor - kMaxVisibleRows + 1;
        const int maxScroll = std::max(0, total - kMaxVisibleRows);
        scroll = std::clamp(scroll, 0, maxScroll);
    }

    static void stepCursor(int& cursor, int& scroll, int total, bool up, bool down) {
        if (total <= 0) return;
        if (up)   cursor = (cursor - 1 + total) % total;
        if (down) cursor = (cursor + 1) % total;
        clampScroll(cursor, scroll, total);
    }

    // Moves cursor normally, or jumps between divider-separated sections when Shift is held.
    // In the last section Shift+Down jumps to the very end (total - 1); in the first section
    // Shift+Up jumps to the very beginning (0).
    static void stepCursorSection(int& cursor, int& scroll, int total, bool up, bool down,
                                  bool shiftDown, const int* secStarts, int secCount) {
        if (total <= 0) return;
        if (!shiftDown || (!up && !down)) {
            stepCursor(cursor, scroll, total, up, down);
            return;
        }
        if (secStarts == nullptr || secCount < 2) {
            cursor = down ? (total - 1) : 0;
            clampScroll(cursor, scroll, total);
            return;
        }
        int curSec = 0;
        for (int s = secCount - 1; s >= 0; --s) {
            if (cursor >= secStarts[s]) {
                curSec = s;
                break;
            }
        }
        if (down) {
            if (curSec >= secCount - 1) {
                cursor = total - 1;
            } else {
                cursor = std::clamp(secStarts[curSec + 1], 0, total - 1);
            }
        } else if (up) {
            if (curSec <= 0) {
                cursor = 0;
            } else {
                cursor = std::clamp(secStarts[curSec - 1], 0, total - 1);
            }
        }
        clampScroll(cursor, scroll, total);
    }

    static bool isBackNavItem(const NavItemView& nav) {
        if (!nav.label.empty()) {
            const char* trLbl = i18n::translateNavLabel(nav.label.c_str());
            if (trLbl && std::strcmp(trLbl, i18n::tr(i18n::Str::NavBack)) == 0) return true;
            if (containsIgnoreCaseAscii(nav.label, "back", 4) ||
                containsIgnoreCaseAscii(nav.label, "return", 6) ||
                containsIgnoreCaseAscii(nav.label, "prev", 4)) {
                return true;
            }
        }
        if (!nav.iconPath.empty()) {
            if (containsIgnoreCaseAscii(nav.iconPath, "back", 4) ||
                containsIgnoreCaseAscii(nav.iconPath, "return", 6) ||
                containsIgnoreCaseAscii(nav.iconPath, "prev", 4)) {
                return true;
            }
        }
        return false;
    }

    static inline unsigned char toLowerAscii(unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
    }

    static bool containsIgnoreCaseAscii(const std::string& haystack, const char* needle, int needleLen) {
        if (needleLen <= 0) return true;
        const size_t nLen = static_cast<size_t>(needleLen);
        if (haystack.size() < nLen) return false;
        const size_t limit = haystack.size() - nLen;
        const unsigned char first = toLowerAscii(static_cast<unsigned char>(needle[0]));
        for (size_t i = 0; i <= limit; ++i) {
            if (toLowerAscii(static_cast<unsigned char>(haystack[i])) != first) continue;
            bool match = true;
            for (size_t j = 1; j < nLen; ++j) {
                if (toLowerAscii(static_cast<unsigned char>(haystack[i + j])) !=
                    toLowerAscii(static_cast<unsigned char>(needle[j]))) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
        return false;
    }

    // Plain substring test on name / id, used only for entries that have no search key.
    static bool matchesAllWordsPlain(const SceneEntryView& sc, const char* query, int queryLen) {
        int i = 0;
        while (i < queryLen) {
            while (i < queryLen && (query[i] == ' ' || query[i] == '\t')) ++i;
            const int start = i;
            while (i < queryLen && query[i] != ' ' && query[i] != '\t') ++i;
            const int len = i - start;
            if (len <= 0) continue;
            if (!containsIgnoreCaseAscii(sc.name, query + start, len) &&
                !containsIgnoreCaseAscii(sc.sceneId, query + start, len)) {
                return false;
            }
        }
        return true;
    }

    // Rows of the SEARCH_MENU list. Every query word must match the scene's search key, in any order
    // ("bed oare" finds "OARE Bed ..."): words shorter than 4 characters must start a word of the name,
    // file id or pack ("ffm" no longer hits "XFffmistress"), gender codes match their exact f/m count ("ffm" =
    // "MFF"), longer words may occur anywhere ("mist" -> "Mistress"), and bj/hj/fj/tj/cg/rcg/gb also match their
    // long forms. If expandedIdx is the first scene of an ordered sequence, the whole sequence follows it in order
    // whatever the filters, and its other scenes are not listed anywhere else. outMatched receives the number of
    // scenes that pass the filters (each once, however the list is unfolded).
    static const SequenceEntryView* queueTargetView(const UiViewState& st, int targetIdx) {
        if (targetIdx == kSeqEditDraft) return &st.seqDraft;
        if (targetIdx >= 0 && st.sequences && targetIdx < static_cast<int>(st.sequences->size())) {
            return &(*st.sequences)[static_cast<size_t>(targetIdx)];
        }
        return nullptr;
    }

    static int queueForceActorCount(const UiViewState& st, int targetIdx) {
        if (const SequenceEntryView* q = queueTargetView(st, targetIdx)) {
            if (q->actorCount > 0) return q->actorCount;
        }
        return 0;
    }

    static std::vector<const SceneEntryView*> filterScenes(const UiViewState& st,
                                                           SceneCategory cat,
                                                           int packIdx,
                                                           const char* query = nullptr,
                                                           int queryLen = 0,
                                                           SceneStage stage = SceneStage::ALL,
                                                           int expandedIdx = -1,
                                                           int* outMatched = nullptr,
                                                           int forceActorCount = 0) {
        if (outMatched != nullptr) *outMatched = 0;
        std::vector<const SceneEntryView*> out;
        if (!st.allScenes || st.allScenes->empty()) return out;
        const std::vector<SceneEntryView>& all = *st.allScenes;
        const int n = static_cast<int>(all.size());
        const uint32_t bit = (cat == SceneCategory::ALL) ? 0u : (1u << static_cast<uint8_t>(cat));
        const int targetActors = (forceActorCount > 0)
                                     ? forceActorCount
                                     : ((cat == SceneCategory::SOLO) ? 1 : (st.sceneActive ? st.actorCount : 0));
        const bool hasQuery = (query != nullptr && queryLen > 0);
        scene_search::QueryWord words[scene_search::kMaxQueryWords];
        const int nWords = hasQuery ? scene_search::parseQuery(query, queryLen, words, scene_search::kMaxQueryWords)
                                    : 0;
        const bool expand = (expandedIdx >= 0 && expandedIdx < n &&
                             all[static_cast<size_t>(expandedIdx)].stage == SceneStage::FIRST);

        out.reserve((packIdx > 0 || hasQuery || stage != SceneStage::ALL) ? 256 : std::min<size_t>(all.size(), 4096));
        for (int i = 0; i < n; ++i) {
            const SceneEntryView& sc = all[static_cast<size_t>(i)];
            if (packIdx > 0 && sc.packIndex != packIdx) continue;
            if (forceActorCount > 0 && sc.actorCount != forceActorCount) continue;
            if (cat == SceneCategory::SOLO) {
                if (sc.actorCount != 1) continue;
            } else {
                if (targetActors > 0 && sc.actorCount != targetActors) continue;
                if (bit != 0u && (sc.categoryMask & bit) == 0u) continue;
            }
            if (stage != SceneStage::ALL && sc.stage != stage) continue;
            if (hasQuery) {
                const bool ok = sc.searchKey.empty() ? matchesAllWordsPlain(sc, query, queryLen)
                                                     : scene_search::matchesAll(sc.searchKey, words, nWords);
                if (!ok) continue;
            }
            if (outMatched != nullptr) ++*outMatched;
            if (expand && i != expandedIdx && sc.seqHeadIdx == expandedIdx) continue;  // listed under its first scene
            out.push_back(&sc);
            if (expand && i == expandedIdx) {
                int guard = 0;
                for (int j = sc.seqNextIdx; j >= 0 && j < n && guard < 255;
                     j = all[static_cast<size_t>(j)].seqNextIdx, ++guard) {
                    out.push_back(&all[static_cast<size_t>(j)]);
                }
            }
        }
        return out;
    }

    // Is this row one of the scenes listed under an expanded sequence head?
    static bool isSequenceChildRow(const UiViewState& st, const SceneEntryView& sc, int expandedIdx) {
        if (expandedIdx < 0 || !st.allScenes || expandedIdx >= static_cast<int>(st.allScenes->size())) return false;
        return sc.seqHeadIdx == expandedIdx && &sc != &(*st.allScenes)[static_cast<size_t>(expandedIdx)];
    }

    std::vector<const SceneEntryView*> filterSearchRowsLocked() const {
        const int forceActors = (searchQueueTarget_ != kSeqEditNone)
                                    ? queueForceActorCount(view_, searchQueueTarget_)
                                    : 0;
        return filterScenes(view_, searchCategory_, searchPackIdx_, searchQuery_, searchQueryLen_,
                            searchStage_, searchExpandedIdx_, nullptr, forceActors);
    }

    void resetSearchListLocked() {
        cursor_       = 0;
        scroll_       = 0;
        searchCursor_ = 0;
        searchScroll_ = 0;
    }

    // R / Shift+R: All stages -> First -> Middle -> Endings of ordered sequences.
    void cycleSearchStageLocked(int dir) {
        constexpr int nStages = static_cast<int>(SceneStage::COUNT);
        searchStage_       = static_cast<SceneStage>((static_cast<int>(searchStage_) + dir + nStages) % nStages);
        searchExpandedIdx_ = -1;
        resetSearchListLocked();
    }

    // X: on the first scene of a sequence, list the whole sequence in order under it; on it again (or on one of the
    // listed scenes) fold it back. One sequence is expanded at a time.
    void toggleSearchExpandLocked() {
        const auto rows = filterSearchRowsLocked();
        const int total = static_cast<int>(rows.size());
        if (!view_.allScenes || cursor_ < 0 || cursor_ >= total) return;
        const SceneEntryView* base = view_.allScenes->data();
        const SceneEntryView& sc   = *rows[static_cast<size_t>(cursor_)];
        const int idx = static_cast<int>(&sc - base);

        int focusIdx = -1;  // allScenes index whose row gets the cursor afterwards
        int showRows = 1;   // rows from it that should be visible
        if (searchExpandedIdx_ >= 0 && (idx == searchExpandedIdx_ || isSequenceChildRow(view_, sc, searchExpandedIdx_))) {
            focusIdx           = searchExpandedIdx_;
            searchExpandedIdx_ = -1;
        } else if (sc.stage == SceneStage::FIRST && sc.seqNextIdx >= 0) {
            searchExpandedIdx_ = idx;
            focusIdx           = idx;
            showRows           = std::max(1, sc.seqLen);
        } else {
            return;
        }

        const auto after = filterSearchRowsLocked();
        const int newTotal = static_cast<int>(after.size());
        for (int r = 0; r < newTotal; ++r) {
            if (after[static_cast<size_t>(r)] == base + focusIdx) {
                cursor_ = r;
                break;
            }
        }
        clampScroll(cursor_, scroll_, newTotal);
        // Bring the whole sequence into view while keeping its first scene visible.
        const int lastRow = cursor_ + showRows - 1;
        if (lastRow >= scroll_ + kMaxVisibleRows) {
            scroll_ = std::min(cursor_, lastRow - kMaxVisibleRows + 1);
            clampScroll(cursor_, scroll_, newTotal);
        }
        searchCursor_ = cursor_;
        searchScroll_ = scroll_;
    }

    void setSearchTypingLocked(bool typing) {
        searchTyping_ = typing;
        searchTypingAtomic_.store(typing, std::memory_order_relaxed);
    }

    void setRenamingSavedLocked(bool renaming) {
        renamingSaved_ = renaming;
        renamingSavedAtomic_.store(renaming, std::memory_order_relaxed);
    }

    void updateHighlightedActorLocked() {
        int hi = -1;
        if (view_.sceneActive && !view_.actors.empty()) {
            const int n = static_cast<int>(view_.actors.size());
            if (panel_ == UiPanel::APPEARANCE_MENU || panel_ == UiPanel::BODY_MORPH_MENU) {
                hi = std::clamp(appTargetIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::ACTORS_MENU) {
                hi = std::clamp(actorsMenuTargetIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::ALIGN_MENU) {
                hi = (alignActorIdx_ > 0) ? std::clamp(alignActorIdx_ - 1, 0, n - 1) : -1;
            } else if (panel_ == UiPanel::PHOTO_STUDIO_MENU && photoStudioTab_ == 0) {
                hi = std::clamp(photoActorIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::WARDROBE_MENU) {
                hi = std::clamp(wardrobeActorIdx_, 0, n - 1);
            } else if (panel_ == UiPanel::FLUIDS_MENU) {
                hi = std::clamp(fluidActorIdx_, 0, n - 1);
            }
        }
        highlightedActorIdx_.store(hi, std::memory_order_relaxed);
    }

    void leaveSearchPanelLocked() {
        if (panel_ == UiPanel::SEARCH_MENU) {
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
        }
        setSearchTypingLocked(false);
    }

    void clearSearchQueryLocked() {
        searchQuery_[0] = '\0';
        searchQueryLen_ = 0;
        cursor_         = 0;
        scroll_         = 0;
        searchCursor_   = 0;
        searchScroll_   = 0;
    }

    void setPanelLocked(UiPanel p) {
        leaveSearchPanelLocked();
        setRenamingSavedLocked(false);
        if (p != UiPanel::SEARCH_MENU) {
            searchQueueTarget_ = kSeqEditNone;
        }
        if (p != UiPanel::SEQUENCES_MENU) {
            seqEditIdx_ = kSeqEditNone;
        }
        panel_ = p;
        if (p == UiPanel::SEARCH_MENU) {
            cursor_ = searchCursor_;
            scroll_ = searchScroll_;
            const auto filtered = filterSearchRowsLocked();
            clampScroll(cursor_, scroll_, static_cast<int>(filtered.size()));
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
        } else {
            cursor_ = 0;
            scroll_ = 0;
        }
        if (p == UiPanel::ALIGN_MENU) {
            const int maxTarget = static_cast<int>(view_.alignSlots.size());
            if (alignActorIdx_ < 0 || alignActorIdx_ > maxTarget) {
                alignActorIdx_ = 0;
            }
        }
        if (p == UiPanel::APPEARANCE_MENU || p == UiPanel::BODY_MORPH_MENU) {
            const int targetCount = (view_.sceneActive && !view_.actors.empty())
                                        ? static_cast<int>(view_.actors.size())
                                        : 2;
            appTargetIdx_ = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));
            const int nPresets = static_cast<int>(view_.appearancePresets.size());
            selectedPresetIdx_ = (nPresets > 0) ? std::clamp(selectedPresetIdx_, 0, nPresets - 1) : 0;
        }
        if (p == UiPanel::ACTORS_MENU) {
            const int nActors = static_cast<int>(view_.actors.size());
            actorsMenuTargetIdx_ = (nActors > 0) ? std::clamp(actorsMenuTargetIdx_, 0, nActors - 1) : 0;
            const int nSaved = static_cast<int>(view_.savedChars.size());
            selectedSavedIdx_ = (nSaved > 0) ? std::clamp(selectedSavedIdx_, 0, nSaved - 1) : 0;
            const int nCast = static_cast<int>(view_.castPresets.size());
            selectedCastPresetIdx_ = (nCast > 0) ? std::clamp(selectedCastPresetIdx_, 0, nCast - 1) : 0;
        }
        updateHighlightedActorLocked();
    }

    // ---- Input Handlers (called with stateMtx_ held) ----
    void handleStartMenuInputLocked(bool up, bool down, bool left, bool right, bool select) {
        constexpr int kCount = 12;
        stepCursor(cursor_, scroll_, kCount, up, down);

        if (cursor_ == 0) {  // Cast Preset selector & quick-start (at the very top)
            const int castCount = static_cast<int>(view_.castPresets.size());
            if (castCount > 0) {
                selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, castCount - 1);
                if (left || right) {
                    selectedCastPresetIdx_ = (selectedCastPresetIdx_ + (right ? +1 : -1) + castCount) % castCount;
                } else if (select) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::START_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
            }
            return;
        }

        if (!select) return;

        switch (cursor_) {
            case 1:
                pushCommand({UiCommandType::START_2P_SCENE});
                break;
            case 2:
                pushCommand({UiCommandType::START_3P_SCENE});
                break;
            case 3:
                pushCommand({UiCommandType::START_1P_SOLO});
                break;
            case 4:
                setPanelLocked(UiPanel::SEARCH_MENU);
                break;
            case 5:
                setPanelLocked(UiPanel::SEQUENCES_MENU);
                break;
            case 6:
                pushCommand({UiCommandType::SCAN_FURNITURE});
                setPanelLocked(UiPanel::FURNITURE_MENU);
                break;
            case 7:
                setPanelLocked(UiPanel::APPEARANCE_MENU);
                break;
            case 8:
                setPanelLocked(UiPanel::ACTORS_MENU);
                break;
            case 9:
                setPanelLocked(UiPanel::SETTINGS_MENU);
                break;
            case 10:
                setPanelLocked(UiPanel::KEYBINDS_MENU);
                break;
            case 11:
                pushCommand({UiCommandType::DUMP_SKELETON});
                break;
            default:
                break;
        }
    }

    // KEYBINDS_MENU: Enter on a key row -> capture mode; last row resets all to defaults.
    void handleKeybindsMenuInputLocked(bool up, bool down, bool select, bool shiftDown) {
        const int total = kKeybindCount + 1;  // +1 = "reset to defaults" row
        const int secs[2] = {0, kKeybindCount};
        stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, 2);
        if (!select) return;

        if (cursor_ < kKeybindCount) {
            rebindCapture_ = cursor_;  // next key press (via onKey) becomes the new bind
            return;
        }

        // Reset-to-defaults row
        OStimConfig def;
        for (int i = 0; i < kKeybindCount; ++i) {
            view_.settings.*(keybindRows()[i].field) = def.*(keybindRows()[i].field);
        }
        pushSaveConfigLocked();
    }

    // Must be called with stateMtx_ held; pushCommand locks a different mutex (cmdMtx_).
    void pushSaveConfigLocked() {
        UiCommand cmd;
        cmd.type          = UiCommandType::SAVE_CONFIG;
        cmd.configPayload = view_.settings;
        pushCommand(std::move(cmd));
    }

    void handleSceneMenuInputLocked(bool up, bool down, bool left, bool right, bool select, bool shiftDown) {
        const int  navCount      = static_cast<int>(view_.navItems.size());
        const bool compactActive = sceneMenuCompact_ && navCount > 0;
        const int  total         = compactActive ? navCount : (navCount + kSceneQuickActionCount);
        if (!compactActive && navCount > 0) {
            const int secs[2] = {0, navCount};
            stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, 2);
        } else {
            stepCursor(cursor_, scroll_, total, up, down);
        }

        if (cursor_ < navCount) {
            if (select) {
                const NavItemView& nav = view_.navItems[static_cast<size_t>(cursor_)];
                if (isBackNavItem(nav)) {
                    preferBackNavOnNextScene_ = true;
                    lastBackNavIcon_          = nav.iconPath;
                } else {
                    preferBackNavOnNextScene_ = false;
                    lastBackNavIcon_.clear();
                }
                UiCommand cmd;
                cmd.type   = UiCommandType::NAVIGATE_SCENE;
                cmd.strArg = nav.destinationId;
                pushCommand(std::move(cmd));
            }
            return;
        }

        const int actionIdx = cursor_ - navCount;
        if (actionIdx == 0) {  // Скорость +/-
            if (left)            pushCommand({UiCommandType::SPEED_DELTA, -1});
            else if (right || select) pushCommand({UiCommandType::SPEED_DELTA, +1});
            return;
        }
        if (actionIdx == 2 && (left || right)) {
            setPanelLocked(UiPanel::WARDROBE_MENU);
            return;
        }
        if (actionIdx == 3 && (left || right)) {
            setPanelLocked(UiPanel::FLUIDS_MENU);
            return;
        }
        if (actionIdx == 5) {  // Поменять роли (все N! перестановок)
            if (left || right || select) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::SWAP_ROLES;
                cmd.intValue = left ? -1 : +1;
                pushCommand(std::move(cmd));
            }
            return;
        }
        if (actionIdx == 7 && (left || right)) {
            UiCommand cmd{};
            cmd.type     = UiCommandType::TOGGLE_CINEMATIC_CAM;
            cmd.intValue = left ? -1 : +1;
            pushCommand(std::move(cmd));
            return;
        }

        if (!select) return;
        switch (actionIdx) {
            case 1: setPanelLocked(UiPanel::ACTORS_MENU); break;
            case 2: pushCommand({UiCommandType::TOGGLE_UNDRESS}); break;
            case 3: pushCommand({UiCommandType::CLEAN_ACTORS}); break;
            case 4: setPanelLocked(UiPanel::APPEARANCE_MENU); break;
            case 6: pushCommand({UiCommandType::TOGGLE_FREECAM}); break;
            case 7: pushCommand({UiCommandType::TOGGLE_CINEMATIC_CAM}); break;
            case 8: setPanelLocked(UiPanel::PHOTO_STUDIO_MENU); break;
            case 9: setPanelLocked(UiPanel::ALIGN_MENU); break;
            case 10: setPanelLocked(UiPanel::SEARCH_MENU); break;
            case 11:
                pushCommand({UiCommandType::SCAN_FURNITURE});
                setPanelLocked(UiPanel::FURNITURE_MENU);
                break;
            case 12: pushCommand({UiCommandType::TOGGLE_AUTOMODE}); break;
            case 13: setPanelLocked(UiPanel::SEQUENCES_MENU); break;
            case 14: setPanelLocked(UiPanel::SETTINGS_MENU); break;
            case 15: setPanelLocked(UiPanel::KEYBINDS_MENU); break;
            case 16:
                pushCommand({UiCommandType::END_SCENE});
                panel_ = UiPanel::NONE;
                updateHighlightedActorLocked();
                break;
            default:
                break;
        }
    }

    static const char* sequencesTitle() {
        return (i18n::getLang() == i18n::Lang::RU) ? "Последовательности" : "Sequences";
    }

    void openSearchQueuePickerLocked(int targetIdx) {
        searchQueueTarget_ = targetIdx;
        searchExpandedIdx_ = -1;
        setPanelLocked(UiPanel::SEARCH_MENU);
    }

    void handleSequencesMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                        bool delKey, bool shiftDown, bool moveUp, bool moveDown) {
        const int listCount = view_.sequences ? static_cast<int>(view_.sequences->size()) : 0;

        // Inline step editor / Draft Queue Builder mode
        if (seqEditIdx_ != kSeqEditNone) {
            const bool isDraft = (seqEditIdx_ == kSeqEditDraft);
            if (!isDraft && (seqEditIdx_ < 0 || seqEditIdx_ >= listCount)) {
                seqEditIdx_ = kSeqEditNone;
                cursor_     = 0;
                scroll_     = 0;
                return;
            }
            const SequenceEntryView& e = isDraft ? view_.seqDraft
                                                 : (*view_.sequences)[static_cast<size_t>(seqEditIdx_)];
            const bool editable = isDraft || e.editable;
            const int stepCount = static_cast<int>(e.stepViews.size());
            const int total     = kSeqEditFirstRow + stepCount;
            if (up || down) {
                const int secs[2] = {0, kSeqEditFirstRow};
                stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, stepCount > 0 ? 2 : 1);
                return;
            }
            cursor_ = std::clamp(cursor_, 0, std::max(0, total - 1));
            UiCommand cmd{};
            if (isDraft) {
                switch (cursor_) {
                    case 0:
                        if (!select) return;
                        openSearchQueuePickerLocked(kSeqEditDraft);
                        return;
                    case 1:
                        if (!select || e.playable <= 0) return;
                        cmd.type     = UiCommandType::SEQ_QUEUE_SAVE;
                        cmd.intValue = 1;  // Save & Play
                        seqEditIdx_  = kSeqEditNone;
                        cursor_      = 0;
                        scroll_      = 0;
                        break;
                    case 2:
                        if (delKey && stepCount > 0) {
                            cmd.type = UiCommandType::SEQ_QUEUE_CLEAR;
                            break;
                        }
                        if (!select || stepCount <= 0) return;
                        cmd.type     = UiCommandType::SEQ_QUEUE_SAVE;
                        cmd.intValue = 0;  // Save only
                        seqEditIdx_  = kSeqEditNone;
                        cursor_      = 0;
                        scroll_      = 0;
                        break;
                    case 3:
                        if (!(select || left || right)) return;
                        cmd.type   = UiCommandType::SEQ_EDIT_LOOP;
                        cmd.intArg = kSeqEditDraft;
                        break;
                    default: {
                        const int sIdx = cursor_ - kSeqEditFirstRow;
                        if (sIdx < 0 || sIdx >= stepCount) return;
                        if (moveUp || moveDown) {
                            const int dir = moveUp ? -1 : +1;
                            if (sIdx + dir < 0 || sIdx + dir >= stepCount) return;
                            cmd.type     = UiCommandType::SEQ_QUEUE_MOVE;
                            cmd.intArg   = kSeqEditDraft;
                            cmd.subArg   = sIdx;
                            cmd.intValue = dir;
                            cursor_     += dir;
                            clampScroll(cursor_, scroll_, total);
                        } else if (left || right) {
                            const float step = shiftDown ? 5.0f : 1.0f;
                            cmd.type     = UiCommandType::SEQ_EDIT_STEP_DUR;
                            cmd.intArg   = kSeqEditDraft;
                            cmd.subArg   = sIdx;
                            cmd.floatArg = left ? -step : +step;
                        } else if (select) {
                            cmd.type   = UiCommandType::SEQ_EDIT_STEP_CLIMAX;
                            cmd.intArg = kSeqEditDraft;
                            cmd.subArg = sIdx;
                        } else if (delKey) {
                            cmd.type   = UiCommandType::SEQ_EDIT_STEP_DEL;
                            cmd.intArg = kSeqEditDraft;
                            cmd.subArg = sIdx;
                            if (sIdx == stepCount - 1 && cursor_ > kSeqEditFirstRow) --cursor_;
                        } else {
                            return;
                        }
                        break;
                    }
                }
            } else {
                switch (cursor_) {
                    case 0:
                        if (!select || e.playable <= 0) return;
                        cmd.type   = UiCommandType::SEQ_PLAY;
                        cmd.intArg = seqEditIdx_;
                        break;
                    case 1:
                        if (!select || !editable) return;
                        openSearchQueuePickerLocked(seqEditIdx_);
                        return;
                    case 2:
                        if (!(select || left || right) || !editable) return;
                        cmd.type   = UiCommandType::SEQ_EDIT_LOOP;
                        cmd.intArg = seqEditIdx_;
                        break;
                    case 3:
                        if (!(left || right) || !editable) return;
                        cmd.type     = UiCommandType::SEQ_EDIT_SCALE_ALL;
                        cmd.intArg   = seqEditIdx_;
                        cmd.floatArg = left ? (shiftDown ? 0.75f : 0.9f) : (shiftDown ? 1.25f : 1.1f);
                        break;
                    default: {
                        const int sIdx = cursor_ - kSeqEditFirstRow;
                        if (sIdx < 0 || sIdx >= stepCount || !editable) return;
                        if (moveUp || moveDown) {
                            const int dir = moveUp ? -1 : +1;
                            if (sIdx + dir < 0 || sIdx + dir >= stepCount) return;
                            cmd.type     = UiCommandType::SEQ_QUEUE_MOVE;
                            cmd.intArg   = seqEditIdx_;
                            cmd.subArg   = sIdx;
                            cmd.intValue = dir;
                            cursor_     += dir;
                            clampScroll(cursor_, scroll_, total);
                        } else if (left || right) {
                            const float step = shiftDown ? 5.0f : 1.0f;
                            cmd.type     = UiCommandType::SEQ_EDIT_STEP_DUR;
                            cmd.intArg   = seqEditIdx_;
                            cmd.subArg   = sIdx;
                            cmd.floatArg = left ? -step : +step;
                        } else if (select) {
                            cmd.type   = UiCommandType::SEQ_EDIT_STEP_CLIMAX;
                            cmd.intArg = seqEditIdx_;
                            cmd.subArg = sIdx;
                        } else if (delKey) {
                            if (stepCount <= 1) return;
                            cmd.type   = UiCommandType::SEQ_EDIT_STEP_DEL;
                            cmd.intArg = seqEditIdx_;
                            cmd.subArg = sIdx;
                            if (sIdx == stepCount - 1 && cursor_ > kSeqEditFirstRow) --cursor_;
                        } else {
                            return;
                        }
                        break;
                    }
                }
            }
            pushCommand(std::move(cmd));
            return;
        }

        const int total = kSeqFirstRow + listCount;
        if (up || down) {
            const int secs[2] = {0, kSeqFirstRow};
            stepCursorSection(cursor_, scroll_, total, up, down, shiftDown, secs, listCount > 0 ? 2 : 1);
            seqDelConfirmIdx_ = -1;
            return;
        }
        cursor_ = std::clamp(cursor_, 0, total - 1);
        const bool playing = view_.seqPlayingIdx >= 0;
        UiCommand  cmd{};
        switch (cursor_) {
            case 0:
                if (!select || (!view_.sceneActive && !view_.seqRecording)) return;
                cmd.type = UiCommandType::SEQ_RECORD;
                break;
            case 1:
                if (delKey && view_.seqDraft.steps > 0) {
                    cmd.type = UiCommandType::SEQ_QUEUE_CLEAR;
                    break;
                }
                if (!(select || right)) return;
                seqSavedCursor_   = cursor_;
                seqSavedScroll_   = scroll_;
                seqDelConfirmIdx_ = -1;
                if (select && view_.seqDraft.steps == 0) {
                    openSearchQueuePickerLocked(kSeqEditDraft);
                } else {
                    seqEditIdx_ = kSeqEditDraft;
                    cursor_     = 0;
                    scroll_     = 0;
                }
                return;
            case 2:
                if (!select || !playing) return;
                cmd.type = UiCommandType::SEQ_PAUSE;
                break;
            case 3:
                if (!playing || !(left || right)) return;
                cmd.type   = UiCommandType::SEQ_SKIP;
                cmd.intArg = left ? -1 : +1;
                break;
            case 4:
                if (!(left || right || select)) return;
                cmd.type     = UiCommandType::SEQ_DURATION_SCALE;
                cmd.floatArg = select ? 0.0f : (left ? -0.25f : +0.25f);
                break;
            case 5:
                if (!playing) return;
                cmd.type = UiCommandType::SEQ_LOOP;
                break;
            case 6:
                if (!select || !playing) return;
                cmd.type = UiCommandType::SEQ_STOP;
                break;
            case 7:
                if (!select) return;
                cmd.type = UiCommandType::SEQ_RELOAD;
                break;
            default: {
                const int idx = cursor_ - kSeqFirstRow;
                if (idx < 0 || idx >= listCount) return;
                const SequenceEntryView& e = (*view_.sequences)[static_cast<size_t>(idx)];
                if (right) {
                    seqSavedCursor_   = cursor_;
                    seqSavedScroll_   = scroll_;
                    seqEditIdx_       = idx;
                    seqDelConfirmIdx_ = -1;
                    cursor_           = 0;
                    scroll_           = 0;
                    return;
                }
                if (delKey) {
                    if (!e.editable) return;
                    const ULONGLONG now = GetTickCount64();
                    if (seqDelConfirmIdx_ == idx && now >= seqDelConfirmMs_ && (now - seqDelConfirmMs_) < 4000ULL) {
                        seqDelConfirmIdx_ = -1;
                        cmd.type          = UiCommandType::SEQ_DELETE;
                        cmd.intArg        = idx;
                        break;
                    }
                    seqDelConfirmIdx_ = idx;
                    seqDelConfirmMs_  = now;
                    return;
                }
                if (!select || e.playable <= 0) return;
                cmd.type   = UiCommandType::SEQ_PLAY;
                cmd.intArg = idx;
                break;
            }
        }
        pushCommand(std::move(cmd));
    }

    void handleWardrobeMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                       bool tabPrev, bool tabNext, bool delKey) {
        if (tabPrev || tabNext) {
            wardrobeTab_ = (wardrobeTab_ + 1) % 2;
            cursor_ = 0;
            scroll_ = 0;
            return;
        }

        const int actorCount = std::max(1, static_cast<int>(view_.actors.size()));
        if (wardrobeActorIdx_ >= actorCount) wardrobeActorIdx_ = 0;

        const int presetCount = static_cast<int>(view_.undressPresets.size());
        // Tab 0 (Slots): Row 0 = Actor selector, Rows 1..10 = 10 ClothSlots
        // Tab 1 (Presets): Row 0 = Actor selector, Row 1 = Save current as preset, Rows 2.. = presets
        const int totalRows = (wardrobeTab_ == 0) ? (1 + vsu::kClothSlotCount) : (2 + presetCount);

        if (up) {
            cursor_ = (cursor_ - 1 + totalRows) % totalRows;
            clampScroll(cursor_, scroll_, totalRows);
            return;
        }
        if (down) {
            cursor_ = (cursor_ + 1) % totalRows;
            clampScroll(cursor_, scroll_, totalRows);
            return;
        }

        if (cursor_ == 0 && (left || right || select)) {
            if (actorCount > 1) {
                wardrobeActorIdx_ = (wardrobeActorIdx_ + (left ? (actorCount - 1) : 1)) % actorCount;
                updateHighlightedActorLocked();
            }
            return;
        }

        if (wardrobeTab_ == 0) {
            const int slotIdx = cursor_ - 1;
            if (slotIdx >= 0 && slotIdx < vsu::kClothSlotCount && (select || left || right)) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::TOGGLE_CLOTH_SLOT;
                cmd.intArg   = wardrobeActorIdx_;
                cmd.intValue = slotIdx;
                pushCommand(std::move(cmd));
            }
        } else {
            if (cursor_ == 1 && select) {
                UiCommand cmd{};
                cmd.type   = UiCommandType::SAVE_UNDRESS_PRESET;
                cmd.intArg = wardrobeActorIdx_;
                pushCommand(std::move(cmd));
            } else if (cursor_ >= 2) {
                const int pIdx = cursor_ - 2;
                if (pIdx >= 0 && pIdx < presetCount) {
                    if (delKey && !view_.undressPresets[static_cast<size_t>(pIdx)].builtin) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::DELETE_UNDRESS_PRESET;
                        cmd.intValue = pIdx;
                        pushCommand(std::move(cmd));
                    } else if (select) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::APPLY_UNDRESS_PRESET;
                        cmd.intArg   = wardrobeActorIdx_;
                        cmd.intValue = pIdx;
                        pushCommand(std::move(cmd));
                    }
                }
            }
        }
    }

    void handleFluidsMenuInputLocked(bool up, bool down, bool left, bool right, bool select, bool delKey, bool shiftDown) {
        const int actorCount = std::max(1, static_cast<int>(view_.actors.size()));
        if (fluidActorIdx_ >= actorCount) fluidActorIdx_ = 0;

        if (up || down) {
            const int secs[2] = {0, kFluidFirstAreaRow};
            stepCursorSection(cursor_, scroll_, kFluidRowCount, up, down, shiftDown, secs, 2);
            return;
        }
        if (cursor_ == 0) {
            if ((left || right || select) && actorCount > 1) {
                fluidActorIdx_ = (fluidActorIdx_ + (left ? (actorCount - 1) : 1)) % actorCount;
                updateHighlightedActorLocked();
            }
            return;
        }
        if (cursor_ == 1) {
            if (left || right || select) fluidAmount_ = (fluidAmount_ + (left ? 2 : 1)) % 3;
            return;
        }
        UiCommand cmd{};
        cmd.intArg = fluidActorIdx_;
        if (cursor_ == 2 || cursor_ == 3) {
            if (!select) return;
            cmd.type = UiCommandType::FLUID_CLEAR;
            if (cursor_ == 3) cmd.intArg = -1;  // everyone + ground
            cmd.intValue = -1;                  // all areas
            pushCommand(std::move(cmd));
            return;
        }
        const int area = cursor_ - kFluidFirstAreaRow;
        if (area < 0 || area >= kFluidAreaCount) return;
        cmd.intValue = kFluidAreas[area].zone;
        if (delKey || left) {
            cmd.type = UiCommandType::FLUID_CLEAR;
        } else if (select || right) {
            cmd.type   = UiCommandType::FLUID_APPLY;
            cmd.subArg = fluidAmount_;
        } else {
            return;
        }
        pushCommand(std::move(cmd));
    }

    void handlePhotoStudioMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                          bool tabPrev, bool tabNext, bool shiftDown) {
        if (tabPrev || tabNext) {
            photoStudioTab_ = (photoStudioTab_ + (tabNext ? 1 : 1)) % 2;
            cursor_ = 0;
            scroll_ = 0;
            updateHighlightedActorLocked();
            return;
        }
        const int dir = right ? +1 : (left ? -1 : 0);
        const int actorCount = std::max(1, static_cast<int>(view_.actors.size()));
        photoActorIdx_ = std::clamp(photoActorIdx_, 0, actorCount - 1);
        photoLightSlot_ = std::clamp(photoLightSlot_, 0, 2);

        if (photoStudioTab_ == 0) {
            // Tab 0: PhotoMode (Freeze-Frame, Step, Roll, DoF, Facial Override)
            constexpr int kRows = 11;
            const int secs[3] = {0, 3, 8};
            stepCursorSection(cursor_, scroll_, kRows, up, down, shiftDown, secs, 3);
            if (dir == 0 && !select) return;

            switch (cursor_) {
                case 0:  // Freeze-Frame toggle
                    pushCommand({UiCommandType::TOGGLE_PHOTOMODE});
                    break;
                case 1:  // Frame Step (-0.05s / +0.05s)
                    if (dir != 0 || select) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_STEP_FRAME;
                        cmd.floatArg = (dir < 0) ? -0.05f : +0.05f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                case 2: {  // Camera Roll (Dutch Angle)
                    UiCommand cmd{};
                    cmd.type = UiCommandType::PHOTO_ADJUST_ROLL;
                    if (select && dir == 0) {
                        cmd.boolValue = true;  // Enter resets roll to 0°
                    } else {
                        cmd.floatArg = static_cast<float>(dir) * std::clamp(view_.settings.photoModeRollStepDeg, 1.0f, 15.0f);
                    }
                    pushCommand(std::move(cmd));
                    break;
                }
                case 3: {  // Depth of Field On/Off
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 0;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 4: {  // DoF Auto-Focus On/Off
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 5: {  // Focus Distance (manual adjust)
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_SET_DOF;
                        cmd.subArg   = 2;
                        cmd.floatArg = static_cast<float>(dir) * 0.15f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 6: {  // DoF Blur Strength
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::PHOTO_SET_DOF;
                        cmd.subArg   = 3;
                        cmd.floatArg = static_cast<float>(dir) * 0.05f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 7: {  // DoF in Cinematic Director
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_DOF;
                    cmd.subArg = 4;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 8: {  // Facial Override Target Actor
                    const int d = (dir != 0) ? dir : +1;
                    photoActorIdx_ = (photoActorIdx_ + d + actorCount) % actorCount;
                    updateHighlightedActorLocked();
                    break;
                }
                case 9: {  // Manual Facial Expression Preset
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::PHOTO_SET_FACIAL;
                    cmd.intArg = photoActorIdx_;
                    cmd.subArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 10:  // Reset Roll & Facial Overrides
                    if (select) {
                        pushCommand({UiCommandType::PHOTO_RESET_ALL});
                    }
                    break;
                default:
                    break;
            }
        } else {
            // Tab 1: Studio Lighting (AutoLight Rig + 3 Custom Placeable Lights)
            constexpr int kRows = 12;
            const int secs[2] = {0, 6};
            stepCursorSection(cursor_, scroll_, kRows, up, down, shiftDown, secs, 2);
            if (dir == 0 && !select) return;

            switch (cursor_) {
                case 0: {  // AutoLight Mode (Off / Auto / Always On)
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 0;
                    cmd.intArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 1: {  // Color Temperature / Aesthetic Preset
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 1;
                    cmd.intArg = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 2: {  // AutoLight Brightness
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 2;
                        cmd.floatArg = static_cast<float>(dir) * 0.15f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 3: {  // AutoLight Range
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 3;
                        cmd.floatArg = static_cast<float>(dir) * 0.5f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 4: {  // Rim Light Strength
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_SET_AUTO;
                        cmd.subArg   = 4;
                        cmd.floatArg = static_cast<float>(dir) * 0.10f;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 5: {  // Intimate / Scene Fill Toggle
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_SET_AUTO;
                    cmd.subArg = 5;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 6: {  // Custom Light Slot (1..3): Left/Right selects slot, Enter toggles ON/OFF
                    if (dir != 0) {
                        photoLightSlot_ = (photoLightSlot_ + dir + 3) % 3;
                    } else if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = photoLightSlot_;
                        cmd.subArg = 0;  // toggle
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 7: {  // Place Selected Custom Light at Camera
                    if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = photoLightSlot_;
                        cmd.subArg = 1;  // place at camera
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 8: {  // Snap Selected Light to Face (Enter/Left) or Scene Center (Right)
                    UiCommand cmd{};
                    cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                    cmd.intArg = photoLightSlot_;
                    cmd.subArg = (right) ? 3 : 2;  // 2=face, 3=center
                    pushCommand(std::move(cmd));
                    break;
                }
                case 9: {  // Selected Light Color Preset
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::LIGHT_CUSTOM_OP;
                    cmd.intArg   = photoLightSlot_;
                    cmd.subArg   = 4;
                    cmd.intValue = (dir != 0) ? dir : +1;
                    pushCommand(std::move(cmd));
                    break;
                }
                case 10: {  // Selected Light Brightness & Range (Left/Right brightness; Shift+Left/Right range)
                    if (dir != 0) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg   = photoLightSlot_;
                        cmd.subArg   = shiftDown ? 6 : 5;
                        cmd.floatArg = static_cast<float>(dir) * (shiftDown ? 0.5f : 0.2f);
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                case 11: {  // Reset All Custom Lights
                    if (select) {
                        UiCommand cmd{};
                        cmd.type   = UiCommandType::LIGHT_CUSTOM_OP;
                        cmd.intArg = 0;
                        cmd.subArg = 7;
                        pushCommand(std::move(cmd));
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }

    void handleAlignMenuInputLocked(bool up, bool down, bool left, bool right, bool select, bool shiftDown) {
        // Target 0 = All Actors (Whole Scene): 0=Target, 1=Step, 2=X, 3=Y, 4=Z, 5=Rot, 6=Reset Scene, 7=Copy to stages, 8=Save
        // Target 1..N = Actor 0..N-1:          0=Target, 1=Step, 2=X, 3=Y, 4=Z, 5=Rot, 6=Tilt Fwd, 7=Tilt Side,
        //                                     8=Scale, 9=SoS Bend, 10=Reset, 11=Copy to stages, 12=Save
        const int actorCount  = std::max(1, static_cast<int>(view_.alignSlots.size()));
        const int targetCount = actorCount + 1;  // 0 = Whole Scene, 1..actorCount = per-actor
        alignActorIdx_ = std::clamp(alignActorIdx_, 0, targetCount - 1);
        alignStepIdx_  = std::clamp(alignStepIdx_, 0, kAlignStepCount - 1);

        const bool wholeScene = (alignActorIdx_ == 0);
        const int kCount      = wholeScene ? 9 : 13;
        const int secs[2]     = {0, wholeScene ? 6 : 10};
        stepCursorSection(cursor_, scroll_, kCount, up, down, shiftDown, secs, 2);

        const int dir = right ? +1 : (left ? -1 : 0);

        if (cursor_ == 0 && (dir != 0 || select)) {
            const int d = (dir != 0) ? dir : +1;
            alignActorIdx_ = (alignActorIdx_ + d + targetCount) % targetCount;
            const int newCount = (alignActorIdx_ == 0) ? 9 : 13;
            if (cursor_ >= newCount) cursor_ = newCount - 1;
            updateHighlightedActorLocked();
        } else if (cursor_ == 1 && (dir != 0 || select)) {
            const int d = (dir != 0) ? dir : +1;
            alignStepIdx_ = (alignStepIdx_ + d + kAlignStepCount) % kAlignStepCount;
        } else if (wholeScene) {
            if (cursor_ >= 2 && cursor_ <= 5 && dir != 0) {
                const int axis = cursor_ - 2;  // 0=Left/Right, 1=Fwd/Back, 2=Up/Down, 3=Rot
                float step = (axis == 3) ? kAlignRotSteps[alignStepIdx_] : kAlignPosSteps[alignStepIdx_];
                if (shiftDown) step *= (axis == 3) ? 2.0f : 5.0f;
                UiCommand cmd;
                cmd.type     = UiCommandType::SCENE_SHIFT;
                cmd.subArg   = axis;
                cmd.floatArg = step * static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 6 && select) {
                pushCommand({UiCommandType::SCENE_SHIFT_RESET});
            } else if (cursor_ == 7 && select) {
                pushCommand({UiCommandType::ALIGN_COPY_STAGES, -1});
            } else if (cursor_ == 8 && select) {
                pushCommand({UiCommandType::ALIGN_SAVE});
            }
        } else {
            const int slot = alignActorIdx_ - 1;
            if (cursor_ >= 2 && cursor_ <= 8 && dir != 0) {
                const int  axis  = kAlignRowAxis[cursor_ - 2];
                const bool isDeg = (axis == 3 || axis == 6 || axis == 7);
                float step = kAlignPosSteps[alignStepIdx_];
                if (isDeg) step = kAlignRotSteps[alignStepIdx_];
                if (axis == 4) step = kAlignSclSteps[alignStepIdx_];
                if (shiftDown) step *= (isDeg || axis == 4) ? 2.0f : 5.0f;
                UiCommand cmd;
                cmd.type     = UiCommandType::ALIGN_ADJUST;
                cmd.intArg   = slot;
                cmd.subArg   = axis;
                cmd.floatArg = step * static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 9 && dir != 0) {
                UiCommand cmd;
                cmd.type     = UiCommandType::ALIGN_ADJUST;
                cmd.intArg   = slot;
                cmd.subArg   = 5;  // 5=SoS Bend (step 1, range -10..+9)
                cmd.floatArg = static_cast<float>(dir);
                pushCommand(std::move(cmd));
            } else if (cursor_ == 10 && select) {
                pushCommand({UiCommandType::ALIGN_RESET, slot});
            } else if (cursor_ == 11 && select) {
                pushCommand({UiCommandType::ALIGN_COPY_STAGES, slot});
            } else if (cursor_ == 12 && select) {
                pushCommand({UiCommandType::ALIGN_SAVE});
            }
        }
    }

    void handleSearchTypingKeyLocked(DWORD vk) {
        if (vk == VK_ESCAPE || vk == VK_RETURN) {
            setSearchTypingLocked(false);
            return;
        }

        if (vk == VK_DELETE) {
            if (searchQueryLen_ > 0) {
                clearSearchQueryLocked();
            }
            return;
        }

        if (vk == VK_BACK) {
            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrlDown) {
                if (searchQueryLen_ > 0) {
                    clearSearchQueryLocked();
                }
            } else if (searchQueryLen_ > 0) {
                --searchQueryLen_;
                searchQuery_[searchQueryLen_] = '\0';
                cursor_       = 0;
                scroll_       = 0;
                searchCursor_ = 0;
                searchScroll_ = 0;
            }
            return;
        }

        // Allow scrolling filtered results even while typing
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
            const auto filtered = filterSearchRowsLocked();
            const int total = static_cast<int>(filtered.size());
            if (total > 0) {
                if (vk == VK_PRIOR) {
                    cursor_ = std::max(0, cursor_ - kMaxVisibleRows);
                    scroll_ = std::max(0, scroll_ - kMaxVisibleRows);
                    clampScroll(cursor_, scroll_, total);
                } else if (vk == VK_NEXT) {
                    cursor_ = std::min(total - 1, cursor_ + kMaxVisibleRows);
                    scroll_ = std::min(std::max(0, total - kMaxVisibleRows), scroll_ + kMaxVisibleRows);
                    clampScroll(cursor_, scroll_, total);
                } else {
                    stepCursor(cursor_, scroll_, total, vk == VK_UP, vk == VK_DOWN);
                }
            } else {
                cursor_ = 0;
                scroll_ = 0;
            }
            searchCursor_ = cursor_;
            searchScroll_ = scroll_;
            return;
        }

        // Map printable ASCII: A-Z, 0-9, space, '-', '_'
        char ch = 0;
        if (vk >= 'A' && vk <= 'Z') {
            ch = static_cast<char>(vk - 'A' + 'a');
        } else if (vk >= '0' && vk <= '9') {
            ch = static_cast<char>(vk);
        } else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
            ch = static_cast<char>('0' + (vk - VK_NUMPAD0));
        } else if (vk == VK_SPACE) {
            ch = ' ';
        } else if (vk == VK_OEM_MINUS) {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            ch = shiftDown ? '_' : '-';
        } else if (vk == VK_SUBTRACT) {
            ch = '-';
        }

        if (ch != 0 && searchQueryLen_ < kSearchQueryMaxLen) {
            searchQuery_[searchQueryLen_++] = ch;
            searchQuery_[searchQueryLen_]   = '\0';
            cursor_       = 0;
            scroll_       = 0;
            searchCursor_ = 0;
            searchScroll_ = 0;
        }
    }

    void handleSearchMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                     bool packPrev, bool packNext,
                                     bool pageUp, bool pageDown, bool jumpHome, bool jumpEnd,
                                     bool shiftDown, bool quickAdd, bool queueUndo, bool preview) {
        if (queueUndo && searchQueueTarget_ != kSeqEditNone) {
            UiCommand cmd{};
            cmd.type   = UiCommandType::SEQ_QUEUE_UNDO;
            cmd.intArg = searchQueueTarget_;
            pushCommand(std::move(cmd));
            return;
        }

        if (packPrev || packNext) {
            const int nPacks = view_.availablePacks ? static_cast<int>(view_.availablePacks->size()) : 1;
            if (nPacks > 1) {
                searchPackIdx_     = (searchPackIdx_ + (packNext ? 1 : -1) + nPacks) % nPacks;
                searchExpandedIdx_ = -1;
                resetSearchListLocked();
            }
            return;
        }

        if (left || right) {
            constexpr int nCat = static_cast<int>(SceneCategory::COUNT);
            int cur = static_cast<int>(searchCategory_);
            cur = (cur + (right ? 1 : -1) + nCat) % nCat;
            searchCategory_    = static_cast<SceneCategory>(cur);
            searchExpandedIdx_ = -1;
            resetSearchListLocked();
            return;
        }

        const auto filtered = filterSearchRowsLocked();
        const int total = static_cast<int>(filtered.size());

        if (total > 0) {
            if (jumpHome) {
                cursor_ = 0;
                scroll_ = 0;
            } else if (jumpEnd) {
                cursor_ = total - 1;
                clampScroll(cursor_, scroll_, total);
            } else if (pageUp) {
                cursor_ = std::max(0, cursor_ - kMaxVisibleRows);
                scroll_ = std::max(0, scroll_ - kMaxVisibleRows);
                clampScroll(cursor_, scroll_, total);
            } else if (pageDown) {
                cursor_ = std::min(total - 1, cursor_ + kMaxVisibleRows);
                scroll_ = std::min(std::max(0, total - kMaxVisibleRows), scroll_ + kMaxVisibleRows);
                clampScroll(cursor_, scroll_, total);
            } else {
                stepCursor(cursor_, scroll_, total, up, down);
            }
        } else {
            cursor_ = 0;
            scroll_ = 0;
        }
        searchCursor_ = cursor_;
        searchScroll_ = scroll_;

        if (cursor_ >= 0 && cursor_ < total) {
            const SceneEntryView* picked = filtered[static_cast<size_t>(cursor_)];
            const bool queueMode = (searchQueueTarget_ != kSeqEditNone);
            if ((queueMode && select) || quickAdd) {
                UiCommand cmd{};
                cmd.type     = UiCommandType::SEQ_QUEUE_ADD;
                cmd.intArg   = queueMode ? searchQueueTarget_ : kSeqEditDraft;
                cmd.strArg   = picked->sceneId;
                cmd.intValue = (shiftDown && picked->stage == SceneStage::FIRST && picked->seqLen >= 2) ? 1 : 0;
                pushCommand(std::move(cmd));
                return;
            }
            if (queueMode && preview && view_.sceneActive) {
                UiCommand cmd{};
                cmd.type   = UiCommandType::JUMP_TO_SCENE;
                cmd.strArg = picked->sceneId;
                pushCommand(std::move(cmd));
                return;
            }
            if (!queueMode && select) {
                UiCommand cmd{};
                cmd.type   = UiCommandType::JUMP_TO_SCENE;
                cmd.strArg = picked->sceneId;
                pushCommand(std::move(cmd));
                if (view_.sceneActive) {
                    setPanelLocked(UiPanel::SCENE_MENU);
                }
                // When idle, stay in SEARCH_MENU until setViewState observes sceneActive==true
                // (so missing-NPC toasts don't drop the user into an empty SCENE_MENU).
            }
        }
    }

    void handleFurnitureMenuInputLocked(bool up, bool down, bool select) {
        // Row 0: Ground, Rows 1..N: nearbyFurniture, Last row: Rescan
        const int nFurn = static_cast<int>(view_.nearbyFurniture.size());
        const int total = nFurn + 2;
        stepCursor(cursor_, scroll_, total, up, down);

        if (!select) return;
        if (cursor_ == 0) {
            pushCommand({UiCommandType::SELECT_FURNITURE, -1});
            panel_ = view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::HUD_ONLY;
        } else if (cursor_ <= nFurn) {
            const int spotIdx = view_.nearbyFurniture[static_cast<size_t>(cursor_ - 1)].spotIndex;
            pushCommand({UiCommandType::SELECT_FURNITURE, spotIdx});
            panel_ = view_.sceneActive ? UiPanel::SCENE_MENU : UiPanel::HUD_ONLY;
        } else {
            pushCommand({UiCommandType::SCAN_FURNITURE});
        }
    }

    void handleSettingsMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                       bool tabPrev, bool tabNext, bool shiftDown) {
        if (tabPrev || tabNext) {
            constexpr int nTabs = static_cast<int>(SettingsTab::COUNT);
            int cur = static_cast<int>(settingsTab_);
            cur = (cur + (tabNext ? 1 : -1) + nTabs) % nTabs;
            settingsTab_ = static_cast<SettingsTab>(cur);
            cursor_ = 0;
            scroll_ = 0;
            return;
        }

        int itemCount = 0;
        const SettingItemDesc* items = settingsTabItems(settingsTab_, itemCount);
        const int totalRows = itemCount + 2;  // +2 footer actions: Save INI, Reset Defaults

        const int secs[2] = {0, itemCount};
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, 2);
        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;

        OStimConfig& c = view_.settings;

        if (cursor_ == itemCount) {
            if (select) {
                pushSaveConfigLocked();
            }
            return;
        }
        if (cursor_ == itemCount + 1) {
            if (select) {
                c.resetGameplayDefaults();
                i18n::applyConfigLanguage(c.language);
                pushSaveConfigLocked();
            }
            return;
        }

        if (cursor_ < 0 || cursor_ >= itemCount) return;
        const SettingItemDesc& desc = items[cursor_];

        if (desc.kind == SettingKind::Language) {
            const int curOpt  = i18n::configCodeToOptionIndex(c.language);
            const int d       = (dir != 0) ? dir : +1;
            const int nextOpt = (curOpt + d + i18n::kLangOptionCount) % i18n::kLangOptionCount;
            std::snprintf(c.language, sizeof(c.language), "%s", i18n::optionIndexToConfigCode(nextOpt));
            i18n::applyConfigLanguage(c.language);
            pushSaveConfigLocked();
            return;
        } else if (desc.kind == SettingKind::VsuMode && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            int curVal = std::clamp(c.*(desc.iField), 0, 2);
            c.*(desc.iField) = (curVal + d + 3) % 3;
        } else if (desc.kind == SettingKind::IntAutoCount && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int lo = static_cast<int>(std::lround(desc.minVal));
            const int hi = static_cast<int>(std::lround(desc.maxVal));
            int curVal = std::clamp(c.*(desc.iField), lo, hi);
            const int stepI = std::max(1, static_cast<int>(std::lround(desc.step)));
            c.*(desc.iField) = std::clamp(curVal + d * stepI, lo, hi);
        } else if (desc.kind == SettingKind::VoicePackFemale || desc.kind == SettingKind::VoicePackMale) {
            const bool isFem = (desc.kind == SettingKind::VoicePackFemale);
            const auto& opts = isFem ? view_.voicePacksFemale : view_.voicePacksMale;
            std::string& field = isFem ? c.voicePackFemale : c.voicePackMale;
            if (opts.size() <= 1) {
                field = opts.empty() ? "default" : opts[0];
            } else {
                int curIdx = 0;
                for (int oi = 0; oi < static_cast<int>(opts.size()); ++oi) {
                    if (_stricmp(opts[static_cast<size_t>(oi)].c_str(), field.c_str()) == 0) {
                        curIdx = oi;
                        break;
                    }
                }
                const int d = (dir != 0) ? dir : +1;
                const int n = static_cast<int>(opts.size());
                const int nextIdx = (curIdx + d + n) % n;
                field = opts[static_cast<size_t>(nextIdx)];
            }
        } else if (desc.kind == SettingKind::GamepadMenuChord && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int n = gamepad::kChordCount;
            const int curVal = std::clamp(c.*(desc.iField), 0, n - 1);
            c.*(desc.iField) = (curVal + d + n) % n;
        } else if (desc.kind == SettingKind::GamepadEndScene && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int n = gamepad::kEndBindCount;
            const int curVal = std::clamp(c.*(desc.iField), 0, n - 1);
            c.*(desc.iField) = (curVal + d + n) % n;
        } else if (desc.kind == SettingKind::GamepadSpeedBind && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int n = gamepad::kSpeedPresetCount;
            const int curVal = std::clamp(c.*(desc.iField), 0, n - 1);
            c.*(desc.iField) = (curVal + d + n) % n;
        } else if (desc.kind == SettingKind::GamepadActionBind && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int n = gamepad::kBindCount;
            const int curVal = std::clamp(c.*(desc.iField), 0, n - 1);
            c.*(desc.iField) = (curVal + d + n) % n;
        } else if (desc.kind == SettingKind::GamepadQuickAlign && desc.iField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const int n = gamepad::kQuickAlignCount;
            const int curVal = std::clamp(c.*(desc.iField), 0, n - 1);
            c.*(desc.iField) = (curVal + d + n) % n;
        } else if (desc.kind == SettingKind::Bool && desc.bField != nullptr) {
            c.*(desc.bField) = !(c.*(desc.bField));
        } else if (desc.fField != nullptr) {
            const int d = (dir != 0) ? dir : +1;
            const float nextVal = std::clamp(c.*(desc.fField) + desc.step * static_cast<float>(d),
                                             desc.minVal, desc.maxVal);
            // Snap cleanly to step increments to avoid floating-point drift (e.g. 0.30000004)
            const float snapped = std::round((nextVal - desc.minVal) / desc.step) * desc.step + desc.minVal;
            c.*(desc.fField) = std::clamp(snapped, desc.minVal, desc.maxVal);
        } else {
            return;
        }

        UiCommand cmd;
        cmd.type          = UiCommandType::APPLY_SETTINGS;
        cmd.configPayload = c;
        pushCommand(std::move(cmd));
    }

    // ---- APPEARANCE_MENU Helpers & Input Handler ----
    enum class AppRowKind : uint8_t {
        Actor = 0,
        Nipples,
        Areolas,
        Genitals,
        GenitalPack,
        PubicHair,
        BodyMorphs,
        Remember,
        Preset,
        SaveNewPreset,
        OverwritePreset,
        DeletePreset,
        ApplyAllGender,
    };

    static int buildAppearanceRows(bool isFemale, bool hasApplyAll, AppRowKind outRows[13]) {
        int n = 0;
        outRows[n++] = AppRowKind::Actor;
        if (isFemale) {
            outRows[n++] = AppRowKind::Nipples;
            outRows[n++] = AppRowKind::Areolas;
            outRows[n++] = AppRowKind::Genitals;
            outRows[n++] = AppRowKind::GenitalPack;
            outRows[n++] = AppRowKind::PubicHair;
        } else {
            outRows[n++] = AppRowKind::Genitals;
            outRows[n++] = AppRowKind::PubicHair;
        }
        outRows[n++] = AppRowKind::BodyMorphs;
        outRows[n++] = AppRowKind::Remember;
        outRows[n++] = AppRowKind::Preset;
        outRows[n++] = AppRowKind::SaveNewPreset;
        outRows[n++] = AppRowKind::OverwritePreset;
        outRows[n++] = AppRowKind::DeletePreset;
        if (hasApplyAll) {
            outRows[n++] = AppRowKind::ApplyAllGender;
        }
        return n;
    }

    static int countSameGenderActors(const UiViewState& st, bool isFemale) {
        if (!st.sceneActive) return 0;
        int cnt = 0;
        for (const auto& a : st.actors) {
            if (a.isFemale == isFemale) ++cnt;
        }
        return cnt;
    }

    static const char* appearancePresetLabel(const AppearancePreset& p) {
        using i18n::Str;
        using i18n::tr;
        if (p.builtin) {
            switch (p.builtinId) {
                case 0:  return tr(Str::AppPresetDefault);
                case 1:  return tr(Str::AppPresetSmooth);
                case 2:  return tr(Str::AppPresetNatural);
                case 3:  return tr(Str::AppPresetFull);
                default: break;
            }
        }
        return p.name.c_str();
    }

    static const char* femaleAreolaLabel(int style, bool isPlayer) {
        using i18n::Str;
        using i18n::tr;
        switch (style) {
            case -1: return tr(isPlayer ? Str::AppAreolaNativeLucia : Str::AppAreolaAutoSkin);
            case 0:  return tr(Str::AppAreola0);
            case 1:  return tr(Str::AppAreola1);
            case 2:  return tr(Str::AppAreola2);
            case 3:  return tr(Str::AppAreola3);
            case 4:  return tr(Str::AppAreola4);
            case 5:  return tr(Str::AppAreola5);
            default: return tr(Str::AppAreolaAutoSkin);
        }
    }

    static const char* femalePackLabel(int pack, bool isPlayer) {
        using i18n::Str;
        using i18n::tr;
        if (isPlayer) return tr(Str::AppPackNativeLucia);
        switch (pack) {
            case -1: return tr(Str::AppPackAuto);
            case 0:  return tr(Str::AppPack1);
            case 1:  return tr(Str::AppPack2);
            case 2:  return tr(Str::AppPack3);
            default: return tr(Str::AppPackAuto);
        }
    }

    static const char* pubicStyleLabel(bool isFemale, int style) {
        using i18n::Str;
        using i18n::tr;
        if (isFemale) {
            switch (style) {
                case -1: return tr(Str::AppPubicAuto);
                case 0:  return tr(Str::AppPubicShaved);
                case 1:  return tr(Str::AppPubicLight);
                case 2:  return tr(Str::AppPubic3D1);
                case 3:  return tr(Str::AppPubic3D2);
                default: return tr(Str::AppPubicAuto);
            }
        }
        switch (style) {
            case -1: return tr(Str::AppPubicAuto);
            case 0:  return tr(Str::AppPubicShaved);
            case 1:  return tr(Str::AppPubic3D1);
            case 2:  return tr(Str::AppPubic3D2);
            default: return tr(Str::AppPubicAuto);
        }
    }

    void handleAppearanceMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                         bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene     = view_.sceneActive && !view_.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(view_.actors.size()) : 2;
        appTargetIdx_          = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));

        auto resolveTarget = [&](bool& outFemale, bool& outPlayer, bool& outHasApplyAll,
                                 FemaleAppearance& outFem, MaleAppearance& outMale, int& outTargetSlot) {
            if (inScene) {
                const ActorHudView& a = view_.actors[static_cast<size_t>(appTargetIdx_)];
                outFemale      = a.isFemale;
                outPlayer      = a.isPlayer;
                outHasApplyAll = (countSameGenderActors(view_, a.isFemale) >= 2);
                outFem         = a.femaleApp;
                outMale        = a.maleApp;
                outTargetSlot  = appTargetIdx_;
            } else {
                outFemale      = (appTargetIdx_ == 0);
                outPlayer      = false;
                outHasApplyAll = false;
                outFem         = view_.defaultFemale;
                outMale        = view_.defaultMale;
                outTargetSlot  = outFemale ? -1 : -2;
            }
        };

        auto switchTarget = [&](int delta) {
            if (targetCount > 1) {
                appTargetIdx_ = (appTargetIdx_ + delta + targetCount) % targetCount;
            }
            updateHighlightedActorLocked();
            bool f = true, pl = false, applyAll = false;
            FemaleAppearance fa{};
            MaleAppearance   ma{};
            int slot = -1;
            resolveTarget(f, pl, applyAll, fa, ma, slot);
            AppRowKind tmpRows[13];
            const int newTotal = buildAppearanceRows(f, applyAll, tmpRows);
            clampScroll(cursor_, scroll_, newTotal);
        };

        // Q/E (or LB/RB) switches character/gender from ANY row
        if (targetPrev || targetNext) {
            switchTarget(targetNext ? +1 : -1);
            return;
        }

        bool isFemale = true, isPlayer = false, hasApplyAll = false;
        FemaleAppearance femApp{};
        MaleAppearance   maleApp{};
        int targetSlot = -1;
        resolveTarget(isFemale, isPlayer, hasApplyAll, femApp, maleApp, targetSlot);

        AppRowKind rows[13];
        const int totalRows = buildAppearanceRows(isFemale, hasApplyAll, rows);
        int secs[3] = {0, 0, 0};
        int nSecs = 1;
        for (int i = 1; i < totalRows && nSecs < 3; ++i) {
            if (rows[i] == AppRowKind::Remember || rows[i] == AppRowKind::ApplyAllGender) {
                secs[nSecs++] = i;
            }
        }
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, nSecs);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= totalRows) return;

        const AppRowKind row = rows[cursor_];

        auto commitActorAppearance = [&]() {
            femApp.clamp();
            maleApp.clamp();
            if (inScene) {
                view_.actors[static_cast<size_t>(appTargetIdx_)].femaleApp = femApp;
                view_.actors[static_cast<size_t>(appTargetIdx_)].maleApp   = maleApp;
                if (view_.rememberAppearance) {
                    if (isFemale) view_.defaultFemale = femApp;
                    else          view_.defaultMale   = maleApp;
                }
            } else {
                if (isFemale) view_.defaultFemale = femApp;
                else          view_.defaultMale   = maleApp;
            }
            UiCommand cmd{};
            cmd.type     = UiCommandType::SET_ACTOR_APPEARANCE;
            cmd.intValue = targetSlot;
            cmd.femApp   = femApp;
            cmd.maleApp  = maleApp;
            pushCommand(std::move(cmd));
        };

        // Combine edited gender with current default of the other gender so saved presets are complete
        auto buildCompletePresetPayload = [&](FemaleAppearance& outF, MaleAppearance& outM) {
            outF = isFemale ? femApp : view_.defaultFemale;
            outM = isFemale ? view_.defaultMale : maleApp;
            outF.clamp();
            outM.clamp();
        };

        const int nPresets = static_cast<int>(view_.appearancePresets.size());
        if (nPresets > 0) {
            selectedPresetIdx_ = std::clamp(selectedPresetIdx_, 0, nPresets - 1);
        } else {
            selectedPresetIdx_ = 0;
        }

        switch (row) {
            case AppRowKind::Actor:
                switchTarget((dir != 0) ? dir : +1);
                break;

            case AppRowKind::Nipples:
                femApp.nipples = !femApp.nipples;
                commitActorAppearance();
                break;

            case AppRowKind::Areolas: {
                const int d = (dir != 0) ? dir : +1;
                // Cycle -1 .. 5 (7 values)
                int idx = (femApp.areolaStyle + 1 + d + 7) % 7;
                femApp.areolaStyle = idx - 1;
                commitActorAppearance();
                break;
            }

            case AppRowKind::Genitals:
                if (isFemale) femApp.genitals = !femApp.genitals;
                else          maleApp.genitals = !maleApp.genitals;
                commitActorAppearance();
                break;

            case AppRowKind::GenitalPack:
                if (isFemale && !isPlayer) {
                    const int d = (dir != 0) ? dir : +1;
                    // Cycle -1 .. 2 (4 values)
                    int idx = (femApp.genitalPack + 1 + d + 4) % 4;
                    femApp.genitalPack = idx - 1;
                    commitActorAppearance();
                }
                break;

            case AppRowKind::PubicHair: {
                const int d = (dir != 0) ? dir : +1;
                if (isFemale) {
                    // Cycle -1 .. 3 (5 values)
                    int idx = (femApp.pubicStyle + 1 + d + 5) % 5;
                    femApp.pubicStyle = idx - 1;
                } else {
                    // Cycle -1 .. 2 (4 values)
                    int idx = (maleApp.pubicStyle + 1 + d + 4) % 4;
                    maleApp.pubicStyle = idx - 1;
                }
                commitActorAppearance();
                break;
            }

            case AppRowKind::BodyMorphs:
                if (select) {
                    setPanelLocked(UiPanel::BODY_MORPH_MENU);
                }
                break;

            case AppRowKind::Remember: {
                view_.rememberAppearance = !view_.rememberAppearance;
                UiCommand cmd{};
                cmd.type      = UiCommandType::SET_REMEMBER_APPEARANCE;
                cmd.boolValue = view_.rememberAppearance;
                pushCommand(std::move(cmd));
                break;
            }

            case AppRowKind::Preset:
                if (nPresets > 0) {
                    if (dir != 0) {
                        selectedPresetIdx_ = (selectedPresetIdx_ + dir + nPresets) % nPresets;
                    } else if (select) {
                        UiCommand cmd{};
                        cmd.type      = UiCommandType::APPLY_APPEARANCE_PRESET;
                        cmd.intValue  = selectedPresetIdx_;
                        cmd.intValue2 = targetSlot;
                        pushCommand(std::move(cmd));
                    }
                }
                break;

            case AppRowKind::SaveNewPreset:
                if (select) {
                    UiCommand cmd{};
                    cmd.type = UiCommandType::SAVE_NEW_APPEARANCE_PRESET;
                    buildCompletePresetPayload(cmd.femApp, cmd.maleApp);
                    appSelectNewestPreset_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::OverwritePreset:
                if (select && nPresets > 0 && !view_.appearancePresets[static_cast<size_t>(selectedPresetIdx_)].builtin) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::OVERWRITE_APPEARANCE_PRESET;
                    cmd.intValue = selectedPresetIdx_;
                    buildCompletePresetPayload(cmd.femApp, cmd.maleApp);
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::DeletePreset:
                if (select && nPresets > 0 && !view_.appearancePresets[static_cast<size_t>(selectedPresetIdx_)].builtin) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_APPEARANCE_PRESET;
                    cmd.intValue = selectedPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case AppRowKind::ApplyAllGender:
                if (select && inScene) {
                    UiCommand cmd{};
                    cmd.type      = UiCommandType::APPLY_APPEARANCE_TO_GENDER;
                    cmd.boolValue = isFemale;
                    cmd.femApp    = femApp;
                    cmd.maleApp   = maleApp;
                    pushCommand(std::move(cmd));
                }
                break;
        }
    }

    // ---- BODY_MORPH_MENU (Advanced Appearance: Basic + All 36 Native Body Morphs) ----
    struct BodyMorphRowDesc {
        int         channelIdx;  // 0..35 (kBodyMorphChannels index), or -1 for Reset
        const char* labelRu;
        const char* labelEn;
    };

    static constexpr int kBodyMorphTotalRows    = 38;  // 36 native controls + 1 direct breast lift + 1 reset
    static constexpr int kBodyMorphSectionCount = 8;
    static constexpr int kBodyMorphSections[kBodyMorphSectionCount] = {
        0,   // Базовые (7)
        7,   // Грудь — продвин. (6)
        13,  // Таз и ягодицы (5)
        18,  // Живот и талия (3)
        21,  // Ноги (4)
        25,  // Руки и плечи (8)
        33,  // Спина и шея (4)
        37,  // Сброс (1)
    };

    static const char* bodyMorphSectionName(int rowIdx, bool ru) {
        if (rowIdx < 7)  return ru ? "Базовые"           : "Basic";
        if (rowIdx < 13) return ru ? "Грудь (продвин.)"  : "Breasts (Adv.)";
        if (rowIdx < 18) return ru ? "Таз и ягодицы"     : "Hips & Butt";
        if (rowIdx < 21) return ru ? "Живот и талия"     : "Belly & Waist";
        if (rowIdx < 25) return ru ? "Ноги"              : "Legs";
        if (rowIdx < 33) return ru ? "Руки и плечи"      : "Arms & Shoulders";
        if (rowIdx < 37) return ru ? "Спина и шея"       : "Back & Neck";
        return ru ? "Сброс" : "Reset";
    }

    static bool isBodyMorphSectionStart(int rowIdx) {
        for (int s = 1; s < kBodyMorphSectionCount; ++s) {
            if (kBodyMorphSections[s] == rowIdx) return true;
        }
        return false;
    }

    static const BodyMorphRowDesc* bodyMorphRows() {
        static constexpr BodyMorphRowDesc kRows[kBodyMorphTotalRows] = {
            // 0..6: Базовые настройки (Basic)
            {0,  "Размер груди",           "Breast Size"},
            {1,  "Высота посадки груди",   "Breast Height"},
            {kBreastLiftChannelIdx, "Подтяжка груди (лифт)", "Breast Lift (Perky)"},
            {13, "Ширина таза / бёдер",    "Hip Width"},
            {17, "Размер ягодиц",          "Butt Size"},
            {11, "Талия (бока)",           "Waist / Love Handles"},
            {8,  "Живот",                  "Belly Fat"},
            // 6..11: Грудь — продвинутые (Breasts & Chest)
            {2,  "Расстояние груди",       "Breast Spacing"},
            {3,  "Округлость груди",       "Breast Roundness"},
            {4,  "Ложбинка (декольте)",    "Cleavage"},
            {5,  "Высота грудной клетки",  "Chest Height"},
            {6,  "Жир грудной клетки",     "Chest Fat"},
            {7,  "Мышцы груди",            "Chest Muscle"},
            // 12..16: Таз и ягодицы (Hips & Butt)
            {14, "Высота бёдер",           "Hip Height"},
            {15, "Жир таза / бёдер",       "Hip Fat"},
            {16, "Мышцы таза",             "Hip Muscle"},
            {18, "Жир ягодиц",             "Butt Fat"},
            {19, "Мышцы ягодиц",           "Butt Muscle"},
            // 17..19: Живот и талия (Belly & Waist)
            {10, "Округлость живота",      "Belly Roundness"},
            {9,  "Пресс (мышцы живота)",   "Belly Muscle"},
            {12, "Мышцы боков",            "Love Handles Muscle"},
            // 20..23: Ноги (Legs)
            {20, "Жир бёдер (ног)",        "Thigh Fat"},
            {21, "Мышцы бёдер (ног)",      "Thigh Muscle"},
            {22, "Жир икр",                "Calf Fat"},
            {23, "Мышцы икр",              "Calf Muscle"},
            // 24..31: Руки и плечи (Arms & Shoulders)
            {24, "Жир плеч",               "Shoulder Fat"},
            {25, "Мышцы плеч",             "Shoulder Muscle"},
            {26, "Жир верха рук",          "Upper Arm Fat"},
            {27, "Мышцы верха рук",        "Upper Arm Muscle"},
            {28, "Бицепс",                 "Biceps"},
            {29, "Трицепс",                "Triceps"},
            {30, "Жир предплечий",         "Forearm Fat"},
            {31, "Мышцы предплечий",       "Forearm Muscle"},
            // 32..35: Спина и шея (Back & Neck)
            {32, "Жир спины",              "Back Fat"},
            {33, "Мышцы спины",            "Back Muscle"},
            {34, "Жир шеи",                "Neck Fat"},
            {35, "Мышцы шеи",              "Neck Muscle"},
            // 36: Сброс
            {-1, "Сбросить форму",         "Reset Body Morphs"},
        };
        return kRows;
    }

    void handleBodyMorphMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                        bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene     = view_.sceneActive && !view_.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(view_.actors.size()) : 1;
        appTargetIdx_          = std::clamp(appTargetIdx_, 0, std::max(0, targetCount - 1));

        if (inScene && (targetPrev || targetNext) && targetCount > 1) {
            appTargetIdx_ = (appTargetIdx_ + (targetNext ? +1 : -1) + targetCount) % targetCount;
            updateHighlightedActorLocked();
            return;
        }

        stepCursorSection(cursor_, scroll_, kBodyMorphTotalRows, up, down, shiftDown,
                          kBodyMorphSections, kBodyMorphSectionCount);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= kBodyMorphTotalRows) return;

        const int targetSlot = inScene ? appTargetIdx_ : -1;  // -1 = player ped outside scene
        const BodyMorphRowDesc& desc = bodyMorphRows()[cursor_];
        float* targetMorphs = inScene
            ? view_.actors[static_cast<size_t>(appTargetIdx_)].bodyMorphs
            : view_.playerBodyMorphs;

        if (desc.channelIdx < 0) {
            if (select) {
                for (int i = 0; i < kBodyMorphChannelCount; ++i) {
                    targetMorphs[i] = 0.0f;
                }
                UiCommand cmd{};
                cmd.type     = UiCommandType::SET_ACTOR_BODY_MORPH;
                cmd.intValue = targetSlot;
                cmd.subArg   = -1;
                cmd.floatArg = 0.0f;
                pushCommand(std::move(cmd));
            }
            return;
        }

        if (dir == 0) return;
        const float step = shiftDown ? 0.20f : 0.05f;
        const float curVal = targetMorphs[desc.channelIdx];
        float nextVal = std::clamp(curVal + step * static_cast<float>(dir), -2.0f, 2.0f);
        nextVal = std::round(nextVal * 20.0f) / 20.0f;
        if (std::fabs(nextVal) < 0.001f) nextVal = 0.0f;
        targetMorphs[desc.channelIdx] = nextVal;

        UiCommand cmd{};
        cmd.type     = UiCommandType::SET_ACTOR_BODY_MORPH;
        cmd.intValue = targetSlot;
        cmd.subArg   = desc.channelIdx;
        cmd.floatArg = nextVal;
        pushCommand(std::move(cmd));
    }

    // ---- ACTORS_MENU Helpers & Input Handler ----
    enum class ActorsRowKind : uint8_t {
        CastPreset = 0,
        ApplyCastPreset,
        SaveCastPreset,
        RenameCastPreset,
        DeleteCastPreset,
        SceneChar,
        ActorVoiceVol,
        ActorErection,
        Save1to1,
        SavePlayer1to1,
        RemoveFromScene,
        ReturnPlayer,
        SavedChar,
        ToggleSavedGender,
        ReplaceSelected,
        AddToScene,
        RenameSaved,
        DeleteSaved,
    };

    static int buildActorsRows(bool inScene, bool playerHidden, bool selIsMale, ActorsRowKind outRows[20]) {
        int n = 0;
        // Top group: Scene Cast Presets (at the very top for convenience!)
        outRows[n++] = ActorsRowKind::CastPreset;
        if (inScene) {
            outRows[n++] = ActorsRowKind::ApplyCastPreset;
            outRows[n++] = ActorsRowKind::SaveCastPreset;
        }
        outRows[n++] = ActorsRowKind::RenameCastPreset;
        outRows[n++] = ActorsRowKind::DeleteCastPreset;

        if (inScene) {
            outRows[n++] = ActorsRowKind::SceneChar;
            outRows[n++] = ActorsRowKind::ActorVoiceVol;
            if (selIsMale) {
                outRows[n++] = ActorsRowKind::ActorErection;
            }
            outRows[n++] = ActorsRowKind::Save1to1;
            outRows[n++] = ActorsRowKind::RemoveFromScene;
            if (playerHidden) {
                outRows[n++] = ActorsRowKind::ReturnPlayer;
            }
            outRows[n++] = ActorsRowKind::SavedChar;
            outRows[n++] = ActorsRowKind::ToggleSavedGender;
            outRows[n++] = ActorsRowKind::ReplaceSelected;
            outRows[n++] = ActorsRowKind::AddToScene;
            outRows[n++] = ActorsRowKind::RenameSaved;
            outRows[n++] = ActorsRowKind::DeleteSaved;
        } else {
            outRows[n++] = ActorsRowKind::SavePlayer1to1;
            outRows[n++] = ActorsRowKind::SavedChar;
            outRows[n++] = ActorsRowKind::ToggleSavedGender;
            outRows[n++] = ActorsRowKind::RenameSaved;
            outRows[n++] = ActorsRowKind::DeleteSaved;
        }
        return n;
    }

    void handleActorsRenameKeyLocked(DWORD vk) {
        if (vk == VK_ESCAPE) {
            setRenamingSavedLocked(false);
            renamingCastPreset_ = false;
            return;
        }
        if (vk == VK_RETURN) {
            // Trim whitespace before submitting
            std::string trimmed(renameBuf_, static_cast<size_t>(renameBufLen_));
            while (!trimmed.empty() && trimmed.front() == ' ') trimmed.erase(trimmed.begin());
            while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
            if (renamingCastPreset_) {
                const int nCast = static_cast<int>(view_.castPresets.size());
                if (!trimmed.empty() && nCast > 0 && selectedCastPresetIdx_ >= 0 && selectedCastPresetIdx_ < nCast) {
                    view_.castPresets[static_cast<size_t>(selectedCastPresetIdx_)].name = trimmed;
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::RENAME_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    cmd.strArg   = trimmed;
                    pushCommand(std::move(cmd));
                }
            } else {
                const int nSaved = static_cast<int>(view_.savedChars.size());
                if (!trimmed.empty() && nSaved > 0 && selectedSavedIdx_ >= 0 && selectedSavedIdx_ < nSaved) {
                    view_.savedChars[static_cast<size_t>(selectedSavedIdx_)].name = trimmed;
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::RENAME_SAVED_CHARACTER;
                    cmd.intValue = selectedSavedIdx_;
                    cmd.strArg   = trimmed;
                    pushCommand(std::move(cmd));
                }
            }
            setRenamingSavedLocked(false);
            renamingCastPreset_ = false;
            return;
        }
        if (vk == VK_DELETE) {
            renameBuf_[0] = '\0';
            renameBufLen_ = 0;
            return;
        }
        if (vk == VK_BACK) {
            const bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrlDown) {
                renameBuf_[0] = '\0';
                renameBufLen_ = 0;
            } else if (renameBufLen_ > 0) {
                // Pop one full UTF-8 codepoint cleanly
                int pos = renameBufLen_ - 1;
                while (pos > 0 && (static_cast<unsigned char>(renameBuf_[pos]) & 0xC0u) == 0x80u) {
                    --pos;
                }
                renameBufLen_ = pos;
                renameBuf_[renameBufLen_] = '\0';
            }
            return;
        }

        // Map printable ASCII: A-Z (with Shift/CapsLock), 0-9, Space, '-', '_'
        char ch = 0;
        if (vk >= 'A' && vk <= 'Z') {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            const bool capsOn    = (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
            const bool upper     = (shiftDown != capsOn);
            ch = upper ? static_cast<char>(vk) : static_cast<char>(vk - 'A' + 'a');
        } else if (vk >= '0' && vk <= '9') {
            ch = static_cast<char>(vk);
        } else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
            ch = static_cast<char>('0' + (vk - VK_NUMPAD0));
        } else if (vk == VK_SPACE) {
            ch = ' ';
        } else if (vk == VK_OEM_MINUS) {
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            ch = shiftDown ? '_' : '-';
        } else if (vk == VK_SUBTRACT) {
            ch = '-';
        }

        if (ch != 0 && renameBufLen_ < kRenameBufMaxLen) {
            renameBuf_[renameBufLen_++] = ch;
            renameBuf_[renameBufLen_]   = '\0';
        }
    }

    void handleActorsMenuInputLocked(bool up, bool down, bool left, bool right, bool select,
                                     bool targetPrev, bool targetNext, bool shiftDown) {
        const bool inScene    = view_.sceneActive && !view_.actors.empty();
        const int  actorCount = static_cast<int>(view_.actors.size());
        const int  savedCount = static_cast<int>(view_.savedChars.size());
        const int  castCount  = static_cast<int>(view_.castPresets.size());

        if (actorCount > 0) {
            actorsMenuTargetIdx_ = std::clamp(actorsMenuTargetIdx_, 0, actorCount - 1);
        } else {
            actorsMenuTargetIdx_ = 0;
        }
        if (savedCount > 0) {
            selectedSavedIdx_ = std::clamp(selectedSavedIdx_, 0, savedCount - 1);
        } else {
            selectedSavedIdx_ = 0;
        }
        if (castCount > 0) {
            selectedCastPresetIdx_ = std::clamp(selectedCastPresetIdx_, 0, castCount - 1);
        } else {
            selectedCastPresetIdx_ = 0;
        }

        // Q/E (or LB/RB) switches scene character from ANY row
        if (inScene && (targetPrev || targetNext)) {
            if (actorCount > 1) {
                actorsMenuTargetIdx_ = (actorsMenuTargetIdx_ + (targetNext ? +1 : -1) + actorCount) % actorCount;
                updateHighlightedActorLocked();
            }
            return;
        }

        const bool selIsMale = inScene && actorsMenuTargetIdx_ >= 0 && actorsMenuTargetIdx_ < actorCount &&
                               !view_.actors[static_cast<size_t>(actorsMenuTargetIdx_)].isFemale;
        ActorsRowKind rows[20];
        const int totalRows = buildActorsRows(inScene, view_.playerHiddenForScene, selIsMale, rows);
        int secs[3] = {0, 0, 0};
        int nSecs = 1;
        for (int i = 1; i < totalRows && nSecs < 3; ++i) {
            if (rows[i] == ActorsRowKind::SceneChar ||
                rows[i] == ActorsRowKind::SavePlayer1to1 ||
                rows[i] == ActorsRowKind::SavedChar) {
                secs[nSecs++] = i;
            }
        }
        stepCursorSection(cursor_, scroll_, totalRows, up, down, shiftDown, secs, nSecs);

        const int dir = right ? +1 : (left ? -1 : 0);
        if (dir == 0 && !select) return;
        if (cursor_ < 0 || cursor_ >= totalRows) return;

        const ActorsRowKind row = rows[cursor_];
        switch (row) {
            case ActorsRowKind::CastPreset:
                if (castCount > 0) {
                    if (dir != 0) {
                        selectedCastPresetIdx_ = (selectedCastPresetIdx_ + dir + castCount) % castCount;
                    } else if (select && inScene) {
                        UiCommand cmd{};
                        cmd.type     = UiCommandType::APPLY_CAST_PRESET;
                        cmd.intValue = selectedCastPresetIdx_;
                        pushCommand(std::move(cmd));
                    }
                }
                break;

            case ActorsRowKind::ApplyCastPreset:
                if (select && inScene && castCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::APPLY_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SaveCastPreset:
                if (select && inScene) {
                    actorsSelectNewestCastPreset_ = true;
                    pushCommand({UiCommandType::SAVE_CAST_PRESET});
                }
                break;

            case ActorsRowKind::RenameCastPreset:
                if (select && castCount > 0) {
                    const std::string& curName = view_.castPresets[static_cast<size_t>(selectedCastPresetIdx_)].name;
                    const size_t copyLen = std::min<size_t>(curName.size(), static_cast<size_t>(kRenameBufMaxLen));
                    std::memcpy(renameBuf_, curName.data(), copyLen);
                    renameBuf_[copyLen] = '\0';
                    renameBufLen_ = static_cast<int>(copyLen);
                    renamingCastPreset_ = true;
                    setRenamingSavedLocked(true);
                }
                break;

            case ActorsRowKind::DeleteCastPreset:
                if (select && castCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_CAST_PRESET;
                    cmd.intValue = selectedCastPresetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SceneChar:
                if (inScene && actorCount > 1) {
                    const int d = (dir != 0) ? dir : +1;
                    actorsMenuTargetIdx_ = (actorsMenuTargetIdx_ + d + actorCount) % actorCount;
                    updateHighlightedActorLocked();
                }
                break;

            case ActorsRowKind::ActorVoiceVol:
                if (inScene && actorsMenuTargetIdx_ >= 0 && actorsMenuTargetIdx_ < actorCount) {
                    auto& act = view_.actors[static_cast<size_t>(actorsMenuTargetIdx_)];
                    const float globalVol = act.isFemale ? view_.settings.femaleVoiceVolume : view_.settings.maleVoiceVolume;
                    float nextVol = act.voiceVolumeOverride;
                    if (select) {
                        // Enter resets back to Default (use global gender volume)
                        nextVol = -1.0f;
                    } else if (dir != 0) {
                        if (nextVol < 0.0f) {
                            // Stepping from Default starts from current global volume
                            nextVol = std::clamp(std::round((globalVol + 0.05f * static_cast<float>(dir)) * 20.0f) / 20.0f, 0.0f, 1.0f);
                        } else if (dir < 0 && nextVol <= 0.001f) {
                            // Stepping Left past 0% returns cleanly to Default
                            nextVol = -1.0f;
                        } else {
                            nextVol = std::clamp(std::round((nextVol + 0.05f * static_cast<float>(dir)) * 20.0f) / 20.0f, 0.0f, 1.0f);
                        }
                    }
                    act.voiceVolumeOverride = nextVol;
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::SET_ACTOR_VOICE_VOLUME;
                    cmd.intValue = actorsMenuTargetIdx_;
                    cmd.floatArg = nextVol;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::ActorErection:
                if (inScene && actorsMenuTargetIdx_ >= 0 && actorsMenuTargetIdx_ < actorCount) {
                    auto& act = view_.actors[static_cast<size_t>(actorsMenuTargetIdx_)];
                    const int d = (dir != 0) ? dir : +1;
                    const int nextMode = ((static_cast<int>(act.erectionOverride) + d) % 3 + 3) % 3;
                    act.erectionOverride = static_cast<int8_t>(nextMode);
                    UiCommand cmd{};
                    cmd.type      = UiCommandType::SET_ACTOR_ERECTION;
                    cmd.intValue  = actorsMenuTargetIdx_;
                    cmd.intValue2 = nextMode;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::Save1to1:
                if (select && inScene) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::SAVE_ACTOR_CHARACTER;
                    cmd.intValue = actorsMenuTargetIdx_;
                    actorsSelectNewestSaved_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::SavePlayer1to1:
                if (select && !inScene) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::SAVE_ACTOR_CHARACTER;
                    cmd.intValue = -1;
                    actorsSelectNewestSaved_ = true;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::RemoveFromScene:
                if (select && inScene && actorCount > 1) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::REMOVE_SCENE_ACTOR;
                    cmd.intValue = actorsMenuTargetIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::ReturnPlayer:
                if (select && inScene && view_.playerHiddenForScene) {
                    pushCommand({UiCommandType::RESTORE_PLAYER_TO_SCENE});
                }
                break;

            case ActorsRowKind::SavedChar:
                if (savedCount > 1 && (dir != 0 || select)) {
                    const int d = (dir != 0) ? dir : +1;
                    selectedSavedIdx_ = (selectedSavedIdx_ + d + savedCount) % savedCount;
                }
                break;

            case ActorsRowKind::ToggleSavedGender:
                if (savedCount > 0 && (dir != 0 || select)) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::TOGGLE_SAVED_CHAR_GENDER;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::ReplaceSelected:
                if (select && inScene && savedCount > 0) {
                    UiCommand cmd{};
                    cmd.type      = UiCommandType::REPLACE_SCENE_ACTOR;
                    cmd.intValue  = actorsMenuTargetIdx_;
                    cmd.intValue2 = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::AddToScene:
                if (select && inScene && savedCount > 0 && actorCount < 8) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::ADD_SAVED_ACTOR_TO_SCENE;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;

            case ActorsRowKind::RenameSaved:
                if (select && savedCount > 0) {
                    const std::string& curName = view_.savedChars[static_cast<size_t>(selectedSavedIdx_)].name;
                    const size_t copyLen = std::min<size_t>(curName.size(), static_cast<size_t>(kRenameBufMaxLen));
                    std::memcpy(renameBuf_, curName.data(), copyLen);
                    renameBuf_[copyLen] = '\0';
                    renameBufLen_ = static_cast<int>(copyLen);
                    renamingCastPreset_ = false;
                    setRenamingSavedLocked(true);
                }
                break;

            case ActorsRowKind::DeleteSaved:
                if (select && savedCount > 0) {
                    UiCommand cmd{};
                    cmd.type     = UiCommandType::DELETE_SAVED_CHARACTER;
                    cmd.intValue = selectedSavedIdx_;
                    pushCommand(std::move(cmd));
                }
                break;
        }
    }

    // ========================================================================
    //  2D Rendering Routines (uiScriptMain fiber ONLY)
    // ========================================================================

    // 1. HUD_ONLY: Top-Right OStim Excitement Bars + Scene Info Card (scales cleanly for 1P-8P)
    void drawExcitementHud(const UiViewState& st, ULONGLONG nowMs, bool compactHud = false) {
        const int nActors = std::min<int>(static_cast<int>(st.actors.size()), 8);
        const bool compact = (nActors >= 4);
        const bool showClipStrip = st.seqRecording || (st.seqPlayingIdx >= 0);
        const float w = panelWidth(compactHud ? 0.195f : 0.290f);
        const float x = 1.0f - w - panelWidth(0.014f);
        const float y = 0.028f;
        const float headerH    = 0.052f;
        const float rowH       = compact ? 0.028f : 0.034f;
        const float clipStripH = showClipStrip ? 0.033f : 0.0f;
        const float padB       = 0.008f;
        const float h          = headerH + static_cast<float>(std::max(1, nActors)) * rowH + clipStripH + padB;
        const float padX       = panelWidth(0.008f);

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawRect(x, y, w, 0.0032f, col::kAccentPink);

        // Scene title + speed badge
        const size_t titleMaxChars = maxCharsForWidth(w - padX * 2.0f, 0.0142f, 12);
        const std::string title = truncateUtf8(st.sceneTitle.empty() ? st.sceneId : st.sceneTitle, titleMaxChars);
        drawText(title.c_str(), x + padX, y + 0.007f, 0.0142f, col::kTextPrimary, 0);

        char metaBuf[128];
        std::snprintf(metaBuf, sizeof(metaBuf), "%dP • S%d/%d (%.2fx)",
                      std::max(1, st.actorCount), st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);
        drawText(metaBuf, x + padX, y + 0.027f, 0.0118f, col::kTextSecondary, 0);

        // Compact right-aligned badges: AutoMode / FreeCam / Cinematic-POV / Edging / Furniture
        float badgeX = x + w - panelWidth(0.007f);
        const float badgeGap = panelWidth(0.004f);
        if (st.autoModeActive) {
            const float bw = panelWidth(0.034f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x22C55E38u);
            drawText(i18n::tr(i18n::Str::BadgeAuto), badgeX + bw * 0.5f, y + 0.027f, 0.0108f, col::kAccentGreen, 1);
            badgeX -= badgeGap;
        }
        if (st.freeCamActive) {
            const float bw = panelWidth(0.042f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x3B82F638u);
            drawText(i18n::tr(i18n::Str::BadgeCam), badgeX + bw * 0.5f, y + 0.027f, 0.0108f, col::kAccentBlue, 1);
            badgeX -= badgeGap;
        } else if (st.cinematicCamMode != 0) {
            const float bw = panelWidth(0.042f);
            badgeX -= bw;
            const bool isPov = (st.cinematicCamMode == 2);
            drawRect(badgeX, y + 0.026f, bw, 0.017f, isPov ? 0xA855F740u : 0xEC489940u);
            char cb[24];
            if (isPov) {
                std::snprintf(cb, sizeof(cb), "%s %d", i18n::tr(i18n::Str::BadgePov), st.cinematicPovIdx + 1);
            } else if (!st.cinematicShotTag.empty()) {
                std::snprintf(cb, sizeof(cb), "%s", st.cinematicShotTag.c_str());
            } else {
                std::snprintf(cb, sizeof(cb), "%s", i18n::tr(i18n::Str::BadgeCine));
            }
            drawText(cb, badgeX + bw * 0.5f, y + 0.027f, 0.0105f, isPov ? col::kAccentPurple : col::kAccentPink, 1);
            badgeX -= badgeGap;
        }
        if (st.photoFrozen) {
            const float bw = panelWidth(0.044f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0x14B8A644u);
            drawText("FREEZE", badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentTeal, 1);
            badgeX -= badgeGap;
        }
        if (st.dofEnabled && (st.freeCamActive || (st.cinematicCamMode != 0 && st.dofDirectorEnabled))) {
            const float bw = panelWidth(0.028f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xA855F738u);
            drawText("DoF", badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentPurple, 1);
            badgeX -= badgeGap;
        }
        if (st.activeLightCount > 0) {
            const float bw = panelWidth(0.036f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xF59E0B38u);
            char lbuf[16];
            std::snprintf(lbuf, sizeof(lbuf), "L:%d", st.activeLightCount);
            drawText(lbuf, badgeX + bw * 0.5f, y + 0.027f, 0.0102f, col::kAccentAmber, 1);
            badgeX -= badgeGap;
        }
        if (st.edgingActive) {
            const float bw = panelWidth(0.038f);
            badgeX -= bw;
            drawRect(badgeX, y + 0.026f, bw, 0.017f, 0xF59E0B38u);
            drawText(i18n::tr(i18n::Str::BadgeEdge), badgeX + bw * 0.5f, y + 0.027f, 0.0105f, col::kAccentAmber, 1);
            badgeX -= badgeGap;
        }
        if (!st.furnitureLabel.empty()) {
            drawText(st.furnitureLabel.c_str(), badgeX, y + 0.027f, 0.0108f, col::kAccentAmber, 2);
        }

        drawRect(x + padX, y + headerH - 0.004f, w - padX * 2.0f, 0.0018f, col::kSeparator);
        // Subtle live animation clip loop progress hairline along the header divider
        if (st.clipDurationRealSec > 0.05f) {
            const float cp    = std::clamp(st.clipProgress, 0.0f, 1.0f);
            const float cpCol = cp;
            const uint32_t hairCol = (st.seqRecording && cpCol >= 0.94f)
                                         ? col::kAccentGreen
                                         : ((st.seqRecording && cpCol >= 0.80f) ? col::kAccentAmber : col::kAccentTeal);
            drawRect(x + padX, y + headerH - 0.0042f, (w - padX * 2.0f) * cp, 0.0022f, hairCol);
        }

        // Actor Excitement Bars (OstimBar)
        const float pulse   = 0.5f + 0.5f * std::sin(static_cast<float>(nowMs % 100000ULL) * 0.009f);
        const float txtSize = compact ? 0.0110f : 0.0118f;
        const float barYOff = compact ? 0.0150f : 0.0180f;
        const float bh      = compact ? 0.0085f : 0.0098f;
        for (int i = 0; i < nActors; ++i) {
            const ActorHudView& a = st.actors[static_cast<size_t>(i)];
            const float ry = y + headerH + static_cast<float>(i) * rowH;
            const float pct = std::clamp(a.excitement, 0.0f, 100.0f);
            const uint32_t barCol = st.settings.matchBarColorToGender
                                        ? (a.isFemale ? col::kAccentPink : col::kAccentBlue)
                                        : actorAccentColor(a.slotIndex);

            const size_t actorMaxChars = maxCharsForWidth(
                w - padX * 2.0f - iconWidthForHeight(txtSize) * 5.2f - 0.006f, txtSize, 10);
            const std::string actorName = truncateUtf8(
                a.label.empty()
                    ? (std::string(i18n::tr(i18n::Str::ActorLabel)) + " " + std::to_string(a.slotIndex))
                    : a.label, actorMaxChars);
            drawText(actorName.c_str(), x + padX, ry + 0.0015f, txtSize, col::kTextPrimary, 0);

            char pctBuf[48];
            if (a.isClimaxing) {
                std::snprintf(pctBuf, sizeof(pctBuf), "%s %.0f%%", i18n::tr(i18n::Str::ClimaxPeak), pct);
            } else if (a.isAfterglow) {
                std::snprintf(pctBuf, sizeof(pctBuf), "%s %.0f%%", i18n::tr(i18n::Str::BadgeAfterglow), pct);
            } else {
                std::snprintf(pctBuf, sizeof(pctBuf), "%.0f%%", pct);
            }
            const uint32_t pctCol = (a.isClimaxing || pct >= 90.0f)
                                        ? col::kAccentPink
                                        : (a.isAfterglow ? col::kAccentPurple : col::kTextSecondary);
            drawText(pctBuf, x + w - padX, ry + 0.0015f, txtSize, pctCol, 2);

            const float bx = x + padX;
            const float by = ry + barYOff;
            const float bw = w - padX * 2.0f;
            drawRect(bx, by, bw, bh, col::kBarTrackBg);
            if (pct > 0.2f) {
                const float fillW = bw * (pct / 100.0f);
                drawRect(bx, by, fillW, bh, barCol);

                // Climax glow pulse when >= 85% or climaxing
                if (a.isClimaxing || pct >= 85.0f) {
                    const uint32_t glowAlpha = static_cast<uint32_t>(40.0f + pulse * 145.0f);
                    const uint32_t glowCol   = 0xFFFFFF00u | (glowAlpha & 0xFFu);
                    drawRect(bx, by, fillW, bh, glowCol);
                    drawRect(bx - 0.0015f, by - 0.0020f, fillW + 0.0030f, bh + 0.0040f,
                             (barCol & 0xFFFFFF00u) | ((glowAlpha / 2u) & 0xFFu));
                }
            }
        }

        // Dedicated Recording / Sequence Playback + Live Clip Loop Progress Bar strip
        if (showClipStrip) {
            const bool ru = (i18n::getLang() == i18n::Lang::RU);
            const float sy = y + headerH + static_cast<float>(std::max(1, nActors)) * rowH + 0.001f;
            const float bw = w - padX * 2.0f;
            drawRect(x + padX, sy, bw, 0.0014f, col::kSeparator);

            if (st.seqRecording) {
                char leftBuf[96], rightBuf[64];
                const bool blinkOn = ((nowMs / 450ULL) % 2ULL) == 0ULL;
                if (st.seqRecArmed) {
                    std::snprintf(leftBuf, sizeof(leftBuf), "%s %s",
                                  blinkOn ? "●" : "○",
                                  ru ? "ОЖИДАНИЕ (выберите позу)" : "ARMED (pick pose / close menu)");
                } else {
                    std::snprintf(leftBuf, sizeof(leftBuf), "%s REC %s (%d)",
                                  blinkOn ? "●" : "○",
                                  formatMinSec(st.seqRecSec).c_str(), st.seqRecSteps);
                }
                const float clipDur = std::max(0.1f, st.clipDurationRealSec);
                const float clipEl  = std::clamp(st.clipElapsedRealSec, 0.0f, clipDur);
                std::snprintf(rightBuf, sizeof(rightBuf), "%.1f/%.1fs · L%d",
                              clipEl, clipDur, st.clipLoopCount + 1);

                const uint32_t recCol = st.seqRecArmed ? col::kAccentAmber : col::kAccentRed;
                drawText(leftBuf, x + padX, sy + 0.0035f, 0.0108f, recCol, 0);
                const float cp = std::clamp(st.clipProgress, 0.0f, 1.0f);
                const uint32_t barCol = (cp >= 0.94f) ? col::kAccentGreen
                                                      : (cp >= 0.80f ? col::kAccentAmber : col::kAccentTeal);
                drawText(rightBuf, x + w - padX, sy + 0.0035f, 0.0104f, barCol, 2);

                const float by = sy + 0.0195f;
                drawRect(x + padX, by, bw, 0.0075f, col::kBarTrackBg);
                drawRect(x + padX, by, bw * cp, 0.0075f, barCol);
                // Subtle 80% transition-window tick mark
                drawRect(x + padX + bw * 0.80f, by - 0.001f, 0.0014f, 0.0095f, 0xFFFFFF55u);
            } else if (st.seqPlayingIdx >= 0) {
                char leftBuf[64], rightBuf[64];
                std::snprintf(leftBuf, sizeof(leftBuf), "%s %s %d/%d",
                              st.seqPaused ? "II" : "▶",
                              ru ? "Очередь" : "Seq",
                              st.seqStep, std::max(1, st.seqStepCount));
                float frac = 0.0f;
                if (st.seqStepUntilClimax) {
                    std::snprintf(rightBuf, sizeof(rightBuf), "%s", ru ? "[до пика]" : "[climax]");
                    frac = std::clamp(st.clipProgress, 0.0f, 1.0f);
                } else {
                    const float sd = std::max(0.1f, st.seqStepDurationSec);
                    const float se = std::clamp(st.seqStepElapsedSec, 0.0f, sd);
                    std::snprintf(rightBuf, sizeof(rightBuf), "%.1f/%.1fs", se, sd);
                    frac = std::clamp(se / sd, 0.0f, 1.0f);
                }
                const uint32_t seqCol = st.seqPaused ? col::kAccentAmber : col::kAccentGreen;
                drawText(leftBuf, x + padX, sy + 0.0035f, 0.0108f, seqCol, 0);
                drawText(rightBuf, x + w - padX, sy + 0.0035f, 0.0104f, col::kTextSecondary, 2);

                const float by = sy + 0.0195f;
                drawRect(x + padX, by, bw, 0.0075f, col::kBarTrackBg);
                drawRect(x + padX, by, bw * frac, 0.0075f, st.seqStepUntilClimax ? col::kAccentPink : seqCol);
            }
        }
    }

    // Context-aware 65% Hotkey Strip (Bottom Center):
    //   Top bar    = mode-specific controls for the currently active camera (POV / Director / FreeCam / Normal)
    //   Bottom bar = general in-scene controls
    void drawHotkeyStrip(const UiViewState& st) {
        using i18n::Str;
        using i18n::tr;
        const KeyHintLabels& k = st.keyHints;
        const bool ru = (i18n::getLang() == i18n::Lang::RU);

        // ---- 1. Active-Mode Context Bar (right above general strip) ----
        char ctxStrip[320] = {};
        uint32_t ctxAccent = col::kAccentTeal;
        if (st.photoFrozen) {
            ctxAccent = col::kAccentTeal;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "ФОТОРЕЖИМ (СТОП-КАДР):  [,/.] Кадр ±0.05с  [N/M] Крен (0 Сброс)  [Shift+%s] Студия  [%s] Скрыть UI  [%s] Продолжить"
                             : "PHOTOMODE (FROZEN):  [,/.] Step ±0.05s  [N/M] Roll (0 Reset)  [Shift+%s] Studio  [%s] Hide UI  [%s] Resume",
                          k.autoLight.c_str(), k.hideAllUi.c_str(), k.photoMode.c_str());
        } else if (st.freeCamActive) {
            ctxAccent = col::kAccentTeal;
            if (st.gamepadConnected) {
                std::snprintf(ctxStrip, sizeof(ctxStrip),
                              ru ? "FreeCam [Pad]:  [LS] Полёт  [RS] Обзор  [LT/RT] Низ/Верх  [LB+LT/RT] FOV  [Y] Орбита  [B/RB] Выход"
                                 : "FreeCam [Pad]:  [LS] Move  [RS] Look/Orbit  [LT/RT] Down/Up  [LB+LT/RT] FOV  [Y] Orbit  [B/RB] Exit");
            } else {
                std::snprintf(ctxStrip, sizeof(ctxStrip),
                              ru ? "FreeCam:  [WASD] Полёт  [Q/E] Верх/Низ  [N/M] Крен (0 Сброс)  [Tab] Орбита  [Колёсико/[ ]] Зум  [%s] Фото  [%s] Выход"
                                 : "FreeCam:  [WASD] Move  [Q/E] Up/Down  [N/M] Roll (0 Reset)  [Tab] Orbit  [Wheel/[ ]] Zoom  [%s] Photo  [%s] Exit",
                              k.photoMode.c_str(), k.freeCam.c_str());
            }
        } else if (st.cinematicCamMode == 1) {
            ctxAccent = col::kAccentPurple;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "КИНО (Director):  [Tab] Сменить ракурс  [Колёсико / [ ]] Зум  [%s] Фото  [%s] Свет  [%s / Shift+%s] Камера"
                             : "DIRECTOR:  [Tab] Next Shot  [Wheel / [ ]] Zoom  [%s] Photo  [%s] Light  [%s / Shift+%s] Camera",
                          k.photoMode.c_str(), k.autoLight.c_str(), k.cinematicCam.c_str(), k.cinematicCam.c_str());
        } else if (st.cinematicCamMode == 2) {
            ctxAccent = col::kAccentPink;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "POV %d:  [Мышь] Осмотр  [Колёсико / [ ]] Зум (FOV)  [%s] Фото  [%s / Shift+%s] След./Пред. камера"
                             : "POV %d:  [Mouse] Look  [Wheel / [ ]] Zoom (FOV)  [%s] Photo  [%s / Shift+%s] Next/Prev Cam",
                          st.cinematicPovIdx + 1, k.photoMode.c_str(), k.cinematicCam.c_str(), k.cinematicCam.c_str());
        } else {
            ctxAccent = col::kTextDim;
            std::snprintf(ctxStrip, sizeof(ctxStrip),
                          ru ? "Камера:  [%s] POV/Кино  [%s] FreeCam  [%s] Фоторежим  [%s] Свет (Shift+%s Студия)"
                             : "Camera:  [%s] POV/Director  [%s] FreeCam  [%s] PhotoMode  [%s] Light (Shift+%s Studio)",
                          k.cinematicCam.c_str(), k.freeCam.c_str(), k.photoMode.c_str(), k.autoLight.c_str(), k.autoLight.c_str());
        }

        if (st.edgingActive) {
            const size_t curLen = std::strlen(ctxStrip);
            if (curLen + 1 < sizeof(ctxStrip)) {
                std::snprintf(ctxStrip + curLen, sizeof(ctxStrip) - curLen,
                              ru ? "   |   [%s] Кончить (96%% стоп)"
                                 : "   |   [%s] Manual Climax (96%% hold)",
                              k.pullout.c_str());
            }
        }

        const float ctxPad   = iconWidthForHeight(0.024f) * 1.8f;
        const float ctxTextW = static_cast<float>(utf8Codepoints(ctxStrip)) * iconWidthForHeight(0.0110f) * 0.72f;
        const float ctxW     = std::clamp(ctxTextW + ctxPad, panelWidth(0.16f), 0.96f);
        constexpr float ctxH = 0.024f;
        const float ctxX     = 0.5f - ctxW * 0.5f;
        constexpr float ctxY = 0.935f;
        drawFrameBox(ctxX, ctxY, ctxW, ctxH, 0x0D1117D8u, col::kBorder);
        drawRect(ctxX + panelWidth(0.001f), ctxY + 0.002f, panelWidth(0.0024f), ctxH - 0.004f, ctxAccent);
        drawText(ctxStrip, 0.5f, ctxY + 0.0045f, 0.0110f, col::kTextPrimary, 1);

        // ---- 2. General Scene Controls Bar (Bottom Center) ----
        char strip[384];
        if (st.gamepadConnected) {
            std::snprintf(strip, sizeof(strip),
                          ru ? "[%s] %s  [LT/RT] %s  [RB] FreeCam  [LB] %s  [Y] Роли  [X] %s  [D-Up] %s  [D-Dn] %s  [LB+B] %s"
                             : "[%s] %s  [LT/RT] %s  [RB] FreeCam  [LB] %s  [Y] Swap  [X] %s  [D-Up] %s  [D-Dn] %s  [LB+B] %s",
                          st.gamepadChordLabel.c_str(), tr(Str::HudMenu),
                          tr(Str::HudSpeed),
                          tr(Str::HudCine),
                          tr(Str::HudSearch),
                          tr(Str::HudAuto),
                          tr(Str::HudPullout),
                          tr(Str::HudStop));
        } else {
            std::snprintf(strip, sizeof(strip),
                          "[%s] %s  [%s] %s  [%s] FreeCam  [%s][%s] %s  [%s] %s  [%s] %s  [%s] %s  [%s] %s  [%s] HUD  [%s] %s  [%s] %s",
                          k.menuStart.c_str(), tr(Str::HudMenu),
                          k.cinematicCam.c_str(), tr(Str::HudCine),
                          k.freeCam.c_str(),
                          k.speedDown.c_str(), k.speedUp.c_str(), tr(Str::HudSpeed),
                          k.alignMenu.c_str(), tr(Str::HudAlign),
                          k.searchMenu.c_str(), tr(Str::HudSearch),
                          k.autoMode.c_str(), tr(Str::HudAuto),
                          k.pullout.c_str(), tr(Str::HudPullout),
                          k.toggleHud.c_str(),
                          k.hideAllUi.c_str(), ru ? "Скрыть UI" : "Hide UI",
                          k.endScene.c_str(), tr(Str::HudStop));
        }

        const float pad   = iconWidthForHeight(0.026f) * 1.8f;
        const float textW = static_cast<float>(utf8Codepoints(strip)) * iconWidthForHeight(0.0114f) * 0.72f;
        const float w     = std::clamp(textW + pad, panelWidth(0.22f), 0.96f);
        constexpr float h = 0.026f;
        const float x     = 0.5f - w * 0.5f;
        constexpr float y = 0.963f;
        drawFrameBox(x, y, w, h, 0x0D1117CCu, col::kBorder);
        drawText(strip, 0.5f, y + 0.0052f, 0.0114f, col::kTextSecondary, 1);
    }

    // Panel Header Helper
    void drawPanelHeader(float x, float y, float w, float headerH,
                         const char* title, const char* subtitle, uint32_t accent = col::kAccentPink) {
        drawRect(x, y, w, headerH, col::kHeaderBg);
        drawRect(x, y, w, 0.0034f, accent);

        const int logoTex = iconCache_.getLogo();
        float textX = x + 0.012f;
        if (logoTex >= 0) {
            // Keep logo strictly above the speed bar (SCENE_MENU headerH=0.072) and header bottom on all aspect ratios (16:9 / 21:9 / 32:9).
            const float logoH = (headerH >= 0.068f) ? 0.036f : std::max(0.024f, headerH - 0.018f);
            const float logoW = iconWidthForHeight(logoH);
            const float logoY = (headerH >= 0.068f) ? (y + 0.010f) : (y + (headerH - logoH) * 0.5f);
            drawImage(logoTex, x + 0.010f, logoY, logoW, logoH, 0.95f);
            textX = x + 0.010f + logoW + 0.008f;
        }
        drawText(title, textX, y + 0.010f, 0.0185f, col::kTextPrimary, 0);
        if (subtitle && subtitle[0] != '\0') {
            drawText(subtitle, textX, y + 0.033f, 0.0128f, col::kTextSecondary, 0);
        }
        drawRect(x, y + headerH - 0.0014f, w, 0.0014f, col::kSeparator);
    }

    // Scrollbar Helper
    static void drawScrollbar(float x, float y, float h, int scroll, int visible, int total) {
        if (total <= visible || total <= 0) return;
        const float sw = panelWidth(0.0035f);
        drawRect(x, y, sw, h, 0x1F293799u);
        const float thumbH = std::max(0.020f, h * (static_cast<float>(visible) / static_cast<float>(total)));
        const float maxScroll = static_cast<float>(std::max(1, total - visible));
        const float thumbY = y + (h - thumbH) * (static_cast<float>(scroll) / maxScroll);
        drawRect(x, thumbY, sw, thumbH, col::kAccentPink);
    }

    // 2. START_MENU
    void drawStartMenu(const UiViewState& st, int cursor, int castPresetIdx) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.340f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.036f;
        constexpr float footerH = 0.030f;
        constexpr int   kRows   = 12;
        constexpr float h       = headerH + kRows * rowH + footerH + 0.012f;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        using i18n::Str;
        using i18n::tr;
        const int packCount = (st.availablePacks && st.availablePacks->size() > 1)
                                  ? static_cast<int>(st.availablePacks->size() - 1)
                                  : 1;
        char sub[160];
        std::snprintf(sub, sizeof(sub), tr(Str::StartSubFmt),
                      st.loadedSceneCount, packCount,
                      st.engineReady ? tr(Str::EngineReady) : tr(Str::EngineWaiting));
        drawPanelHeader(x, y, w, headerH, "OStimGTA", sub);

        char npcHint[96];
        if (st.hasNearestNpc) {
            std::snprintf(npcHint, sizeof(npcHint), "%.1f%s • %s",
                          st.nearestNpcDist, tr(Str::UnitMeters),
                          st.nearestNpcFemale ? tr(Str::GenderFemale) : tr(Str::GenderMale));
        } else {
            std::snprintf(npcHint, sizeof(npcHint), "%s", tr(Str::NoNpcNearby));
        }

        char npc3pHint[64];
        if (st.nearbyAdultNpcCount >= 2) {
            std::snprintf(npc3pHint, sizeof(npc3pHint), "3P • %d NPC", st.nearbyAdultNpcCount);
        } else {
            std::snprintf(npc3pHint, sizeof(npc3pHint), tr(Str::Need2NpcFmt), st.nearbyAdultNpcCount);
        }

        char catalogHint[48];
        std::snprintf(catalogHint, sizeof(catalogHint), tr(Str::CatalogCountFmt), st.loadedSceneCount);

        char seqHint[32];
        std::snprintf(seqHint, sizeof(seqHint), "%zu ▸", st.sequences ? st.sequences->size() : size_t{0});

        char furnHint[48];
        std::snprintf(furnHint, sizeof(furnHint), tr(Str::FurnNearbyFmt), st.nearbyFurniture.size());

        char savedHint[32];
        if (!st.savedChars.empty()) {
            std::snprintf(savedHint, sizeof(savedHint), "%zu ▸", st.savedChars.size());
        } else {
            std::snprintf(savedHint, sizeof(savedHint), "▸");
        }

        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int castCount = static_cast<int>(st.castPresets.size());
        const int safeCast  = (castCount > 0) ? std::clamp(castPresetIdx, 0, castCount - 1) : 0;
        char castHint[96];
        if (castCount > 0) {
            const auto& cp = st.castPresets[static_cast<size_t>(safeCast)];
            std::snprintf(castHint, sizeof(castHint), "◄ %s (%dP) ►",
                          truncateUtf8(cp.name, 14).c_str(), cp.actorCount);
        } else {
            std::snprintf(castHint, sizeof(castHint), "%s", ru ? "Нет пресетов" : "No presets");
        }

        struct StartRow {
            const char* title;
            const char* rightBadge;
            uint32_t    badgeCol;
            const char* icon;
        };
        const StartRow rows[kRows] = {
            {ru ? "Пресет состава" : "Cast Preset",   castHint, castCount > 0 ? col::kAccentPurple : col::kTextDim, ""},
            {tr(Str::Start2P),           npcHint,     st.hasNearestNpc ? col::kAccentGreen : col::kTextDim, "OStim/symbols/gender_mf"},
            {tr(Str::Start3P),           npc3pHint,   (st.nearbyAdultNpcCount >= 2) ? col::kAccentPurple : col::kTextDim, "OStim/symbols/gender_mff"},
            {tr(Str::Start1P),           "1P",        col::kAccentBlue,  "OStim/symbols/gender_f"},
            {tr(Str::StartCatalog),      catalogHint, col::kAccentPurple, ""},
            {sequencesTitle(),           seqHint,     col::kAccentGreen, ""},
            {tr(Str::StartFurniture),    furnHint,    col::kAccentAmber, "OStim/positional/squatting_f"},
            {tr(Str::StartAppearance),   "▸",         col::kAccentPink,  ""},
            {tr(Str::StartSavedChars),   savedHint,   col::kAccentPink,  ""},
            {tr(Str::StartSettings),     "INI",       col::kTextSecondary, ""},
            {tr(Str::StartKeybinds),     "KEY",       col::kAccentTeal, ""},
            {tr(Str::StartDumpSkeleton), "DEBUG",     col::kAccentTeal, ""},
        };

        const float listY = y + headerH + 0.006f;
        for (int i = 0; i < kRows; ++i) {
            const float ry = listY + static_cast<float>(i) * rowH;
            const bool sel = (i == cursor);
            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.012f, rowH - 0.004f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, col::kAccentPink);
            }

            const int tex = iconCache_.get(rows[i].icon);
            float tx = x + 0.014f;
            if (tex >= 0) {
                constexpr float iconH = 0.025f;
                const float iconW = iconWidthForHeight(iconH);
                drawImage(tex, x + 0.013f, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.80f);
                tx = x + 0.013f + iconW + 0.007f;
            }
            drawText(rows[i].title, tx, ry + 0.010f, 0.0140f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(rows[i].rightBadge, x + w - 0.012f, ry + 0.011f, 0.0122f, rows[i].badgeCol, 2);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        char startFoot[160];
        std::snprintf(startFoot, sizeof(startFoot), tr(Str::StartFooter), st.keyHints.menuStart.c_str());
        drawText(startFoot, x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 3. SCENE_MENU (Main OStim In-Scene Navigation Panel)
    void drawSceneMenu(const UiViewState& st, int cursor, int scroll, bool compactMode) {
        const int  navCount      = static_cast<int>(st.navItems.size());
        const bool compactActive = compactMode && navCount > 0;
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(compactActive ? 0.255f : 0.385f);
        constexpr float headerH = 0.070f;
        constexpr float rowH    = 0.033f;
        constexpr float footerH = 0.028f;

        const int  total         = compactActive ? navCount : (navCount + kSceneQuickActionCount);
        clampScroll(cursor, scroll, total);
        const bool ru            = (i18n::getLang() == i18n::Lang::RU);
        const char* descLine1    = nullptr;
        const char* descLine2    = nullptr;
        if (!compactActive && cursor >= navCount) {
            const int actIdx = cursor - navCount;
            if (actIdx == 12) {
                descLine1 = ru ? "Авто-режим: ИИ сам выбирает позы, темп и развитие по возбуждению."
                               : "Auto-Mode: AI picks poses, speed & pacing based on arousal.";
                descLine2 = ru ? "Отличается от «Авто-переход Next» в Настройках (тот идёт строго по Next)."
                               : "Unlike Auto-Next Stage in Settings, which only follows each stage's Next link.";
            } else if (actIdx == 13) {
                descLine1 = ru ? "Последовательности: запуск, запись с авто-обрезкой и конструктор очереди."
                               : "Sequences: play, auto-trimmed recording & direct animation queue builder.";
                descLine2 = ru ? "Можно набрать анимации из каталога сразу без ожидания проигрывания."
                               : "Pick animations from the catalog straight into a queue without waiting.";
            }
        }
        const float descH        = (descLine1 != nullptr) ? 0.034f : 0.0f;
        const int  visible       = std::min(total, kMaxVisibleRows);
        const bool hasDivider    = (!compactActive && navCount > 0 && scroll < navCount && (scroll + visible) > navCount);
        constexpr float sepGap   = 0.009f;
        const float listH        = static_cast<float>(std::max(1, visible)) * rowH + (hasDivider ? sepGap : 0.0f) + 0.010f;
        const float h            = headerH + listH + descH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        using i18n::Str;
        using i18n::tr;
        const float titleAvailW = w - (0.010f + iconWidthForHeight(0.036f) + 0.008f) - 0.010f;
        const std::string title = truncateUtf8(st.sceneTitle.empty() ? st.sceneId : st.sceneTitle,
                                               maxCharsForWidth(titleAvailW, 0.0185f, 12));
        char sub[160];
        std::snprintf(sub, sizeof(sub), "%s  •  S%d/%d (%.2fx)",
                      st.furnitureLabel.empty() ? tr(Str::OnGround) : st.furnitureLabel.c_str(),
                      st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);
        drawPanelHeader(x, y, w, headerH, title.c_str(), sub);

        // Speed segmented progress bar inside header
        const int segs = std::clamp(st.speedCount, 1, 6);
        const float barX = x + 0.012f;
        const float barY = y + headerH - 0.014f;
        const float barW = w - 0.024f;
        const float gap  = 0.004f;
        const float segW = (barW - gap * static_cast<float>(segs - 1)) / static_cast<float>(segs);
        for (int s = 0; s < segs; ++s) {
            const uint32_t sc = (s <= st.speedIndex) ? col::kAccentPink : col::kBarTrackBg;
            drawRect(barX + static_cast<float>(s) * (segW + gap), barY, segW, 0.0055f, sc);
        }

        // Scrollable rows: Navigations + Quick Actions
        const KeyHintLabels& k = st.keyHints;
        char speedVal[48];
        std::snprintf(speedVal, sizeof(speedVal), "◄ S%d/%d (%.2fx) ►",
                      st.speedIndex + 1, std::max(1, st.speedCount), st.speedMultiplier);

        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float sepOff = (hasDivider && idx >= navCount) ? sepGap : 0.0f;
            const float ry = listY + static_cast<float>(vi) * rowH + sepOff;
            const bool sel = (idx == cursor);

            if (hasDivider && idx == navCount) {
                drawRect(x + 0.010f, ry - sepGap * 0.5f - 0.0007f, w - 0.020f, 0.0014f, col::kSeparator);
            }

            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            if (idx < navCount) {
                const NavItemView& nav = st.navItems[static_cast<size_t>(idx)];
                const int tex = iconCache_.get(nav.iconPath);
                float tx = x + 0.015f;
                if (tex >= 0) {
                    constexpr float iconH = 0.023f;
                    const float iconW = iconWidthForHeight(iconH);
                    drawImage(tex, x + 0.013f, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.85f);
                    tx = x + 0.013f + iconW + 0.007f;
                } else {
                    drawRect(x + 0.014f, ry + 0.010f, 0.008f, 0.013f,
                             nav.isTransition ? col::kAccentBlue : col::kAccentPink);
                    tx = x + 0.028f;
                }
                const std::string& rawLbl = nav.label.empty() ? nav.destinationId : nav.label;
                const char* dispLbl = i18n::translateNavLabel(rawLbl.c_str());
                drawText(dispLbl, tx, ry + 0.008f, 0.0140f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("▸", x + w - 0.016f, ry + 0.007f, 0.0150f,
                         sel ? col::kAccentPink : col::kTextDim, 2);
            } else {
                const int act = idx - navCount;
                const char* label = "";
                std::string rightTxt;
                uint32_t    rightCol = col::kTextSecondary;
                uint32_t    labelCol = sel ? col::kTextPrimary : col::kTextSecondary;

                switch (act) {
                    case 0:
                        label = tr(Str::SceneSpeedAdjust);
                        rightTxt = speedVal;
                        rightCol = col::kAccentPink;
                        break;
                    case 1: {
                        label = tr(Str::SceneActors);
                        char actBuf[32];
                        std::snprintf(actBuf, sizeof(actBuf), "[%dP] ▸", std::max(1, st.actorCount));
                        rightTxt = actBuf;
                        rightCol = col::kAccentPink;
                        break;
                    }
                    case 2: {
                        label = tr(Str::SceneUndressToggle);
                        const char* stateLbl = st.actorsUndressed
                                                   ? tr(Str::StateUndressed)
                                                   : (st.actorsPartialUndressed
                                                          ? (ru ? "ЧАСТИЧНО" : "PARTIAL")
                                                          : tr(Str::StateDressed));
                        rightTxt = std::string(stateLbl) +
                                   (ru ? "  |  → Слоты/Пресеты ▸" : "  |  → Slots/Presets ▸");
                        rightCol = st.actorsUndressed
                                       ? col::kAccentPink
                                       : (st.actorsPartialUndressed ? col::kAccentAmber : col::kAccentTeal);
                        break;
                    }
                    case 3:
                        label = tr(Str::SceneCleanActors);
                        rightTxt = (i18n::getLang() == i18n::Lang::RU) ? "✦  |  → Нанести OCum ▸" : "✦  |  → Apply OCum ▸";
                        rightCol = col::kAccentTeal;
                        break;
                    case 4:
                        label = tr(Str::SceneAppearance);
                        rightTxt = "▸";
                        rightCol = col::kAccentPink;
                        break;
                    case 5:
                        label = tr(Str::SceneSwapRoles);
                        if (st.rolePermTotal > 1) {
                            char permBuf[32];
                            std::snprintf(permBuf, sizeof(permBuf), "◂ %d/%d ▸",
                                          st.rolePermIndex + 1, st.rolePermTotal);
                            rightTxt = permBuf;
                        } else {
                            rightTxt = "⇄";
                        }
                        rightCol = col::kAccentBlue;
                        break;
                    case 6:
                        label = tr(Str::SceneFreeCam);
                        rightTxt = st.freeCamActive ? (std::string(tr(Str::On)) + " (" + k.freeCam + ")") : ("(" + k.freeCam + ")");
                        rightCol = st.freeCamActive ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 7:
                        label = tr(Str::SceneCinematicCam);
                        if (st.cinematicCamMode == 1) {
                            rightTxt = std::string(tr(Str::BadgeCine)) + " (" + k.cinematicCam + ")";
                            rightCol = col::kAccentPink;
                        } else if (st.cinematicCamMode == 2) {
                            rightTxt = std::string(tr(Str::BadgePov)) + " " + std::to_string(st.cinematicPovIdx + 1) + " (" + k.cinematicCam + ")";
                            rightCol = col::kAccentPurple;
                        } else {
                            rightTxt = std::string(tr(Str::Off)) + " (" + k.cinematicCam + ")";
                            rightCol = col::kTextDim;
                        }
                        break;
                    case 8: {
                        label = ru ? "Фоторежим и Свет (Студия)" : "PhotoMode & Studio Lighting";
                        if (st.photoFrozen) {
                            rightTxt = "FREEZE (" + k.photoMode + ") ▸";
                            rightCol = col::kAccentTeal;
                        } else if (st.activeLightCount > 0) {
                            rightTxt = "L:" + std::to_string(st.activeLightCount) + " (" + k.photoMode + "/" + k.autoLight + ") ▸";
                            rightCol = col::kAccentAmber;
                        } else {
                            rightTxt = "(" + k.photoMode + "/" + k.autoLight + ") ▸";
                            rightCol = col::kAccentTeal;
                        }
                        break;
                    }
                    case 9:
                        label = tr(Str::SceneAlign);
                        rightTxt = "(" + k.alignMenu + ") ▸";
                        rightCol = col::kAccentBlue;
                        break;
                    case 10:
                        label = tr(Str::SceneSearch);
                        rightTxt = "(" + k.searchMenu + ") ▸";
                        rightCol = col::kAccentPurple;
                        break;
                    case 11:
                        label = tr(Str::SceneFurniture);
                        rightTxt = "▸";
                        rightCol = col::kAccentAmber;
                        break;
                    case 12:
                        label = tr(Str::SceneAutoMode);
                        rightTxt = st.autoModeActive
                                       ? (std::string(tr(Str::On)) + " (" + k.autoMode + ")")
                                       : (std::string(tr(Str::Off)) + " (" + k.autoMode + ")");
                        rightCol = st.autoModeActive ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 13:
                        label = sequencesTitle();
                        if (st.seqRecording) {
                            rightTxt = st.seqRecArmed ? "● ARMED ▸" : "● REC ▸";
                            rightCol = st.seqRecArmed ? col::kAccentAmber : col::kAccentRed;
                        } else if (st.seqPlayingIdx >= 0) {
                            rightTxt = std::string(st.seqPaused ? "II " : "") + std::to_string(st.seqStep) + "/" +
                                       std::to_string(st.seqStepCount) + " ▸";
                            rightCol = col::kAccentGreen;
                        } else if (st.seqDraft.steps > 0) {
                            rightTxt = "+" + std::to_string(st.seqDraft.steps) + " ▸";
                            rightCol = col::kAccentTeal;
                        } else {
                            rightTxt = "▸";
                            rightCol = col::kAccentGreen;
                        }
                        break;
                    case 14:
                        label = tr(Str::StartSettings);
                        rightTxt = "INI ▸";
                        rightCol = col::kTextSecondary;
                        break;
                    case 15:
                        label = tr(Str::StartKeybinds);
                        rightTxt = "KEY ▸";
                        rightCol = col::kAccentTeal;
                        break;
                    case 16:
                        label = tr(Str::SceneEnd);
                        rightTxt = "(" + k.endScene + ")";
                        rightCol = col::kAccentRed;
                        labelCol = sel ? col::kAccentRed : 0xFCA5A5FFu;
                        break;
                    default:
                        break;
                }
                drawText(truncateUtf8(label, 38).c_str(), x + 0.012f, ry + 0.008f, 0.0132f, labelCol, 0);
                drawText(rightTxt.c_str(), x + w - 0.012f, ry + 0.0085f, 0.0114f, rightCol, 2);
            }
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, total);

        if (descLine1 != nullptr) {
            const float dy = y + h - footerH - descH;
            drawRect(x, dy, w, descH, 0x0F172AE6u);
            drawRect(x, dy, w, 0.0014f, col::kSeparator);
            drawText(descLine1, x + 0.010f, dy + 0.0045f, 0.0102f, col::kTextPrimary, 0);
            if (descLine2 != nullptr) {
                drawText(descLine2, x + 0.010f, dy + 0.0180f, 0.0098f, col::kTextSecondary, 0);
            }
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        char foot[128];
        if (compactActive) {
            std::snprintf(foot, sizeof(foot),
                          ru ? "Enter Выбор  Tab Полное  %d/%d" : "Enter Select  Tab Full  %d/%d",
                          cursor + 1, std::max(1, total));
        } else {
            std::snprintf(foot, sizeof(foot),
                          ru ? "Shift+↑/↓ Группа  Tab Компакт  %d/%d" : "Shift+↑/↓ Group  Tab Compact  %d/%d",
                          cursor + 1, std::max(1, total));
        }
        drawText(foot, x + 0.008f, fy + 0.0065f, 0.0105f, col::kTextDim, 0);
    }

    // 4. ALIGN_MENU (Whole-Scene Move & Per-Actor 6-DOF Position Editor)
    void drawAlignMenu(const UiViewState& st, int cursor, int targetIdx, int stepIdx) {
        const bool wholeScene = (targetIdx <= 0);
        const int  safeStep   = std::clamp(stepIdx, 0, kAlignStepCount - 1);
        const int  rowCount   = wholeScene ? 9 : 13;

        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.295f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.036f;
        constexpr float footerH = 0.030f;
        const float h           = headerH + static_cast<float>(rowCount) * rowH + footerH + 0.012f;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::AlignTitle),
                        tr(Str::AlignSubtitle), wholeScene ? col::kAccentTeal : col::kAccentBlue);

        const char* uM = tr(Str::UnitMeters);
        char stepBuf[48];
        std::snprintf(stepBuf, sizeof(stepBuf), "◄ %.3f%s / %.0f° ►",
                      kAlignPosSteps[safeStep], uM, kAlignRotSteps[safeStep]);

        constexpr int kMaxRows = 13;
        char        valBuf[kMaxRows][64]{};
        const char* labels[kMaxRows]{};

        if (wholeScene) {
            auto nz = [](float v) { return (std::fabs(v) < 5e-4f) ? 0.0f : v; };
            auto nr = [](float v) { return (std::fabs(v) < 5e-2f) ? 0.0f : v; };
            std::snprintf(valBuf[0], sizeof(valBuf[0]), "◄ %s ►", tr(Str::AlignAllScene));
            std::snprintf(valBuf[1], sizeof(valBuf[1]), "%s", stepBuf);
            std::snprintf(valBuf[2], sizeof(valBuf[2]), "◄ %+.3f %s ►", nz(st.sceneShiftX), uM);
            std::snprintf(valBuf[3], sizeof(valBuf[3]), "◄ %+.3f %s ►", nz(st.sceneShiftY), uM);
            std::snprintf(valBuf[4], sizeof(valBuf[4]), "◄ %+.3f %s ►", nz(st.sceneShiftZ), uM);
            std::snprintf(valBuf[5], sizeof(valBuf[5]), "◄ %+.1f° ►",  nr(st.sceneShiftRot));
            std::snprintf(valBuf[6], sizeof(valBuf[6]), "[Enter]");

            labels[0] = tr(Str::AlignActor);
            labels[1] = tr(Str::AlignStep);
            labels[2] = tr(Str::AlignOffsetX);
            labels[3] = tr(Str::AlignOffsetY);
            labels[4] = tr(Str::AlignOffsetZ);
            labels[5] = tr(Str::AlignRotation);
            labels[6] = tr(Str::AlignResetScene);
            std::snprintf(valBuf[7], sizeof(valBuf[7]), "[Enter]");
            labels[7] = tr(Str::AlignCopyStages);
            std::snprintf(valBuf[8], sizeof(valBuf[8]), "[Enter]");
            labels[8] = tr(Str::AlignSave);
        } else {
            const int actorSlot = targetIdx - 1;
            AlignSlotView slot{};
            if (!st.alignSlots.empty()) {
                const size_t safeIdx = static_cast<size_t>(
                    std::clamp(actorSlot, 0, static_cast<int>(st.alignSlots.size()) - 1));
                slot = st.alignSlots[safeIdx];
            } else {
                slot.label = std::string(tr(Str::ActorLabel)) + " 0";
            }

            const std::string fallbackActor = std::string(tr(Str::ActorLabel)) + " " + std::to_string(actorSlot);
            std::snprintf(valBuf[0], sizeof(valBuf[0]), "◄ %s ►",
                          slot.label.empty() ? fallbackActor.c_str() : slot.label.c_str());
            std::snprintf(valBuf[1], sizeof(valBuf[1]), "%s", stepBuf);
            std::snprintf(valBuf[2], sizeof(valBuf[2]), "◄ %+.3f %s ►", slot.offsetX, uM);
            std::snprintf(valBuf[3], sizeof(valBuf[3]), "◄ %+.3f %s ►", slot.offsetY, uM);
            std::snprintf(valBuf[4], sizeof(valBuf[4]), "◄ %+.3f %s ►", slot.offsetZ, uM);
            std::snprintf(valBuf[5], sizeof(valBuf[5]), "◄ %+.1f° ►",  slot.rotation);
            std::snprintf(valBuf[6], sizeof(valBuf[6]), "◄ %+.1f° ►",  slot.tiltFwd);
            std::snprintf(valBuf[7], sizeof(valBuf[7]), "◄ %+.1f° ►",  slot.tiltSide);
            std::snprintf(valBuf[8], sizeof(valBuf[8]), "◄ %.2fx ►",   slot.scale);
            if (slot.sosBend <= -10) {
                std::snprintf(valBuf[9], sizeof(valBuf[9]), "◄ %s ►", tr(Str::AlignSosFlaccid));
            } else {
                std::snprintf(valBuf[9], sizeof(valBuf[9]), "◄ %+d ►", slot.sosBend);
            }
            for (int r = 10; r <= 12; ++r) std::snprintf(valBuf[r], sizeof(valBuf[r]), "[Enter]");

            labels[0] = tr(Str::AlignActor);
            labels[1] = tr(Str::AlignStep);
            labels[2] = tr(Str::AlignOffsetX);
            labels[3] = tr(Str::AlignOffsetY);
            labels[4] = tr(Str::AlignOffsetZ);
            labels[5] = tr(Str::AlignRotation);
            labels[6] = tr(Str::AlignTiltFwd);
            labels[7] = tr(Str::AlignTiltSide);
            labels[8] = tr(Str::AlignScale);
            labels[9] = tr(Str::AlignSosBend);
            labels[10] = tr(Str::AlignReset);
            labels[11] = tr(Str::AlignCopyStages);
            labels[12] = tr(Str::AlignSave);
        }

        const int sepRow = wholeScene ? 6 : 10;
        const uint32_t accent = wholeScene ? col::kAccentTeal : col::kAccentBlue;
        const uint32_t selBg  = wholeScene ? 0x14B8A638u : 0x3B82F638u;

        const float listY = y + headerH + 0.006f;
        for (int i = 0; i < rowCount; ++i) {
            const float ry = listY + static_cast<float>(i) * rowH;
            const bool sel = (i == cursor);
            if (i == sepRow) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.012f, rowH - 0.004f, selBg);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, accent);
            }
            uint32_t vc = sel ? accent : col::kTextPrimary;
            if (wholeScene) {
                if (i == 0) vc = col::kAccentTeal;
                else if (i == 6) vc = col::kAccentAmber;
                else if (i == 8) vc = col::kAccentGreen;
            } else {
                if (i == 12) vc = col::kAccentGreen;
                else if (i == 10) vc = col::kAccentAmber;
            }
            drawText(labels[i], x + 0.014f, ry + 0.009f, 0.0140f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(valBuf[i], x + w - 0.014f, ry + 0.009f, 0.0135f, vc, 2);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::AlignFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 5. SEARCH_MENU (5,000+ Scene Categorized, Pack-Filtered & Text-Searchable Browser + Queue Picker)
    void drawSearchMenu(const UiViewState& st, int cursor, int scroll, SceneCategory cat, int packIdx,
                        const char* searchQuery, int searchQueryLen, bool searchTyping, ULONGLONG nowMs,
                        SceneStage stage = SceneStage::ALL, int expandedIdx = -1,
                        int queueTarget = kSeqEditNone) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const bool queueMode = (queueTarget != kSeqEditNone);
        const SequenceEntryView* qView = queueMode ? queueTargetView(st, queueTarget) : nullptr;
        const int forceActors = queueMode ? queueForceActorCount(st, queueTarget) : 0;

        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(queueMode ? 0.355f : 0.320f);
        constexpr float headerH    = 0.052f;
        constexpr float searchBarH = 0.028f;
        constexpr float tabsH      = 0.028f;
        constexpr float packBarH   = 0.026f;
        constexpr float stageBarH  = 0.026f;
        constexpr float rowH       = 0.032f;
        constexpr float footerH    = 0.028f;

        const int nPacks = st.availablePacks ? static_cast<int>(st.availablePacks->size()) : 0;
        const int safePackIdx = (nPacks > 0) ? std::clamp(packIdx, 0, nPacks - 1) : 0;

        int found = 0;  // scenes matching the filters (rows of an unfolded sequence that do not match excluded)
        const auto filtered = filterScenes(st, cat, safePackIdx, searchQuery, searchQueryLen, stage, expandedIdx,
                                           &found, forceActors);
        const int total   = static_cast<int>(filtered.size());
        clampScroll(cursor, scroll, total);
        const int visible = std::min(std::max(1, total), kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + searchBarH + tabsH + packBarH + stageBarH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[192];
        if (queueMode) {
            const int qSteps = qView ? qView->steps : 0;
            if (qSteps > 0 && qView) {
                const std::string lastNm = qView->stepViews.empty()
                                               ? std::string()
                                               : truncateUtf8(qView->stepViews.back().sceneName, 18);
                std::snprintf(sub, sizeof(sub),
                              ru ? "Очередь: %d шаг. (%dP · ~%s)  Посл.: %s"
                                 : "Queue: %d st. (%dP · ~%s)  Last: %s",
                              qSteps, std::max(1, qView->actorCount),
                              formatMinSec(qView->totalSec).c_str(), lastNm.c_str());
            } else {
                std::snprintf(sub, sizeof(sub), "%s",
                              ru ? "Очередь пуста — жмите Enter, чтобы добавить анимации"
                                 : "Queue empty — press Enter to add animations (1 pass each)");
            }
            const char* qTitle = (queueTarget == kSeqEditDraft)
                                     ? (ru ? "Конструктор очереди: выбор анимаций" : "Queue Builder: Pick Animations")
                                     : (ru ? "Добавить шаги в последовательность" : "Add Steps to Sequence");
            drawPanelHeader(x, y, w, headerH, qTitle, sub, col::kAccentGreen);
        } else {
            if (st.sceneActive) {
                std::snprintf(sub, sizeof(sub), tr(Str::SearchSubActiveFmt),
                              categoryLabel(cat), found, std::max(1, st.actorCount));
            } else {
                std::snprintf(sub, sizeof(sub), tr(Str::SearchSubIdleFmt),
                              categoryLabel(cat), found);
            }
            drawPanelHeader(x, y, w, headerH, tr(Str::SearchTitle), sub, col::kAccentPurple);
        }

        // Text Search Bar right under Header
        const float sy = y + headerH + 0.004f;
        const float sbH = searchBarH - 0.005f;
        const uint32_t sbBg     = searchTyping ? 0x1F2937F0u : col::kFooterBg;
        const uint32_t sbBorder = searchTyping ? col::kAccentPink
                                               : (searchQueryLen > 0 ? col::kAccentPurple : col::kBorder);
        drawFrameBox(x + 0.008f, sy, w - 0.016f, sbH, sbBg, sbBorder);
        drawRect(x + 0.008f, sy, 0.0030f, sbH,
                 searchTyping ? col::kAccentPink : (searchQueryLen > 0 ? col::kAccentPurple : col::kTextDim));

        char searchLeft[128];
        uint32_t searchLeftCol = col::kTextDim;
        if (searchTyping) {
            const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
            std::snprintf(searchLeft, sizeof(searchLeft), "%s: %s%s",
                          tr(Str::SearchLabel), searchQuery, blink ? "_" : " ");
            searchLeftCol = col::kTextPrimary;
        } else if (searchQueryLen > 0) {
            std::snprintf(searchLeft, sizeof(searchLeft), "%s: %s", tr(Str::SearchLabel), searchQuery);
            searchLeftCol = col::kAccentPink;
        } else {
            std::snprintf(searchLeft, sizeof(searchLeft), "%s", tr(Str::SearchPlaceholder));
            searchLeftCol = col::kTextDim;
        }
        drawText(searchLeft, x + 0.016f, sy + 0.0045f, 0.0124f, searchLeftCol, 0);

        char searchRight[64];
        uint32_t searchRightCol = col::kTextSecondary;
        if (searchTyping) {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchMatchesTypingFmt), found);
            searchRightCol = (found == 0 && searchQueryLen > 0) ? col::kAccentRed : col::kAccentPink;
        } else if (searchQueryLen > 0) {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchMatchesClearFmt), found);
            searchRightCol = (found == 0) ? col::kAccentRed : col::kAccentPurple;
        } else {
            std::snprintf(searchRight, sizeof(searchRight), tr(Str::SearchTotalFmt), found);
            searchRightCol = col::kTextDim;
        }
        drawText(searchRight, x + w - 0.015f, sy + 0.0052f, 0.0110f, searchRightCol, 2);

        // Category Tabs bar
        const float ty = y + headerH + searchBarH + 0.003f;
        constexpr int nTabs = static_cast<int>(SceneCategory::COUNT);
        const float tabW = (w - 0.012f) / static_cast<float>(nTabs);
        for (int t = 0; t < nTabs; ++t) {
            const SceneCategory sc = static_cast<SceneCategory>(t);
            const bool active = (sc == cat);
            const float tx = x + 0.006f + static_cast<float>(t) * tabW;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f,
                     active ? col::kTabActiveBg : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, col::kAccentPink);
            }
            drawText(categoryLabel(sc), tx + tabW * 0.5f, ty + 0.0045f, 0.0096f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        // Compact Pack Filter Bar right under Category Tabs
        const float py = y + headerH + searchBarH + tabsH + 0.002f;
        drawRect(x + 0.006f, py, w - 0.012f, packBarH - 0.004f, col::kFooterBg);
        drawRect(x + 0.006f, py, 0.0028f, packBarH - 0.004f,
                 (safePackIdx > 0) ? col::kAccentTeal : col::kAccentPurple);

        // "◄ Пак: OARE — 12 (289) ►": scenes found with the current query/filters, the pack's total in parentheses
        char packLeft[128];
        if (nPacks > 0) {
            const PackOptionView& pk = (*st.availablePacks)[static_cast<size_t>(safePackIdx)];
            const char* pkLbl = pk.name.empty() ? tr(Str::CatAll) : pk.label.c_str();
            std::snprintf(packLeft, sizeof(packLeft), tr(Str::SearchPackFmt),
                          pkLbl, found, pk.sceneCount);
        } else {
            std::snprintf(packLeft, sizeof(packLeft), tr(Str::SearchPackFallbackFmt),
                          tr(Str::CatAll), found, st.loadedSceneCount);
        }
        drawText(truncateUtf8(packLeft, 28).c_str(), x + 0.013f, py + 0.0040f, 0.0108f,
                 (safePackIdx > 0) ? col::kAccentTeal : col::kTextPrimary, 0);
        drawText(tr(Str::SearchPackHint), x + w - 0.010f, py + 0.0048f, 0.0096f,
                 col::kTextDim, 2);

        // Stage filter tabs (R): All / Endings / First / Middle
        const float gy = y + headerH + searchBarH + tabsH + packBarH + 0.001f;
        constexpr int nStages = static_cast<int>(SceneStage::COUNT);
        const float stW = (w - 0.012f) / static_cast<float>(nStages);
        for (int t = 0; t < nStages; ++t) {
            const SceneStage sg = static_cast<SceneStage>(t);
            const bool active = (sg == stage);
            const float tx = x + 0.006f + static_cast<float>(t) * stW;
            drawRect(tx + 0.001f, gy, stW - 0.002f, stageBarH - 0.006f, active ? 0x14B8A655u : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, gy + stageBarH - 0.0085f, stW - 0.002f, 0.0025f, col::kAccentTeal);
            }
            drawText(stageLabel(sg), tx + stW * 0.5f, gy + 0.0040f, 0.0108f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        const float listY = y + headerH + searchBarH + tabsH + packBarH + stageBarH + 0.004f;
        if (total == 0) {
            if (stage != SceneStage::ALL &&
                !filterScenes(st, cat, safePackIdx, searchQuery, searchQueryLen).empty()) {
                drawText(tr(Str::SearchEmptyStage), x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            } else if (searchQueryLen > 0) {
                char emptyMsg[160];
                std::snprintf(emptyMsg, sizeof(emptyMsg), tr(Str::SearchEmptyQueryFmt), searchQuery);
                drawText(emptyMsg, x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            } else {
                drawText(tr(Str::SearchEmptyFilter),
                         x + w * 0.5f, listY + 0.009f, 0.0130f, col::kTextDim, 1);
            }
        } else {
            const bool showPackTag = (safePackIdx == 0);
            for (int vi = 0; vi < visible; ++vi) {
                const int idx = scroll + vi;
                if (idx >= total) break;
                const SceneEntryView& sc = *filtered[static_cast<size_t>(idx)];
                const float ry = listY + static_cast<float>(vi) * rowH;
                const bool sel = (idx == cursor);
                // Scenes of an expanded sequence are listed indented under its first scene
                const bool  seqChild = isSequenceChildRow(st, sc, expandedIdx);
                const float ix       = x + (seqChild ? 0.031f : 0.013f);

                if (seqChild) {
                    drawRect(x + 0.019f, ry, 0.0016f, rowH, col::kAccentTeal);
                }
                if (sel) {
                    drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f,
                             queueMode ? 0x22C55E34u : 0xA855F738u);
                    drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f,
                             queueMode ? col::kAccentGreen : col::kAccentPurple);
                }

                const int tex = iconCache_.get(sc.iconPath);
                constexpr float iconH = 0.023f;
                const float iconW = iconWidthForHeight(iconH);
                const float tx = ix + std::max(iconW, 0.016f) + 0.007f;
                if (tex >= 0) {
                    drawImage(tex, ix, ry + (rowH - iconH) * 0.5f, iconW, iconH, sel ? 1.0f : 0.80f);
                } else {
                    // Crisp category/actor fallback glyph when icon texture isn't loaded
                    uint32_t gCol = col::kAccentBlue;
                    const char* glyph = "•";
                    if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::SEX))) {
                        gCol = col::kAccentPink;
                        glyph = "♥";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::ORAL))) {
                        gCol = col::kAccentPurple;
                        glyph = "♦";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::FURNITURE))) {
                        gCol = col::kAccentAmber;
                        glyph = "■";
                    } else if (sc.categoryMask & (1u << static_cast<uint8_t>(SceneCategory::FOREPLAY))) {
                        gCol = col::kAccentTeal;
                        glyph = "✦";
                    } else if (sc.actorCount == 1) {
                        gCol = col::kAccentBlue;
                        glyph = "1";
                    } else if (sc.actorCount >= 3) {
                        gCol = col::kAccentPurple;
                        glyph = "+";
                    }
                    drawRect(ix, ry + 0.0060f, 0.016f, 0.021f, (gCol & 0xFFFFFF00u) | 0x30u);
                    drawText(glyph, ix + 0.008f, ry + 0.0080f, 0.0122f, gCol, 1);
                }

                // Right badges: [Pack] (when Pack: All) + [XP] + optional furniture + position in an ordered
                // sequence ("3/5": 1 = first scene, 5/5 = ending)
                char tag[112];
                const char* pkStr = sc.modpack.empty() ? "OStim" : sc.modpack.c_str();
                const char* furnStr = i18n::translateFurnitureType(sc.furnitureType.c_str());
                const bool hasFurn = (furnStr && furnStr[0] != '\0');
                if (showPackTag) {
                    if (hasFurn) {
                        std::snprintf(tag, sizeof(tag), "[%s] [%dP] %s",
                                      pkStr, sc.actorCount, furnStr);
                    } else {
                        std::snprintf(tag, sizeof(tag), "[%s] [%dP]", pkStr, sc.actorCount);
                    }
                } else {
                    if (hasFurn) {
                        std::snprintf(tag, sizeof(tag), "[%dP] • %s", sc.actorCount, furnStr);
                    } else {
                        std::snprintf(tag, sizeof(tag), "[%dP]", sc.actorCount);
                    }
                }
                const bool inSeq = (sc.seqPos > 0 && sc.seqLen > 0);
                if (inSeq) {
                    const size_t tl = std::strlen(tag);
                    std::snprintf(tag + tl, sizeof(tag) - tl, "  %d/%d", sc.seqPos, sc.seqLen);
                }

                // Name; "[+]" / "[-]" marks the first scene of a sequence (X unfolds / folds it).
                // Cut only where it would run into the tag on the right (widths estimated: no text metrics API).
                const float nameCharW = iconWidthForHeight(0.0120f) * 0.54f;
                const float tagCharW  = iconWidthForHeight(0.0104f) * 0.54f;
                const float tagLeft   = (x + w - 0.012f) - static_cast<float>(utf8Codepoints(tag)) * tagCharW;
                const float room      = tagLeft - 0.009f - tx;
                const size_t maxNameChars =
                    static_cast<size_t>(std::clamp(room / std::max(nameCharW, 1e-4f), 8.0f, 200.0f));
                const std::string& baseName = sc.name.empty() ? sc.sceneId : sc.name;
                std::string nm;
                if (sc.stage == SceneStage::FIRST && !seqChild) {
                    const bool open = (st.allScenes && expandedIdx >= 0 &&
                                       expandedIdx < static_cast<int>(st.allScenes->size()) &&
                                       &sc == &(*st.allScenes)[static_cast<size_t>(expandedIdx)]);
                    nm = std::string(open ? "[-] " : "[+] ") + truncateUtf8(baseName, maxNameChars > 4u ? maxNameChars - 4u : 4u);
                } else {
                    nm = truncateUtf8(baseName, maxNameChars);
                }
                drawText(nm.c_str(), tx, ry + 0.008f, 0.0120f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                uint32_t tagCol = col::kTextDim;
                if (hasFurn) {
                    tagCol = col::kAccentAmber;
                } else if (sc.actorCount >= 3) {
                    tagCol = col::kAccentPurple;
                } else if (sc.actorCount == 1) {
                    tagCol = col::kAccentBlue;
                } else if (showPackTag) {
                    tagCol = col::kTextSecondary;
                }
                drawText(tag, x + w - 0.012f, ry + 0.0085f, 0.0104f, tagCol, 2);
            }
            drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        char foot[192];
        if (searchTyping) {
            std::snprintf(foot, sizeof(foot), "%s", tr(Str::SearchFooterTyping));
        } else if (queueMode) {
            std::snprintf(foot, sizeof(foot),
                          ru ? "Enter +Очередь  Shift+Enter Цепочка  Z Отмена  P Предпр.  Bksp Готово  %d/%d"
                             : "Enter +Queue  Shift+Enter Chain  Z Undo  P Preview  Bksp Done  %d/%d",
                          total > 0 ? (cursor + 1) : 0, total);
        } else if (searchQueryLen > 0) {
            std::snprintf(foot, sizeof(foot), tr(Str::SearchFooterQueryFmt),
                          total > 0 ? (cursor + 1) : 0, total);
        } else {
            std::snprintf(foot, sizeof(foot), tr(Str::SearchFooterDefaultFmt),
                          total > 0 ? (cursor + 1) : 0, total);
        }
        drawText(foot, x + 0.008f, fy + 0.0065f, 0.0094f,
                 searchTyping ? col::kAccentPink : (queueMode ? col::kAccentGreen : col::kTextDim), 0);
    }

    // 6. FURNITURE_MENU
    void drawFurnitureMenu(const UiViewState& st, int cursor, int scroll) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.265f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.036f;
        constexpr float footerH = 0.030f;

        const int nFurn   = static_cast<int>(st.nearbyFurniture.size());
        const int total   = nFurn + 2;
        const int visible = std::min(total, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        char sub[96];
        std::snprintf(sub, sizeof(sub), tr(Str::FurnSubFmt), nFurn);
        drawPanelHeader(x, y, w, headerH, tr(Str::FurnTitle), sub, col::kAccentAmber);

        const char* uM = tr(Str::UnitMeters);
        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (sel) {
                drawRect(x + 0.006f, ry + 0.002f, w - 0.016f, rowH - 0.004f, 0xF59E0B38u);
                drawRect(x + 0.006f, ry + 0.002f, 0.0032f, rowH - 0.004f, col::kAccentAmber);
            }

            if (idx == 0) {
                drawText(tr(Str::FurnGroundPos), x + 0.014f, ry + 0.009f, 0.0140f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                char zeroDist[24];
                std::snprintf(zeroDist, sizeof(zeroDist), "0.0%s", uM);
                drawText(zeroDist, x + w - 0.016f, ry + 0.0095f, 0.0125f, col::kAccentGreen, 2);
            } else if (idx <= nFurn) {
                const FurnitureSpotView& f = st.nearbyFurniture[static_cast<size_t>(idx - 1)];
                const char* locName = i18n::translateFurnitureType(f.type.c_str());
                char leftBuf[96];
                std::snprintf(leftBuf, sizeof(leftBuf), "%s (%s)",
                              (locName && locName[0]) ? locName : f.type.c_str(), f.type.c_str());
                char distBuf[32];
                std::snprintf(distBuf, sizeof(distBuf), "%.1f%s", f.distanceMeters, uM);
                drawText(leftBuf, x + 0.014f, ry + 0.009f, 0.0138f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText(distBuf, x + w - 0.016f, ry + 0.0095f, 0.0125f, col::kAccentAmber, 2);
            } else {
                drawText(tr(Str::FurnRescan), x + 0.014f, ry + 0.009f, 0.0138f,
                         sel ? col::kAccentBlue : col::kTextSecondary, 0);
            }
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::FurnFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 7. SETTINGS_MENU (Categorized 7-Tab OStim MCM-Style Configuration)
    void drawSettingsMenu(const UiViewState& st, int cursor, int scroll, SettingsTab tab) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.365f);
        constexpr float headerH = 0.056f;
        constexpr float tabsH   = 0.030f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        int itemCount = 0;
        const SettingItemDesc* items = settingsTabItems(tab, itemCount);
        const int totalRows = itemCount + 2;  // +2: Save INI, Reset Defaults
        clampScroll(cursor, scroll, totalRows);

        const int visible = std::min(totalRows, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const char* curDesc = (cursor >= 0 && cursor < itemCount)
                                  ? i18n::settingDesc(items[cursor].labelId)
                                  : nullptr;
        const float descH = (curDesc != nullptr) ? 0.030f : 0.0f;
        const float h     = headerH + tabsH + listH + descH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[160];
        std::snprintf(sub, sizeof(sub), tr(Str::SettingsSubFmt),
                      settingsTabLabel(tab), itemCount);
        drawPanelHeader(x, y, w, headerH, tr(Str::SettingsTitle), sub, col::kAccentTeal);

        // 6-Tab Bar matching SEARCH_MENU visual style
        const float ty = y + headerH + 0.004f;
        constexpr int nTabs = static_cast<int>(SettingsTab::COUNT);
        const float tabW = (w - 0.016f) / static_cast<float>(nTabs);
        for (int t = 0; t < nTabs; ++t) {
            const SettingsTab stTab = static_cast<SettingsTab>(t);
            const bool active = (stTab == tab);
            const float tx = x + 0.008f + static_cast<float>(t) * tabW;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f,
                     active ? 0x14B8A655u : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, col::kAccentTeal);
            }
            drawText(settingsTabLabel(stTab), tx + tabW * 0.5f, ty + 0.0050f, 0.0100f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        const OStimConfig& c = st.settings;
        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const float listY = y + headerH + tabsH + 0.004f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (idx == itemCount) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0x14B8A638u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentTeal);
            }

            if (idx == itemCount) {
                drawText(tr(Str::SettingsSaveIni), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentGreen, 2);
                continue;
            }
            if (idx == itemCount + 1) {
                drawText(tr(Str::SettingsResetDefaults), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentAmber, 2);
                continue;
            }

            const SettingItemDesc& desc = items[idx];
            char val[64] = {};
            uint32_t vc = col::kAccentTeal;

            if (desc.kind == SettingKind::Language) {
                i18n::formatLanguageSettingValue(c.language, val, sizeof(val));
                vc = col::kAccentPink;
            } else if (desc.kind == SettingKind::VsuMode && desc.iField != nullptr) {
                const int mv = std::clamp(c.*(desc.iField), 0, 2);
                const char* mTxt = (mv == 1) ? tr(Str::VsuStaged)
                                 : (mv == 2) ? tr(Str::VsuBottomOnly)
                                             : tr(Str::VsuOff);
                std::snprintf(val, sizeof(val), "◄ %s ►", mTxt);
                vc = (mv == 0) ? col::kTextDim : col::kAccentPink;
            } else if (desc.kind == SettingKind::IntAutoCount && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField),
                                          static_cast<int>(std::lround(desc.minVal)),
                                          static_cast<int>(std::lround(desc.maxVal)));
                if (iv <= 0) {
                    std::snprintf(val, sizeof(val), "◄ %s ►", tr(Str::LangAuto));
                    vc = col::kAccentTeal;
                } else {
                    std::snprintf(val, sizeof(val), "◄ %d ►", iv);
                    vc = col::kAccentPink;
                }
            } else if (desc.kind == SettingKind::VoicePackFemale || desc.kind == SettingKind::VoicePackMale) {
                const bool isFem = (desc.kind == SettingKind::VoicePackFemale);
                const auto& opts = isFem ? view_.voicePacksFemale : view_.voicePacksMale;
                const std::string& curPack = isFem ? c.voicePackFemale : c.voicePackMale;
                const bool ru = (i18n::getLang() == i18n::Lang::RU);
                if (opts.size() <= 1) {
                    std::snprintf(val, sizeof(val), "%s", ru ? "По умолчанию (нет паков)" : "Default (no packs)");
                    vc = col::kTextDim;
                } else {
                    std::string disp = curPack.empty() ? "default" : curPack;
                    if (_stricmp(disp.c_str(), "default") == 0) {
                        disp = ru ? "По умолчанию" : "Default";
                        vc = col::kAccentTeal;
                    } else if (_stricmp(disp.c_str(), "random") == 0) {
                        disp = ru ? "Случайный" : "Random";
                        vc = col::kAccentAmber;
                    } else {
                        disp = truncateUtf8(disp, 18);
                        vc = col::kAccentPink;
                    }
                    std::snprintf(val, sizeof(val), "◄ %s ►", disp.c_str());
                }
            } else if (desc.kind == SettingKind::GamepadMenuChord && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField), 0, gamepad::kChordCount - 1);
                std::snprintf(val, sizeof(val), "◄ %s ►", gamepad::menuChordLabel(iv));
                vc = col::kAccentPink;
            } else if (desc.kind == SettingKind::GamepadEndScene && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField), 0, gamepad::kEndBindCount - 1);
                const char* lbl = (iv == gamepad::kEndDisabled) ? tr(Str::Off) : gamepad::endSceneBindLabel(iv);
                std::snprintf(val, sizeof(val), "◄ %s ►", lbl);
                vc = (iv == gamepad::kEndDisabled) ? col::kTextDim : col::kAccentAmber;
            } else if (desc.kind == SettingKind::GamepadSpeedBind && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField), 0, gamepad::kSpeedPresetCount - 1);
                const char* lbl = (iv == gamepad::kSpeedOff) ? tr(Str::Off) : gamepad::speedBindLabel(iv);
                std::snprintf(val, sizeof(val), "◄ %s ►", lbl);
                vc = (iv == gamepad::kSpeedOff) ? col::kTextDim : col::kAccentTeal;
            } else if (desc.kind == SettingKind::GamepadActionBind && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField), 0, gamepad::kBindCount - 1);
                const char* lbl = (iv == gamepad::kBindNone) ? tr(Str::Off) : gamepad::actionBindLabel(iv);
                std::snprintf(val, sizeof(val), "◄ %s ►", lbl);
                vc = (iv == gamepad::kBindNone) ? col::kTextDim : col::kAccentTeal;
            } else if (desc.kind == SettingKind::GamepadQuickAlign && desc.iField != nullptr) {
                const int iv = std::clamp(c.*(desc.iField), 0, gamepad::kQuickAlignCount - 1);
                const char* lbl = (iv == gamepad::kQuickAlignOff) ? tr(Str::Off) : gamepad::quickAlignModeLabel(iv);
                std::snprintf(val, sizeof(val), "◄ %s ►", lbl);
                vc = (iv == gamepad::kQuickAlignOff) ? col::kTextDim : col::kAccentPink;
            } else if (desc.kind == SettingKind::Bool && desc.bField != nullptr) {
                const bool bv = c.*(desc.bField);
                std::snprintf(val, sizeof(val), "%s", boolTxt(bv));
                vc = boolCol(bv);
            } else if (desc.fField != nullptr) {
                const float fv = c.*(desc.fField);
                switch (desc.kind) {
                    case SettingKind::FloatPct:
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(fv * 100.0f)));
                        break;
                    case SettingKind::FloatRawPct:
                        std::snprintf(val, sizeof(val), "◄ %.0f%% ►", fv);
                        break;
                    case SettingKind::FloatMult:
                        std::snprintf(val, sizeof(val), "◄ %.1fx ►", fv);
                        break;
                    case SettingKind::FloatSec:
                        std::snprintf(val, sizeof(val), "◄ %.1f%s ►", fv, tr(Str::UnitSec));
                        break;
                    case SettingKind::FloatMeters:
                        std::snprintf(val, sizeof(val), "◄ %.0f%s ►", fv, tr(Str::UnitMeters));
                        break;
                    case SettingKind::FloatSpeed:
                        std::snprintf(val, sizeof(val), "◄ %.1f %s ►", fv, tr(Str::UnitMetersPerSec));
                        break;
                    case SettingKind::FloatDeg:
                        std::snprintf(val, sizeof(val), "◄ %.0f° ►", fv);
                        break;
                    case SettingKind::FloatRate:
                        std::snprintf(val, sizeof(val), "◄ %.2f%s ►", fv, tr(Str::UnitPerSec));
                        break;
                    default:
                        std::snprintf(val, sizeof(val), "◄ %.2f ►", fv);
                        break;
                }
            }

            drawText(tr(desc.labelId), x + 0.014f, ry + 0.008f, 0.0136f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(val, x + w - 0.016f, ry + 0.0085f, 0.0130f, vc, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        if (curDesc != nullptr) {
            const float dy = y + h - footerH - descH;
            drawRect(x, dy, w, descH, 0x0F172AE6u);
            drawRect(x, dy, w, 0.0014f, col::kSeparator);
            drawText(curDesc, x + 0.010f, dy + 0.0075f, 0.0108f, col::kTextSecondary, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::SettingsFooter),
                 x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // KEYBINDS_MENU: list of rebindable keys + their current key labels, with inline capture prompt.
    void drawKeybindsMenu(const UiViewState& st, int cursor, int scroll, int rebindCap) {
        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.285f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        const int total   = kKeybindCount + 1;  // +reset row
        const int visible = std::min(total, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + listH + footerH;

        using i18n::Str;
        using i18n::tr;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::KeybindsTitle),
                        tr(Str::KeybindsSubtitle), col::kAccentTeal);

        const OStimConfig& c = st.settings;
        const float listY = y + headerH + 0.005f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= total) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (idx == kKeybindCount) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0x14B8A638u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentTeal);
            }

            if (idx < kKeybindCount) {
                const auto& kr = keybindRows()[idx];
                const DWORD vk = c.*(kr.field);
                const bool capturing = (rebindCap == idx);
                const std::string keyLbl = capturing ? std::string(tr(Str::KbPressKey))
                                                     : ("[ " + OStimConfig::vkToShortLabel(vk) + " ]");
                const char* rowLbl = kr.customRu
                                         ? ((i18n::getLang() == i18n::Lang::RU) ? kr.customRu : kr.customEn)
                                         : tr(kr.labelId);
                drawText(rowLbl, x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText(keyLbl.c_str(), x + w - 0.016f, ry + 0.0085f, 0.0130f,
                         capturing ? col::kAccentAmber : (sel ? col::kTextPrimary : col::kAccentTeal), 2);
            } else {
                drawText(tr(Str::KbResetDefaults), x + 0.014f, ry + 0.008f, 0.0136f,
                         sel ? col::kTextPrimary : col::kTextSecondary, 0);
                drawText("[Enter]", x + w - 0.016f, ry + 0.0085f, 0.0130f, col::kAccentGreen, 2);
            }
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        const char* footer = (rebindCap >= 0) ? tr(Str::KbFooterCapture) : tr(Str::KbFooterDefault);
        drawText(footer, x + 0.010f, fy + 0.007f, 0.0115f, col::kTextDim, 0);
    }

    // 8. APPEARANCE_MENU (Appearance / Anatomy Customizer & Presets)
    void drawAppearanceMenu(const UiViewState& st, int cursor, int scroll, int targetIdx, int presetIdx) {
        using i18n::Str;
        using i18n::tr;

        const bool inScene     = st.sceneActive && !st.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(st.actors.size()) : 2;
        const int  safeTarget  = std::clamp(targetIdx, 0, std::max(0, targetCount - 1));

        bool             isFemale    = true;
        bool             isPlayer    = false;
        bool             isDressed   = false;
        bool             hasApplyAll = false;
        FemaleAppearance femApp{};
        MaleAppearance   maleApp{};
        std::string      targetLabel;

        if (inScene) {
            const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
            isFemale    = a.isFemale;
            isPlayer    = a.isPlayer;
            isDressed   = !a.isUndressed;
            hasApplyAll = (countSameGenderActors(st, isFemale) >= 2);
            femApp      = a.femaleApp;
            maleApp     = a.maleApp;

            char tbuf[128];
            const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
            std::snprintf(tbuf, sizeof(tbuf), "[%d/%d] %s",
                          safeTarget + 1, targetCount,
                          a.label.empty() ? fallbackNm.c_str() : a.label.c_str());
            targetLabel = tbuf;
        } else {
            isFemale    = (safeTarget == 0);
            isPlayer    = false;
            isDressed   = false;
            hasApplyAll = false;
            femApp      = st.defaultFemale;
            maleApp     = st.defaultMale;
            targetLabel = tr(isFemale ? Str::AppTargetFemale : Str::AppTargetMale);
        }

        AppRowKind rows[13];
        const int totalRows = buildAppearanceRows(isFemale, hasApplyAll, rows);
        clampScroll(cursor, scroll, totalRows);

        const int nPresets = static_cast<int>(st.appearancePresets.size());
        const int safePreset = (nPresets > 0) ? std::clamp(presetIdx, 0, nPresets - 1) : 0;
        const AppearancePreset* curPreset = (nPresets > 0) ? &st.appearancePresets[static_cast<size_t>(safePreset)] : nullptr;
        const bool isBuiltinPreset = (curPreset != nullptr && curPreset->builtin);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float descBoxH = 0.054f;
        constexpr float footerH  = 0.030f;

        const int visible  = std::min(totalRows, kMaxVisibleRows);
        const float listH  = static_cast<float>(visible) * rowH + 0.012f;
        const float h      = headerH + listH + descBoxH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, tr(Str::AppTitle),
                        tr(inScene ? Str::AppSubInScene : Str::AppSubDefault), col::kAccentPink);

        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const float listY = y + headerH + 0.006f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const AppRowKind rk = rows[idx];
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (rk == AppRowKind::Remember || rk == AppRowKind::ApplyAllGender) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            const char* lbl = "";
            char val[128] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = sel ? col::kTextPrimary : col::kAccentPink;

            switch (rk) {
                case AppRowKind::Actor:
                    lbl = tr(Str::AppRowActor);
                    std::snprintf(val, sizeof(val), "◄ %s ►", targetLabel.c_str());
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;

                case AppRowKind::Nipples:
                    lbl = tr(Str::AppRowNipples);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(femApp.nipples));
                    valCol = boolCol(femApp.nipples);
                    break;

                case AppRowKind::Areolas:
                    lbl = tr(Str::AppRowAreolas);
                    std::snprintf(val, sizeof(val), "◄ %s ►", femaleAreolaLabel(femApp.areolaStyle, isPlayer));
                    valCol = col::kAccentPink;
                    break;

                case AppRowKind::Genitals: {
                    const bool gv = isFemale ? femApp.genitals : maleApp.genitals;
                    lbl = tr(Str::AppRowGenitals);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(gv));
                    valCol = boolCol(gv);
                    break;
                }

                case AppRowKind::GenitalPack:
                    lbl = tr(Str::AppRowGenitalPack);
                    if (isPlayer) {
                        std::snprintf(val, sizeof(val), "%s", femalePackLabel(femApp.genitalPack, true));
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        std::snprintf(val, sizeof(val), "◄ %s ►", femalePackLabel(femApp.genitalPack, false));
                        valCol = col::kAccentPink;
                    }
                    break;

                case AppRowKind::PubicHair: {
                    const int ps = isFemale ? femApp.pubicStyle : maleApp.pubicStyle;
                    lbl = tr(Str::AppRowPubicHair);
                    std::snprintf(val, sizeof(val), "◄ %s ►", pubicStyleLabel(isFemale, ps));
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
                }

                case AppRowKind::BodyMorphs: {
                    const bool ru = (i18n::getLang() == i18n::Lang::RU);
                    lbl = ru ? "Продвинутая внешность" : "Advanced Body Morphs";
                    std::snprintf(val, sizeof(val), "▸");
                    valCol = col::kAccentPurple;
                    break;
                }

                case AppRowKind::Remember:
                    lbl = tr(Str::AppRowRemember);
                    std::snprintf(val, sizeof(val), "%s", boolTxt(st.rememberAppearance));
                    valCol = boolCol(st.rememberAppearance);
                    break;

                case AppRowKind::Preset:
                    lbl = tr(Str::AppRowPreset);
                    if (curPreset) {
                        std::snprintf(val, sizeof(val), "◄ %s ►",
                                      truncateUtf8(appearancePresetLabel(*curPreset), 24).c_str());
                        valCol = curPreset->builtin ? col::kAccentTeal : col::kAccentPurple;
                    } else {
                        std::snprintf(val, sizeof(val), "-");
                        valCol = col::kTextDim;
                    }
                    break;

                case AppRowKind::SaveNewPreset:
                    lbl = tr(Str::AppRowSaveNewPreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case AppRowKind::OverwritePreset:
                    lbl = tr(Str::AppRowOverwritePreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (isBuiltinPreset || !curPreset) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentAmber;
                    }
                    break;

                case AppRowKind::DeletePreset:
                    lbl = tr(Str::AppRowDeletePreset);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (isBuiltinPreset || !curPreset) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case AppRowKind::ApplyAllGender:
                    lbl = tr(isFemale ? Str::AppRowApplyAllF : Str::AppRowApplyAllM);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
            }

            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0132f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0126f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        // Description & contextual note box above footer
        const float descY = y + headerH + listH;
        drawRect(x, descY, w, descBoxH, 0x11161DC8u);
        drawRect(x + 0.008f, descY, w - 0.016f, 0.0014f, col::kSeparator);

        const AppRowKind curRow = (cursor >= 0 && cursor < totalRows) ? rows[cursor] : AppRowKind::Actor;
        char descLine1[256] = {};
        if (curRow == AppRowKind::Preset && curPreset != nullptr) {
            std::snprintf(descLine1, sizeof(descLine1), "%s: %s %s, %s | %s: %s, %s",
                          tr(Str::GenderShortF),
                          tr(Str::AppRowNipples), boolTxt(curPreset->female.nipples),
                          pubicStyleLabel(true, curPreset->female.pubicStyle),
                          tr(Str::GenderShortM),
                          boolTxt(curPreset->male.genitals),
                          pubicStyleLabel(false, curPreset->male.pubicStyle));
        } else {
            const char* d = "";
            switch (curRow) {
                case AppRowKind::Actor:           d = tr(Str::AppDescActor); break;
                case AppRowKind::Nipples:         d = tr(Str::AppDescNipples); break;
                case AppRowKind::Areolas:         d = tr(Str::AppDescAreolas); break;
                case AppRowKind::Genitals:        d = tr(Str::AppDescGenitals); break;
                case AppRowKind::GenitalPack:     d = tr(Str::AppDescGenitalPack); break;
                case AppRowKind::PubicHair:       d = tr(Str::AppDescPubicHair); break;
                case AppRowKind::BodyMorphs:
                    d = (i18n::getLang() == i18n::Lang::RU)
                            ? "Настройка пропорций тела: базовые (грудь, таз, ягодицы) и продвинутые"
                            : "Adjust body proportions: basic (chest, hips, butt) and advanced morphs";
                    break;
                case AppRowKind::Remember:        d = tr(Str::AppDescRemember); break;
                case AppRowKind::SaveNewPreset:   d = tr(Str::AppDescSaveNew); break;
                case AppRowKind::OverwritePreset: d = tr(Str::AppDescOverwrite); break;
                case AppRowKind::DeletePreset:    d = tr(Str::AppDescDelete); break;
                case AppRowKind::ApplyAllGender:  d = tr(isFemale ? Str::AppDescApplyAllF : Str::AppDescApplyAllM); break;
                default: break;
            }
            std::snprintf(descLine1, sizeof(descLine1), "%s", d);
        }
        drawText(truncateUtf8(descLine1, 68).c_str(), x + 0.012f, descY + 0.008f, 0.0116f, col::kTextPrimary, 0);

        const char* noteLine2 = nullptr;
        if (curRow == AppRowKind::GenitalPack && isFemale && isPlayer) {
            noteLine2 = tr(Str::AppNoteLuciaNative);
        } else if ((curRow == AppRowKind::OverwritePreset || curRow == AppRowKind::DeletePreset) && isBuiltinPreset) {
            noteLine2 = tr(Str::AppNoteBuiltinLocked);
        } else if (inScene && isDressed) {
            noteLine2 = tr(Str::AppNoteDressed);
        }
        if (noteLine2 && noteLine2[0] != '\0') {
            drawText(truncateUtf8(noteLine2, 68).c_str(), x + 0.012f, descY + 0.029f, 0.0112f, col::kAccentAmber, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(tr(Str::AppFooter), x + 0.010f, fy + 0.007f, 0.0112f, col::kTextDim, 0);
    }

    // 8b. BODY_MORPH_MENU (Advanced Body Proportions: Basic Group + All Native Groups)
    void drawBodyMorphMenu(const UiViewState& st, int cursor, int scroll, int targetIdx) {
        using i18n::Str;
        using i18n::tr;
        const bool ru          = (i18n::getLang() == i18n::Lang::RU);
        const bool inScene     = st.sceneActive && !st.actors.empty();
        const int  targetCount = inScene ? static_cast<int>(st.actors.size()) : 1;
        const int  safeTarget  = std::clamp(targetIdx, 0, std::max(0, targetCount - 1));

        float morphs[kBodyMorphChannelCount] = {};
        std::string targetLabel;
        if (inScene) {
            const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
            std::memcpy(morphs, a.bodyMorphs, sizeof(morphs));
            char tbuf[128];
            const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
            std::snprintf(tbuf, sizeof(tbuf), "[%d/%d] %s",
                          safeTarget + 1, targetCount,
                          a.label.empty() ? fallbackNm.c_str() : a.label.c_str());
            targetLabel = tbuf;
        } else {
            std::memcpy(morphs, st.playerBodyMorphs, sizeof(morphs));
            targetLabel = ru ? "Игрок" : "Player";
        }

        const BodyMorphRowDesc* rows = bodyMorphRows();
        clampScroll(cursor, scroll, kBodyMorphTotalRows);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float sepGap   = 0.009f;
        constexpr float footerH  = 0.030f;

        const int visible = std::min(kBodyMorphTotalRows - scroll, kMaxVisibleRows);
        int dividerCount = 0;
        for (int vi = 1; vi < visible; ++vi) {
            if (isBodyMorphSectionStart(scroll + vi)) ++dividerCount;
        }
        const float listH = static_cast<float>(visible) * rowH + static_cast<float>(dividerCount) * sepGap + 0.012f;
        const float h     = headerH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        char sub[160];
        std::snprintf(sub, sizeof(sub), "%s  •  %s",
                      targetLabel.c_str(),
                      bodyMorphSectionName(cursor, ru));
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Продвинутая внешность" : "Advanced Appearance",
                        sub, col::kAccentPurple);

        const float listY = y + headerH + 0.006f;
        float sepOff = 0.0f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= kBodyMorphTotalRows) break;
            if (vi > 0 && isBodyMorphSectionStart(idx)) {
                sepOff += sepGap;
                const float sepY = listY + static_cast<float>(vi) * rowH + sepOff - sepGap * 0.5f - 0.0007f;
                drawRect(x + 0.010f, sepY, w - 0.020f, 0.0014f, col::kSeparator);
            }
            const float ry = listY + static_cast<float>(vi) * rowH + sepOff;
            const bool sel = (idx == cursor);

            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, 0xA855F738u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPurple);
            }

            const BodyMorphRowDesc& desc = rows[idx];
            const char* lbl = ru ? desc.labelRu : desc.labelEn;
            char val[48] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = col::kTextSecondary;

            if (desc.channelIdx < 0) {
                std::snprintf(val, sizeof(val), "[Enter]");
                valCol = col::kAccentAmber;
            } else {
                const float v = morphs[desc.channelIdx];
                const int pct = static_cast<int>(std::lround(v * 100.0f));
                if (pct > 0) {
                    std::snprintf(val, sizeof(val), "◄ +%d%% ►", pct);
                    valCol = col::kAccentPink;
                } else if (pct < 0) {
                    std::snprintf(val, sizeof(val), "◄ %d%% ►", pct);
                    valCol = col::kAccentBlue;
                } else {
                    std::snprintf(val, sizeof(val), "◄ 0%% ►");
                    valCol = col::kTextDim;
                }
            }
            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0130f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0124f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, kBodyMorphTotalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Shift+↑/↓ Группа  ◄/► ±5% (Shift ±20%)  Q/E Актёр  Esc"
                    : "Shift+↑/↓ Group  ◄/► ±5% (Shift ±20%)  Q/E Actor  Esc",
                 x + 0.008f, fy + 0.007f, 0.0102f, col::kTextDim, 0);
    }

    // 9. ACTORS_MENU (Scene Cast Presets + Scene Characters & Saved 1:1 Characters)
    void drawActorsMenu(const UiViewState& st, int cursor, int scroll,
                        int targetIdx, int savedIdx, int castPresetIdx,
                        bool renaming, bool renamingCast, const char* renameBuf, ULONGLONG nowMs) {
        using i18n::Str;
        using i18n::tr;
        const bool ru = (i18n::getLang() == i18n::Lang::RU);

        const bool inScene    = st.sceneActive && !st.actors.empty();
        const int  actorCount = static_cast<int>(st.actors.size());
        const int  savedCount = static_cast<int>(st.savedChars.size());
        const int  castCount  = static_cast<int>(st.castPresets.size());
        const int  safeTarget = (actorCount > 0) ? std::clamp(targetIdx, 0, actorCount - 1) : 0;
        const int  safeSaved  = (savedCount > 0) ? std::clamp(savedIdx, 0, savedCount - 1) : 0;
        const int  safeCast   = (castCount > 0)  ? std::clamp(castPresetIdx, 0, castCount - 1) : 0;

        const bool selIsMale = inScene && safeTarget >= 0 && safeTarget < actorCount &&
                               !st.actors[static_cast<size_t>(safeTarget)].isFemale;
        ActorsRowKind rows[20];
        const int totalRows = buildActorsRows(inScene, st.playerHiddenForScene, selIsMale, rows);
        clampScroll(cursor, scroll, totalRows);

        const float x            = panelWidth(0.018f);
        constexpr float y        = 0.045f;
        const float w            = panelWidth(0.355f);
        constexpr float headerH  = 0.056f;
        constexpr float rowH     = 0.032f;
        constexpr float descBoxH = 0.052f;
        constexpr float footerH  = 0.030f;

        const int   visible = std::min(totalRows, kMaxVisibleRows);
        const float listH   = static_cast<float>(visible) * rowH + 0.012f;
        const float h       = headerH + listH + descBoxH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[160];
        if (inScene) {
            std::snprintf(sub, sizeof(sub), tr(Str::ActorsSubInSceneFmt), actorCount, savedCount);
        } else {
            std::snprintf(sub, sizeof(sub), tr(Str::ActorsSubIdleFmt), savedCount);
        }
        drawPanelHeader(x, y, w, headerH,
                        tr(inScene ? Str::ActorsTitleInScene : Str::ActorsTitleSaved),
                        sub, col::kAccentPink);

        const float listY = y + headerH + 0.006f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const ActorsRowKind rk = rows[idx];
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if (rk == ActorsRowKind::SceneChar ||
                rk == ActorsRowKind::SavePlayer1to1 ||
                rk == ActorsRowKind::SavedChar) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f, col::kAccentPinkSoft);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, col::kAccentPink);
            }

            const char* lbl = "";
            char val[160] = {};
            uint32_t lblCol = sel ? col::kTextPrimary : col::kTextSecondary;
            uint32_t valCol = sel ? col::kTextPrimary : col::kAccentPink;

            switch (rk) {
                case ActorsRowKind::CastPreset:
                    lbl = ru ? "Пресет состава" : "Cast Preset";
                    if (castCount > 0) {
                        const auto& cp = st.castPresets[static_cast<size_t>(safeCast)];
                        const std::string nm = truncateUtf8(cp.name, 16);
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s (%dP) ►",
                                      safeCast + 1, castCount, nm.c_str(), cp.actorCount);
                        valCol = col::kAccentPurple;
                    } else {
                        std::snprintf(val, sizeof(val), "%s", ru ? "Нет пресетов" : "No presets");
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ApplyCastPreset:
                    lbl = ru ? "Загрузить состав" : "Spawn Cast Preset";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (castCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentTeal;
                    }
                    break;

                case ActorsRowKind::SaveCastPreset:
                    lbl = ru ? "Сохранить текущий состав" : "Save Current Cast";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::RenameCastPreset:
                    lbl = ru ? "Переименовать пресет" : "Rename Cast Preset";
                    if (renaming && renamingCast) {
                        const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
                        std::snprintf(val, sizeof(val), "[ %s%s ]",
                                      renameBuf ? renameBuf : "", blink ? "_" : " ");
                        lblCol = col::kAccentPink;
                        valCol = col::kTextPrimary;
                    } else {
                        std::snprintf(val, sizeof(val), "[Enter]");
                        if (castCount == 0) {
                            lblCol = col::kTextDim;
                            valCol = col::kTextDim;
                        } else {
                            valCol = col::kAccentAmber;
                        }
                    }
                    break;

                case ActorsRowKind::DeleteCastPreset:
                    lbl = ru ? "Удалить пресет" : "Delete Cast Preset";
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (castCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case ActorsRowKind::SceneChar: {
                    lbl = tr(Str::ActorsRowSceneChar);
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
                    const std::string fallbackNm = std::string(tr(Str::ActorLabel)) + " " + std::to_string(safeTarget + 1);
                    const std::string nm = truncateUtf8(a.label.empty() ? fallbackNm : a.label, 24);
                    std::snprintf(val, sizeof(val), "◄ [%d/%d] %s ►",
                                  safeTarget + 1, actorCount, nm.c_str());
                    valCol = a.isFemale ? col::kAccentPink : col::kAccentBlue;
                    break;
                }

                case ActorsRowKind::ActorVoiceVol: {
                    lbl = tr(Str::ActorsRowVoiceVol);
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
                    const float globalVol = a.isFemale ? st.settings.femaleVoiceVolume : st.settings.maleVoiceVolume;
                    if (a.voiceVolumeOverride < 0.0f) {
                        const int gPct = static_cast<int>(std::lround(std::clamp(globalVol, 0.0f, 1.0f) * 100.0f));
                        std::snprintf(val, sizeof(val),
                                      ru ? "◄ По умолчанию (%d%%) ►" : "◄ Default (%d%%) ►", gPct);
                        valCol = col::kAccentTeal;
                    } else if (a.voiceVolumeOverride <= 0.001f) {
                        std::snprintf(val, sizeof(val),
                                      ru ? "◄ Выкл (вручную) ►" : "◄ Muted (custom) ►");
                        valCol = col::kAccentRed;
                    } else {
                        const int cPct = static_cast<int>(std::lround(std::clamp(a.voiceVolumeOverride, 0.0f, 1.0f) * 100.0f));
                        std::snprintf(val, sizeof(val),
                                      ru ? "◄ %d%% (вручную) ►" : "◄ %d%% (custom) ►", cPct);
                        valCol = col::kAccentAmber;
                    }
                    break;
                }

                case ActorsRowKind::ActorErection: {
                    lbl = tr(Str::ActorsRowErection);
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeTarget)];
                    if (a.erectionOverride == 1) {
                        std::snprintf(val, sizeof(val), ru ? "◄ Вкл (принуд.) ►" : "◄ Erect (forced) ►");
                        valCol = col::kAccentPink;
                    } else if (a.erectionOverride == 2) {
                        std::snprintf(val, sizeof(val), ru ? "◄ Выкл (принуд.) ►" : "◄ Flaccid (forced) ►");
                        valCol = col::kAccentAmber;
                    } else {
                        std::snprintf(val, sizeof(val), ru ? "◄ Авто (PPA) ►" : "◄ Auto (PPA) ►");
                        valCol = col::kAccentTeal;
                    }
                    break;
                }

                case ActorsRowKind::Save1to1:
                    lbl = tr(Str::ActorsRowSave1to1);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::SavePlayer1to1:
                    lbl = tr(Str::ActorsRowSavePlayer1to1);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentGreen;
                    break;

                case ActorsRowKind::RemoveFromScene:
                    lbl = tr(Str::ActorsRowRemoveFromScene);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (actorCount <= 1) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;

                case ActorsRowKind::ReturnPlayer:
                    lbl = tr(Str::ActorsRowReturnPlayer);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    valCol = col::kAccentTeal;
                    break;

                case ActorsRowKind::SavedChar:
                    lbl = tr(Str::ActorsRowSavedChar);
                    if (savedCount > 0) {
                        const auto& sc = st.savedChars[static_cast<size_t>(safeSaved)];
                        const std::string nm = truncateUtf8(sc.name, 20);
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s (%s) ►",
                                      safeSaved + 1, savedCount, nm.c_str(),
                                      tr(sc.isFemale ? Str::GenderShortF : Str::GenderShortM));
                        valCol = sc.isFemale ? col::kAccentPink : col::kAccentBlue;
                    } else {
                        std::snprintf(val, sizeof(val), "%s", tr(Str::ActorsNoSaved));
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ToggleSavedGender:
                    lbl = (i18n::getLang() == i18n::Lang::RU) ? "Пол персонажа" : "Character Gender";
                    if (savedCount > 0) {
                        const auto& sc = st.savedChars[static_cast<size_t>(safeSaved)];
                        std::snprintf(val, sizeof(val), "◄ %s ►",
                                      tr(sc.isFemale ? Str::GenderFemale : Str::GenderMale));
                        valCol = sc.isFemale ? col::kAccentPink : col::kAccentBlue;
                    } else {
                        std::snprintf(val, sizeof(val), "—");
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    }
                    break;

                case ActorsRowKind::ReplaceSelected:
                    lbl = tr(Str::ActorsRowReplaceSelected);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentBlue;
                    }
                    break;

                case ActorsRowKind::AddToScene:
                    lbl = tr(Str::ActorsRowAddToScene);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0 || actorCount >= 8) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentPurple;
                    }
                    break;

                case ActorsRowKind::RenameSaved:
                    lbl = tr(Str::ActorsRowRenameSaved);
                    if (renaming && !renamingCast) {
                        const bool blink = ((nowMs / 450ULL) % 2ULL) == 0ULL;
                        std::snprintf(val, sizeof(val), "[ %s%s ]",
                                      renameBuf ? renameBuf : "", blink ? "_" : " ");
                        lblCol = col::kAccentPink;
                        valCol = col::kTextPrimary;
                    } else {
                        std::snprintf(val, sizeof(val), "[Enter]");
                        if (savedCount == 0) {
                            lblCol = col::kTextDim;
                            valCol = col::kTextDim;
                        } else {
                            valCol = col::kAccentAmber;
                        }
                    }
                    break;

                case ActorsRowKind::DeleteSaved:
                    lbl = tr(Str::ActorsRowDeleteSaved);
                    std::snprintf(val, sizeof(val), "[Enter]");
                    if (savedCount == 0) {
                        lblCol = col::kTextDim;
                        valCol = col::kTextDim;
                    } else {
                        valCol = col::kAccentRed;
                    }
                    break;
            }

            drawText(lbl, x + 0.014f, ry + 0.007f, 0.0132f, lblCol, 0);
            drawText(val, x + w - 0.016f, ry + 0.0075f, 0.0124f, valCol, 2);
        }

        drawScrollbar(x + w - 0.007f, listY, listH - 0.010f, scroll, visible, totalRows);

        // Description & contextual note box above footer
        const float descY = y + headerH + listH;
        drawRect(x, descY, w, descBoxH, 0x11161DC8u);
        drawRect(x + 0.008f, descY, w - 0.016f, 0.0014f, col::kSeparator);

        const ActorsRowKind curRow = (cursor >= 0 && cursor < totalRows) ? rows[cursor] : rows[0];
        const char* desc1 = "";
        const char* note2 = nullptr;

        if (renaming) {
            desc1 = tr(Str::ActorsRenamePrompt);
        } else {
            switch (curRow) {
                case ActorsRowKind::CastPreset:
                    if (castCount > 0) {
                        desc1 = st.castPresets[static_cast<size_t>(safeCast)].actorsDesc.c_str();
                        if (!desc1 || !desc1[0]) {
                            desc1 = ru ? "◄/► выбор пресета • Enter загрузить состав в сцену"
                                       : "◄/► pick preset • Enter spawn cast into scene";
                        }
                    } else {
                        desc1 = ru ? "Сохраните текущий состав сцены с настройками всех актёров"
                                   : "Save current scene cast with all actors' settings";
                    }
                    break;
                case ActorsRowKind::ApplyCastPreset:
                    desc1 = ru ? "Заменить текущих участников сцены на состав из выбранного пресета"
                               : "Replace current scene actors with the selected cast preset";
                    break;
                case ActorsRowKind::SaveCastPreset:
                    desc1 = ru ? "Запомнить всех текущих участников сцены 1:1 (без сохранения по отдельности)"
                               : "Save all current scene actors 1:1 as a reusable cast preset";
                    break;
                case ActorsRowKind::RenameCastPreset:
                    desc1 = ru ? "Переименовать выбранный пресет состава"
                               : "Rename the selected cast preset";
                    break;
                case ActorsRowKind::DeleteCastPreset:
                    desc1 = ru ? "Удалить выбранный пресет состава"
                               : "Delete the selected cast preset";
                    break;
                case ActorsRowKind::SceneChar:       desc1 = tr(Str::ActorsDescSceneChar); break;
                case ActorsRowKind::ActorVoiceVol:
                    desc1 = ru ? "◄/► громкость этого персонажа (выше общей по полу) • Enter — сбросить на «По умолчанию»"
                               : "◄/► per-actor voice volume (overrides global gender volume) • Enter — reset to Default";
                    break;
                case ActorsRowKind::ActorErection:
                    desc1 = ru ? "◄/► ручное управление эрекцией актёра (Авто PPA / Вкл / Выкл) — удобно для MxM сцен"
                               : "◄/► manual per-actor erection override (Auto PPA / Erect / Flaccid) — ideal for MxM scenes";
                    break;
                case ActorsRowKind::Save1to1:        desc1 = tr(Str::ActorsDescSave1to1); break;
                case ActorsRowKind::SavePlayer1to1:  desc1 = tr(Str::ActorsDescSavePlayer1to1); break;
                case ActorsRowKind::RemoveFromScene: desc1 = tr(Str::ActorsDescRemoveFromScene); break;
                case ActorsRowKind::ReturnPlayer:    desc1 = tr(Str::ActorsDescReturnPlayer); break;
                case ActorsRowKind::SavedChar:       desc1 = tr(Str::ActorsDescSavedChar); break;
                case ActorsRowKind::ToggleSavedGender:
                    desc1 = (i18n::getLang() == i18n::Lang::RU)
                                ? "Переключить пол (М/Ж) и сохранить (исправляет VicePeds 1.0.x)"
                                : "Toggle character gender (M/F) and save (fixes VicePeds 1.0.x)";
                    break;
                case ActorsRowKind::ReplaceSelected: desc1 = tr(Str::ActorsDescReplaceSelected); break;
                case ActorsRowKind::AddToScene:      desc1 = tr(Str::ActorsDescAddToScene); break;
                case ActorsRowKind::RenameSaved:     desc1 = tr(Str::ActorsDescRenameSaved); break;
                case ActorsRowKind::DeleteSaved:     desc1 = tr(Str::ActorsDescDeleteSaved); break;
            }
            if (curRow == ActorsRowKind::RemoveFromScene && actorCount <= 1) {
                note2 = tr(Str::ActorsNoteMinOne);
            } else if (curRow == ActorsRowKind::AddToScene && actorCount >= 8) {
                note2 = tr(Str::ActorsNoteMaxActors);
            } else if (savedCount == 0 &&
                       (curRow == ActorsRowKind::ReplaceSelected || curRow == ActorsRowKind::AddToScene ||
                        curRow == ActorsRowKind::RenameSaved || curRow == ActorsRowKind::DeleteSaved)) {
                note2 = tr(Str::ActorsNoSaved);
            }
        }
        drawText(truncateUtf8(desc1, 68).c_str(), x + 0.012f, descY + 0.008f, 0.0116f,
                 renaming ? col::kAccentPink : col::kTextPrimary, 0);
        if (note2 && note2[0] != '\0') {
            drawText(truncateUtf8(note2, 68).c_str(), x + 0.012f, descY + 0.029f, 0.0112f, col::kAccentAmber, 0);
        }

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        const char* footStr = renaming ? tr(Str::ActorsFooterRename)
                                       : tr(inScene ? Str::ActorsFooterInScene : Str::ActorsFooterIdle);
        drawText(footStr, x + 0.010f, fy + 0.007f, 0.0112f,
                 renaming ? col::kAccentPink : col::kTextDim, 0);
    }

    // 3D -> 2D Highlighted Actor Head Marker (capsule + gender accent + downward pointer ▼)
    static void drawHeadMarker(const HeadMarkerView& hm) {
        if (!hm.visible) return;
        const uint32_t accent = hm.isFemale ? 0xFF4F8BFFu : 0x4FA8FFFFu;  // #FF4F8B (F) / #4FA8FF (M)
        const std::string lbl = truncateUtf8(hm.label, 28);

        // Estimate capsule width from UTF-8 codepoint count
        size_t cpCount = 0;
        for (size_t i = 0; i < lbl.size(); ) {
            const unsigned char c = static_cast<unsigned char>(lbl[i]);
            size_t adv = 1;
            if ((c & 0xE0u) == 0xC0u)      adv = 2;
            else if ((c & 0xF0u) == 0xE0u) adv = 3;
            else if ((c & 0xF8u) == 0xF0u) adv = 4;
            i += adv;
            ++cpCount;
        }
        const float boxW = std::clamp(0.036f + static_cast<float>(cpCount) * 0.0068f, 0.090f, 0.210f);
        constexpr float boxH     = 0.028f;
        constexpr float arrowGap = 0.013f;

        const float bx = std::clamp(hm.sx - boxW * 0.5f, 0.010f, 0.990f - boxW);
        const float by = std::clamp(hm.sy - boxH - arrowGap, 0.012f, 0.940f - boxH);

        drawFrameBox(bx, by, boxW, boxH, 0x0D1117DCu, col::kBorder);
        // Left & bottom gender-colored accent bars
        drawRect(bx, by, 0.0032f, boxH, accent);
        drawRect(bx, by + boxH - 0.0024f, boxW, 0.0024f, accent);

        drawText(lbl.c_str(), bx + boxW * 0.5f + 0.0015f, by + 0.0055f, 0.0132f, col::kTextPrimary, 1);

        // Crisp downward pointer ▼ right below the capsule pointing to actor's head
        const float ax = std::clamp(hm.sx, bx + 0.010f, bx + boxW - 0.010f);
        const float ay = by + boxH - 0.0015f;
        drawText("▼", ax + 0.0008f, ay + 0.0012f, 0.0155f, 0x000000CCu, 1);
        drawText("▼", ax, ay, 0.0155f, accent, 1);
    }

    static const char* lightPresetLabel(int p, bool ru) {
        switch (p) {
            case 1: return ru ? "Тёплый закат (3200K)" : "Warm Sunset (3200K)";
            case 2: return ru ? "Vice Неон (Pink/Cyan)" : "Vice Neon (Pink/Cyan)";
            case 3: return ru ? "Лунный свет (7200K)" : "Moonlight (7200K)";
            case 4: return ru ? "Свеча (2400K)" : "Candlelight (2400K)";
            default: return ru ? "Нейтральный (5600K)" : "Neutral Studio (5600K)";
        }
    }

    static const char* lightModeLabel(int m, bool ru) {
        switch (m) {
            case 0: return ru ? "Выкл" : "Off";
            case 2: return ru ? "Всегда Вкл" : "Always On";
            default: return ru ? "Авто (Ночь/Интерьер)" : "Auto (Night/Interior)";
        }
    }

    static const char* facialPresetLabel(int p, bool ru) {
        switch (p) {
            case 1:  return ru ? "Нейтральное" : "Neutral";
            case 2:  return ru ? "Удовольствие" : "Pleasure";
            case 3:  return ru ? "Интенсивное" : "Intense";
            case 4:  return ru ? "Кульминация" : "Climax";
            case 5:  return ru ? "Ахегао" : "Ahegao";
            case 6:  return ru ? "Послевкусие" : "Afterglow";
            case 7:  return ru ? "Поцелуй" : "Kiss";
            case 8:  return ru ? "Открытый рот" : "Open Mouth";
            case 9:  return ru ? "Смущение" : "Shy";
            case 10: return ru ? "Улыбка" : "Smile";
            default: return ru ? "Авто (Сцена)" : "Auto (Scene)";
        }
    }

    // 10. PHOTO_STUDIO_MENU — 2-Tab PhotoMode (Freeze/Roll/DoF/Facial) & Studio Lighting Toolkit
    void drawPhotoStudioMenu(const UiViewState& st, int cursor, int scroll,
                             int tab, int actorIdx, int lightSlot) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int totalRows = (tab == 0) ? 11 : 12;
        clampScroll(cursor, scroll, totalRows);

        const float x = panelWidth(0.018f);
        constexpr float y = 0.045f;
        const float w = panelWidth(0.360f);
        constexpr float headerH = 0.056f;
        constexpr float tabsH   = 0.030f;
        constexpr float rowH    = 0.032f;
        constexpr float footerH = 0.030f;

        const int visible = std::min(totalRows, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + tabsH + listH + footerH;

        const uint32_t accent = (tab == 0) ? col::kAccentTeal : col::kAccentAmber;
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);

        char sub[128];
        if (tab == 0) {
            std::snprintf(sub, sizeof(sub),
                          ru ? "%s  •  Крен %.0f°  •  Фокус %.2fм" : "%s  •  Roll %.0f°  •  Focus %.2fm",
                          st.photoFrozen ? (ru ? "СТОП-КАДР" : "FROZEN") : (ru ? "Живая сцена" : "Live Scene"),
                          st.cameraRollDeg, st.dofFocusDist);
        } else {
            std::snprintf(sub, sizeof(sub),
                          ru ? "Активно ламп: %d  •  %02d:00 (%s)" : "Active Lights: %d  •  %02d:00 (%s)",
                          st.activeLightCount, st.autoLightHour,
                          st.autoLightInterior ? (ru ? "Интерьер" : "Interior") : (ru ? "Улица" : "Outdoor"));
        }
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Фоторежим и Студийный Свет" : "PhotoMode & Studio Lighting",
                        sub, accent);

        // 2-Tab Bar (Q / E)
        const float ty = y + headerH + 0.004f;
        const float tabW = (w - 0.016f) * 0.5f;
        const char* tabNames[2] = {
            ru ? "Фото / DoF / Мимика" : "Photo / DoF / Facial",
            ru ? "Свет и Лампы (1–3)"  : "Lighting & Custom (1–3)"
        };
        for (int t = 0; t < 2; ++t) {
            const bool active = (t == tab);
            const float tx = x + 0.008f + static_cast<float>(t) * tabW;
            const uint32_t tAccent = (t == 0) ? col::kAccentTeal : col::kAccentAmber;
            const uint32_t tBg     = active ? ((t == 0) ? 0x14B8A655u : 0xF59E0B55u) : col::kTabInactiveBg;
            drawRect(tx + 0.001f, ty, tabW - 0.002f, tabsH - 0.006f, tBg);
            if (active) {
                drawRect(tx + 0.001f, ty + tabsH - 0.0085f, tabW - 0.002f, 0.0025f, tAccent);
            }
            drawText(tabNames[t], tx + tabW * 0.5f, ty + 0.005f, 0.0114f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        auto boolTxt = [](bool v) { return i18n::tr(v ? i18n::Str::On : i18n::Str::Off); };
        auto boolCol = [](bool v) { return v ? col::kAccentGreen : col::kTextDim; };

        const int actorCount = std::max(1, static_cast<int>(st.actors.size()));
        const int safeActor  = std::clamp(actorIdx, 0, actorCount - 1);
        const int safeSlot   = std::clamp(lightSlot, 0, 2);

        const float listY = y + headerH + tabsH + 0.004f;
        for (int vi = 0; vi < visible; ++vi) {
            const int idx = scroll + vi;
            if (idx >= totalRows) break;
            const float ry = listY + static_cast<float>(vi) * rowH;
            const bool sel = (idx == cursor);

            if ((tab == 0 && (idx == 3 || idx == 8)) || (tab == 1 && idx == 6)) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.006f, ry + 0.0015f, w - 0.016f, rowH - 0.003f,
                         (tab == 0) ? 0x14B8A638u : 0xF59E0B38u);
                drawRect(x + 0.006f, ry + 0.0015f, 0.0032f, rowH - 0.003f, accent);
            }

            const char* lbl = "";
            char val[96] = {};
            uint32_t vc = accent;

            if (tab == 0) {
                switch (idx) {
                    case 0:
                        lbl = ru ? "Стоп-кадр (Freeze-Frame)" : "Freeze-Frame PhotoMode";
                        std::snprintf(val, sizeof(val), "%s (%s)", boolTxt(st.photoFrozen), st.keyHints.photoMode.c_str());
                        vc = boolCol(st.photoFrozen);
                        break;
                    case 1:
                        lbl = ru ? "Шаг кадра (±0.05с)" : "Frame Step (±0.05s)";
                        std::snprintf(val, sizeof(val), "%s", st.photoFrozen ? "◄ -0.05s | +0.05s ►" : (ru ? "(Вкл. стоп-кадр)" : "(Freeze first)"));
                        vc = st.photoFrozen ? col::kAccentTeal : col::kTextDim;
                        break;
                    case 2:
                        lbl = ru ? "Крен камеры (Dutch Angle)" : "Camera Roll (Dutch Angle)";
                        std::snprintf(val, sizeof(val), "◄ %+.0f° ►  [Enter=0]", st.cameraRollDeg);
                        vc = (std::fabs(st.cameraRollDeg) > 0.5f) ? col::kAccentPink : col::kTextSecondary;
                        break;
                    case 3:
                        lbl = ru ? "Глубина резкости (DoF)" : "Depth of Field (DoF)";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofEnabled));
                        vc = boolCol(st.dofEnabled);
                        break;
                    case 4:
                        lbl = ru ? "Автофокус (взгляд камеры)" : "DoF Auto-Focus (Camera Gaze)";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofAutoFocus));
                        vc = boolCol(st.dofAutoFocus);
                        break;
                    case 5:
                        lbl = ru ? "Дистанция фокуса" : "Focus Distance";
                        if (st.dofAutoFocus) {
                            std::snprintf(val, sizeof(val), "%s %.2f m", ru ? "Авто:" : "Auto:", st.dofFocusDist);
                            vc = col::kTextSecondary;
                        } else {
                            std::snprintf(val, sizeof(val), "◄ %.2f m ►", st.dofManualDist);
                            vc = col::kAccentTeal;
                        }
                        break;
                    case 6:
                        lbl = ru ? "Сила размытия (Апертура)" : "DoF Blur Strength";
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(st.dofStrength * 100.0f)));
                        vc = col::kAccentPurple;
                        break;
                    case 7:
                        lbl = ru ? "DoF в режиме Кино / 1-е лицо" : "DoF in Cinematic / POV";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.dofDirectorEnabled));
                        vc = boolCol(st.dofDirectorEnabled);
                        break;
                    case 8: {
                        lbl = ru ? "Актёр (Ручная мимика)" : "Actor (Manual Facial)";
                        const std::string aName = (safeActor < static_cast<int>(st.actors.size()) && !st.actors[safeActor].label.empty())
                                                      ? st.actors[safeActor].label
                                                      : (std::string(i18n::tr(i18n::Str::ActorLabel)) + " " + std::to_string(safeActor + 1));
                        std::snprintf(val, sizeof(val), "◄ [%d/%d] %s ►", safeActor + 1, actorCount,
                                      truncateUtf8(aName, 16).c_str());
                        vc = (safeActor < static_cast<int>(st.actors.size()) && st.actors[static_cast<size_t>(safeActor)].isFemale)
                                 ? col::kAccentPink
                                 : col::kAccentBlue;
                        break;
                    }
                    case 9: {
                        lbl = ru ? "Выражение лица" : "Facial Expression";
                        const int ep = (safeActor < 8) ? st.actorFacialPreset[safeActor] : 0;
                        std::snprintf(val, sizeof(val), "◄ %s ►", facialPresetLabel(ep, ru));
                        vc = (ep == 0) ? col::kTextSecondary : col::kAccentPink;
                        break;
                    }
                    case 10:
                        lbl = ru ? "Сбросить крен и мимику" : "Reset Roll & Facial Overrides";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentAmber;
                        break;
                    default:
                        break;
                }
            } else {
                const auto& cl = st.customLights[safeSlot];
                switch (idx) {
                    case 0:
                        lbl = ru ? "Режим AutoLight" : "AutoLight Mode";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightModeLabel(st.autoLightMode, ru));
                        vc = (st.autoLightMode == 0) ? col::kTextDim : col::kAccentGreen;
                        break;
                    case 1:
                        lbl = ru ? "Цветовая температура / Стиль" : "Color Temperature / Preset";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightPresetLabel(st.autoLightPreset, ru));
                        vc = col::kAccentAmber;
                        break;
                    case 2:
                        lbl = ru ? "Яркость FaceLight" : "FaceLight Brightness";
                        std::snprintf(val, sizeof(val), "◄ %.2fx ►", st.autoLightIntensity);
                        vc = col::kAccentAmber;
                        break;
                    case 3:
                        lbl = ru ? "Радиус освещения" : "Light Range";
                        std::snprintf(val, sizeof(val), "◄ %.1f m ►", st.autoLightRange);
                        vc = col::kAccentAmber;
                        break;
                    case 4:
                        lbl = ru ? "Контровой свет (RimLight)" : "RimLight Strength";
                        std::snprintf(val, sizeof(val), "◄ %d%% ►", static_cast<int>(std::lround(st.autoLightRimStrength * 100.0f)));
                        vc = col::kAccentTeal;
                        break;
                    case 5:
                        lbl = ru ? "Заполняющий свет сцены" : "Intimate / Scene Fill";
                        std::snprintf(val, sizeof(val), "%s", boolTxt(st.autoLightCrotchFill));
                        vc = boolCol(st.autoLightCrotchFill);
                        break;
                    case 6:
                        lbl = ru ? "Слот ручной лампы (Enter Вкл)" : "Custom Light Slot (Enter Toggle)";
                        std::snprintf(val, sizeof(val), "◄ #%d [%s] ►", safeSlot + 1, boolTxt(cl.enabled));
                        vc = cl.enabled ? col::kAccentGreen : col::kTextDim;
                        break;
                    case 7:
                        lbl = ru ? "Поставить лампу в камеру" : "Place Light at Camera";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentTeal;
                        break;
                    case 8:
                        lbl = ru ? "Привязать к лицу / центру" : "Snap to Face / Center";
                        std::snprintf(val, sizeof(val), ru ? "◄ Лицо | Центр ►" : "◄ Face | Center ►");
                        vc = col::kAccentBlue;
                        break;
                    case 9:
                        lbl = ru ? "Цвет ручной лампы" : "Slot Color Preset";
                        std::snprintf(val, sizeof(val), "◄ %s ►", lightPresetLabel(cl.preset, ru));
                        vc = col::kAccentPink;
                        break;
                    case 10:
                        lbl = ru ? "Яркость / Радиус (Shift)" : "Brightness / Range (Shift)";
                        std::snprintf(val, sizeof(val), "◄ %.1fx / %.1fm ►", cl.intensity, cl.range);
                        vc = col::kAccentAmber;
                        break;
                    case 11:
                        lbl = ru ? "Выключить все ручные лампы" : "Reset All Custom Lights";
                        std::snprintf(val, sizeof(val), "[Enter]");
                        vc = col::kAccentRed;
                        break;
                    default:
                        break;
                }
            }

            drawText(lbl, x + 0.012f, ry + 0.008f, 0.0130f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(val, x + w - 0.012f, ry + 0.0085f, 0.0118f, vc, 2);
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, totalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Q/E Вкладка   ◄/► Значение   Enter Действие   Backspace Назад"
                    : "Q/E Tab   ◄/► Adjust   Enter Action   Backspace Back",
                 x + 0.010f, fy + 0.007f, 0.0108f, col::kTextDim, 0);
    }

    static const char* clothSlotLabel(vsu::ClothSlot sl) {
        using i18n::Str;
        using i18n::tr;
        switch (sl) {
            case vsu::ClothSlot::Headgear:   return tr(Str::SlotHeadgear);
            case vsu::ClothSlot::OuterUpper: return tr(Str::SlotOuterUpper);
            case vsu::ClothSlot::Hands:      return tr(Str::SlotHands);
            case vsu::ClothSlot::BodyGear:   return tr(Str::SlotBodyGear);
            case vsu::ClothSlot::MidUpper:   return tr(Str::SlotMidUpper);
            case vsu::ClothSlot::MidLower:   return tr(Str::SlotMidLower);
            case vsu::ClothSlot::Shoes:      return tr(Str::SlotShoes);
            case vsu::ClothSlot::Socks:      return tr(Str::SlotSocks);
            case vsu::ClothSlot::UnderUpper: return tr(Str::SlotUnderUpper);
            case vsu::ClothSlot::UnderLower: return tr(Str::SlotUnderLower);
            default:                         return "";
        }
    }

    static std::string formatMinSec(int sec) {
        char b[24];
        std::snprintf(b, sizeof(b), "%d:%02d", std::max(0, sec) / 60, std::max(0, sec) % 60);
        return b;
    }

    void drawSequencesMenu(const UiViewState& st, int cursor, int scroll,
                           int editIdx, int delConfirmIdx, ULONGLONG delConfirmMs, ULONGLONG nowMs) {
        const bool ru        = (i18n::getLang() == i18n::Lang::RU);
        const int  listCount = st.sequences ? static_cast<int>(st.sequences->size()) : 0;

        // Inline step editor / Draft Queue Builder view
        if (editIdx == kSeqEditDraft || (editIdx >= 0 && editIdx < listCount)) {
            const bool isDraft = (editIdx == kSeqEditDraft);
            const SequenceEntryView& e = isDraft ? st.seqDraft
                                                 : (*st.sequences)[static_cast<size_t>(editIdx)];
            const bool editable = isDraft || e.editable;
            const int stepCount = static_cast<int>(e.stepViews.size());
            const int total     = kSeqEditFirstRow + stepCount;
            clampScroll(cursor, scroll, total);

            const float x = panelWidth(0.018f);
            constexpr float y       = 0.045f;
            const float w = panelWidth(0.380f);
            constexpr float headerH = 0.056f;
            constexpr float rowH    = 0.034f;
            constexpr float footerH = 0.030f;
            const int   visible = std::min(total, kMaxVisibleRows);
            const float listH   = static_cast<float>(visible) * rowH + 0.010f;
            const float h       = headerH + listH + footerH + (stepCount == 0 ? rowH : 0.0f);

            const std::string title = isDraft
                                          ? (ru ? "Конструктор очереди" : "Sequence Queue Builder")
                                          : ((ru ? "Шаги: " : "Steps: ") + truncateUtf8(e.name, 22));
            const std::string sub   = std::to_string(e.steps) + (ru ? " шаг. · " : " steps · ") +
                                      (e.actorCount > 0 ? (std::to_string(e.actorCount) + "P · ") : "") +
                                      formatMinSec(e.totalSec) +
                                      (e.eventCount > 0 ? (" · " + std::to_string(e.eventCount) + (ru ? " соб." : " ev")) : "") +
                                      (editable ? "" : (ru ? " (только чтение)" : " (read-only)"));
            drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
            drawPanelHeader(x, y, w, headerH, title.c_str(), sub.c_str(),
                            isDraft ? col::kAccentTeal : col::kAccentGreen);

            const float listY = y + headerH + 0.005f;
            for (int i = 0; i < visible; ++i) {
                const int idx = scroll + i;
                if (idx >= total) break;
                const float ry  = listY + static_cast<float>(i) * rowH;
                const bool  sel = (idx == cursor);
                if (idx == kSeqEditFirstRow) drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
                if (sel) {
                    drawRect(x + 0.004f, ry, w - 0.012f, rowH - 0.002f, 0x22C55E30u);
                    drawRect(x + 0.004f, ry, 0.0025f, rowH - 0.002f, col::kAccentGreen);
                }
                std::string lbl, val;
                uint32_t vc = col::kTextSecondary;
                bool     on = true;
                if (isDraft) {
                    switch (idx) {
                        case 0:
                            lbl = ru ? "+ Добавить анимации из каталога" : "+ Add animations from Catalog";
                            val = "[Enter] ▸";
                            vc  = col::kAccentGreen;
                            break;
                        case 1:
                            on  = e.playable > 0;
                            lbl = ru ? "Сохранить и запустить" : "Save & Play";
                            val = on ? "[Enter]" : "—";
                            vc  = col::kAccentTeal;
                            break;
                        case 2:
                            on  = stepCount > 0;
                            lbl = ru ? "Сохранить в My Sequences (Del: очистить)" : "Save to My Sequences (Del: clear)";
                            val = on ? "[Enter]" : "—";
                            vc  = col::kAccentBlue;
                            break;
                        case 3:
                            lbl = ru ? "Повторять очередь" : "Loop queue";
                            val = e.loop ? i18n::tr(i18n::Str::On) : i18n::tr(i18n::Str::Off);
                            vc  = e.loop ? col::kAccentGreen : col::kTextDim;
                            break;
                        default: {
                            const int sIdx = idx - kSeqEditFirstRow;
                            const SequenceStepView& sv = e.stepViews[static_cast<size_t>(sIdx)];
                            on = sv.playable;
                            lbl = std::to_string(sIdx + 1) + ". " + truncateUtf8(sv.sceneName, 22);
                            if (sv.speed >= 0) lbl += " [v" + std::to_string(sv.speed + 1) + "]";
                            char durBuf[32];
                            if (sv.durationSec <= 0.05f) {
                                std::snprintf(durBuf, sizeof(durBuf), "%s", ru ? "1 цикл" : "1 pass");
                            } else {
                                std::snprintf(durBuf, sizeof(durBuf), "%.1fs", sv.durationSec);
                            }
                            val = "◄ " + std::string(durBuf) + " ►";
                            if (sv.untilClimax) val += (ru ? " [до пика]" : " [climax]");
                            vc = !on ? col::kTextDim : (sv.untilClimax ? col::kAccentPink : col::kAccentTeal);
                            break;
                        }
                    }
                } else {
                    switch (idx) {
                        case 0:
                            on  = e.playable > 0;
                            lbl = ru ? "Запустить последовательность" : "Play sequence";
                            val = on ? "[Enter]" : "—";
                            vc  = col::kAccentGreen;
                            break;
                        case 1:
                            on  = editable;
                            lbl = ru ? "+ Добавить анимации из каталога" : "+ Add animations from Catalog";
                            val = on ? "[Enter] ▸" : "—";
                            vc  = col::kAccentTeal;
                            break;
                        case 2:
                            on  = editable;
                            lbl = ru ? "Повторять (сохранить в файл)" : "Loop (saved to file)";
                            val = e.loop ? i18n::tr(i18n::Str::On) : i18n::tr(i18n::Str::Off);
                            vc  = e.loop ? col::kAccentGreen : col::kTextDim;
                            break;
                        case 3:
                            on  = editable;
                            lbl = ru ? "Длительность всех шагов" : "Scale all step durations";
                            val = on ? "◄ -10% | +10% ►" : "—";
                            vc  = col::kAccentBlue;
                            break;
                        default: {
                            const int sIdx = idx - kSeqEditFirstRow;
                            const SequenceStepView& sv = e.stepViews[static_cast<size_t>(sIdx)];
                            on = sv.playable;
                            lbl = std::to_string(sIdx + 1) + ". " + truncateUtf8(sv.sceneName, 22);
                            if (sv.speed >= 0) lbl += " [v" + std::to_string(sv.speed + 1) + "]";
                            char durBuf[32];
                            if (sv.durationSec <= 0.05f) {
                                std::snprintf(durBuf, sizeof(durBuf), "%s", ru ? "1 цикл" : "1 pass");
                            } else {
                                std::snprintf(durBuf, sizeof(durBuf), "%.1fs", sv.durationSec);
                            }
                            val = (editable ? "◄ " : "") + std::string(durBuf) + (editable ? " ►" : "");
                            if (sv.untilClimax) val += (ru ? " [до пика]" : " [climax]");
                            else if (sv.hasClimaxEv) val += " ★";
                            if (sv.eventCount > 0) val += " +" + std::to_string(sv.eventCount);
                            vc = !on ? col::kTextDim : (sv.untilClimax || sv.hasClimaxEv ? col::kAccentPink : col::kAccentTeal);
                            break;
                        }
                    }
                }
                drawText(lbl.c_str(), x + 0.012f, ry + 0.009f, 0.0126f,
                         !on ? col::kTextDim : (sel ? col::kTextPrimary : col::kTextSecondary), 0);
                drawText(val.c_str(), x + w - 0.012f, ry + 0.0095f, 0.0110f, on ? vc : col::kTextDim, 2);
            }
            if (stepCount == 0) {
                drawText(ru ? "Очередь пуста — нажмите «+ Добавить анимации из каталога»."
                            : "Queue is empty — select '+ Add animations from Catalog'.",
                         x + 0.012f, listY + static_cast<float>(visible) * rowH + 0.009f, 0.0114f, col::kTextDim, 0);
            }
            drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, total);

            const float fy = y + h - footerH;
            drawRect(x, fy, w, footerH, col::kFooterBg);
            drawText(ru ? "◄/► Длит.(0=1 цикл)  Q/E Порядок  Enter Пик  Del Удал.  Bksp Назад"
                        : "◄/► Dur.(0=1 pass)  Q/E Reorder  Enter Climax  Del Remove  Bksp Back",
                     x + 0.010f, fy + 0.007f, 0.0100f, col::kTextDim, 0);
            return;
        }

        const int  total     = kSeqFirstRow + listCount;
        const bool playing   = st.seqPlayingIdx >= 0;
        clampScroll(cursor, scroll, total);

        const float x = panelWidth(0.018f);
        constexpr float y       = 0.045f;
        const float w = panelWidth(0.365f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;
        const int   visible = std::min(total, kMaxVisibleRows);
        const float listH   = static_cast<float>(visible) * rowH + 0.010f;
        const float h       = headerH + listH + footerH + (listCount == 0 ? rowH : 0.0f);

        std::string sub;
        if (playing) {
            const std::string nm = (st.sequences && st.seqPlayingIdx < listCount)
                                       ? (*st.sequences)[static_cast<size_t>(st.seqPlayingIdx)].name : std::string();
            sub = std::string(st.seqPaused ? (ru ? "Пауза: " : "Paused: ") : (ru ? "Играет: " : "Playing: ")) +
                  truncateUtf8(nm, 24) + "  " + std::to_string(st.seqStep) + "/" + std::to_string(st.seqStepCount);
        } else {
            sub = ru ? "Запись (с авто-обрезкой), конструктор очереди и плейлисты"
                     : "Auto-trimmed recording, queue builder & playlists";
        }
        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH, sequencesTitle(), sub.c_str(), col::kAccentGreen);

        const float listY = y + headerH + 0.005f;
        for (int i = 0; i < visible; ++i) {
            const int idx = scroll + i;
            if (idx >= total) break;
            const float ry  = listY + static_cast<float>(i) * rowH;
            const bool  sel = (idx == cursor);
            if (idx == kSeqFirstRow) drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            if (sel) {
                drawRect(x + 0.004f, ry, w - 0.012f, rowH - 0.002f, 0x22C55E30u);
                drawRect(x + 0.004f, ry, 0.0025f, rowH - 0.002f, col::kAccentGreen);
            }
            std::string lbl, val;
            uint32_t vc = col::kTextSecondary;
            bool     on = true;
            switch (idx) {
                case 0:
                    on = st.sceneActive || st.seqRecording;
                    if (st.seqRecording) {
                        lbl = ru ? "Остановить и сохранить запись" : "Stop and save recording";
                        if (st.seqRecArmed) {
                            val = ru ? "● ОЖИДАНИЕ" : "● ARMED";
                            vc  = col::kAccentAmber;
                        } else {
                            val = "● " + formatMinSec(st.seqRecSec) + " (" + std::to_string(st.seqRecSteps) +
                                  (st.seqRecEvents > 0 ? (" / +" + std::to_string(st.seqRecEvents)) : "") + ")";
                            vc  = col::kAccentRed;
                        }
                    } else {
                        lbl = ru ? "Записать новую (авто-обрезка)" : "Record a new one (auto-trim)";
                        val = on ? "●" : (ru ? "нужна сцена" : "start a scene first");
                        vc  = on ? col::kAccentRed : col::kTextDim;
                    }
                    break;
                case 1:
                    if (st.seqDraft.steps > 0) {
                        lbl = ru ? "Конструктор очереди (черновик)" : "Sequence queue builder (draft)";
                        val = std::to_string(st.seqDraft.steps) + (ru ? " шаг. · " : " st. · ") +
                              formatMinSec(st.seqDraft.totalSec) + " ▸";
                        vc  = col::kAccentTeal;
                    } else {
                        lbl = ru ? "Собрать очередь из каталога" : "Build queue from Catalog";
                        val = ru ? "[+ Выбор] ▸" : "[+ Pick] ▸";
                        vc  = col::kAccentGreen;
                    }
                    break;
                case 2:
                    on  = playing;
                    lbl = st.seqPaused ? (ru ? "Продолжить" : "Resume") : (ru ? "Пауза" : "Pause");
                    val = on ? "[Enter]" : "—";
                    vc  = col::kAccentAmber;
                    break;
                case 3:
                    on  = playing;
                    lbl = ru ? "Предыдущий / следующий шаг" : "Previous / next step";
                    val = on ? "◄ " + std::to_string(st.seqStep) + "/" + std::to_string(st.seqStepCount) + " ►" : "—";
                    vc  = col::kAccentBlue;
                    break;
                case 4: {
                    char scBuf[24];
                    std::snprintf(scBuf, sizeof(scBuf), "◄ %.2fx ►", st.seqDurationScale);
                    lbl = ru ? "Множитель длительности" : "Duration scale";
                    val = scBuf;
                    vc  = (std::fabs(st.seqDurationScale - 1.0f) < 0.01f) ? col::kAccentTeal : col::kAccentAmber;
                    break;
                }
                case 5:
                    on  = playing;
                    lbl = ru ? "Повторять" : "Repeat";
                    val = on ? (st.seqLoop ? i18n::tr(i18n::Str::On) : i18n::tr(i18n::Str::Off)) : "—";
                    vc  = st.seqLoop ? col::kAccentGreen : col::kTextDim;
                    break;
                case 6:
                    on  = playing;
                    lbl = ru ? "Остановить (сцена продолжится)" : "Stop (scene carries on)";
                    val = on ? "[Enter]" : "—";
                    vc  = col::kAccentAmber;
                    break;
                case 7:
                    lbl = ru ? "Перечитать файлы" : "Reload files";
                    val = "[Enter]";
                    vc  = col::kAccentTeal;
                    break;
                default: {
                    const int sIdx = idx - kSeqFirstRow;
                    const SequenceEntryView& e = (*st.sequences)[static_cast<size_t>(sIdx)];
                    on  = e.playable > 0;
                    const bool confirmDel = (delConfirmIdx == sIdx && nowMs >= delConfirmMs && (nowMs - delConfirmMs) < 4000ULL);
                    lbl = std::string(sIdx == st.seqPlayingIdx ? "▶ " : "") + truncateUtf8(e.name, 25);
                    if (confirmDel) {
                        val = ru ? "Del ещё раз — удалить!" : "Press Del again to delete!";
                        vc  = col::kAccentRed;
                    } else if (!on) {
                        val = ru ? "сцены не найдены" : "scenes missing";
                        vc  = col::kTextDim;
                    } else {
                        val = std::to_string(e.actorCount) + "P  " +
                              (e.playable < e.steps ? std::to_string(e.playable) + "/" : std::string()) +
                              std::to_string(e.steps) + (ru ? " шаг.  " : " st.  ") + formatMinSec(e.totalSec);
                        if (e.eventCount > 0) val += " ★" + std::to_string(e.eventCount);
                        if (!e.furniture.empty()) val = truncateUtf8(e.furniture, 9) + "  " + val;
                        vc = (e.playable < e.steps) ? col::kAccentAmber : col::kAccentGreen;
                    }
                    break;
                }
            }
            drawText(lbl.c_str(), x + 0.012f, ry + 0.009f, 0.0132f,
                     !on ? col::kTextDim : (sel ? col::kTextPrimary : col::kTextSecondary), 0);
            drawText(val.c_str(), x + w - 0.012f, ry + 0.0095f, 0.0114f, on ? vc : col::kTextDim, 2);
        }
        if (listCount == 0) {
            drawText(ru ? "Пока пусто. Запишите первую в сцене." : "Nothing here yet. Record your first one in a scene.",
                     x + 0.012f, listY + static_cast<float>(visible) * rowH + 0.009f, 0.0120f, col::kTextDim, 0);
        }
        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, total);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Enter Пуск   → Шаги/Длит.   Del Удалить   Shift+↓ Список"
                    : "Enter Play   → Steps/Dur.   Del Delete   Shift+↓ List",
                 x + 0.010f, fy + 0.007f, 0.0108f, col::kTextDim, 0);
    }

    void drawWardrobeMenu(const UiViewState& st, int cursor, int scroll, int tab, int actorIdx) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int actorCount = static_cast<int>(st.actors.size());
        const int safeActor  = (actorCount > 0) ? std::clamp(actorIdx, 0, actorCount - 1) : 0;
        const int presetCount = static_cast<int>(st.undressPresets.size());
        const int totalRows   = (tab == 0) ? (1 + vsu::kClothSlotCount) : (2 + presetCount);

        constexpr float x       = 0.022f;
        constexpr float y       = 0.145f;
        constexpr float w       = 0.315f;
        constexpr float headerH = 0.042f;
        constexpr float tabsH   = 0.030f;
        constexpr float rowH    = 0.032f;
        constexpr float footerH = 0.028f;

        const int visible = std::min(totalRows, kMaxVisibleRows);
        const float listH = static_cast<float>(visible) * rowH + 0.010f;
        const float h     = headerH + tabsH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH,
                        ru ? "Одежда (по 1) и Пресеты" : "Clothing (Per-Slot) & Presets",
                        tab == 0 ? (ru ? "Поштучное снятие по типам" : "Per-Slot Toggle")
                                 : (ru ? "Сохраняемые пресеты" : "Saveable Presets"),
                        col::kAccentPink);

        const float ty = y + headerH;
        const float tw = w * 0.5f;
        for (int t = 0; t < 2; ++t) {
            const bool active = (t == tab);
            const float tx = x + tw * static_cast<float>(t);
            drawRect(tx + 0.002f, ty + 0.003f, tw - 0.004f, tabsH - 0.006f,
                     active ? col::kTabActiveBg : col::kTabInactiveBg);
            if (active) {
                drawRect(tx + 0.002f, ty + tabsH - 0.0055f, tw - 0.004f, 0.0025f, col::kAccentPink);
            }
            const char* tLbl = (t == 0) ? (ru ? "Слоты (по 1)" : "Slots (1 by 1)")
                                        : (ru ? "Пресеты снятия" : "Undress Presets");
            drawText(tLbl, tx + tw * 0.5f, ty + 0.006f, 0.0118f,
                     active ? col::kTextPrimary : col::kTextSecondary, 1);
        }

        const float listY = ty + tabsH + 0.005f;
        const uint16_t wornMask     = (actorCount > 0) ? st.actors[static_cast<size_t>(safeActor)].wornSlotMask : 0;
        const uint16_t strippedMask = (actorCount > 0) ? st.actors[static_cast<size_t>(safeActor)].strippedSlotMask : 0;

        for (int i = 0; i < visible; ++i) {
            const int idx = scroll + i;
            if (idx >= totalRows) break;
            const float ry  = listY + static_cast<float>(i) * rowH;
            const bool  sel = (idx == cursor);
            if (sel) {
                drawRect(x + 0.004f, ry, w - 0.012f, rowH - 0.002f, col::kAccentPinkSoft);
                drawRect(x + 0.004f, ry, 0.0025f, rowH - 0.002f, col::kAccentPink);
            }

            std::string lbl;
            std::string val;
            uint32_t vc = col::kTextSecondary;

            if (idx == 0) {
                lbl = ru ? "Актёр" : "Actor";
                if (actorCount > 0) {
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeActor)];
                    val = "◄ " + a.label + " ►";
                    vc  = a.isFemale ? col::kAccentPink : col::kAccentBlue;
                } else {
                    val = "—";
                }
            } else if (tab == 0) {
                const auto sl = static_cast<vsu::ClothSlot>(idx - 1);
                const uint16_t bit = vsu::slotBit(sl);
                lbl = clothSlotLabel(sl);
                if (wornMask & bit) {
                    val = ru ? "[Надето] → Снять" : "[Worn] → Strip";
                    vc  = col::kAccentGreen;
                } else if (strippedMask & bit) {
                    val = ru ? "[Снято] → Надеть" : "[Stripped] → Wear";
                    vc  = col::kAccentPink;
                } else {
                    val = ru ? "Нет на персонаже" : "Not worn";
                    vc  = col::kTextDim;
                }
            } else {
                if (idx == 1) {
                    lbl = ru ? "+ Сохранить текущее как пресет" : "+ Save Current as Preset";
                    val = "[Enter]";
                    vc  = col::kAccentTeal;
                } else {
                    const auto& pr = st.undressPresets[static_cast<size_t>(idx - 2)];
                    lbl = pr.name;
                    int cnt = 0;
                    for (int b = 0; b < vsu::kClothSlotCount; ++b) {
                        if (pr.stripMask & (1u << b)) ++cnt;
                    }
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), pr.builtin ? (ru ? "[%d сл.] Enter" : "[%d sl.] Enter")
                                                               : (ru ? "[%d сл.] Enter / Del" : "[%d sl.] Enter / Del"), cnt);
                    val = buf;
                    vc  = pr.builtin ? col::kAccentAmber : col::kAccentPink;
                }
            }

            drawText(lbl.c_str(), x + 0.012f, ry + 0.008f, 0.0128f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            drawText(val.c_str(), x + w - 0.012f, ry + 0.0085f, 0.0114f, vc, 2);
        }

        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, totalRows);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Q/E Вкладка   Enter Снять/Надеть/Применить   Del Удалить   Backspace Назад"
                    : "Q/E Tab   Enter Toggle/Apply   Del Delete   Backspace Back",
                 x + 0.010f, fy + 0.007f, 0.0104f, col::kTextDim, 0);
    }

    void drawFluidsMenu(const UiViewState& st, int cursor, int scroll, int actorIdx, int amount) {
        const bool ru = (i18n::getLang() == i18n::Lang::RU);
        const int actorCount = static_cast<int>(st.actors.size());
        const int safeActor  = (actorCount > 0) ? std::clamp(actorIdx, 0, actorCount - 1) : 0;
        clampScroll(cursor, scroll, kFluidRowCount);

        const float x           = panelWidth(0.018f);
        constexpr float y       = 0.045f;
        const float w           = panelWidth(0.340f);
        constexpr float headerH = 0.056f;
        constexpr float rowH    = 0.034f;
        constexpr float footerH = 0.030f;

        const int   visible = std::min(kFluidRowCount, kMaxVisibleRows);
        const float listH   = static_cast<float>(visible) * rowH + 0.010f;
        const float h       = headerH + listH + footerH;

        drawFrameBox(x, y, w, h, col::kPanelBg, col::kBorder);
        drawPanelHeader(x, y, w, headerH,
                        ru ? "OCum: нанести вручную" : "OCum: Apply Manually",
                        ru ? "Выберите область тела" : "Pick a body area",
                        col::kAccentPink);

        const float listY = y + headerH + 0.005f;
        for (int i = 0; i < visible; ++i) {
            const int idx = scroll + i;
            if (idx >= kFluidRowCount) break;
            const float ry  = listY + static_cast<float>(i) * rowH;
            const bool  sel = (idx == cursor);
            if (idx == kFluidFirstAreaRow) {
                drawRect(x + 0.010f, ry - 0.001f, w - 0.020f, 0.0014f, col::kSeparator);
            }
            if (sel) {
                drawRect(x + 0.004f, ry, w - 0.012f, rowH - 0.002f, col::kAccentPinkSoft);
                drawRect(x + 0.004f, ry, 0.0025f, rowH - 0.002f, col::kAccentPink);
            }

            std::string lbl;
            std::string val;
            uint32_t vc = col::kTextSecondary;
            if (idx == 0) {
                lbl = ru ? "Актёр" : "Actor";
                if (actorCount > 0) {
                    const ActorHudView& a = st.actors[static_cast<size_t>(safeActor)];
                    val = "◄ " + a.label + " ►";
                    vc  = a.isFemale ? col::kAccentPink : col::kAccentBlue;
                } else {
                    val = "—";
                    vc  = col::kTextDim;
                }
            } else if (idx == 1) {
                static const char* const kEn[3] = {"◄ Light ►", "◄ Medium ►", "◄ Heavy ►"};
                static const char* const kRu[3] = {"◄ Мало ►", "◄ Средне ►", "◄ Много ►"};
                lbl = ru ? "Количество" : "Amount";
                val = (ru ? kRu : kEn)[std::clamp(amount, 0, 2)];
                vc  = col::kAccentBlue;
            } else if (idx == 2) {
                lbl = ru ? "Очистить этого актёра" : "Clear this actor";
                val = "[Enter]";
                vc  = col::kAccentTeal;
            } else if (idx == 3) {
                lbl = ru ? "Очистить всех и пол" : "Clear everyone and floor";
                val = "[Enter]";
                vc  = col::kAccentTeal;
            } else {
                const FluidAreaDef& a = kFluidAreas[idx - kFluidFirstAreaRow];
                lbl = ru ? a.ru : a.en;
                val = sel ? (ru ? "Enter + / Del −" : "Enter add / Del clear") : "";
                vc  = col::kAccentPink;
            }
            drawText(lbl.c_str(), x + 0.012f, ry + 0.009f, 0.0132f,
                     sel ? col::kTextPrimary : col::kTextSecondary, 0);
            if (!val.empty()) drawText(val.c_str(), x + w - 0.012f, ry + 0.0095f, 0.0116f, vc, 2);
        }
        drawScrollbar(x + w - 0.006f, listY, listH - 0.010f, scroll, visible, kFluidRowCount);

        const float fy = y + h - footerH;
        drawRect(x, fy, w, footerH, col::kFooterBg);
        drawText(ru ? "Enter/→ Нанести   Del/← Убрать   Shift+↓ К зонам"
                    : "Enter/→ Add   Del/← Clear   Shift+↓ Jump to areas",
                 x + 0.010f, fy + 0.007f, 0.0110f, col::kTextDim, 0);
    }

    static void drawStatusBanner(const std::string& msg) {
        size_t cpCount = 0;
        for (unsigned char ch : msg) {
            if ((ch & 0xC0u) != 0x80u) ++cpCount;
        }
        const float minW = panelWidth(0.32f);
        const float fitW = static_cast<float>(cpCount) * 0.0056f + 0.032f;
        const float w = std::clamp(std::max(minW, fitW), minW, 0.78f);
        constexpr float h = 0.032f;
        const float x = 0.5f - w * 0.5f;
        constexpr float y = 0.025f;
        drawFrameBox(x, y, w, h, 0x0D1117E8u, col::kAccentPink);
        drawText(msg.c_str(), 0.5f, y + 0.0065f, 0.0140f, col::kTextPrimary, 1);
    }

    // ---- Synchronized State ----
    mutable std::mutex    stateMtx_;
    UiViewState           view_;
    UiPanel               panel_          = UiPanel::NONE;
    int                   cursor_         = 0;
    int                   scroll_         = 0;
    int                   alignActorIdx_  = 0;  // 0 = All Actors (Whole Scene), 1..N = Actor 0..N-1
    int                   alignStepIdx_   = 2;  // Default 0.05m / 15°
    SceneCategory         searchCategory_ = SceneCategory::ALL;
    int                   searchPackIdx_  = 0;  // 0 = "Все"
    SceneStage            searchStage_    = SceneStage::ALL;  // R: stage filter
    int                   searchExpandedIdx_ = -1;  // X: allScenes index of the expanded sequence head (-1 = none)
    char                  searchQuery_[kSearchQueryCap] = {};
    int                   searchQueryLen_ = 0;
    bool                  searchTyping_   = false;
    std::atomic<bool>     searchTypingAtomic_{false};
    int                   searchCursor_   = 0;
    int                   searchScroll_   = 0;
    SettingsTab           settingsTab_           = SettingsTab::GENERAL;
    int                   rebindCapture_         = -1; // >=0: capturing a new key for keybindRows()[idx]
    int                   appTargetIdx_          = 0;
    int                   selectedPresetIdx_     = 0;
    bool                  appSelectNewestPreset_ = false;
    int                   actorsMenuTargetIdx_         = 0;
    int                   selectedSavedIdx_            = 0;
    bool                  actorsSelectNewestSaved_     = false;
    int                   selectedCastPresetIdx_       = 0;
    bool                  actorsSelectNewestCastPreset_= false;
    bool                  renamingSaved_               = false;
    bool                  renamingCastPreset_          = false;
    bool                  sceneMenuCompact_            = false;
    int                   photoStudioTab_              = 0;  // 0=PhotoMode/DoF/Facial, 1=Studio Lighting
    int                   photoActorIdx_               = 0;
    int                   photoLightSlot_              = 0;
    int                   fluidActorIdx_               = 0;
    int                   fluidAmount_                 = 1;  // 0=Light, 1=Medium, 2=Heavy
    int                   seqEditIdx_                  = kSeqEditNone; // kSeqEditDraft or >=0: step/queue editor
    int                   searchQueueTarget_           = kSeqEditNone; // != kSeqEditNone: Catalog Queue Picker Mode
    int                   seqSavedCursor_              = 0;
    int                   seqSavedScroll_              = 0;
    int                   seqDelConfirmIdx_            = -1;
    ULONGLONG             seqDelConfirmMs_             = 0;
    int                   wardrobeTab_                 = 0;  // 0=Per-Slot (1 by 1), 1=Presets
    int                   wardrobeActorIdx_            = 0;
    bool                  allUiHidden_                 = false;
    std::atomic<bool>     allUiHiddenAtomic_{false};
    bool                  preferBackNavOnNextScene_    = false;
    std::string           lastBackNavIcon_;
    std::atomic<bool>     renamingSavedAtomic_{false};
    char                  renameBuf_[kRenameBufCap] = {};
    int                   renameBufLen_            = 0;
    std::atomic<int>      highlightedActorIdx_{-1};

    mutable std::mutex    headMarkerMtx_;
    HeadMarkerView        headMarker_{};

    std::mutex            cmdMtx_;
    std::deque<UiCommand> cmdQueue_;

    // Used exclusively on uiScriptMain fiber
    IconCache             iconCache_;
};

}  // namespace ostim::ui
