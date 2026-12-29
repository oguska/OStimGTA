// src/physiology_engine.h — Block 1 Physiology, Skin & Visual Feedback Engine for OStimGTA.
//
// Implements three tightly coupled Skyrim OStim addon equivalents natively for GTA VI:
//   1. OCum Ascended (CumSystem):
//        - Level 1: Directed PTFX bursts from MH_C_PenisTip synced to PPA climax arterial throbs
//        - Level 2: Context-aware body stain layers (Face/Chest/Belly/Back/Thighs/Pelvis) + ground decals
//        - Level 3: Drying/persistence timers, automatic water wash (IS_ENTITY_IN_WATER), manual clean
//   2. OSweat (Wet Function) & OBlush (SweatBlushSystem):
//        - Smooth excitement/stamina/speed/climax-driven skin sweat + wetness specular sheen
//        - Excitement & climax-driven facial blush with warm Afterglow linger & post-scene decay
//   3. OInflation / Belly Morph (InflationSystem):
//        - Smooth automatic belly inflation on internal climax using GTA VI's verified 37-channel
//          CrExpressions morphs (belly_round ch 10 + belly_fat ch 8), stacking on multi-climax
//          and gradually deflating back to exact actor baseline without overwriting saved shapes.
//
// Architecture:
//   - namespace ostim::phys    : 100% pure, deterministic math & state machines (zero Windows/RAGE deps,
//                                standalone unit-testable via g++ -DOSTIM_PHYS_PURE_ONLY).
//   - namespace ostim::phys_rt : scriptMain-fiber GTA VI driver wiring natives.h, ppa_engine.h & undress_metaped.h.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(OSTIM_PENGVIN)
namespace ostim::ocum_gfx {
static constexpr uint32_t kFluidFlagHair         = 1u << 0;
static constexpr uint32_t kFluidFlagHasRibbon    = 1u << 1;
static constexpr uint32_t kFluidFlagHasDrip      = 1u << 2;
static constexpr uint32_t kFluidFlagPool         = 1u << 3;
static constexpr uint32_t kFluidFlagCreampiePool = 1u << 4;
static constexpr uint32_t kFluidFlagCreampieFlow = 1u << 5;
static constexpr uint32_t kFluidFlagFloorPuddle  = 1u << 6;
}  // namespace ostim::ocum_gfx
#endif

namespace ostim::phys {

constexpr float kPi       = 3.14159265358979323846f;
constexpr float kTau      = 6.28318530717958647692f;
constexpr float kRadToDeg = 180.0f / kPi;

inline float smoothstep01(float x) {
    const float u = std::clamp(x, 0.0f, 1.0f);
    return u * u * (3.0f - 2.0f * u);
}

// ============================================================================
//  1. OCum Ascended — Context, Spurts, Body Layers & Drying/Wash
// ============================================================================
enum class CumContext : uint8_t {
    Ground          = 0,
    InternalVaginal = 1,
    InternalAnal    = 2,
    Oral            = 3,
    Facial          = 4,
    ChestBelly      = 5,
    BackGlutes      = 6,
    Thighs          = 7,
};

enum class CumZone : uint8_t {
    Face            = 0,
    Chest           = 1,
    Belly           = 2,
    Back            = 3,
    Thighs          = 4,   // Left inner/medial thigh (bone-locked to SKEL_L_Thigh)
    Pelvis          = 5,   // Anterior mons pubis / lower pubis
    Neck            = 6,
    LeftShoulder    = 7,
    RightShoulder   = 8,
    Hair            = 9,
    RightThigh      = 10,  // Right inner/medial thigh (bone-locked to SKEL_R_Thigh)
    Vulva           = 11,  // Vaginal introitus & vulvar cleft (kVaginalSite)
    Perineum        = 12,  // Curved perineal bridge -> gluteal cleft & underside of buttocks
    Buttocks        = 13,  // Posterior glutes (SKEL_Pelvis rear)
    LeftThighOuter  = 14,  // 360-deg left thigh cylinder (front/outer/top/back)
    RightThighOuter = 15,  // 360-deg right thigh cylinder (front/outer/top/back)
    LeftCalf        = 16,  // 360-deg left knee/shin/calf cylinder
    RightCalf       = 17,  // 360-deg right knee/shin/calf cylinder
    LeftArm         = 18,  // 360-deg left forearm/wrist cylinder
    RightArm        = 19,  // 360-deg right forearm/wrist cylinder
    COUNT           = 20,
};

struct CumContextInput {
    uint8_t penisTargetMode    = 0;      // 0=None, 1=Oral, 2=Handjob, 3=Other, 4=Vaginal, 5=Anal
    bool    isPullout          = false;  // scene tagged pullout / cumon* / facial / external
    bool    isFacialTagged     = false;  // explicit facial / bukkake tag
    bool    isChestTagged      = false;  // boobjob / titjob / chest / belly tag
    bool    isBackTagged       = false;  // doggy / behind / back / ass pullout tag
    bool    isThighTagged      = false;  // thighjob / legs tag
    bool    partnerGivingOral  = false;
    bool    hasPartner         = false;
    bool    hasPenisTip        = false;  // true when live MH_C_PenisTip telemetry was read
    bool    isPenetrating      = false;  // live PPA calcPenetrationAim engaged flag
    float   distToPartnerFace  = 9.9f;   // meters
    float   distToPartnerTorso = 9.9f;   // meters
    float   distToPartnerPelvis = 9.9f;  // meters (measured to exact Vulva/Perineum opening when available)
    float   depth01            = 0.0f;   // PPA live penetration depth 0..1
};

inline CumContext classifyCumContext(const CumContextInput& in) {
    if (!in.hasPartner) return CumContext::Ground;

    // Explicit external / pullout tags take top priority
    if (in.isFacialTagged) return CumContext::Facial;
    if (in.isPullout) {
        if (in.isChestTagged)  return CumContext::ChestBelly;
        if (in.isBackTagged)   return CumContext::BackGlutes;
        if (in.isThighTagged)  return CumContext::Thighs;
        if (in.distToPartnerFace <= 0.58f)   return CumContext::Facial;
        if (in.distToPartnerTorso <= 0.68f)  return CumContext::ChestBelly;
        if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
        return CumContext::Ground;
    }

    // Internal penetration modes apply ONLY during genuine physical penetration (NOT pulled-out or external poses!).
    // When live MH_C_PenisTip telemetry is available, verify active PPA depth OR direct glans proximity to the opening.
    const bool physicallyPenetrating = in.hasPenisTip
        ? ((in.isPenetrating && in.depth01 >= 0.08f) || in.distToPartnerPelvis <= 0.18f)
        : (in.distToPartnerPelvis <= 0.36f);
    if (in.penisTargetMode == 4 && physicallyPenetrating) {
        return CumContext::InternalVaginal;
    }
    if (in.penisTargetMode == 5 && physicallyPenetrating) {
        return CumContext::InternalAnal;
    }

    if (in.isChestTagged)  return CumContext::ChestBelly;
    if (in.isThighTagged)  return CumContext::Thighs;

    // Oral
    if (in.penisTargetMode == 1 || in.partnerGivingOral) {
        return (in.distToPartnerFace <= 0.24f) ? CumContext::Oral : CumContext::Facial;
    }

    // Handjob / Boobjob / Other close-range external
    if (in.penisTargetMode == 2 || in.penisTargetMode == 3) {
        if (in.distToPartnerFace <= 0.42f)   return CumContext::Facial;
        if (in.distToPartnerTorso <= 0.65f)  return CumContext::ChestBelly;
        if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
    }

    // Pure geometry fallback
    if (in.distToPartnerFace <= 0.48f)   return CumContext::Facial;
    if (in.distToPartnerTorso <= 0.65f)  return CumContext::ChestBelly;
    if (in.distToPartnerPelvis <= 0.65f) return CumContext::Thighs;
    return CumContext::Ground;
}

inline bool isInternalCumContext(CumContext ctx) {
    return ctx == CumContext::InternalVaginal || ctx == CumContext::InternalAnal;
}

inline CumZone primaryZoneForContext(CumContext ctx) {
    switch (ctx) {
        case CumContext::Facial:          return CumZone::Face;
        case CumContext::Oral:            return CumZone::Face;
        case CumContext::ChestBelly:      return CumZone::Chest;
        case CumContext::BackGlutes:      return CumZone::Back;
        case CumContext::Thighs:          return CumZone::Thighs;
        case CumContext::InternalVaginal: return CumZone::Vulva;
        case CumContext::InternalAnal:    return CumZone::Perineum;
        default:                          return CumZone::Pelvis;
    }
}

struct CumZoneLayer {
    float intensity   = 0.0f;  // 0..1 visual opacity / intensity
    int   layers      = 0;     // 0..3 accumulated climaxes
    float ageSec      = 0.0f;  // seconds since last deposit
    float maxLifeSec  = 180.0f;
};

struct PedCumState {
    CumZoneLayer zones[static_cast<size_t>(CumZone::COUNT)]{};
    bool         dirtyDecalApply[static_cast<size_t>(CumZone::COUNT)]{};

    float maxIntensity() const {
        float m = 0.0f;
        for (const auto& z : zones) m = std::max(m, z.intensity);
        return m;
    }

    int totalLayers() const {
        int sum = 0;
        for (const auto& z : zones) sum += z.layers;
        return sum;
    }

    bool hasAny() const { return maxIntensity() > 0.01f; }

    void addDeposit(CumZone zone, float amount, float durationSec) {
        const size_t idx = static_cast<size_t>(zone);
        if (idx >= static_cast<size_t>(CumZone::COUNT)) return;
        CumZoneLayer& z = zones[idx];
        z.layers     = std::min(3, z.layers + 1);
        z.intensity  = std::clamp(z.intensity + std::clamp(amount, 0.10f, 1.0f), 0.0f, 1.0f);
        z.ageSec     = 0.0f;
        z.maxLifeSec = std::clamp(durationSec, 15.0f, 1200.0f);
        dirtyDecalApply[idx] = true;
    }

    // Smooth drying & fade out. Returns true if all layers dried away cleanly on this tick.
    bool tickDecay(float dtSec) {
        if (dtSec <= 0.0f) return false;
        bool hadAny = hasAny();
        for (auto& z : zones) {
            if (z.intensity <= 0.0f) continue;
            z.ageSec += dtSec;
            const float life = std::max(15.0f, z.maxLifeSec);
            // Stay vivid for first 55% of duration, then fade smoothly to 0 over the remaining 45%
            const float fadeStart = life * 0.55f;
            if (z.ageSec >= life) {
                z.intensity = 0.0f;
                z.layers    = 0;
                z.ageSec    = 0.0f;
            } else if (z.ageSec > fadeStart) {
                const float rem01 = 1.0f - (z.ageSec - fadeStart) / (life - fadeStart);
                z.intensity = std::min(z.intensity, std::clamp(rem01, 0.0f, 1.0f));
            }
        }
        return hadAny && !hasAny();
    }

    void clearAll() {
        for (size_t i = 0; i < static_cast<size_t>(CumZone::COUNT); ++i) {
            zones[i]           = CumZoneLayer{};
            dirtyDecalApply[i] = false;
        }
    }
};

// Synchronized climax spurt pulse generator:
// Fires 4..7 decaying spurts aligned to PPA climaxThrob peaks (or 1.95 Hz fallback pulse train).
struct ClimaxSpurtTracker {
    bool       active          = false;
    CumContext context         = CumContext::Ground;
    int        receiverSlot    = -1;
    float      elapsedSec      = 0.0f;
    float      durationSec     = 5.0f;
    int        spurtsFired     = 0;
    int        maxSpurts       = 6;
    float      cooldownSec     = 0.0f;
    float      prevThrob       = 0.0f;
    bool       decalCommitted  = false;
    bool       inflatCommitted = false;

    void start(CumContext ctx, int targetSlot, float durSec, float strength, int spurtCountOverride = 0) {
        active          = true;
        context         = ctx;
        receiverSlot    = targetSlot;
        elapsedSec      = 0.0f;
        spurtsFired     = 0;
        if (spurtCountOverride > 0) {
            maxSpurts = std::clamp(spurtCountOverride, 1, 15);
        } else {
            maxSpurts = std::clamp(static_cast<int>(std::lround(4.0f + 2.0f * std::clamp(strength, 0.2f, 2.0f))), 3, 8);
        }
        // Ensure high spurt counts aren't cut off early by a short climaxDurationSec
        const float minDurForSpurts = static_cast<float>(maxSpurts) * ((maxSpurts > 8) ? 0.36f : 0.48f) + 0.40f;
        durationSec     = std::clamp(std::max(durSec, minDurForSpurts), 1.0f, 24.0f);
        cooldownSec     = 0.0f;
        prevThrob       = 0.0f;
        decalCommitted  = false;
        inflatCommitted = false;
    }

    void stop() { active = false; }

    struct SpurtOutput {
        bool  firePtfx        = false;
        float burstScale      = 0.0f;  // 0.15 .. 1.4
        float decayFactor     = 1.0f;  // 0.35 .. 1.0 per-spurt arterial decay
        bool  applyBodyDecal  = false;
        bool  applyWorldDecal = false;
        bool  triggerInflation = false;
    };

    // Steps the climax spurt tracker; uses live PPA climaxThrob if available, otherwise deterministic pulse wave.
    SpurtOutput step(float dtSec, float ppaThrob, bool hasLivePpaThrob, float depth01, float strength) {
        SpurtOutput out{};
        if (!active || dtSec <= 0.0f) return out;

        elapsedSec += dtSec;
        if (cooldownSec > 0.0f) cooldownSec = std::max(0.0f, cooldownSec - dtSec);

        if (elapsedSec >= durationSec || spurtsFired >= maxSpurts) {
            if (elapsedSec >= durationSec) active = false;
            return out;
        }

        const float clampedStr = std::clamp(strength, 0.0f, 2.0f);
        if (clampedStr <= 0.01f) return out;

        // Compute pulse envelope (matching ppa_engine.h; gently accelerates cadence for high spurt counts > 8)
        const bool  fastCadence = (maxSpurts > 8);
        const float pulseHz     = fastCadence ? 2.45f : 1.95f;
        float wave = ppaThrob;
        // When PPA throb decays late into an extended high-spurt sequence, fall back smoothly to the rhythmic pulse train
        const bool useLiveWave = hasLivePpaThrob && (!fastCadence || elapsedSec < 3.2f) && (ppaThrob > 0.05f || elapsedSec < 2.2f);
        if (!useLiveWave) {
            const float decayRate = fastCadence ? 0.11f : 0.24f;
            const float decay     = std::exp(-elapsedSec * decayRate);
            const float rawWave   = 0.5f + 0.5f * std::sin(elapsedSec * kTau * pulseHz - kPi * 0.5f);
            wave = std::pow(std::clamp(rawWave, 0.0f, 1.0f), 1.55f) * std::max(decay, 0.45f);
        }

        // Trigger on rising edge crossing 0.34 (or immediately on first pulse at t >= 0.08s)
        const bool risingEdge = (wave >= 0.34f && prevThrob < 0.34f) ||
                                (spurtsFired == 0 && elapsedSec >= 0.08f);
        prevThrob = wave;

        if (risingEdge && cooldownSec <= 0.0f && spurtsFired < maxSpurts) {
            ++spurtsFired;
            cooldownSec = fastCadence ? 0.25f : 0.34f;  // minimum gap between discrete spurts

            const float decayBase = (maxSpurts > 6) ? 0.91f : 0.84f;
            const float decayIdx  = std::max(0.38f, std::pow(decayBase, static_cast<float>(spurtsFired - 1)));
            (void)depth01;

            // Level 1: High-velocity external ballistic jet (NEVER fired during internal vaginal or anal creampie —
            // internal climaxes deposit directly into Vaginal/Anal creampie reservoirs for pose-aware gravity outflow!)
            if (!isInternalCumContext(context)) {
                out.firePtfx    = true;
                out.decayFactor = decayIdx;
                out.burstScale  = std::clamp(0.42f * clampedStr * decayIdx, 0.14f, 1.35f);
            }

            // Level 2: Commit body stain on 2nd spurt (or 1st if maxSpurts <= 2)
            if (!decalCommitted && (spurtsFired >= 2 || spurtsFired == maxSpurts)) {
                decalCommitted = true;
                if (context == CumContext::Ground) {
                    out.applyWorldDecal = true;
                } else {
                    out.applyBodyDecal = true;
                }
            }

            // Trigger OInflation on first spurt of an internal climax
            if (!inflatCommitted && isInternalCumContext(context)) {
                inflatCommitted      = true;
                out.triggerInflation = true;
            }
        }
        return out;
    }
};

// Converts a normalized 3D world direction vector into RAGE Euler rotation (pitchDeg, rollDeg, yawDeg)
// suitable for START_PARTICLE_FX_NON_LOOPED_AT_COORD.
inline void dirToEulerDeg(const float dir[3], float outRotDeg[3]) {
    float dx = dir[0], dy = dir[1], dz = dir[2];
    const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 1e-5f) {
        outRotDeg[0] = 0.0f;
        outRotDeg[1] = 0.0f;
        outRotDeg[2] = 0.0f;
        return;
    }
    dx /= len;
    dy /= len;
    dz /= len;
    const float horiz = std::sqrt(dx * dx + dy * dy);
    outRotDeg[0] = std::atan2(dz, horiz) * kRadToDeg;        // pitch (+up)
    outRotDeg[1] = 0.0f;                                      // roll
    outRotDeg[2] = std::atan2(-dx, dy) * kRadToDeg;           // GTA heading yaw (+Y forward)
}

// ============================================================================
//  2. OSweat (Wet Function) & OBlush — Continuous Skin Physiology
// ============================================================================
struct SweatBlushState {
    float sweat01            = 0.0f;   // 0..1 skin sweat & specular wetness
    float blush01            = 0.0f;   // 0..1 cheek/neck rosy blush
    float sceneActiveSec     = 0.0f;   // cumulative active scene exertion time
    bool  appliedWetness     = false;  // tracks whether wetness was pushed so we clear cleanly once
    bool  appliedBlush       = false;  // tracks whether blush overlay was pushed
    float lastAppliedSweat   = -1.0f;
    float lastAppliedBlush   = -1.0f;

    void reset() {
        sweat01          = 0.0f;
        blush01          = 0.0f;
        sceneActiveSec   = 0.0f;
        appliedWetness   = false;
        appliedBlush     = false;
        lastAppliedSweat = -1.0f;
        lastAppliedBlush = -1.0f;
    }

    bool isActive() const {
        return sweat01 > 0.01f || blush01 > 0.01f || appliedWetness || appliedBlush;
    }
};

struct SweatBlushInput {
    bool  inScene        = false;
    bool  isClimaxing    = false;
    bool  isAfterglow    = false;
    bool  isIdlePose     = false;
    float excitement01   = 0.0f;   // 0..1
    float stamina01      = 1.0f;   // 1 = fresh, 0.15 = fatigued
    float displaySpeed   = 1.0f;   // animation speed
    bool  sweatEnabled   = true;
    float sweatStrength  = 1.0f;   // 0..2
    bool  blushEnabled   = true;
    float blushStrength  = 1.0f;   // 0..2
};

inline void stepSweatBlush(SweatBlushState& st, const SweatBlushInput& in, float dtSec) {
    if (dtSec <= 0.0f) return;
    const float dt = std::min(dtSec, 0.25f);

    // ---- Sweat dynamics ----
    if (in.sweatEnabled && in.sweatStrength > 0.01f) {
        const float str = std::clamp(in.sweatStrength, 0.0f, 2.0f);
        if (in.inScene) {
            if (!in.isIdlePose) {
                st.sceneActiveSec = std::min(600.0f, st.sceneActiveSec + dt);
            }
            const float fatigue01 = std::clamp((1.0f - in.stamina01) / 0.85f, 0.0f, 1.0f);
            const float dur01     = smoothstep01(st.sceneActiveSec / 95.0f);
            const float speed01   = std::clamp((in.displaySpeed - 0.6f) / 2.2f, 0.0f, 1.0f);

            float targetSweat = (0.50f * in.excitement01 +
                                 0.28f * fatigue01 +
                                 0.18f * dur01 +
                                 0.14f * speed01) * str;
            if (in.isClimaxing) {
                targetSweat = std::max(targetSweat, (0.86f + 0.14f * fatigue01) * str);
            }
            targetSweat = std::clamp(targetSweat, 0.0f, 1.0f);

            // Rise smoothly with arousal & exertion; cool down slowly during afterglow/idle
            const float tau = (targetSweat >= st.sweat01)
                                  ? (in.isClimaxing ? 1.5f : 9.5f)
                                  : (in.isAfterglow ? 42.0f : 55.0f);
            const float alpha = 1.0f - std::exp(-dt / tau);
            st.sweat01 += (targetSweat - st.sweat01) * alpha;
        } else {
            // Post-scene natural sweat evaporation (~80s cooldown)
            const float alpha = 1.0f - std::exp(-dt / 80.0f);
            st.sweat01 += (0.0f - st.sweat01) * alpha;
            if (st.sweat01 < 0.008f) st.sweat01 = 0.0f;
            st.sceneActiveSec = std::max(0.0f, st.sceneActiveSec - dt * 1.5f);
        }
    } else {
        st.sweat01 = 0.0f;
    }

    // ---- Blush dynamics ----
    if (in.blushEnabled && in.blushStrength > 0.01f) {
        const float str = std::clamp(in.blushStrength, 0.0f, 2.0f);
        if (in.inScene) {
            float targetBlush = smoothstep01((in.excitement01 - 0.15f) / 0.78f) * 0.78f * str;
            if (in.isClimaxing) {
                targetBlush = std::max(targetBlush, 1.0f * str);
            } else if (in.isAfterglow) {
                targetBlush = std::max(targetBlush, 0.65f * str);
            }
            targetBlush = std::clamp(targetBlush, 0.0f, 1.0f);

            const float tau = (targetBlush >= st.blush01)
                                  ? (in.isClimaxing ? 0.9f : 4.5f)
                                  : (in.isAfterglow ? 18.0f : 14.0f);
            const float alpha = 1.0f - std::exp(-dt / tau);
            st.blush01 += (targetBlush - st.blush01) * alpha;
        } else {
            // Post-scene blush fades over ~30s
            const float alpha = 1.0f - std::exp(-dt / 30.0f);
            st.blush01 += (0.0f - st.blush01) * alpha;
            if (st.blush01 < 0.008f) st.blush01 = 0.0f;
        }
    } else {
        st.blush01 = 0.0f;
    }
}

// Maps sweat01 (0..1) into RAGE SET_PED_WETNESS_HEIGHT (-0.80 dry -> +1.05 glossy full body).
inline float computeWetnessHeight(float sweat01) {
    const float u = std::clamp(sweat01, 0.0f, 1.0f);
    if (u <= 0.12f) return -1.0f;
    const float s = smoothstep01((u - 0.12f) / 0.88f);
    return -0.55f + 1.60f * s;  // rises smoothly from torso/waist sheen to full-body sweat gloss
}

// ============================================================================
//  3. OInflation / Belly Morph (Cumflation) — Smooth CrExpressions Belly State
// ============================================================================
struct InflationState {
    float currentAmount   = 0.0f;    // current smoothed inflation level (0 .. 1.65)
    float targetAmount    = 0.0f;    // target peak inflation level
    float holdTimerSec    = 0.0f;    // brief peak hold before gradual deflation begins
    float durationSec     = 120.0f;  // deflation duration (seconds)
    int   stackCount      = 0;       // number of internal climaxes accumulated
    bool  appliedToMorph  = false;   // true while non-zero offset is active on ped CrExpressions

    void reset() {
        currentAmount  = 0.0f;
        targetAmount   = 0.0f;
        holdTimerSec   = 0.0f;
        stackCount     = 0;
        appliedToMorph = false;
    }

    bool isActive() const {
        return currentAmount > 0.004f || targetAmount > 0.004f || appliedToMorph;
    }
};

// Adds an internal climax inflation impulse (stacks across multiple orgasms up to a safe cap).
inline void triggerInflation(InflationState& st, float strength, float durationSec) {
    const float str = std::clamp(strength, 0.0f, 2.0f);
    if (str <= 0.01f) return;
    st.stackCount   = std::min(5, st.stackCount + 1);
    const float add = (st.stackCount == 1 ? 0.52f : 0.34f) * str;
    const float cap = std::clamp(1.35f * str, 0.35f, 1.75f);
    st.targetAmount = std::min(cap, std::max(st.currentAmount, st.targetAmount) + add);
    st.holdTimerSec = 10.0f;  // hold peak fullness for 10s before gradual deflation
    st.durationSec  = std::clamp(durationSec, 20.0f, 600.0f);
}

// Steps inflation ease-in (2.8s) -> brief peak hold -> gradual smooth deflation back to 0.
inline void stepInflation(InflationState& st, float dtSec) {
    if (dtSec <= 0.0f) return;
    const float dt = std::min(dtSec, 0.25f);

    if (st.currentAmount < st.targetAmount) {
        // Smooth ease-in during climax (~1.4s time constant -> ~95% in ~3.5s)
        const float alpha = 1.0f - std::exp(-dt / 1.35f);
        st.currentAmount += (st.targetAmount - st.currentAmount) * alpha;
        if (st.targetAmount - st.currentAmount < 0.008f) {
            st.currentAmount = st.targetAmount;
        }
        return;
    }

    if (st.holdTimerSec > 0.0f) {
        st.holdTimerSec = std::max(0.0f, st.holdTimerSec - dt);
        return;
    }

    if (st.currentAmount > 0.0f) {
        const float dur = std::max(20.0f, st.durationSec);
        const float rate = std::max(0.003f, 1.0f / dur);
        st.currentAmount = std::max(0.0f, st.currentAmount - rate * dt);
        st.targetAmount  = st.currentAmount;
        if (st.currentAmount <= 0.004f) {
            st.currentAmount = 0.0f;
            st.targetAmount  = 0.0f;
            st.stackCount    = 0;
        }
    }
}

struct BellyMorphDeltas {
    float bellyRoundDelta = 0.0f;  // channel 10 (belly_round: 0xA1AEDE2Au)
    float bellyFatDelta   = 0.0f;  // channel 8  (belly_fat:   0xEFC858C0u / 0x74A5940Eu)
};

// Converts current inflation amount into subtle, anatomically natural CrExpressions deltas (2x toned down default).
inline BellyMorphDeltas computeInflationMorphs(float currentAmount) {
    const float a = std::clamp(currentAmount, 0.0f, 1.75f);
    BellyMorphDeltas d{};
    d.bellyRoundDelta = std::clamp(a * 0.46f, 0.0f, 0.85f);
    d.bellyFatDelta   = std::clamp(a * 0.15f, 0.0f, 0.35f);
    return d;
}

// ============================================================================
//  4. Full Render-FPS Fluid Simulation Clock (Zero Double-Step, Pause-Safe)
// ============================================================================
// Shared monotonic clock coordinating full native render-FPS fluid stepping (30-120+ FPS
// inside D3D12 PresentSync) with scriptMain fallback (11-16 Hz when minimized/offline).
struct FluidSimClock {
    double lastStepQpc      = 0.0;
    double lastRenderQpc    = 0.0;
    double lastHeartbeatQpc = 0.0;
    double activeSinceQpc   = 0.0;

    void heartbeat(double nowQpc) {
        if (nowQpc > lastHeartbeatQpc) lastHeartbeatQpc = nowQpc;
    }

    // Called when no 3D fluid visuals are active so the next activation grants D3D12 a fresh grace window.
    void onIdle() {
        lastStepQpc    = 0.0;
        lastRenderQpc  = 0.0;
        activeSinceQpc = 0.0;
    }

    // Computes exact dt to step on render frame `frameQpc`. Returns 0.0f if frozen, paused, or already stepped.
    float consumeRenderDt(double frameQpc, bool frozen, double maxHeartbeatLagSec = 0.40) {
        if (frameQpc <= 0.0) return 0.0f;
        if (frameQpc > lastRenderQpc) lastRenderQpc = frameQpc;
        const bool scriptAlive = (lastHeartbeatQpc > 0.0) && ((frameQpc - lastHeartbeatQpc) <= maxHeartbeatLagSec);
        if (frozen || !scriptAlive) {
            if (frameQpc > lastStepQpc) lastStepQpc = frameQpc;
            return 0.0f;
        }
        if (lastStepQpc <= 0.0 || (frameQpc - lastStepQpc) > 0.25) {
            lastStepQpc = frameQpc;
            return 0.0f;
        }
        const double delta = frameQpc - lastStepQpc;
        if (delta <= 0.0002) return 0.0f;
        lastStepQpc = frameQpc;
        return std::clamp(static_cast<float>(delta), 0.0005f, 0.10f);
    }

    // Fallback dt for scriptMain ONLY when render thread has not stepped recently (e.g. minimized or no D3D12 hook).
    float consumeScriptFallbackDt(double nowQpc, float scriptDt, bool frozen,
                                  double fallbackLagSec = 0.22) {
        heartbeat(nowQpc);
        if (frozen || nowQpc <= 0.0) {
            if (nowQpc > lastStepQpc) lastStepQpc = nowQpc;
            return 0.0f;
        }
        if (activeSinceQpc <= 0.0) {
            activeSinceQpc = nowQpc;
        }
        // Defer 100% of stepping to full native render FPS whenever D3D12 PresentSync is active
        // (or within the brief initial grace window right after fluid activates).
        if (lastRenderQpc > 0.0 && (nowQpc - lastRenderQpc) <= fallbackLagSec) {
            return 0.0f;
        }
        if (lastRenderQpc <= 0.0 && (nowQpc - activeSinceQpc) < fallbackLagSec) {
            return 0.0f;
        }
        const double prev = lastStepQpc;
        lastStepQpc = nowQpc;
        if (prev <= 0.0) {
            return std::clamp(scriptDt, 0.0f, 0.10f);
        }
        const double delta = nowQpc - prev;
        if (delta <= 0.0002) return 0.0f;
        return std::clamp(static_cast<float>(delta), 0.0005f, 0.10f);
    }

    void reset() {
        lastStepQpc      = 0.0;
        lastRenderQpc    = 0.0;
        lastHeartbeatQpc = 0.0;
        activeSinceQpc   = 0.0;
    }
};

}  // namespace ostim::phys

// ============================================================================
//  GTA VI Runtime Physiology Driver (scriptMain natives + Full Render-FPS Fluid Sim!)
//  Excluded in pure unit tests via -DOSTIM_PHYS_PURE_ONLY.
// ============================================================================
#ifndef OSTIM_PHYS_PURE_ONLY

#include <atomic>
#include <mutex>

#include "config.h"
#include "natives.h"
#include "ocum_d3d12.h"
#include "ppa_engine.h"
#include "skeleton_engine.h"
#include "undress_metaped.h"

namespace ostim::phys_rt {

struct ClimaxEventInfo {
    int         actorIdx        = -1;
    Ped         actorPed{};
    bool        actorIsFemale   = false;
    int         partnerIdx      = -1;
    Ped         partnerPed{};
    uint8_t     penisTargetMode = 0;
    bool        isPullout       = false;
    bool        isFacialTagged  = false;
    bool        isChestTagged   = false;
    bool        isBackTagged    = false;
    bool        isThighTagged   = false;
    bool        partnerOral     = false;
    float       climaxDurSec    = 5.0f;
};

struct ActiveActorPhysInput {
    int   slotIdx        = 0;
    Ped   ped{};
    bool  isFemale       = true;
    bool  isClimaxing    = false;
    bool  isAfterglow    = false;
    bool  isIdlePose     = false;
    bool  upperUndressed = false;
    bool  lowerUndressed = false;
    bool  outerStripped  = false;
    float excitement01   = 0.0f;
    float stamina01      = 1.0f;
    float displaySpeed   = 1.0f;
};

struct ZonePoseInfo {
    Vector3 pos{};
    Vector3 fwd{0.0f, 1.0f, 0.0f};
    Vector3 right{1.0f, 0.0f, 0.0f};
    Vector3 up{0.0f, 0.0f, 1.0f};
    float   faceFwdDist   = 0.074f;
    float   mouthOpen01   = 0.0f;
    float   mouthLocalU   = 0.0f;
    float   mouthLocalV   = -0.34f;
    float   mouthHalfW    = 0.0f;
    float   mouthHalfH    = 0.0f;
    Vector3 mouthWorldPos{};
    float   mouthOpenRadM = 0.0f;
};
using ZonePoseQueryFn  = bool(*)(Ped ped, int zoneIdx, ZonePoseInfo& out);
using ActorSlotQueryFn = int(*)(Ped ped);

class PhysiologyDriver {
public:
    static constexpr int kBellyFatChannelIdx   = 8;
    static constexpr int kBellyRoundChannelIdx = 10;

    struct SkinSplat3D {
        phys::CumZone zone           = phys::CumZone::Face;
        // Bone-local anchor offset in METERS relative to zone surface center along (zoneT, zoneB, zoneN)
        float         anchorT        = 0.0f;
        float         anchorB        = 0.0f;
        float         anchorN        = 0.0f;
        // Local curved OBB tangent frame expressed in zone (T, B, N) coordinates
        float         locT[3]        = {1.0f, 0.0f, 0.0f};
        float         locB[3]        = {0.0f, 1.0f, 0.0f};
        float         locN[3]        = {0.0f, 0.0f, 1.0f};
        // OBB half-extents in METERS
        float         hx             = 0.042f;
        float         hy             = 0.052f;
        float         hz             = 0.024f;
        // Physical v6.2 fluid morphology in METERS
        float         coreRadM       = 0.0062f;
        float         wetHalo        = 0.58f;
        float         mass           = 0.65f; // remaining mobile liquid mass in droplet head (spent on trail!)
        float         initMass       = 0.65f;
        // Quadratic Bezier ribbon points p0 -> p1 -> p2 (meters in OBB local T/B plane)
        float         p0U            = 0.0f;
        float         p0V            = 0.0f;
        float         p1U            = 0.0f;
        float         p1V            = 0.0f;
        float         p2U            = 0.0f;
        float         p2V            = 0.0f;
        // Mass-conserving curved gravity rivulet p0 -> dripMid -> dripEnd (meters in OBB local T/B plane)
        float         dripMidU       = 0.0f;
        float         dripMidV       = 0.0f;
        float         dripEndU       = 0.0f;
        float         dripEndV       = 0.0f;
        float         dripDistM      = 0.0f;
        float         seed           = 1.0f;
        uint32_t      flags          = 0u;    // kFluidFlagHair | HasRibbon | HasDrip | Pool
        uint32_t      streamId       = 0u;
        float         jawWeight      = 0.0f;  // 0..1: lower-lip/chin splats track mouthOpen01
        float         spawnMouthOpen = 0.0f;  // mouthOpen01 at impact time
        float         ageSec         = 0.0f;
        float         growDurSec     = 0.0f;  // >0: smooth physical well-up ramp (creampie emergence, zero pop!)
        float         maxLifeSec     = 180.0f;
        float         intensity      = 0.94f;
        bool          handedOff      = false; // true once Vulva rivulet has spawned seamless Perineum/Thigh continuation
    };

    // Pose-aware internal vaginal creampie reservoir & viscoelastic dripping/outflow state
    enum HangPhase : uint8_t {
        HangIdle         = 0, // brief pause between drops as canal refills labial rim
        HangAccumulating = 1, // fluid pools & swells at lowest labial edge under surface tension
        HangStretching   = 2, // elasto-capillary spinnbarkeit filament + BOAS pearls stretching under gravity
        HangRecoiling    = 3, // severed upper thread elastically snapping back up into vulva after rupture
    };

    struct VaginalCreampieState {
        bool      active              = false;
        int       emitterActorIdx     = -1;
        int       loadCount           = 0;      // 1..4 stacked internal vaginal climaxes
        float     reservoirVol        = 0.0f;   // remaining fluid inside canal (feeds outflow & hanging drops)
        float     elapsedSec          = 0.0f;
        float     nextWaveSec         = 0.0f;
        int       wavesSpawned        = 0;
        HangPhase hangPhase           = HangIdle;
        float     hangPhaseT          = 0.0f;   // 0..1 progress inside active hangPhase
        float     hangIdleRemSec      = 0.40f;  // wait timer in HangIdle before next accumulation starts
        float     hangRuptureLenM     = 0.088f; // 6.8..12.2 cm viscoelastic spinnbarkeit break length
        float     hangCurLenM         = 0.0f;   // live vertical filament length (meters)
        float     hangRecoilStartLenM = 0.0f;   // severed upper filament length right at pinch-off
        float     hangBulbRadM        = 0.0046f;// leading teardrop bulb radius (meters)
        float     hangSeed            = 42.7f;
        float     hangSideU           = 0.0f;   // small organic offset across labial cleft (meters)
        float     hangFwdV            = 0.0f;   // small organic offset along labial cleft (meters)
        float     hangWorldTop[3]     = {};     // live 3D attachment point on lowest labial rim
        float     hangWorldMid[3]     = {};     // live 3D mid-filament joint (bowed by pendulum inertia)
        float     hangWorldTip[3]     = {};     // live 3D leading teardrop tip (damped 3D pendulum inertia)
        float     hangTipVel[3]       = {};     // live 3D velocity of hanging tip
        bool      hangInitTip         = false;
        bool      hangVisible         = false;
        float     hangGroundZ         = -9999.0f;
        float     hangGroundNorm[3]   = {0.0f, 0.0f, 1.0f};
        float     hangGroundTimer     = 0.0f;
        double    lastGroundProbeQpc  = -10.0;
        int       dropsPinched        = 0;
        float     prevDepth01         = 1.0f;
        bool      unpluggedSurge      = false;
        int       lastPoseMode        = 0;      // 0=none, 1=supine, 2=doggy, 3=standing/side
        float     lastPoseSwitchSec   = -10.0f; // hysteresis cooldown against rhythmic pelvic-thrust thrashing
        int       poseReroutes        = 0;      // cap dynamic pose re-routes so rhythmic thrusting never loops forever
        uint32_t  nextFlowId          = 8000u;

        void reset() {
            *this = VaginalCreampieState{};
        }
    };

    // Sparse, pose-aware gravity-rolling sweat bead state (0..2 per major anatomical zone at high exertion!)
    struct SweatRoller3D {
        bool  active      = false;
        float startU      = 0.0f;
        float startV      = 0.0f;
        float midU        = 0.0f;
        float midV        = 0.0f;
        float curU        = 0.0f;
        float curV        = 0.0f;
        float travelM     = 0.0f;
        float maxTravelM  = 0.08f;
        float radM        = 0.00125f;
        float ageSec      = 0.0f;
        float maxAgeSec   = 7.0f;
        float cooldownSec = 2.0f;
        float seed        = 1.0f;
    };
    static constexpr int kSweatZoneCount = 9;

    // Lightweight (~380 B) live bone rig for post-scene 60-120 FPS OCum / OSweat body tracking.
    // Populated on scriptMain via skel::openSkeleton() + readFullBindPose() + calibrateCharacterBasis()
    // when a ped exits an OStim scene (or rebuilds its crSkeleton on redress/outfit change), and
    // evaluated live via SEH-guarded skel::guardedWorldPos/Rot on both scriptMain and D3D12 PresentSync!
    struct PostSceneZoneRig {
        bool      valid               = false;
        uintptr_t skelObj             = 0;
        uint32_t  totalBones          = 0;
        int       posedSlots          = 0;
        double    lastValidatedQpc    = 0.0;

        int16_t   pelvisBoneIdx       = -1;
        int16_t   headBoneIdx         = -1;
        int16_t   chestBoneIdx        = -1;
        int16_t   bellyBoneIdx        = -1;
        int16_t   backBoneIdx         = -1;
        int16_t   neckZoneBoneIdx     = -1;
        int16_t   lClavicleBoneIdx    = -1;
        int16_t   rClavicleBoneIdx    = -1;
        int16_t   lUpperArmBoneIdx    = -1;
        int16_t   rUpperArmBoneIdx    = -1;
        int16_t   aimHipBoneIdx[2]    = {-1, -1};
        int16_t   thighKneeBoneIdx[2] = {-1, -1};
        int16_t   limbProxBoneIdx[4]  = {-1, -1, -1, -1};
        int16_t   limbDistBoneIdx[4]  = {-1, -1, -1, -1};
        int16_t   lipUpperBoneIdx     = -1;
        int16_t   lipLowerBoneIdx     = -1;
        int16_t   bellyMidSoftBoneIdx = -1;
        int16_t   bellyLowSoftBoneIdx = -1;
        bool      hasThighBindRot     = false;

        float     aimPelvBindToChar[4]    = {0.0f, 0.0f, 0.0f, 1.0f};
        float     headBindToChar[4]       = {0.0f, 0.0f, 0.0f, 1.0f};
        float     chestBindToChar[4]      = {0.0f, 0.0f, 0.0f, 1.0f};
        float     bellyBindToChar[4]      = {0.0f, 0.0f, 0.0f, 1.0f};
        float     backBindToChar[4]       = {0.0f, 0.0f, 0.0f, 1.0f};
        float     neckBindToChar[4]       = {0.0f, 0.0f, 0.0f, 1.0f};
        float     lClavBindToChar[4]      = {0.0f, 0.0f, 0.0f, 1.0f};
        float     rClavBindToChar[4]      = {0.0f, 0.0f, 0.0f, 1.0f};
        float     lThighBindToChar[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
        float     rThighBindToChar[4]     = {0.0f, 0.0f, 0.0f, 1.0f};
        float     limbLocalRefFwd[4][3]   = {
            {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f},
            {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}
        };
        float     bellyMidBindCharOff[3]  = {};
        float     pelvisLowBindCharOff[3] = {};

        void reset() { *this = PostSceneZoneRig{}; }
    };

    struct PedPhysRecord {
        Ped                        ped{};
        phys::PedCumState          cum{};
        std::vector<SkinSplat3D>   splats;
        VaginalCreampieState       creampie{};      // InternalVaginal reservoir (anchored to CumZone::Vulva / kVaginalSite)
        VaginalCreampieState       analCreampie{};  // InternalAnal reservoir (anchored to CumZone::Perineum / kAnalSite)
        phys::SweatBlushState      sb{};
        phys::InflationState       infl{};
        SweatRoller3D              sweatRollers[kSweatZoneCount][2]{};
        bool                       upperUndressed   = false;
        bool                       lowerUndressed   = false;
        bool                       outerStripped    = false;
        bool                       clearedNativeWet = false;
        bool                       pedExistsCached  = true;
        bool                       inSceneCached    = false;
        bool                       pendingNativeCumClear = false;
        int                        actorSlotIdx     = -1;
        Vector3                    cachedEntPos{};
        float                      cachedHdgRad     = 0.0f;
        ZonePoseInfo               cachedFallbackZones[static_cast<size_t>(phys::CumZone::COUNT)]{};
        bool                       hasCachedFallbackZone[static_cast<size_t>(phys::CumZone::COUNT)]{};
        PostSceneZoneRig           postRig{};
        float                      sweatSeed        = 0.0f;
        float                      waterCheckAccum  = 0.0f;
        float                      lastRoundDelta   = 0.0f;
        float                      lastFatDelta     = 0.0f;
    };

    uint32_t renderFluidSteps()    const { return renderFluidSteps_.load(std::memory_order_relaxed); }
    uint32_t renderDropSteps()     const { return renderDropSteps_.load(std::memory_order_relaxed); }
    uint32_t renderHangSteps()     const { return renderHangSteps_.load(std::memory_order_relaxed); }
    uint32_t scriptFallbackSteps() const { return scriptFallbackSteps_.load(std::memory_order_relaxed); }

    static uint64_t pedKey(Ped p) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(p.a)) << 32) |
                static_cast<uint64_t>(static_cast<uint32_t>(p.b));
    }

    void applyConfig(const OStimConfig& cfg) {
        std::lock_guard<std::mutex> lk(fluidMtx_);
        cfgEnableCumEffects_     = cfg.enableCumEffects;
        cfgEnableCumDecals_      = cfg.enableCumDecals;
        cfgCumStrength_          = std::clamp(cfg.cumStrength, 0.0f, 2.0f);
        cfgCumJetIntensity_      = std::clamp(cfg.cumJetIntensity, 0.2f, 2.5f);
        cfgCumSprayHeightDeg_    = std::clamp(cfg.cumSprayHeightDeg, -60.0f, 60.0f);
        cfgCumSpraySideDeg_      = std::clamp(cfg.cumSpraySideDeg, -60.0f, 60.0f);
        cfgCumSprayWidthDeg_     = std::clamp(cfg.cumSprayWidthDeg, 0.0f, 45.0f);
        cfgCumColorRed_          = std::clamp(cfg.cumColorRed, 0.0f, 1.5f);
        cfgCumColorGreen_        = std::clamp(cfg.cumColorGreen, 0.0f, 1.5f);
        cfgCumColorBlue_         = std::clamp(cfg.cumColorBlue, 0.0f, 1.5f);
        cfgCumOpacity_           = std::clamp(cfg.cumOpacity, 0.1f, 3.0f);
        cfgCumThickness_         = std::clamp(cfg.cumThickness, 0.2f, 3.0f);
        cfgCumViscosity_         = std::clamp(cfg.cumViscosity, 0.25f, 4.0f);
        cfgCumSpurtCount_        = std::clamp(cfg.cumSpurtCount, 0, 15);
        cfgCumDurationSec_       = std::clamp(cfg.cumDurationSec, 30.0f, 600.0f);
        cfgEnableSweat_          = cfg.enableSweat;
        cfgSweatStrength_        = std::clamp(cfg.sweatStrength, 0.0f, 2.0f);
        cfgEnableBlush_          = cfg.enableBlush;
        cfgBlushStrength_        = std::clamp(cfg.blushStrength, 0.0f, 2.0f);
        cfgEnableInflation_      = cfg.enableInflation;
        cfgInflationStrength_    = std::clamp(cfg.inflationStrength, 0.0f, 2.0f);
        cfgInflationDurationSec_ = std::clamp(cfg.inflationDurationSec, 20.0f, 600.0f);
    }

    // Called on scriptMain when an actor triggers climax in OStimThread.
    void onClimaxEvent(const ClimaxEventInfo& ev,
                       const Vector3* partnerFacePos = nullptr,
                       const Vector3* partnerTorsoPos = nullptr,
                       const Vector3* partnerPelvisPos = nullptr) {
        logNativeSupportOnce();
        if (!ev.actorPed.valid()) return;

        bool enableEffects = false, enableDecals = false, enableInfl = false;
        float cumStr = 1.0f, cumDur = 180.0f;
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            PedPhysRecord& emitterRec = getOrCreate(ev.actorPed);
            emitterRec.ped = ev.actorPed;
            emitterRec.pedExistsCached = true;
            if (ev.actorIdx >= 0) emitterRec.actorSlotIdx = ev.actorIdx;
            enableEffects = cfgEnableCumEffects_;
            enableDecals  = cfgEnableCumDecals_;
            enableInfl    = cfgEnableInflation_;
            cumStr        = cfgCumStrength_;
            cumDur        = cfgCumDurationSec_;
        }

        // Female climax: extra sweat/blush surge (OCum spurts apply to male emitters)
        if (ev.actorIsFemale) {
            return;
        }
        if (!enableEffects && !enableDecals && !enableInfl) return;

        // Gather live MH_C_PenisTip pose from PPA telemetry (fallback to actor entity coords — OUTSIDE lock!)
        ppa::PenisTipTelemetry tip{};
        const bool hasTip = (ev.actorIdx >= 0 && ev.actorIdx < ppa::kMaxActors) &&
                            ppa::readPenisTip(ev.actorIdx, tip);
        const Vector3 origin = hasTip
                                   ? Vector3{tip.tipPos[0], tip.tipPos[1], tip.tipPos[2]}
                                   : nat::getEntityCoords(ev.actorPed);

        auto dist3 = [](Vector3 a, Vector3 b) {
            const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };

        phys::CumContextInput cin{};
        cin.penisTargetMode   = ev.penisTargetMode;
        cin.isPullout         = ev.isPullout;
        cin.isFacialTagged    = ev.isFacialTagged;
        cin.isChestTagged     = ev.isChestTagged;
        cin.isBackTagged      = ev.isBackTagged;
        cin.isThighTagged     = ev.isThighTagged;
        cin.partnerGivingOral = ev.partnerOral;
        cin.hasPartner        = ev.partnerPed.valid() && nat::doesEntityExist(ev.partnerPed);
        cin.hasPenisTip       = hasTip;
        cin.isPenetrating     = hasTip && tip.isPenetrating;
        cin.depth01           = hasTip ? tip.depth01 : 0.0f;

        Vector3 pBase{};
        float   pHdg = 0.0f;
        if (cin.hasPartner) {
            pBase = nat::getEntityCoords(ev.partnerPed);
            pHdg  = nat::getEntityHeading(ev.partnerPed) * (phys::kPi / 180.0f);
            cin.distToPartnerFace   = dist3(origin, partnerFacePos   ? *partnerFacePos   : Vector3{pBase.x, pBase.y, pBase.z + 0.62f});
            cin.distToPartnerTorso  = dist3(origin, partnerTorsoPos  ? *partnerTorsoPos  : Vector3{pBase.x, pBase.y, pBase.z + 0.24f});
            cin.distToPartnerPelvis = dist3(origin, partnerPelvisPos ? *partnerPelvisPos : pBase);
        }

        const phys::CumContext ctx = phys::classifyCumContext(cin);
        std::vector<std::string> pendingLogs;
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            if (ev.actorIdx >= 0 && ev.actorIdx < ppa::kMaxActors) {
                spurts_[ev.actorIdx].start(ctx, ev.partnerIdx, ev.climaxDurSec, cumStr, cfgCumSpurtCount_);
                spurtEmitterPed_[ev.actorIdx]  = ev.actorPed;
                spurtReceiverPed_[ev.actorIdx] = ev.partnerPed;
            }

            // Seed pose-aware Vaginal or Anal Creampie reservoir immediately on internal climax!
            if (phys::isInternalCumContext(ctx) && enableDecals && cin.hasPartner) {
                PedPhysRecord& recvRec = getOrCreate(ev.partnerPed);
                recvRec.ped             = ev.partnerPed;
                recvRec.pedExistsCached = true;
                recvRec.inSceneCached   = true;
                if (ev.partnerIdx >= 0) recvRec.actorSlotIdx = ev.partnerIdx;
                recvRec.cachedEntPos    = pBase;
                recvRec.cachedHdgRad    = pHdg;
                const bool isAnal = (ctx == phys::CumContext::InternalAnal);
                auto& cp = isAnal ? recvRec.analCreampie : recvRec.creampie;
                cp.active             = true;
                cp.emitterActorIdx    = ev.actorIdx;
                cp.loadCount          = std::min(4, cp.loadCount + 1);
                cp.reservoirVol       = std::clamp(cp.reservoirVol + 1.85f * cumStr, 0.65f, 3.0f);
                cp.elapsedSec         = 0.0f;
                cp.nextWaveSec        = 0.42f;
                cp.prevDepth01        = hasTip ? tip.depth01 : 0.75f;
                cp.unpluggedSurge     = false;
                cp.lastGroundProbeQpc = -10.0;
                if (cp.loadCount > 1) {
                    cp.wavesSpawned = std::min(cp.wavesSpawned, 1);
                }
                recvRec.cum.addDeposit(isAnal ? phys::CumZone::Perineum : phys::CumZone::Vulva,
                                       0.72f * cumStr, cumDur);
                collectDirtyCumLogsLocked(recvRec, pendingLogs);
            }
        }

        for (const auto& s : pendingLogs) logLine(s.c_str());

        if (enableEffects) {
            ensurePtfxAssetRequested();
        }

        char logBuf[256];
        std::snprintf(logBuf, sizeof(logBuf),
                      "[OStimGTA] Physiology climax: actor=%d partner=%d ctx=%u tip=%d depth=%.2f",
                      ev.actorIdx, ev.partnerIdx, static_cast<unsigned>(ctx), hasTip ? 1 : 0, cin.depth01);
        logLine(logBuf);
    }

    // Per-frame tick on scriptMain fiber. Runs BOTH during scenes and post-scene for smooth decay!
    // 3-phase lock-safe architecture (v7.24):
    //   Phase A (outside fluidMtx_): GTA native reads, groundZ probes (0.45s), water check (0.50s), world decals & PTFX.
    //   Phase B (under fluidMtx_):   pure-C++ sweat/blush/inflation update, cached fallback zones, FluidSimClock heartbeat & fallback step.
    //   Phase C (outside fluidMtx_): GTA native writes (wetness clear, blush head overlay, belly morphs, decal clear) & log flush.
    // Returns true if any tracked ped was automatically washed by entering water.
    bool tick(float dtSec, const std::vector<ActiveActorPhysInput>& activeActors,
              bool* outBellyMorphChanged = nullptr, int* outChangedActorSlot = nullptr,
              ZonePoseQueryFn zoneQuery = nullptr, double nowQpcSec = 0.0,
              bool frozen = false, ActorSlotQueryFn slotQuery = nullptr) {
        if (outBellyMorphChanged) *outBellyMorphChanged = false;
        if (outChangedActorSlot)  *outChangedActorSlot  = -1;
        logNativeSupportOnce();
        if (dtSec <= 0.0f) {
            if (nowQpcSec > 0.0) {
                std::lock_guard<std::mutex> lk(fluidMtx_);
                simClock_.heartbeat(nowQpcSec);
            }
            return false;
        }
        const float dt = std::min(dtSec, 0.25f);

        auto computeFallbackZonePose = [](const Vector3& rp, float hdgRad, int zIdx, ZonePoseInfo& zp) {
            const Vector3 pFwd{-std::sin(hdgRad), std::cos(hdgRad), 0.0f};
            const Vector3 pRight{std::cos(hdgRad), std::sin(hdgRad), 0.0f};
            const Vector3 pUp{0.0f, 0.0f, 1.0f};
            zp = ZonePoseInfo{};
            zp.fwd   = pFwd;
            zp.right = pRight;
            zp.up    = pUp;
            if (zIdx == 4) {
                zp.pos   = {rp.x - pRight.x * 0.093f, rp.y - pRight.y * 0.093f, rp.z - 0.060f};
                zp.fwd   = pRight;
                zp.right = {-pFwd.x, -pFwd.y, 0.0f};
                zp.up    = pUp;
                return;
            }
            if (zIdx == 10) {
                zp.pos   = {rp.x + pRight.x * 0.093f, rp.y + pRight.y * 0.093f, rp.z - 0.060f};
                zp.fwd   = {-pRight.x, -pRight.y, 0.0f};
                zp.right = pFwd;
                zp.up    = pUp;
                return;
            }
            if (zIdx == 11) {
                zp.pos   = {rp.x + pFwd.x * 0.022f, rp.y + pFwd.y * 0.022f, rp.z - 0.126f};
                zp.right = pRight;
                zp.fwd   = {-pFwd.x * 0.100f, -pFwd.y * 0.100f, -0.99499f};
                zp.up    = { pFwd.x * 0.99499f, pFwd.y * 0.99499f, -0.100f};
                return;
            }
            if (zIdx == 12) {
                zp.pos   = {rp.x - pFwd.x * 0.058f, rp.y - pFwd.y * 0.058f, rp.z - 0.106f};
                zp.right = pRight;
                zp.fwd   = {-pFwd.x * 0.720f, -pFwd.y * 0.720f, -0.69397f};
                zp.up    = { pFwd.x * 0.69397f,  pFwd.y * 0.69397f, -0.720f};
                return;
            }
            if (zIdx == 13) {
                zp.pos   = {rp.x, rp.y, rp.z - 0.05f};
                zp.fwd   = {-pFwd.x, -pFwd.y, 0.0f};
                zp.right = {-pRight.x, -pRight.y, 0.0f};
                zp.up    = pUp;
                return;
            }
            if (zIdx == 14 || zIdx == 15) {
                const float sgn = (zIdx == 14) ? -1.0f : 1.0f;
                zp.pos   = {rp.x + pRight.x * (0.095f * sgn), rp.y + pRight.y * (0.095f * sgn), rp.z - 0.24f};
                return;
            }
            if (zIdx == 16 || zIdx == 17) {
                const float sgn = (zIdx == 16) ? -1.0f : 1.0f;
                zp.pos   = {rp.x + pRight.x * (0.095f * sgn), rp.y + pRight.y * (0.095f * sgn), rp.z - 0.66f};
                return;
            }
            if (zIdx == 18 || zIdx == 19) {
                const float sgn = (zIdx == 18) ? -1.0f : 1.0f;
                zp.pos   = {rp.x + pRight.x * (0.24f * sgn), rp.y + pRight.y * (0.24f * sgn), rp.z + 0.14f};
                return;
            }
            float xOff = 0.0f, zOff = 0.0f;
            switch (zIdx) {
                case 0: zOff =  0.58f; break;
                case 1: zOff =  0.34f; break;
                case 2: zOff =  0.14f; break;
                case 3: zOff =  0.22f; break;
                case 5: zOff = -0.05f; break;
                case 6: zOff =  0.46f; break;
                case 7: zOff =  0.40f; xOff = -0.15f; break;
                case 8: zOff =  0.40f; xOff =  0.15f; break;
                case 9: zOff =  0.60f; break;
                default: zOff = 0.0f; break;
            }
            zp.pos = {rp.x + zp.right.x * xOff, rp.y + zp.right.y * xOff, rp.z + zOff};
        };

        // ---- Phase A0: Snapshot tracked peds & advance climax spurt trackers (short lock, ZERO natives) ----
        struct SpurtAction {
            bool                   firePtfx         = false;
            bool                   applyWorldDecal  = false;
            bool                   triggerInflation = false;
            float                  burstScale       = 1.0f;
            float                  decayFactor      = 1.0f;
            int                    actorIdx         = -1;
            int                    spurtOrdinal     = 0;
            Ped                    emitterPed{};
            Ped                    receiverPed{};
            bool                   hasTip           = false;
            ppa::PenisTipTelemetry tip{};
        };
        struct TrackedSnap {
            uint64_t         key            = 0;
            Ped              ped{};
            bool             needWaterCheck = false;
            bool             needVagGround  = false;
            bool             needAnalGround = false;
            bool             needPostRig    = false;
            uint32_t         activeZoneMask = 0u;
            PostSceneZoneRig prevPostRig{};
        };

        bool enableCumEffects = false, enableCumDecals = false, enableInflation = false;
        std::vector<SpurtAction> spurtActions;
        std::vector<TrackedSnap> trackedSnaps;

        {
            ppa::PenisTipTelemetry tips[ppa::kMaxActors]{};
            bool hasTips[ppa::kMaxActors]{};
            for (int i = 0; i < ppa::kMaxActors; ++i) {
                hasTips[i] = ppa::readPenisTip(i, tips[i]);
            }

            std::lock_guard<std::mutex> lk(fluidMtx_);
            enableCumEffects = cfgEnableCumEffects_;
            enableCumDecals  = cfgEnableCumDecals_;
            enableInflation  = cfgEnableInflation_;

            for (int i = 0; i < ppa::kMaxActors; ++i) {
                auto& sp = spurts_[i];
                if (!sp.active) continue;
                const auto res = sp.step(dt, hasTips[i] ? tips[i].climaxThrob : 0.0f, hasTips[i],
                                         hasTips[i] ? tips[i].depth01 : 0.0f, cfgCumStrength_);
                if (res.firePtfx || res.applyWorldDecal || res.triggerInflation) {
                    SpurtAction sa{};
                    sa.firePtfx         = res.firePtfx;
                    sa.applyWorldDecal  = res.applyWorldDecal;
                    sa.triggerInflation = res.triggerInflation;
                    sa.burstScale       = res.burstScale;
                    sa.decayFactor      = res.decayFactor;
                    sa.actorIdx         = i;
                    sa.spurtOrdinal     = sp.spurtsFired;
                    sa.emitterPed       = spurtEmitterPed_[i];
                    sa.receiverPed      = spurtReceiverPed_[i];
                    sa.hasTip           = hasTips[i];
                    sa.tip              = tips[i];
                    spurtActions.push_back(sa);
                }
            }

            trackedSnaps.reserve(records_.size());
            for (const auto& kv : records_) {
                const auto& rec = kv.second;
                TrackedSnap ts{};
                ts.key            = kv.first;
                ts.ped            = rec.ped;
                ts.needWaterCheck = (rec.waterCheckAccum + dt >= 0.50f);
                ts.needVagGround  = rec.creampie.active &&
                                    (rec.creampie.hangGroundZ < -9000.0f ||
                                     (nowQpcSec - rec.creampie.lastGroundProbeQpc) >= 0.45);
                ts.needAnalGround = rec.analCreampie.active &&
                                    (rec.analCreampie.hangGroundZ < -9000.0f ||
                                     (nowQpcSec - rec.analCreampie.lastGroundProbeQpc) >= 0.45);
                ts.activeZoneMask = computeActiveZoneMaskLocked(rec);
                ts.needPostRig    = (ts.activeZoneMask != 0u);
                if (ts.needPostRig && rec.postRig.valid) {
                    ts.prevPostRig = rec.postRig;
                }
                trackedSnaps.push_back(ts);
            }
        }

        // ---- Phase A1: Execute all native reads, groundZ probes & script-only PTFX/world-decal expiry OUTSIDE fluidMtx_ ----
        struct PendingBurst {
            Vector3 pos{};
            float   dir[3]        = {0.0f, 1.0f, 0.15f};
            float   scale         = 1.0f;
            float   decayFactor   = 1.0f;
            float   groundZ       = -9999.0f;
            float   groundNorm[3] = {0.0f, 0.0f, 1.0f};
            int     actorIdx      = -1;
            int     spurtOrdinal  = 0;
            Ped     recvPed{};
        };
        std::vector<PendingBurst> pendingBursts;
        std::vector<Ped>          pendingInflations;

        for (const auto& sa : spurtActions) {
            const bool emitterExists = sa.emitterPed.valid() && nat::doesEntityExist(sa.emitterPed);
            const bool recvExists    = sa.receiverPed.valid() && nat::doesEntityExist(sa.receiverPed);

            if (sa.firePtfx && enableCumEffects && emitterExists) {
                PendingBurst pb{};
                pb.scale        = sa.burstScale;
                pb.decayFactor  = sa.decayFactor;
                pb.actorIdx     = sa.actorIdx;
                pb.spurtOrdinal = sa.spurtOrdinal;
                pb.recvPed      = recvExists ? sa.receiverPed : Ped{};
                if (sa.hasTip) {
                    pb.pos    = Vector3{sa.tip.tipPos[0], sa.tip.tipPos[1], sa.tip.tipPos[2]};
                    pb.dir[0] = sa.tip.tipDir[0];
                    pb.dir[1] = sa.tip.tipDir[1];
                    pb.dir[2] = sa.tip.tipDir[2];
                } else {
                    pb.pos = nat::getEntityCoords(sa.emitterPed);
                    const float hdgRad = nat::getEntityHeading(sa.emitterPed) * (phys::kPi / 180.0f);
                    pb.dir[0] = -std::sin(hdgRad);
                    pb.dir[1] =  std::cos(hdgRad);
                    pb.dir[2] =  0.22f;
                    pb.pos.x += pb.dir[0] * 0.25f;
                    pb.pos.y += pb.dir[1] * 0.25f;
                    pb.pos.z += 0.10f;
                }
                // Probe live ground/floor plane along the jet landing zone so missed droplets form real 3D floor puddles!
                Vector3 gProbe{pb.pos.x + pb.dir[0] * 0.45f, pb.pos.y + pb.dir[1] * 0.45f, pb.pos.z + 0.15f};
                float gz = -9999.0f;
                Vector3 gn{0.0f, 0.0f, 1.0f};
                if (!nat::getGroundZAndNormal(gProbe, gz, &gn)) {
                    gProbe = Vector3{pb.pos.x, pb.pos.y, pb.pos.z + 0.15f};
                    nat::getGroundZAndNormal(gProbe, gz, &gn);
                }
                if (gz > -9000.0f && gz < pb.pos.z + 0.05f) {
                    pb.groundZ       = gz;
                    pb.groundNorm[0] = gn.x;
                    pb.groundNorm[1] = gn.y;
                    pb.groundNorm[2] = gn.z;
                }
                pendingBursts.push_back(pb);
            }

            if (sa.applyWorldDecal && enableCumDecals && emitterExists) {
                Vector3 basePos = sa.hasTip
                                      ? Vector3{sa.tip.tipPos[0], sa.tip.tipPos[1], sa.tip.tipPos[2]}
                                      : nat::getEntityCoords(sa.emitterPed);
                float gz = basePos.z - 0.90f;
                nat::getGroundZAndNormal(basePos, gz, nullptr);
                spawnGroundCumDecal(Vector3{basePos.x, basePos.y, gz + 0.01f});
            }

            if (sa.triggerInflation && enableInflation && recvExists) {
                pendingInflations.push_back(sa.receiverPed);
            }
        }

        // Expire script-only looped PTFX & world decals (never touched by render thread)
        for (size_t i = 0; i < loopedPtfx_.size();) {
            loopedPtfx_[i].remSec -= dt;
            if (loopedPtfx_[i].remSec <= 0.0f) {
                nat::stopParticleFxLooped(loopedPtfx_[i].handle);
                loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        for (size_t i = 0; i < worldDecals_.size();) {
            worldDecals_[i].remSec -= dt;
            if (worldDecals_[i].remSec <= 0.0f) {
                nat::removeWorldDecal(worldDecals_[i].handle);
                worldDecals_.erase(worldDecals_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        struct NativePedProbe {
            Ped              ped{};
            bool             exists            = false;
            bool             populated         = false;
            bool             inScene           = false;
            size_t           activeIdx         = 0;
            int              actorSlotIdx      = -1;
            bool             checkedWater      = false;
            bool             inWater           = false;
            Vector3          entPos{};
            float            hdgRad            = 0.0f;
            ZonePoseInfo     zones[static_cast<size_t>(phys::CumZone::COUNT)]{};
            bool             hasZone[static_cast<size_t>(phys::CumZone::COUNT)]{};
            bool             postRigUpdated    = false;
            bool             postRigKeepValid  = false;
            bool             postRigInvalidate = false;
            PostSceneZoneRig newPostRig{};
            bool             probedVagGround   = false;
            bool             vagGroundValid    = false;
            float            vagGroundZ        = -9999.0f;
            float            vagGroundNorm[3]  = {0.0f, 0.0f, 1.0f};
            bool             probedAnalGround  = false;
            bool             analGroundValid   = false;
            float            analGroundZ       = -9999.0f;
            float            analGroundNorm[3] = {0.0f, 0.0f, 1.0f};
        };

        std::unordered_map<uint64_t, NativePedProbe> probes;
        probes.reserve(activeActors.size() + trackedSnaps.size());

        auto populateProbe = [&](NativePedProbe& pr, bool needWater, bool needVagGnd, bool needAnalGnd,
                                 bool needPostRig, uint32_t postZoneMask, const PostSceneZoneRig* prevRig) {
            if (!pr.exists) return;
            pr.populated = true;
            pr.entPos = nat::getEntityCoords(pr.ped);
            pr.hdgRad = nat::getEntityHeading(pr.ped) * (phys::kPi / 180.0f);
            if (slotQuery) {
                pr.actorSlotIdx = slotQuery(pr.ped);
            } else if (pr.inScene) {
                pr.actorSlotIdx = activeActors[pr.activeIdx].slotIdx;
            }
            if (needWater && !pr.checkedWater) {
                pr.checkedWater = true;
                pr.inWater      = nat::isEntityInWater(pr.ped);
            }

            // Post-scene live bone tracking: bind/validate ped's live RAGE9 crSkeleton once per tick,
            // and evaluate ONLY zones present in postZoneMask (eliminates 40+ VirtualQuery syscalls/tick!).
            const PostSceneZoneRig* activePostRig = nullptr;
            skel::LiveHipFrame postHip{};
            bool hasPostHip = false;
            static constexpr uint32_t kHipZoneMask =
                (1u << 4) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15);
            if (!pr.inScene && needPostRig) {
                skel::SkelView sv{};
                if (skel::isReady() && skel::openSkeleton(pr.ped, sv)) {
                    if (prevRig && prevRig->valid &&
                        prevRig->skelObj == sv.obj &&
                        prevRig->totalBones == sv.totalBones &&
                        prevRig->posedSlots == sv.n) {
                        pr.postRigKeepValid = true;
                        activePostRig       = prevRig;
                    } else if (bindPostSceneZoneRig(sv, pr.newPostRig, nowQpcSec)) {
                        pr.postRigUpdated = true;
                        activePostRig     = &pr.newPostRig;
                    } else {
                        pr.postRigInvalidate = true;
                    }
                } else {
                    pr.postRigInvalidate = true;
                }
                if (activePostRig && (postZoneMask & kHipZoneMask) != 0u) {
                    postHip    = computePostSceneHipFrame(*activePostRig, /*skipSafeCheck=*/true);
                    hasPostHip = true;
                }
            }

            for (int zIdx = 0; zIdx < static_cast<int>(phys::CumZone::COUNT); ++zIdx) {
                if (zoneQuery && zoneQuery(pr.ped, zIdx, pr.zones[zIdx])) {
                    pr.hasZone[zIdx] = true;
                } else if (!pr.inScene && (postZoneMask & (1u << zIdx)) != 0u) {
                    if (activePostRig &&
                        evaluatePostSceneZonePose(*activePostRig, zIdx, hasPostHip ? &postHip : nullptr,
                                                  pr.zones[zIdx], /*skipSafeCheck=*/true)) {
                        pr.hasZone[zIdx] = true;
                    } else {
                        // Last-resort upright entity-space fallback only if live crSkeleton is unavailable
                        computeFallbackZonePose(pr.entPos, pr.hdgRad, zIdx, pr.zones[zIdx]);
                        pr.hasZone[zIdx] = true;
                    }
                }
            }
            if (needVagGnd && !pr.probedVagGround && pr.hasZone[static_cast<size_t>(phys::CumZone::Vulva)]) {
                pr.probedVagGround = true;
                const Vector3& vp = pr.zones[static_cast<size_t>(phys::CumZone::Vulva)].pos;
                Vector3 gProbe{vp.x, vp.y, vp.z + 0.05f};
                float gz = -9999.0f;
                Vector3 gn{0.0f, 0.0f, 1.0f};
                if (nat::getGroundZAndNormal(gProbe, gz, &gn) && gz < vp.z - 0.02f) {
                    pr.vagGroundValid    = true;
                    pr.vagGroundZ        = gz;
                    pr.vagGroundNorm[0]  = gn.x;
                    pr.vagGroundNorm[1]  = gn.y;
                    pr.vagGroundNorm[2]  = gn.z;
                }
            }
            if (needAnalGnd && !pr.probedAnalGround && pr.hasZone[static_cast<size_t>(phys::CumZone::Perineum)]) {
                pr.probedAnalGround = true;
                const auto& zp = pr.zones[static_cast<size_t>(phys::CumZone::Perineum)];
                constexpr float kAnalAnchorB = -0.0375f;
                const Vector3 ap{
                    zp.pos.x + zp.up.x * kAnalAnchorB + zp.fwd.x * 0.012f,
                    zp.pos.y + zp.up.y * kAnalAnchorB + zp.fwd.y * 0.012f,
                    zp.pos.z + zp.up.z * kAnalAnchorB + zp.fwd.z * 0.012f
                };
                Vector3 gProbe{ap.x, ap.y, ap.z + 0.05f};
                float gz = -9999.0f;
                Vector3 gn{0.0f, 0.0f, 1.0f};
                if (nat::getGroundZAndNormal(gProbe, gz, &gn) && gz < ap.z - 0.02f) {
                    pr.analGroundValid   = true;
                    pr.analGroundZ       = gz;
                    pr.analGroundNorm[0] = gn.x;
                    pr.analGroundNorm[1] = gn.y;
                    pr.analGroundNorm[2] = gn.z;
                }
            }
        };

        for (size_t i = 0; i < activeActors.size(); ++i) {
            const Ped p = activeActors[i].ped;
            if (!p.valid()) continue;
            const uint64_t key = pedKey(p);
            auto& pr = probes[key];
            pr.ped       = p;
            pr.exists    = nat::doesEntityExist(p);
            pr.inScene   = true;
            pr.activeIdx = i;
        }
        for (const auto& ts : trackedSnaps) {
            auto it = probes.find(ts.key);
            const PostSceneZoneRig* prevRigPtr = ts.prevPostRig.valid ? &ts.prevPostRig : nullptr;
            if (it == probes.end()) {
                NativePedProbe pr{};
                pr.ped    = ts.ped;
                pr.exists = ts.ped.valid() && nat::doesEntityExist(ts.ped);
                populateProbe(pr, ts.needWaterCheck, ts.needVagGround, ts.needAnalGround, ts.needPostRig, ts.activeZoneMask, prevRigPtr);
                probes.emplace(ts.key, pr);
            } else {
                populateProbe(it->second, ts.needWaterCheck, ts.needVagGround, ts.needAnalGround, ts.needPostRig, ts.activeZoneMask, prevRigPtr);
            }
        }
        for (auto& kv : probes) {
            if (kv.second.exists && !kv.second.populated) {
                populateProbe(kv.second, false, false, false, false, 0u, nullptr);
            }
        }

        // ---- Phase B: Pure in-memory physiology update under fluidMtx_ (ZERO GTA natives, ZERO disk I/O!) ----
        struct SweatBlushNativeTask {
            Ped   ped{};
            bool  clearWetness  = false;
            bool  setBlushColor = false;
            bool  setBlush      = false;
            float blushAlpha    = 0.0f;
            bool  clearBlush    = false;
        };
        struct MorphNativeTask {
            Ped   ped{};
            bool  clear      = false;
            float roundDelta = 0.0f;
            float fatDelta   = 0.0f;
        };

        bool                              anyWaterWashed = false;
        std::vector<Ped>                  pendingNativeCumClears;
        std::vector<SweatBlushNativeTask> pendingSweatBlushTasks;
        std::vector<MorphNativeTask>      pendingMorphTasks;
        std::vector<std::string>          pendingLogs;

        {
            std::lock_guard<std::mutex> lk(fluidMtx_);

            for (const auto& pb : pendingBursts) {
                const ZonePoseInfo* recvFace  = nullptr;
                const ZonePoseInfo* recvChest = nullptr;
                const ZonePoseInfo* recvBelly = nullptr;
                if (pb.recvPed.valid()) {
                    auto rpit = probes.find(pedKey(pb.recvPed));
                    if (rpit != probes.end() && rpit->second.exists) {
                        if (rpit->second.hasZone[0]) recvFace  = &rpit->second.zones[0];
                        if (rpit->second.hasZone[1]) recvChest = &rpit->second.zones[1];
                        if (rpit->second.hasZone[2]) recvBelly = &rpit->second.zones[2];
                    }
                }
                emitCumPtfxBurstLocked(pb.pos, pb.dir, pb.scale, pb.decayFactor,
                                       pb.groundZ, pb.groundNorm, pb.actorIdx, pb.spurtOrdinal,
                                       pb.recvPed, recvFace, recvChest, recvBelly, pendingLogs);
            }
            for (const Ped rp : pendingInflations) {
                PedPhysRecord& rec = getOrCreate(rp);
                rec.ped             = rp;
                rec.pedExistsCached = true;
                phys::triggerInflation(rec.infl, cfgInflationStrength_, cfgInflationDurationSec_);
            }

            // Rebuild fast active-actor list & ensure active scene actors are registered for sweat/blush
            activeActorsFast_.clear();
            activeActorsFast_.reserve(activeActors.size());
            for (size_t i = 0; i < activeActors.size(); ++i) {
                const Ped p = activeActors[i].ped;
                if (!p.valid()) continue;
                const uint64_t key = pedKey(p);
                auto pit = probes.find(key);
                if (pit == probes.end() || !pit->second.exists) continue;
                activeActorsFast_.push_back(FastActorRef{p, key, pit->second.actorSlotIdx});
                if (cfgEnableSweat_ || cfgEnableBlush_) {
                    PedPhysRecord& rec = getOrCreate(p);
                    rec.ped             = p;
                    rec.pedExistsCached = true;
                }
            }

            std::vector<uint64_t> toErase;
            for (auto& kv : records_) {
                PedPhysRecord& rec = kv.second;
                auto pit = probes.find(kv.first);
                const bool exists = (pit != probes.end()) ? pit->second.exists : false;
                if (!rec.ped.valid() || !exists) {
                    rec.pedExistsCached = false;
                    pendingMorphTasks.push_back(MorphNativeTask{rec.ped, true, 0.0f, 0.0f});
                    toErase.push_back(kv.first);
                    continue;
                }

                const auto& pr = pit->second;
                rec.pedExistsCached = true;
                rec.inSceneCached   = pr.inScene;
                rec.actorSlotIdx    = pr.actorSlotIdx;
                rec.cachedEntPos    = pr.entPos;
                rec.cachedHdgRad    = pr.hdgRad;
                for (int zIdx = 0; zIdx < static_cast<int>(phys::CumZone::COUNT); ++zIdx) {
                    rec.hasCachedFallbackZone[zIdx] = pr.hasZone[zIdx];
                    if (pr.hasZone[zIdx]) {
                        rec.cachedFallbackZones[zIdx] = pr.zones[zIdx];
                    }
                }
                if (pr.inScene) {
                    if (rec.postRig.valid) rec.postRig.reset();
                } else {
                    if (pr.postRigUpdated) {
                        rec.postRig = pr.newPostRig;
                    } else if (pr.postRigKeepValid) {
                        rec.postRig.lastValidatedQpc = nowQpcSec;
                    } else if (pr.postRigInvalidate) {
                        rec.postRig.reset();
                    }
                }
                if (pr.probedVagGround) {
                    rec.creampie.lastGroundProbeQpc = nowQpcSec;
                    if (pr.vagGroundValid) {
                        rec.creampie.hangGroundZ = pr.vagGroundZ;
                        std::memcpy(rec.creampie.hangGroundNorm, pr.vagGroundNorm, 12);
                    }
                }
                if (pr.probedAnalGround) {
                    rec.analCreampie.lastGroundProbeQpc = nowQpcSec;
                    if (pr.analGroundValid) {
                        rec.analCreampie.hangGroundZ = pr.analGroundZ;
                        std::memcpy(rec.analCreampie.hangGroundNorm, pr.analGroundNorm, 12);
                    }
                }

                // Water wash check (probed in Phase A every 0.50s)
                rec.waterCheckAccum += dt;
                bool inWater = false;
                if (pr.checkedWater) {
                    rec.waterCheckAccum = 0.0f;
                    inWater = pr.inWater;
                    if (inWater && (rec.cum.hasAny() || !rec.splats.empty() ||
                                    rec.creampie.active || rec.analCreampie.active)) {
                        clearPedCumMemoryLocked(rec);
                        rec.pendingNativeCumClear = true;
                        anyWaterWashed = true;
                    }
                }

                // Sweat & Blush step
                phys::SweatBlushInput sbi{};
                sbi.inScene       = pr.inScene;
                sbi.sweatEnabled  = cfgEnableSweat_;
                sbi.sweatStrength = cfgSweatStrength_;
                sbi.blushEnabled  = cfgEnableBlush_;
                sbi.blushStrength = cfgBlushStrength_;
                if (pr.inScene) {
                    const auto& a       = activeActors[pr.activeIdx];
                    sbi.isClimaxing     = a.isClimaxing;
                    sbi.isAfterglow     = a.isAfterglow;
                    sbi.isIdlePose      = a.isIdlePose;
                    sbi.excitement01    = a.excitement01;
                    sbi.stamina01       = a.stamina01;
                    sbi.displaySpeed    = a.displaySpeed;
                    rec.upperUndressed  = a.upperUndressed;
                    rec.lowerUndressed  = a.lowerUndressed;
                    rec.outerStripped   = a.outerStripped;
                }
                if (rec.sweatSeed <= 0.001f) {
                    rec.sweatSeed = 1.0f + static_cast<float>((pedKey(rec.ped) * 2654435761ull) & 0xFFFFu) * (100.0f / 65535.0f);
                }
                phys::stepSweatBlush(rec.sb, sbi, dt);

                // Queue native wetness-clear & facial blush overlay writes for Phase C
                SweatBlushNativeTask sbTask{};
                sbTask.ped = rec.ped;
                if (!inWater && !rec.clearedNativeWet) {
                    sbTask.clearWetness     = true;
                    rec.clearedNativeWet    = true;
                    rec.sb.appliedWetness   = false;
                    rec.sb.lastAppliedSweat = 0.0f;
                }
                if (rec.sb.blush01 > 0.02f) {
                    if (std::fabs(rec.sb.blush01 - rec.sb.lastAppliedBlush) > 0.025f || !rec.sb.appliedBlush) {
                        sbTask.setBlushColor    = !rec.sb.appliedBlush;
                        sbTask.setBlush         = true;
                        sbTask.blushAlpha       = std::clamp(rec.sb.blush01 * 0.72f, 0.0f, 0.85f);
                        rec.sb.appliedBlush     = true;
                        rec.sb.lastAppliedBlush = rec.sb.blush01;
                    }
                } else if (rec.sb.appliedBlush) {
                    sbTask.clearBlush       = true;
                    rec.sb.appliedBlush     = false;
                    rec.sb.lastAppliedBlush = 0.0f;
                }
                if (sbTask.clearWetness || sbTask.setBlush || sbTask.clearBlush) {
                    pendingSweatBlushTasks.push_back(sbTask);
                }

                if (!cfgEnableSweat_ || rec.sb.sweat01 <= 0.48f) {
                    for (int sz = 0; sz < kSweatZoneCount; ++sz) {
                        rec.sweatRollers[sz][0].active = false;
                        rec.sweatRollers[sz][1].active = false;
                    }
                }

                // OInflation step & queued CrExpressions belly morph writes for Phase C
                if (!cfgEnableInflation_ && rec.infl.isActive()) {
                    rec.infl.reset();
                } else {
                    phys::stepInflation(rec.infl, dt);
                }
                const auto deltas = phys::computeInflationMorphs(rec.infl.currentAmount);
                const bool morphChanged =
                    (std::fabs(deltas.bellyRoundDelta - rec.lastRoundDelta) > 0.015f) ||
                    (std::fabs(deltas.bellyFatDelta - rec.lastFatDelta) > 0.010f) ||
                    (rec.infl.appliedToMorph && deltas.bellyRoundDelta <= 0.004f);

                if (morphChanged) {
                    if (deltas.bellyRoundDelta > 0.004f || deltas.bellyFatDelta > 0.004f) {
                        pendingMorphTasks.push_back(MorphNativeTask{rec.ped, false, deltas.bellyRoundDelta, deltas.bellyFatDelta});
                        rec.infl.appliedToMorph = true;
                    } else {
                        pendingMorphTasks.push_back(MorphNativeTask{rec.ped, true, 0.0f, 0.0f});
                        rec.infl.appliedToMorph = false;
                    }
                    rec.lastRoundDelta = deltas.bellyRoundDelta;
                    rec.lastFatDelta   = deltas.bellyFatDelta;
                    if (outBellyMorphChanged) *outBellyMorphChanged = true;
                    if (outChangedActorSlot && pr.inScene) {
                        *outChangedActorSlot = activeActors[pr.activeIdx].slotIdx;
                    }
                }
            }

            // Heartbeat FluidSimClock & step fluid ONLY in fallback mode (minimized / non-D3D12).
            // During active D3D12 rendering, stepAndPackRenderFrame() owns 100% of stepping at full native render FPS!
            if (hasActive3DFluidVisualsLocked()) {
                const float fbDt = simClock_.consumeScriptFallbackDt(nowQpcSec, dt, frozen);
                if (fbDt > 0.0f) {
                    auto queryCachedZone = [this](Ped ped, int zIdx, ZonePoseInfo& zp) -> bool {
                        if (zIdx < 0 || zIdx >= static_cast<int>(phys::CumZone::COUNT)) return false;
                        auto it = records_.find(pedKey(ped));
                        if (it != records_.end() && it->second.hasCachedFallbackZone[zIdx]) {
                            zp = it->second.cachedFallbackZones[zIdx];
                            return true;
                        }
                        return false;
                    };
                    stepFastFluidPhysicsLocked(fbDt, queryCachedZone);
                    scriptFallbackSteps_.fetch_add(1u, std::memory_order_relaxed);
                }
            } else {
                simClock_.heartbeat(nowQpcSec);
                simClock_.onIdle();
            }

            // Flush dirty cum logs, native cum clears & prune cooled post-scene peds
            for (auto& kv : records_) {
                PedPhysRecord& rec = kv.second;
                if (!rec.pedExistsCached) continue;
                collectDirtyCumLogsLocked(rec, pendingLogs);
                if (rec.pendingNativeCumClear) {
                    rec.pendingNativeCumClear = false;
                    pendingNativeCumClears.push_back(rec.ped);
                }
                if (!rec.inSceneCached && !rec.cum.hasAny() && rec.splats.empty() &&
                    !rec.creampie.active && !rec.analCreampie.active &&
                    !rec.sb.isActive() && !rec.infl.isActive()) {
                    toErase.push_back(kv.first);
                }
            }

            for (uint64_t k : toErase) {
                records_.erase(k);
            }

            // Publish lock-free post-scene rig snapshot for RAGE9 RenderDrawList Frame-K bone capture!
            publishPostSceneRigTableLocked();
        }

        // ---- Phase C: Execute all native writes & log lines OUTSIDE fluidMtx_ ----
        for (const Ped p : pendingNativeCumClears) {
            clearPedNativeCumOnly(p);
        }
        for (const auto& st : pendingSweatBlushTasks) {
            if (!st.ped.valid() || !nat::doesEntityExist(st.ped)) continue;
            if (st.clearWetness) {
                nat::clearPedSweat(st.ped);
                nat::clearPedWetness(st.ped);
            }
            if (st.setBlushColor) {
                nat::setPedHeadOverlayColor(st.ped, 5, 2, 25, 25);
            }
            if (st.setBlush) {
                nat::setPedHeadOverlay(st.ped, 5, 0, st.blushAlpha);
            } else if (st.clearBlush) {
                nat::setPedHeadOverlay(st.ped, 5, 255, 0.0f);
            }
        }
        for (const auto& mt : pendingMorphTasks) {
            if (mt.clear) {
                clearTransientBodyMorphOffset(mt.ped, kBellyRoundChannelIdx);
                clearTransientBodyMorphOffset(mt.ped, kBellyFatChannelIdx);
            } else {
                setTransientBodyMorphOffset(mt.ped, kBellyRoundChannelIdx, mt.roundDelta);
                setTransientBodyMorphOffset(mt.ped, kBellyFatChannelIdx,   mt.fatDelta);
            }
        }
        for (const auto& s : pendingLogs) {
            logLine(s.c_str());
        }

        return anyWaterWashed;
    }

    // Manual cleanliness action: washes cum decals, sweat, blush, belly inflation, dirt & blood.
    int cleanPed(Ped ped, bool resetInflation = true) {
        if (!ped.valid() || !nat::doesEntityExist(ped)) return 0;
        const float dirtBefore = nat::getPedDirtLevel(ped);
        nat::washPedDirtAndDecals(ped, /*resetPerschar=*/true);
        nat::clearPedSweat(ped);
        nat::clearPedWetness(ped);
        nat::setPedHeadOverlay(ped, 5 /*Blush*/, 255 /*None*/, 0.0f);
        clearPedNativeCumOnly(ped);
        const float dirtAfter = nat::getPedDirtLevel(ped);
        {
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "[OStimGTA] Cleaned ped=%016llX: dirt=%.2f->%.2f perscharNatives=%d",
                          static_cast<unsigned long long>(ped.a),
                          dirtBefore, dirtAfter,
                          nat::hasPerscharDirtNatives() ? 1 : 0);
            logLine(buf);
        }
        if (resetInflation) {
            clearTransientBodyMorphOffset(ped, kBellyRoundChannelIdx);
            clearTransientBodyMorphOffset(ped, kBellyFatChannelIdx);
        }

        std::lock_guard<std::mutex> lk(fluidMtx_);
        auto it = records_.find(pedKey(ped));
        if (it != records_.end()) {
            clearPedCumMemoryLocked(it->second);
            it->second.pendingNativeCumClear = false;
            it->second.sb.reset();
            it->second.clearedNativeWet = false;
            for (int sz = 0; sz < kSweatZoneCount; ++sz) {
                it->second.sweatRollers[sz][0] = SweatRoller3D{};
                it->second.sweatRollers[sz][1] = SweatRoller3D{};
            }
            if (resetInflation) {
                it->second.infl.reset();
                it->second.lastRoundDelta = 0.0f;
                it->second.lastFatDelta   = 0.0f;
            }
        }
        return 1;
    }

    // ---- Manual fluid marks (FLUIDS_MENU) ----
    // Places `hits` marks at random points on one body area of `ped`, using the same surface maths
    // as real droplet impacts in stepAndPackRenderFrame().
    bool applyManualMarks(Ped ped, int slotIdx, phys::CumZone zone, int hits) {
        const int zIdx = static_cast<int>(zone);
        if (!ped.valid() || !nat::doesEntityExist(ped)) return false;
        if (zIdx < 0 || zIdx >= static_cast<int>(phys::CumZone::COUNT)) return false;

        std::lock_guard<std::mutex> lk(fluidMtx_);
        PedPhysRecord& rec  = getOrCreate(ped);
        rec.ped             = ped;
        rec.pedExistsCached = true;
        if (slotIdx >= 0) rec.actorSlotIdx = slotIdx;

        const auto& zspec = kZoneSpecs_[static_cast<size_t>(zIdx)];
        hits = std::clamp(hits, 1, 10);
        for (int h = 0; h < hits; ++h) {
            const float ru = nextRng01() * 2.0f - 1.0f;
            const float rv = nextRng01() * 2.0f - 1.0f;
            float lT[3], lB[3], lN[3];
            float hitT = 0.0f, hitB = 0.0f, hitN = 0.0f;

            if (zspec.isCylinder) {
                const float ang = ru * phys::kPi;
                const float nx  = std::sin(ang);
                const float nz  = std::cos(ang);
                const float r   = zspec.Rx + zspec.frontPad * 0.25f;
                hitT = nx * r;
                hitB = rv * zspec.halfV * 0.70f;
                hitN = nz * r;
                lN[0] = nx;   lN[1] = 0.0f; lN[2] = nz;
                lB[0] = 0.0f; lB[1] = 1.0f; lB[2] = 0.0f;
                lT[0] = nz;   lT[1] = 0.0f; lT[2] = -nx;
            } else {
                float locX = ru * zspec.halfU * 0.60f;
                float locY = rv * zspec.halfV * 0.60f;
                if (zspec.isHair) locY = 0.068f + 0.040f * nextRng01();  // stay above the face cut-out

                const float jawTaper = (zone == phys::CumZone::Face)
                                           ? (1.0f - 0.28f * std::clamp(-locY / 0.090f, 0.0f, 1.0f)) : 1.0f;
                const float Rx = std::max(0.035f, zspec.Rx * jawTaper);
                const float Ry = std::max(0.045f, zspec.Ry);
                const float ax = std::clamp(locX / Rx, -1.18f, 1.18f);
                const float ay = std::clamp(locY / Ry, -0.95f, 0.95f);
                const float surfN = -(Rx * (1.0f - std::cos(ax)) + Ry * (1.0f - std::cos(ay)) * 0.45f);

                lN[0] = std::sin(ax);
                lN[1] = std::sin(ay) * 0.50f + zspec.upNormalTilt;
                lN[2] = std::cos(ax) * std::cos(ay);
                normalizeManual3(lN, 0.0f, 0.0f, 1.0f);
                lB[0] = -lN[1] * lN[0]; lB[1] = 1.0f - lN[1] * lN[1]; lB[2] = -lN[1] * lN[2];
                normalizeManual3(lB, 0.0f, 1.0f, 0.0f);
                lT[0] = lB[1] * lN[2] - lB[2] * lN[1];
                lT[1] = lB[2] * lN[0] - lB[0] * lN[2];
                lT[2] = lB[0] * lN[1] - lB[1] * lN[0];
                normalizeManual3(lT, 1.0f, 0.0f, 0.0f);

                // Protruding areas: sit partway into the impact pad, as real droplets do.
                const bool deep = (zIdx == 1 || zIdx == 2 || zIdx == 3 || zIdx == 5 ||
                                   zIdx == 7 || zIdx == 8 || zIdx == 13);
                hitT = locX;
                hitB = locY;
                hitN = deep ? (surfN + zspec.frontPad * 0.50f) : surfN;
            }

            uint32_t sid = nextStreamId_++;
            if (sid == 0u) sid = nextStreamId_++;
            const float splashU = (nextRng01() - 0.5f) * 1.2f;
            const float splashL = std::sqrt(splashU * splashU + 1.0f);
            addRealImpactSplat(rec, zone, hitT, hitB, hitN, lT, lB, lN, 0.0052f,
                               splashU / splashL, -1.0f / splashL, 0.0f, 0.0f, 0.75f, sid);
        }
        rec.cum.addDeposit(zone, 0.12f * static_cast<float>(hits), cfgCumDurationSec_);
        return true;
    }

    // Removes marks from one area only (inner + outer thigh are cleared together).
    void clearManualZone(Ped ped, phys::CumZone zone) {
        std::lock_guard<std::mutex> lk(fluidMtx_);
        auto it = records_.find(pedKey(ped));
        if (it == records_.end()) return;
        PedPhysRecord& rec = it->second;
        clearZoneLocked(rec, zone);
        if (zone == phys::CumZone::LeftThighOuter)  clearZoneLocked(rec, phys::CumZone::Thighs);
        if (zone == phys::CumZone::RightThighOuter) clearZoneLocked(rec, phys::CumZone::RightThigh);
    }

    // Removes every mark from one person, leaving sweat, dirt and body shape alone.
    void clearManualPed(Ped ped) {
        clearPedNativeCumOnly(ped);
        std::lock_guard<std::mutex> lk(fluidMtx_);
        auto it = records_.find(pedKey(ped));
        if (it != records_.end()) clearPedCumMemoryLocked(it->second);
    }

    void clearManualGround() {
        for (const auto& wd : worldDecals_) nat::removeWorldDecal(wd.handle);
        worldDecals_.clear();
        std::lock_guard<std::mutex> lk(fluidMtx_);
        droplets_.clear();
        groundPuddles_.clear();
    }

    void cleanAllTracked(bool resetInflation = true) {
        std::vector<Ped> peds;
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            peds.reserve(records_.size());
            for (const auto& kv : records_) {
                peds.push_back(kv.second.ped);
            }
        }
        for (const Ped p : peds) {
            if (p.valid() && nat::doesEntityExist(p)) {
                cleanPed(p, resetInflation);
            }
        }
        for (const auto& wd : worldDecals_) {
            nat::removeWorldDecal(wd.handle);
        }
        worldDecals_.clear();
        for (const auto& lp : loopedPtfx_) {
            nat::stopParticleFxLooped(lp.handle);
        }
        loopedPtfx_.clear();
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            droplets_.clear();
            groundPuddles_.clear();
            activeActorsFast_.clear();
            simClock_.reset();
            for (auto& sp : spurts_) sp.stop();
            if (resetInflation) {
                records_.clear();
            }
            publishPostSceneRigTableLocked();
        }
#if !defined(OSTIM_PENGVIN)
        ocum_gfx::D3D12FluidRenderer::instance().clearFrame();
#endif
    }

    void onSceneEnded(bool redressed = true) {
        std::lock_guard<std::mutex> lk(fluidMtx_);
        for (auto& sp : spurts_) sp.stop();
        activeActorsFast_.clear();
        // Deliberately keep records_ (splats, creampie, sweat, blush, inflation) alive so they
        // persist on character bodies post-scene, updating from live RAGE9 ped bones as peds walk around!
        for (auto& kv : records_) {
            kv.second.inSceneCached = false;
            kv.second.actorSlotIdx  = -1;
            if (redressed) {
                kv.second.upperUndressed = false;
                kv.second.outerStripped  = false;
                kv.second.lowerUndressed = false;
            }
        }
        publishPostSceneRigTableLocked();
    }

    void shutdown() {
#if !defined(OSTIM_PENGVIN)
        ocum_gfx::D3D12FluidRenderer::instance().setPresentSyncCallback(nullptr);
        ocum_gfx::D3D12FluidRenderer::instance().clearFrame();
#endif
        cleanAllTracked(true);
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            records_.clear();
            droplets_.clear();
            groundPuddles_.clear();
            activeActorsFast_.clear();
            simClock_.reset();
            publishPostSceneRigTableLocked();
        }
    }

    // Query current actor physiology values (for UI/HUD feedback if needed)
    void queryPedStats(Ped ped, float& outSweat01, float& outBlush01,
                       float& outInflation01, int& outCumLayers) const {
        outSweat01 = outBlush01 = outInflation01 = 0.0f;
        outCumLayers = 0;
        std::lock_guard<std::mutex> lk(fluidMtx_);
        auto it = records_.find(pedKey(ped));
        if (it == records_.end()) return;
        outSweat01     = it->second.sb.sweat01;
        outBlush01     = it->second.sb.blush01;
        outInflation01 = std::clamp(it->second.infl.currentAmount, 0.0f, 1.0f);
        outCumLayers   = it->second.cum.totalLayers();
    }

    bool hasActive3DFluidVisuals() const {
        std::lock_guard<std::mutex> lk(fluidMtx_);
        return hasActive3DFluidVisualsLocked();
    }

#if !defined(OSTIM_PENGVIN)
    // Publishes lighting context & baseline 3D fluid frame from scriptMain fiber (11-16 Hz).
    // Full native render-FPS stepping & Frame-K repacking run inside stepAndPackRenderFrame() on every D3D12 frame!
    void publishD3D12Frame(const Vector3& camPos, const Vector3& camRot, float fovDeg, bool rotIsDeg,
                           float nearClip, float farClip,
                           int clockHour, int clockMin = 0, bool isInterior = false,
                           const Vector3* sceneLightPos = nullptr, float sceneLightRange = 0.0f,
                           float sceneLightBoost = 0.0f, float timeSec = 0.0f,
                           ZonePoseQueryFn zoneQuery = nullptr, ActorSlotQueryFn slotQuery = nullptr) {
        (void)zoneQuery;
        (void)slotQuery;
        auto& r = ocum_gfx::D3D12FluidRenderer::instance();
        if (!r.isInstalled()) return;
        if (!std::isfinite(camPos.x + camPos.y + camPos.z + camRot.x + camRot.y + camRot.z)) return;
        if (!std::isfinite(fovDeg) || fovDeg < 10.0f || fovDeg > 140.0f) fovDeg = 55.0f;

        const float k     = rotIsDeg ? (phys::kPi / 180.0f) : 1.0f;
        const float pitch = camRot.x * k;
        const float roll  = camRot.y * k;
        const float yaw   = camRot.z * k;
        const float cp = std::cos(pitch), sp = std::sin(pitch);
        const float cy = std::cos(yaw),   sy = std::sin(yaw);
        const float cr = std::cos(roll),  sr = std::sin(roll);

        // Exact RAGE camera basis matching cam_perframe_hook.h (rotation order 2 = ZXY: +X right, +Y fwd, +Z up)
        const float fwd[3]    = {-sy * cp, cy * cp, sp};
        const float right0[3] = {cy, sy, 0.0f};
        const float up0[3]    = {sy * sp, -cy * sp, cp};
        const float right[3]  = {right0[0] * cr - up0[0] * sr, right0[1] * cr - up0[1] * sr, right0[2] * cr - up0[2] * sr};
        const float up[3]     = {up0[0] * cr + right0[0] * sr, up0[1] * cr + right0[1] * sr, up0[2] * cr + right0[2] * sr};

        ocum_gfx::FluidCamState camState{};
        camState.pos[0]   = camPos.x; camState.pos[1]   = camPos.y; camState.pos[2]   = camPos.z;
        camState.right[0] = right[0]; camState.right[1] = right[1]; camState.right[2] = right[2];
        camState.up[0]    = up[0];    camState.up[1]    = up[1];    camState.up[2]    = up[2];
        camState.fwd[0]   = fwd[0];   camState.fwd[1]   = fwd[1];   camState.fwd[2]   = fwd[2];
        camState.fovDeg   = fovDeg;
        camState.nearClip = std::clamp(nearClip, 0.005f, 5.0f);
        camState.farClip  = std::clamp(farClip,  50.0f,  100000.0f);
        camState.valid    = true;

        // Physically-calibrated LINEAR solar/moonlight/interior lighting (exact v6.2 offline preview calibration!)
        RenderLightingState light{};
        const float hourF = std::clamp(static_cast<float>(clockHour) + static_cast<float>(clockMin) / 60.0f, 0.0f, 24.0f);
        const bool isNight  = (hourF < 5.75f || hourF >= 20.5f);
        const bool isSunset = (hourF >= 17.5f && hourF < 20.5f) || (hourF >= 5.75f && hourF < 8.0f);
        if (isInterior) {
            light.lightDirInt[0] = 0.15f; light.lightDirInt[1] = 0.20f; light.lightDirInt[2] = 0.96f; light.lightDirInt[3] = 0.65f;
            light.skyColor[0]    = 0.58f; light.skyColor[1]    = 0.55f; light.skyColor[2]    = 0.50f; light.skyColor[3]    = 0.32f;
            light.groundColor[0] = 0.22f; light.groundColor[1] = 0.18f; light.groundColor[2] = 0.15f; light.groundColor[3] = sceneLightBoost;
        } else if (isNight) {
            light.lightDirInt[0] = 0.25f; light.lightDirInt[1] = 0.35f; light.lightDirInt[2] = 0.90f; light.lightDirInt[3] = 0.16f;
            light.skyColor[0]    = 0.12f; light.skyColor[1]    = 0.16f; light.skyColor[2]    = 0.28f; light.skyColor[3]    = 0.12f;
            light.groundColor[0] = 0.04f; light.groundColor[1] = 0.04f; light.groundColor[2] = 0.06f; light.groundColor[3] = sceneLightBoost;
        } else {
            const float dayT  = std::clamp((hourF - 6.0f) / 14.0f, 0.0f, 1.0f);
            const float sunAz = (0.5f - dayT) * phys::kPi;
            const float sunEl = std::max(0.22f, std::sin(dayT * phys::kPi) * 1.18f);
            const float ce    = std::cos(sunEl);
            float lx = std::sin(sunAz) * ce;
            float ly = -std::cos(sunAz) * ce * 0.85f;
            float lz = std::sin(sunEl);
            const float llen = std::sqrt(lx*lx + ly*ly + lz*lz);
            if (llen > 1e-4f) { lx /= llen; ly /= llen; lz /= llen; }
            light.lightDirInt[0] = lx;
            light.lightDirInt[1] = ly;
            light.lightDirInt[2] = lz;
            if (isSunset) {
                light.lightDirInt[3] = 1.05f;
                light.skyColor[0]    = 0.90f; light.skyColor[1]    = 0.62f; light.skyColor[2]    = 0.44f; light.skyColor[3]    = 0.38f;
                light.groundColor[0] = 0.34f; light.groundColor[1] = 0.24f; light.groundColor[2] = 0.18f; light.groundColor[3] = sceneLightBoost;
            } else {
                light.lightDirInt[3] = 1.35f;
                light.skyColor[0]    = 0.68f; light.skyColor[1]    = 0.82f; light.skyColor[2]    = 1.00f; light.skyColor[3]    = 0.42f;
                light.groundColor[0] = 0.34f; light.groundColor[1] = 0.28f; light.groundColor[2] = 0.23f; light.groundColor[3] = sceneLightBoost;
            }
        }
        if (sceneLightPos && sceneLightRange > 0.1f) {
            light.sceneLightPos[0] = sceneLightPos->x;
            light.sceneLightPos[1] = sceneLightPos->y;
            light.sceneLightPos[2] = sceneLightPos->z;
            light.sceneLightPos[3] = sceneLightRange;
        }
        light.valid = true;

        ocum_gfx::FluidFrameCB cb{};
        ocum_gfx::FluidPrimSyncMeta syncMeta[ocum_gfx::kMaxFluidPrimitives]{};
        int count = 0;
        bool hasAny = false;
        bool forceActive = false;
        {
            std::lock_guard<std::mutex> lk(fluidMtx_);
            renderLight_ = light;
            hasAny = hasActive3DFluidVisualsLocked();
            if (hasAny) {
                forceActive = hasActiveDynamicFluidLocked();
                auto queryCachedZone = [this](Ped ped, int zIdx, ZonePoseInfo& zp) -> bool {
                    if (zIdx < 0 || zIdx >= static_cast<int>(phys::CumZone::COUNT)) return false;
                    auto it = records_.find(pedKey(ped));
                    if (it != records_.end() && it->second.hasCachedFallbackZone[zIdx]) {
                        zp = it->second.cachedFallbackZones[zIdx];
                        return true;
                    }
                    return false;
                };
                packD3D12PrimitivesLocked(camState, timeSec, queryCachedZone, cb, count, syncMeta);
            }
        }
        if (!hasAny) {
            r.clearFrame();
            return;
        }
        r.publishFrame(cb, camState, count, syncMeta, forceActive);
    }

    // Lock-free Frame-K post-scene bone capture called on RAGE9's Render Thread inside
    // dlDrawListMgr::RenderDrawList (strictly BEFORE FlipRenderBufIdx), pairing post-scene OCum/OSweat
    // bit-for-bit with Frame-K grcViewport & gSceneDepth with ZERO VirtualQuery syscalls and ZERO fluidMtx_ lock!
    template <typename PodT>
    int capturePostSceneRenderZones(double nowQpcSec, PodT* outPods, int maxPods) const {
        if (!outPods || maxPods <= 0 || !skel::isReady()) return 0;
        if (postRigCountFast_.load(std::memory_order_acquire) == 0) return 0;

        PostRigEntry localEntries[kMaxPostRigEntries]{};
        int localCount = 0;
        for (int att = 0; att < 3; ++att) {
            const uint32_t s0 = postRigSeq_.load(std::memory_order_acquire);
            if (s0 == 0u || (s0 & 1u) != 0u) continue;
            const int cnt = std::clamp(postRigCount_, 0, kMaxPostRigEntries);
            for (int i = 0; i < cnt; ++i) localEntries[i] = postRigEntries_[i];
            std::atomic_thread_fence(std::memory_order_acquire);
            if (postRigSeq_.load(std::memory_order_acquire) == s0) {
                localCount = cnt;
                break;
            }
        }
        if (localCount <= 0) return 0;

        static constexpr uint32_t kHipZoneMask =
            (1u << 4) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15);
        int outCount = 0;
        for (int i = 0; i < localCount && outCount < maxPods; ++i) {
            const auto& e = localEntries[i];
            if (e.activeZoneMask == 0u || !e.rig.valid) continue;
            if (nowQpcSec > 0.0 && e.rig.lastValidatedQpc > 0.0 &&
                (nowQpcSec - e.rig.lastValidatedQpc) > 0.75) {
                continue;
            }
            if (!isPostSkelObjSafeFast(e.rig)) continue;

            PodT& pod = outPods[outCount];
            pod.pedKey    = e.pedKey;
            pod.validMask = 0u;
            pod.faceFwdDist = 0.074f;
            pod.mouthOpen01 = 0.0f;
            pod.mouthLocalU = 0.0f;
            pod.mouthLocalV = -0.34f;
            pod.mouthHalfW  = 0.0f;
            pod.mouthHalfH  = 0.0f;
            pod.mouthWorldPos[0] = pod.mouthWorldPos[1] = pod.mouthWorldPos[2] = 0.0f;
            pod.mouthOpenRadM = 0.0f;

            skel::LiveHipFrame hip{};
            const bool hasHip = ((e.activeZoneMask & kHipZoneMask) != 0u);
            if (hasHip) {
                hip = computePostSceneHipFrame(e.rig, /*skipSafeCheck=*/true);
            }

            uint32_t mask = e.activeZoneMask;
            for (int z = 0; z < static_cast<int>(phys::CumZone::COUNT) && mask != 0u; ++z) {
                if ((mask & (1u << z)) == 0u) continue;
                mask &= ~(1u << z);
                ZonePoseInfo zp{};
                if (!evaluatePostSceneZonePose(e.rig, z, hasHip ? &hip : nullptr, zp, /*skipSafeCheck=*/true)) {
                    continue;
                }
                pod.validMask |= (1u << z);
                pod.pos[z][0]   = zp.pos.x;   pod.pos[z][1]   = zp.pos.y;   pod.pos[z][2]   = zp.pos.z;
                pod.fwd[z][0]   = zp.fwd.x;   pod.fwd[z][1]   = zp.fwd.y;   pod.fwd[z][2]   = zp.fwd.z;
                pod.right[z][0] = zp.right.x; pod.right[z][1] = zp.right.y; pod.right[z][2] = zp.right.z;
                pod.up[z][0]    = zp.up.x;    pod.up[z][1]    = zp.up.y;    pod.up[z][2]    = zp.up.z;
                if (z == 0) {
                    pod.faceFwdDist      = zp.faceFwdDist;
                    pod.mouthOpen01      = zp.mouthOpen01;
                    pod.mouthLocalU      = zp.mouthLocalU;
                    pod.mouthLocalV      = zp.mouthLocalV;
                    pod.mouthHalfW       = zp.mouthHalfW;
                    pod.mouthHalfH       = zp.mouthHalfH;
                    pod.mouthWorldPos[0] = zp.mouthWorldPos.x;
                    pod.mouthWorldPos[1] = zp.mouthWorldPos.y;
                    pod.mouthWorldPos[2] = zp.mouthWorldPos.z;
                    pod.mouthOpenRadM    = zp.mouthOpenRadM;
                }
            }
            if (pod.validMask != 0u) {
                ++outCount;
            }
        }
        return outCount;
    }

    // Full native render-FPS (30-120+ FPS) fluid physics stepper & exact Frame-K primitive packer!
    // Called inside D3D12 PresentSync on every GPU frame with exact Frame-K RenderDrawList qpcSec & skeleton bones.
    // ZERO GTA natives, ZERO VirtualQuery, ZERO disk I/O (< 25 us under fluidMtx_).
    template <typename QueryZoneBySlotFn, typename QueryPostZoneByKeyFn>
    void stepAndPackRenderFrame(double frameQpcSec, bool frozen,
                                const ocum_gfx::FluidCamState& cam,
                                ocum_gfx::FluidFrameCB& ioCB,
                                int& ioPrimCount,
                                QueryZoneBySlotFn&& queryZoneBySlot,
                                QueryPostZoneByKeyFn&& queryPostZoneByKey) {
        std::lock_guard<std::mutex> lk(fluidMtx_);
        if (simEpochQpc_ <= 0.0 && frameQpcSec > 0.0) {
            simEpochQpc_ = frameQpcSec;
        }

        // Per-frame stack cache for post-scene fallback (only used if RenderDrawList hook is unavailable).
        struct PostPedFrameCache {
            uint64_t           key        = 0;
            bool               safeOk     = false;
            bool               hipChecked = false;
            skel::LiveHipFrame hip{};
            bool               zChecked[static_cast<size_t>(phys::CumZone::COUNT)]{};
            bool               zValid[static_cast<size_t>(phys::CumZone::COUNT)]{};
            ZonePoseInfo       zones[static_cast<size_t>(phys::CumZone::COUNT)]{};
        };
        PostPedFrameCache postCache[8]{};
        int postCacheCount = 0;

        auto queryZoneRenderLocked = [&](Ped ped, int zIdx, ZonePoseInfo& out) -> bool {
            if (zIdx < 0 || zIdx >= static_cast<int>(phys::CumZone::COUNT)) return false;
            const uint64_t pk = pedKey(ped);
            int slotIdx = -1;
            auto it = records_.find(pk);
            if (it != records_.end()) {
                slotIdx = it->second.actorSlotIdx;
            }
            if (slotIdx < 0) {
                for (const auto& fa : activeActorsFast_) {
                    if (fa.key == pk) { slotIdx = fa.slotIdx; break; }
                }
            }
            if (slotIdx >= 0 && queryZoneBySlot(slotIdx, zIdx, out)) {
                return true;
            }
            // Post-scene PRIMARY (0-frame lag, 0 syscalls, 0 cross-thread crSkeleton calls):
            // Read the exact Frame-K RenderDrawList snapshot captured atomically with grcViewport & gSceneDepth!
            if (queryPostZoneByKey(pk, zIdx, out)) {
                return true;
            }
            // Post-scene FALLBACK (only when RenderDrawList snapshot has no entry for this ped/zone):
            // Validate crSkeleton ONCE per ped per frame using fast SEH-only check (ZERO VirtualQuery!).
            if (it != records_.end() && !it->second.inSceneCached && it->second.postRig.valid) {
                const auto& rig = it->second.postRig;
                const bool fresh = (frameQpcSec <= 0.0 || rig.lastValidatedQpc <= 0.0 ||
                                    (frameQpcSec - rig.lastValidatedQpc) <= 0.75);
                if (fresh) {
                    PostPedFrameCache* pc = nullptr;
                    for (int ci = 0; ci < postCacheCount; ++ci) {
                        if (postCache[ci].key == pk) { pc = &postCache[ci]; break; }
                    }
                    if (!pc && postCacheCount < 8) {
                        pc = &postCache[postCacheCount++];
                        pc->key    = pk;
                        pc->safeOk = isPostSkelObjSafeFast(rig);
                    }
                    if (pc && pc->safeOk) {
                        if (pc->zChecked[zIdx]) {
                            if (pc->zValid[zIdx]) {
                                out = pc->zones[zIdx];
                                return true;
                            }
                        } else {
                            pc->zChecked[zIdx] = true;
                            const bool needHip = (zIdx == 4 || zIdx == 10 || zIdx == 11 ||
                                                  zIdx == 12 || zIdx == 13 || zIdx == 14 || zIdx == 15);
                            if (needHip && !pc->hipChecked) {
                                pc->hipChecked = true;
                                pc->hip = computePostSceneHipFrame(rig, /*skipSafeCheck=*/true);
                            }
                            if (evaluatePostSceneZonePose(rig, zIdx, pc->hipChecked ? &pc->hip : nullptr,
                                                          pc->zones[zIdx], /*skipSafeCheck=*/true)) {
                                pc->zValid[zIdx] = true;
                                out = pc->zones[zIdx];
                                return true;
                            }
                        }
                    }
                }
            }
            if (it != records_.end() && it->second.hasCachedFallbackZone[zIdx]) {
                out = it->second.cachedFallbackZones[zIdx];
                return true;
            }
            return false;
        };

        const float simDt = simClock_.consumeRenderDt(frameQpcSec, frozen);
        if (simDt > 0.0f) {
            const bool hadDrops = !droplets_.empty();
            bool hadHang = false;
            for (const auto& kv : records_) {
                if (kv.second.creampie.hangVisible || kv.second.analCreampie.hangVisible) {
                    hadHang = true;
                    break;
                }
            }
            stepFastFluidPhysicsLocked(simDt, queryZoneRenderLocked);
            renderFluidSteps_.fetch_add(1u, std::memory_order_relaxed);
            if (hadDrops || !droplets_.empty()) {
                renderDropSteps_.fetch_add(1u, std::memory_order_relaxed);
            }
            bool hasHangNow = hadHang;
            if (!hasHangNow) {
                for (const auto& kv : records_) {
                    if (kv.second.creampie.hangVisible || kv.second.analCreampie.hangVisible) {
                        hasHangNow = true;
                        break;
                    }
                }
            }
            if (hasHangNow) {
                renderHangSteps_.fetch_add(1u, std::memory_order_relaxed);
            }
        }

        const float relTimeSec = (frameQpcSec > simEpochQpc_)
                                     ? static_cast<float>(frameQpcSec - simEpochQpc_)
                                     : 0.0f;
        packD3D12PrimitivesLocked(cam, relTimeSec, queryZoneRenderLocked, ioCB, ioPrimCount, nullptr);
    }
#endif

private:
    struct FastActorRef {
        Ped      ped{};
        uint64_t key     = 0;
        int      slotIdx = -1;
    };
    struct RenderLightingState {
        float lightDirInt[4]   = {0.3f, -0.5f, 0.8f, 1.2f};
        float skyColor[4]      = {0.68f, 0.82f, 1.00f, 0.42f};
        float groundColor[4]   = {0.34f, 0.28f, 0.23f, 0.0f};
        float sceneLightPos[4] = {};
        bool  valid            = false;
    };

    static void normQuat4(float q[4]) {
        const float n2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
        if (n2 > 1e-12f && std::isfinite(n2)) {
            const float inv = 1.0f / std::sqrt(n2);
            q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
        } else {
            q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
        }
    }

    static bool isPostSkelObjSafeFast(const PostSceneZoneRig& rig) {
        if (!rig.valid || rig.skelObj < 0x10000 || !skel::isReady()) return false;
        uintptr_t buf = 0;
        uint32_t totalBones = 0;
        int posedSlots = 0;
        if (!skel::rd(rig.skelObj + 0x00, buf) || buf < 0x10000) return false;
        if (!skel::rd(rig.skelObj + 0x1D4, totalBones) || totalBones != rig.totalBones) return false;
        if (!skel::rd(rig.skelObj + 0x1D8, posedSlots) || posedSlots != rig.posedSlots) return false;
        return true;
    }

    uint32_t computeActiveZoneMaskLocked(const PedPhysRecord& rec) const {
        uint32_t mask = 0u;
        for (const auto& s : rec.splats) {
            const int zi = static_cast<int>(s.zone);
            if (zi >= 0 && zi < static_cast<int>(phys::CumZone::COUNT)) {
                mask |= (1u << zi);
            }
        }
        if (rec.creampie.active || rec.creampie.hangVisible) {
            mask |= (1u << static_cast<int>(phys::CumZone::Vulva));
            mask |= (1u << static_cast<int>(phys::CumZone::Thighs));
            mask |= (1u << static_cast<int>(phys::CumZone::RightThigh));
        }
        if (rec.analCreampie.active || rec.analCreampie.hangVisible) {
            mask |= (1u << static_cast<int>(phys::CumZone::Perineum));
            mask |= (1u << static_cast<int>(phys::CumZone::Buttocks));
        }
        const float swMin = rec.inSceneCached ? 0.05f : 0.14f;
        if (cfgEnableSweat_ && rec.sb.sweat01 > swMin) {
            for (int sz = 0; sz < kSweatZoneCount; ++sz) {
                const auto& sw = kSweatZoneTable_[sz];
                if (sw.reqUpper && !rec.upperUndressed) continue;
                if (sw.reqOuter && !rec.outerStripped && !rec.upperUndressed) continue;
                if (sw.reqLower && !rec.lowerUndressed) continue;
                if (rec.sb.sweat01 * sw.regionWeight <= swMin) continue;
                mask |= (1u << static_cast<int>(sw.zone));
            }
        }
        return mask;
    }

    void publishPostSceneRigTableLocked() {
        PostRigEntry tmp[kMaxPostRigEntries]{};
        int cnt = 0;
        for (const auto& kv : records_) {
            if (cnt >= kMaxPostRigEntries) break;
            const auto& rec = kv.second;
            if (rec.inSceneCached || !rec.pedExistsCached || !rec.postRig.valid) continue;
            const uint32_t mask = computeActiveZoneMaskLocked(rec);
            if (mask == 0u) continue;
            tmp[cnt].pedKey         = kv.first;
            tmp[cnt].activeZoneMask = mask;
            tmp[cnt].rig            = rec.postRig;
            ++cnt;
        }
        const uint32_t s = postRigSeq_.load(std::memory_order_relaxed);
        postRigSeq_.store((s + 1u) | 1u, std::memory_order_release);
        postRigCount_ = cnt;
        for (int i = 0; i < cnt; ++i) postRigEntries_[i] = tmp[i];
        postRigSeq_.store((s + 2u) & ~1u, std::memory_order_release);
        postRigCountFast_.store(cnt, std::memory_order_release);
    }

    static bool bindPostSceneZoneRig(const skel::SkelView& sv, PostSceneZoneRig& out, double nowQpcSec) {
        out.reset();
        if (!skel::isReady() || sv.obj < 0x10000) return false;

        std::vector<skel::BoneInfo> allBones;
        if (!skel::readFullBindPose(sv, allBones) || allBones.empty()) return false;
        const skel::CalibratedBasis basis = skel::calibrateCharacterBasis(sv, allBones);

        auto findBone = [&](const char* primary, const char* fallback = nullptr) -> int {
            if (primary) {
                const int ix = skel::boneIndexByName(sv.obj, primary);
                if (ix >= 0 && ix < static_cast<int>(allBones.size())) return ix;
            }
            if (fallback) {
                const int ix = skel::boneIndexByName(sv.obj, fallback);
                if (ix >= 0 && ix < static_cast<int>(allBones.size())) return ix;
            }
            return -1;
        };

        auto bindZoneRot = [&](int bIdx, int16_t& outIdx, float outQ[4]) {
            if (bIdx < 0 || bIdx >= static_cast<int>(allBones.size())) return;
            outIdx = static_cast<int16_t>(bIdx);
            float qBindInv[4];
            skel::math::qconj(allBones[bIdx].bindObjRot, qBindInv);
            skel::math::qmul(qBindInv, basis.qBasis, outQ);
            normQuat4(outQ);
        };

        out.skelObj          = sv.obj;
        out.totalBones       = sv.totalBones;
        out.posedSlots       = sv.n;
        out.lastValidatedQpc = nowQpcSec;

        const int iPelv = findBone("skel_pelvis");
        if (iPelv >= 0) {
            bindZoneRot(iPelv, out.pelvisBoneIdx, out.aimPelvBindToChar);
            out.aimHipBoneIdx[0]    = static_cast<int16_t>(findBone("skel_l_thigh"));
            out.aimHipBoneIdx[1]    = static_cast<int16_t>(findBone("skel_r_thigh"));
            out.thighKneeBoneIdx[0] = static_cast<int16_t>(findBone("skel_l_calf"));
            out.thighKneeBoneIdx[1] = static_cast<int16_t>(findBone("skel_r_calf"));
            if (out.aimHipBoneIdx[0] >= 0 && out.aimHipBoneIdx[1] >= 0) {
                float qInvL[4], qInvR[4];
                skel::math::qconj(allBones[out.aimHipBoneIdx[0]].bindObjRot, qInvL);
                skel::math::qmul(qInvL, basis.qBasis, out.lThighBindToChar);
                normQuat4(out.lThighBindToChar);
                skel::math::qconj(allBones[out.aimHipBoneIdx[1]].bindObjRot, qInvR);
                skel::math::qmul(qInvR, basis.qBasis, out.rThighBindToChar);
                normQuat4(out.rThighBindToChar);
                out.hasThighBindRot = true;
            }
        }

        const int iHead = findBone("skel_head");
        if (iHead >= 0) {
            bindZoneRot(iHead, out.headBoneIdx, out.headBindToChar);
        }

        int iChest = findBone("skel_spine4", "skel_spine5");
        if (iChest < 0) iChest = findBone("skel_spine3", "skel_spine2");
        if (iChest < 0) iChest = out.pelvisBoneIdx;
        bindZoneRot(iChest, out.chestBoneIdx, out.chestBindToChar);

        int iBelly = findBone("skel_spine1", "skel_spine2");
        if (iBelly < 0) iBelly = findBone("skel_spine0", "skel_spine3");
        if (iBelly < 0) iBelly = out.pelvisBoneIdx;
        bindZoneRot(iBelly, out.bellyBoneIdx, out.bellyBindToChar);

        const int iBellyMidSoft = findBone("bm_stomach");
        const int iBellyLowSoft = findBone("bm_stomach_low");
        out.bellyMidSoftBoneIdx = static_cast<int16_t>(iBellyMidSoft);
        out.bellyLowSoftBoneIdx = static_cast<int16_t>(iBellyLowSoft);
        auto captureCharBindOff = [&](int softIdx, int refIdx, float outOff[3]) {
            if (softIdx < 0 || refIdx < 0 ||
                softIdx >= static_cast<int>(allBones.size()) ||
                refIdx  >= static_cast<int>(allBones.size())) return;
            const float dObj[3] = {
                allBones[softIdx].bindObjPos[0] - allBones[refIdx].bindObjPos[0],
                allBones[softIdx].bindObjPos[1] - allBones[refIdx].bindObjPos[1],
                allBones[softIdx].bindObjPos[2] - allBones[refIdx].bindObjPos[2]
            };
            skel::math::qrot(basis.qBasisInv, dObj, outOff);
        };
        captureCharBindOff(iBellyMidSoft, iBelly, out.bellyMidBindCharOff);
        captureCharBindOff(iBellyLowSoft, out.pelvisBoneIdx, out.pelvisLowBindCharOff);

        int iBack = findBone("skel_spine4", "skel_spine3");
        if (iBack < 0) iBack = findBone("skel_spine5", "skel_spine2");
        if (iBack < 0) iBack = out.pelvisBoneIdx;
        bindZoneRot(iBack, out.backBoneIdx, out.backBindToChar);

        int iNeckZ = findBone("skel_neck1", "skel_neck0");
        if (iNeckZ < 0) iNeckZ = findBone("skel_neck2", "skel_head");
        bindZoneRot(iNeckZ, out.neckZoneBoneIdx, out.neckBindToChar);

        bindZoneRot(findBone("skel_l_clavicle"), out.lClavicleBoneIdx, out.lClavBindToChar);
        bindZoneRot(findBone("skel_r_clavicle"), out.rClavicleBoneIdx, out.rClavBindToChar);
        out.lUpperArmBoneIdx = static_cast<int16_t>(findBone("skel_l_upperarm"));
        out.rUpperArmBoneIdx = static_cast<int16_t>(findBone("skel_r_upperarm"));

        out.lipUpperBoneIdx  = static_cast<int16_t>(findBone("fb_c_lipupper", "fb_retargeting_c_lipupper"));
        out.lipLowerBoneIdx  = static_cast<int16_t>(findBone("fb_c_liplower", "fb_retargeting_c_liplower"));

        const char* const kLimbProxNames[4] = {"skel_l_calf", "skel_r_calf", "skel_l_forearm", "skel_r_forearm"};
        const char* const kLimbDistNames[4] = {"skel_l_foot", "skel_r_foot", "skel_l_hand",    "skel_r_hand"};
        for (int li = 0; li < 4; ++li) {
            const int iP = findBone(kLimbProxNames[li]);
            const int iD = findBone(kLimbDistNames[li]);
            out.limbProxBoneIdx[li] = static_cast<int16_t>(iP);
            out.limbDistBoneIdx[li] = static_cast<int16_t>(iD);
            if (iP >= 0 && iD >= 0) {
                float uObj[3] = {
                    allBones[iP].bindObjPos[0] - allBones[iD].bindObjPos[0],
                    allBones[iP].bindObjPos[1] - allBones[iD].bindObjPos[1],
                    allBones[iP].bindObjPos[2] - allBones[iD].bindObjPos[2],
                };
                if (skel::math::vnorm(uObj)) {
                    const float axF[3] = {0.0f, 1.0f, 0.0f};
                    const float axU[3] = {0.0f, 0.0f, 1.0f};
                    float fObj[3] = {};
                    skel::math::qrot(basis.qBasis, axF, fObj);
                    if (std::fabs(skel::math::vdot(fObj, uObj)) > 0.85f) {
                        skel::math::qrot(basis.qBasis, axU, fObj);
                    }
                    const float dp = skel::math::vdot(fObj, uObj);
                    for (int k = 0; k < 3; ++k) fObj[k] -= uObj[k] * dp;
                    if (skel::math::vnorm(fObj)) {
                        float qPInv[4], fLoc[3] = {};
                        skel::math::qconj(allBones[iP].bindObjRot, qPInv);
                        skel::math::qrot(qPInv, fObj, fLoc);
                        if (skel::math::vnorm(fLoc)) {
                            std::memcpy(out.limbLocalRefFwd[li], fLoc, 12);
                        }
                    }
                }
            }
        }

        out.valid = (out.pelvisBoneIdx >= 0 || out.headBoneIdx >= 0);
        return out.valid;
    }

    static skel::LiveHipFrame computePostSceneHipFrame(const PostSceneZoneRig& rig, bool skipSafeCheck = false) {
        skel::LiveHipFrame h{};
        if ((!skipSafeCheck && !isPostSkelObjSafeFast(rig)) || rig.pelvisBoneIdx < 0) return h;
        float qp[4] = {}, qChar[4] = {};
        if (!skel::guardedWorldRot(rig.skelObj, rig.pelvisBoneIdx, qp)) return h;
        skel::math::qmul(qp, rig.aimPelvBindToChar, qChar);
        normQuat4(qChar);
        const float axR[3] = {1.0f, 0.0f, 0.0f};
        const float axF[3] = {0.0f, 1.0f, 0.0f};
        const float axU[3] = {0.0f, 0.0f, 1.0f};
        skel::math::qrot(qChar, axR, h.R);
        skel::math::qrot(qChar, axF, h.F);
        skel::math::qrot(qChar, axU, h.U);
        if (!skel::math::vnorm(h.R) || !skel::math::vnorm(h.F) || !skel::math::vnorm(h.U)) return h;
        if (rig.aimHipBoneIdx[0] >= 0 && rig.aimHipBoneIdx[1] >= 0 &&
            skel::guardedWorldPos(rig.skelObj, rig.aimHipBoneIdx[0], h.lThigh) &&
            skel::guardedWorldPos(rig.skelObj, rig.aimHipBoneIdx[1], h.rThigh)) {
            float d[3];
            for (int k = 0; k < 3; ++k) {
                h.mid[k] = 0.5f * (h.lThigh[k] + h.rThigh[k]);
                d[k]     = h.rThigh[k] - h.lThigh[k];
            }
            h.sc      = std::clamp(skel::math::vlen(d) / skel::kRefHipSpan, 0.70f, 1.40f);
            h.hasHip  = std::isfinite(h.mid[0] + h.mid[1] + h.mid[2]);
            h.hasPair = h.hasHip && skel::math::vlen(d) > 0.04f;
        } else if (skel::guardedWorldPos(rig.skelObj, rig.pelvisBoneIdx, h.mid)) {
            h.sc     = 1.0f;
            h.hasHip = std::isfinite(h.mid[0] + h.mid[1] + h.mid[2]);
        }
        return h;
    }

    static bool evaluatePostSceneZonePose(const PostSceneZoneRig& rig, int z,
                                          const skel::LiveHipFrame* optHip,
                                          ZonePoseInfo& out,
                                          bool skipSafeCheck = false) {
        out = ZonePoseInfo{};
        if (z < 0 || z >= static_cast<int>(phys::CumZone::COUNT)) return false;
        if (!skipSafeCheck && !isPostSkelObjSafeFast(rig)) return false;
        const uintptr_t skelObj = rig.skelObj;

        skel::LiveHipFrame localHip{};
        const skel::LiveHipFrame* hipPtr = optHip;
        if (!hipPtr && (z == 4 || z == 10 || z == 11 || z == 12 || z == 13 || z == 14 || z == 15)) {
            localHip = computePostSceneHipFrame(rig, /*skipSafeCheck=*/true);
            hipPtr   = &localHip;
        }

        float outPos[3] = {}, outFwd[3] = {}, outRight[3] = {}, outUp[3] = {};
        bool ok = false;

        if (z == 4 || z == 10) {
            const auto& hip = *hipPtr;
            const int side     = (z == 4) ? 0 : 1;
            const int hipIdx   = rig.aimHipBoneIdx[side];
            const int otherIdx = rig.aimHipBoneIdx[1 - side];
            const int kneeIdx  = rig.thighKneeBoneIdx[side];
            float thisHip[3] = {}, otherHip[3] = {}, thisKnee[3] = {};
            bool gotPair = false;
            if (hip.hasPair) {
                std::memcpy(thisHip,  side == 0 ? hip.lThigh : hip.rThigh, 12);
                std::memcpy(otherHip, side == 0 ? hip.rThigh : hip.lThigh, 12);
                gotPair = true;
            } else if (hipIdx >= 0 && otherIdx >= 0 &&
                       skel::guardedWorldPos(skelObj, hipIdx, thisHip) &&
                       skel::guardedWorldPos(skelObj, otherIdx, otherHip)) {
                gotPair = true;
            }
            if (!gotPair) return false;
            float thighUp[3] = {hip.U[0], hip.U[1], hip.U[2]};
            if (kneeIdx >= 0 && skel::guardedWorldPos(skelObj, kneeIdx, thisKnee)) {
                float tmpUp[3] = {thisHip[0] - thisKnee[0], thisHip[1] - thisKnee[1], thisHip[2] - thisKnee[2]};
                if (skel::math::vnorm(tmpUp)) std::memcpy(thighUp, tmpUp, 12);
            }
            if (!skel::math::vnorm(thighUp)) return false;
            float rawMed[3]   = {otherHip[0] - thisHip[0], otherHip[1] - thisHip[1], otherHip[2] - thisHip[2]};
            float toMedial[3] = {rawMed[0], rawMed[1], rawMed[2]};
            const float proj  = skel::math::vdot(toMedial, thighUp);
            for (int k = 0; k < 3; ++k) toMedial[k] -= thighUp[k] * proj;
            if (!skel::math::vnorm(toMedial) && hip.hasHip) {
                const float sgn = (side == 0) ? 1.0f : -1.0f;
                for (int k = 0; k < 3; ++k) toMedial[k] = hip.R[k] * sgn;
                const float p2 = skel::math::vdot(toMedial, thighUp);
                for (int k = 0; k < 3; ++k) toMedial[k] -= thighUp[k] * p2;
                if (!skel::math::vnorm(toMedial)) return false;
            }
            if (skel::math::vdot(toMedial, rawMed) < 0.0f) {
                for (int k = 0; k < 3; ++k) toMedial[k] = -toMedial[k];
            }
            float tanT[3] = {};
            skel::math::vcross(toMedial, thighUp, tanT);
            if (!skel::math::vnorm(tanT)) return false;
            std::memcpy(outPos,   thisHip,  12);
            std::memcpy(outFwd,   toMedial, 12);
            std::memcpy(outRight, tanT,     12);
            std::memcpy(outUp,    thighUp,  12);
            ok = true;
        } else if (z == 11 || z == 12 || z == 13) {
            const auto& hip = *hipPtr;
            if (!hip.hasHip) return false;
            if (z == 13) {
                for (int k = 0; k < 3; ++k) {
                    outPos[k]   = hip.mid[k];
                    outFwd[k]   = -hip.F[k];
                    outRight[k] = -hip.R[k];
                    outUp[k]    =  hip.U[k];
                }
                ok = true;
            } else if (z == 11) {
                for (int k = 0; k < 3; ++k) {
                    outPos[k]   = hip.mid[k] + hip.F[k] * (skel::kVaginalSite.point[1] * hip.sc)
                                             + hip.U[k] * (skel::kVaginalSite.point[2] * hip.sc);
                    outRight[k] = hip.R[k];
                    outFwd[k]   = -hip.F[k] * 0.100f - hip.U[k] * 0.99499f;
                    outUp[k]    =  hip.F[k] * 0.99499f - hip.U[k] * 0.100f;
                }
                ok = skel::math::vnorm(outRight) && skel::math::vnorm(outFwd) && skel::math::vnorm(outUp);
            } else {
                for (int k = 0; k < 3; ++k) {
                    outPos[k]   = hip.mid[k] + hip.F[k] * (-0.058f * hip.sc)
                                             + hip.U[k] * (-0.046f * hip.sc);
                    outRight[k] = hip.R[k];
                    outFwd[k]   = -hip.F[k] * 0.720f - hip.U[k] * 0.69397f;
                    outUp[k]    =  hip.F[k] * 0.69397f - hip.U[k] * 0.720f;
                }
                ok = skel::math::vnorm(outRight) && skel::math::vnorm(outFwd) && skel::math::vnorm(outUp);
            }
        } else if (z == 14 || z == 15) {
            const auto& hip = *hipPtr;
            const int side     = (z == 14) ? 0 : 1;
            const int hipIdx   = rig.aimHipBoneIdx[side];
            const int otherIdx = rig.aimHipBoneIdx[1 - side];
            const int kneeIdx  = rig.thighKneeBoneIdx[side];
            float thisHip[3] = {}, thisKnee[3] = {};
            if (hip.hasPair) {
                std::memcpy(thisHip, side == 0 ? hip.lThigh : hip.rThigh, 12);
            } else if (hipIdx < 0 || !skel::guardedWorldPos(skelObj, hipIdx, thisHip)) {
                return false;
            }
            if (kneeIdx < 0 || !skel::guardedWorldPos(skelObj, kneeIdx, thisKnee)) return false;

            float limbUp[3] = {thisHip[0] - thisKnee[0], thisHip[1] - thisKnee[1], thisHip[2] - thisKnee[2]};
            if (!skel::math::vnorm(limbUp)) return false;

            float antFwd[3] = {};
            bool gotFwd = false;
            if (rig.hasThighBindRot && hipIdx >= 0) {
                float qThigh[4] = {}, qChar[4] = {};
                if (skel::guardedWorldRot(skelObj, hipIdx, qThigh)) {
                    skel::math::qmul(qThigh, (side == 0) ? rig.lThighBindToChar : rig.rThighBindToChar, qChar);
                    normQuat4(qChar);
                    const float axF[3] = {0.0f, 1.0f, 0.0f};
                    skel::math::qrot(qChar, axF, antFwd);
                    const float dp = skel::math::vdot(antFwd, limbUp);
                    for (int k = 0; k < 3; ++k) antFwd[k] -= limbUp[k] * dp;
                    gotFwd = skel::math::vnorm(antFwd);
                }
            }
            if (!gotFwd) {
                float otherHip[3] = {};
                const bool gotOther = hip.hasPair
                                          ? (std::memcpy(otherHip, side == 0 ? hip.rThigh : hip.lThigh, 12), true)
                                          : (otherIdx >= 0 && skel::guardedWorldPos(skelObj, otherIdx, otherHip));
                if (gotOther) {
                    float rawMed[3]   = {otherHip[0] - thisHip[0], otherHip[1] - thisHip[1], otherHip[2] - thisHip[2]};
                    float toMedial[3] = {rawMed[0], rawMed[1], rawMed[2]};
                    const float proj  = skel::math::vdot(toMedial, limbUp);
                    for (int k = 0; k < 3; ++k) toMedial[k] -= limbUp[k] * proj;
                    if (skel::math::vnorm(toMedial)) {
                        if (skel::math::vdot(toMedial, rawMed) < 0.0f) {
                            for (int k = 0; k < 3; ++k) toMedial[k] = -toMedial[k];
                        }
                        if (side == 0) skel::math::vcross(limbUp, toMedial, antFwd);
                        else           skel::math::vcross(toMedial, limbUp, antFwd);
                        gotFwd = skel::math::vnorm(antFwd);
                    }
                }
            }
            if (!gotFwd) return false;
            float tanR[3] = {};
            skel::math::vcross(antFwd, limbUp, tanR);
            if (!skel::math::vnorm(tanR)) return false;
            for (int k = 0; k < 3; ++k) outPos[k] = 0.5f * (thisHip[k] + thisKnee[k]);
            std::memcpy(outFwd,   antFwd, 12);
            std::memcpy(outRight, tanR,   12);
            std::memcpy(outUp,    limbUp, 12);
            ok = true;
        } else if (z >= 16 && z <= 19) {
            const int li       = z - 16;
            const int proxBone = rig.limbProxBoneIdx[li];
            const int distBone = rig.limbDistBoneIdx[li];
            float pProx[3] = {}, pDist[3] = {}, qProx[4] = {};
            if (proxBone < 0 || distBone < 0 ||
                !skel::guardedWorldPos(skelObj, proxBone, pProx) ||
                !skel::guardedWorldPos(skelObj, distBone, pDist) ||
                !skel::guardedWorldRot(skelObj, proxBone, qProx)) {
                return false;
            }
            float limbUp[3] = {pProx[0] - pDist[0], pProx[1] - pDist[1], pProx[2] - pDist[2]};
            if (!skel::math::vnorm(limbUp)) return false;
            float refV[3] = {};
            skel::math::qrot(qProx, rig.limbLocalRefFwd[li], refV);
            const float dp = skel::math::vdot(refV, limbUp);
            for (int k = 0; k < 3; ++k) refV[k] -= limbUp[k] * dp;
            if (!skel::math::vnorm(refV)) return false;
            float tanR[3] = {};
            skel::math::vcross(refV, limbUp, tanR);
            if (!skel::math::vnorm(tanR)) return false;
            for (int k = 0; k < 3; ++k) outPos[k] = 0.5f * (pProx[k] + pDist[k]);
            std::memcpy(outFwd,   refV,   12);
            std::memcpy(outRight, tanR,   12);
            std::memcpy(outUp,    limbUp, 12);
            ok = true;
        } else {
            int posBone = -1;
            int rotBone = -1;
            const float* bindToChar = nullptr;
            switch (z) {
                case 0:
                case 9:
                    posBone = rotBone = rig.headBoneIdx;
                    bindToChar = rig.headBindToChar;
                    break;
                case 1:
                    posBone = rotBone = rig.chestBoneIdx;
                    bindToChar = rig.chestBindToChar;
                    break;
                case 2:
                    posBone = rotBone = rig.bellyBoneIdx;
                    bindToChar = rig.bellyBindToChar;
                    break;
                case 3:
                    posBone = rotBone = rig.backBoneIdx;
                    bindToChar = rig.backBindToChar;
                    break;
                case 5:
                    posBone = rotBone = rig.pelvisBoneIdx;
                    bindToChar = rig.aimPelvBindToChar;
                    break;
                case 6:
                    posBone = rotBone = rig.neckZoneBoneIdx;
                    bindToChar = rig.neckBindToChar;
                    break;
                case 7:
                    posBone    = (rig.lUpperArmBoneIdx >= 0) ? static_cast<int>(rig.lUpperArmBoneIdx)
                                                             : static_cast<int>(rig.lClavicleBoneIdx);
                    rotBone    = (rig.lClavicleBoneIdx >= 0) ? static_cast<int>(rig.lClavicleBoneIdx)
                                                             : static_cast<int>(rig.chestBoneIdx);
                    bindToChar = (rig.lClavicleBoneIdx >= 0) ? rig.lClavBindToChar : rig.chestBindToChar;
                    break;
                case 8:
                    posBone    = (rig.rUpperArmBoneIdx >= 0) ? static_cast<int>(rig.rUpperArmBoneIdx)
                                                             : static_cast<int>(rig.rClavicleBoneIdx);
                    rotBone    = (rig.rClavicleBoneIdx >= 0) ? static_cast<int>(rig.rClavicleBoneIdx)
                                                             : static_cast<int>(rig.chestBoneIdx);
                    bindToChar = (rig.rClavicleBoneIdx >= 0) ? rig.rClavBindToChar : rig.chestBindToChar;
                    break;
                default:
                    return false;
            }
            if (posBone < 0 || rotBone < 0 || !bindToChar) return false;
            if (!skel::guardedWorldPos(skelObj, posBone, outPos)) return false;
            if (z == 7 || z == 8) {
                const int clavBone = (z == 7) ? rig.lClavicleBoneIdx : rig.rClavicleBoneIdx;
                if (clavBone >= 0 && clavBone != posBone) {
                    float cPos[3] = {};
                    if (skel::guardedWorldPos(skelObj, clavBone, cPos) &&
                        std::isfinite(cPos[0] + cPos[1] + cPos[2])) {
                        outPos[0] = outPos[0] * 0.65f + cPos[0] * 0.35f;
                        outPos[1] = outPos[1] * 0.65f + cPos[1] * 0.35f;
                        outPos[2] = outPos[2] * 0.65f + cPos[2] * 0.35f;
                    }
                }
            }
            float qBone[4] = {}, qChar[4] = {};
            if (!skel::guardedWorldRot(skelObj, rotBone, qBone)) return false;
            skel::math::qmul(qBone, bindToChar, qChar);
            normQuat4(qChar);
            const float axR[3] = {1.0f, 0.0f, 0.0f};
            const float axF[3] = {0.0f, 1.0f, 0.0f};
            const float axU[3] = {0.0f, 0.0f, 1.0f};
            skel::math::qrot(qChar, axR, outRight);
            skel::math::qrot(qChar, axF, outFwd);
            skel::math::qrot(qChar, axU, outUp);

            if (z == 2 || z == 5) {
                const int16_t softIdx = (z == 2) ? rig.bellyMidSoftBoneIdx : rig.bellyLowSoftBoneIdx;
                const float*  bindOff = (z == 2) ? rig.bellyMidBindCharOff : rig.pelvisLowBindCharOff;
                if (softIdx >= 0) {
                    float liveP[3] = {};
                    if (skel::guardedWorldPos(skelObj, softIdx, liveP) &&
                        std::isfinite(liveP[0] + liveP[1] + liveP[2])) {
                        float rigidOffW[3] = {};
                        skel::math::qrot(qChar, bindOff, rigidOffW);
                        float dSoft[3] = {
                            liveP[0] - (outPos[0] + rigidOffW[0]),
                            liveP[1] - (outPos[1] + rigidOffW[1]),
                            liveP[2] - (outPos[2] + rigidOffW[2])
                        };
                        if (std::isfinite(dSoft[0] + dSoft[1] + dSoft[2])) {
                            const float dLen = skel::math::vlen(dSoft);
                            constexpr float kMaxSoftD = 0.030f;
                            if (dLen > kMaxSoftD && dLen > 1e-6f) {
                                const float sc = kMaxSoftD / dLen;
                                dSoft[0] *= sc; dSoft[1] *= sc; dSoft[2] *= sc;
                            }
                            outPos[0] += dSoft[0];
                            outPos[1] += dSoft[1];
                            outPos[2] += dSoft[2];
                        }
                    }
                }
            }
            ok = skel::math::vnorm(outRight) && skel::math::vnorm(outFwd) && skel::math::vnorm(outUp);
        }

        if (!ok || !std::isfinite(outPos[0] + outPos[1] + outPos[2])) return false;

        out.pos   = {outPos[0], outPos[1], outPos[2]};
        out.fwd   = {outFwd[0], outFwd[1], outFwd[2]};
        out.right = {outRight[0], outRight[1], outRight[2]};
        out.up    = {outUp[0], outUp[1], outUp[2]};

        // Exact Face zone lip-surface forward plane + live lip aperture (matches getActorZoneWorldTransform)
        if (z == 0 && rig.lipUpperBoneIdx >= 0 && rig.lipLowerBoneIdx >= 0) {
            float pUp[3] = {}, pLo[3] = {};
            if (skel::guardedWorldPos(skelObj, rig.lipUpperBoneIdx, pUp) &&
                skel::guardedWorldPos(skelObj, rig.lipLowerBoneIdx, pLo)) {
                constexpr float kFaceHalfSize = 0.088f;
                const Vector3 mWp{0.5f * (pUp[0] + pLo[0]), 0.5f * (pUp[1] + pLo[1]), 0.5f * (pUp[2] + pLo[2])};
                const float lmx = mWp.x - out.pos.x;
                const float lmy = mWp.y - out.pos.y;
                const float lmz = mWp.z - out.pos.z;
                const float rawFwd = lmx * out.fwd.x + lmy * out.fwd.y + lmz * out.fwd.z;
                if (rawFwd > 0.045f && rawFwd < 0.115f) {
                    out.faceFwdDist = rawFwd - 0.004f;
                }
                const float faceCx = out.pos.x + out.fwd.x * out.faceFwdDist + out.up.x * 0.014f;
                const float faceCy = out.pos.y + out.fwd.y * out.faceFwdDist + out.up.y * 0.014f;
                const float faceCz = out.pos.z + out.fwd.z * out.faceFwdDist + out.up.z * 0.014f;
                const float dx = pUp[0] - pLo[0], dy = pUp[1] - pLo[1], dz = pUp[2] - pLo[2];
                const float lipGap = std::sqrt(dx * dx + dy * dy + dz * dz);
                const float open01 = std::clamp((lipGap - 0.018f) / 0.036f, 0.0f, 1.0f);
                const float mx = mWp.x - faceCx, my = mWp.y - faceCy, mz = mWp.z - faceCz;
                out.mouthOpen01 = open01;
                out.mouthLocalU = std::clamp((mx * out.right.x + my * out.right.y + mz * out.right.z) / kFaceHalfSize, -0.45f, 0.45f);
                out.mouthLocalV = std::clamp((mx * out.up.x + my * out.up.y + mz * out.up.z) / kFaceHalfSize, -0.75f, 0.20f);
                if (open01 > 0.10f) {
                    out.mouthHalfW    = std::clamp((0.025f + 0.010f * open01) / kFaceHalfSize, 0.18f, 0.42f);
                    out.mouthHalfH    = std::clamp(std::max(lipGap * 0.56f, 0.010f + 0.026f * open01) / kFaceHalfSize, 0.12f, 0.42f);
                    out.mouthOpenRadM = std::clamp(std::max(lipGap * 0.44f, 0.012f + 0.016f * open01), 0.012f, 0.030f);
                    out.mouthWorldPos = mWp;
                }
            }
        }
        return true;
    }

    bool hasActiveDynamicFluidLocked() const {
        if (!droplets_.empty()) return true;
        for (const auto& kv : records_) {
            if (kv.second.creampie.active || kv.second.analCreampie.active) return true;
        }
        return false;
    }

    bool hasActive3DFluidVisualsLocked() const {
        if (!droplets_.empty() || !groundPuddles_.empty()) return true;
        for (const auto& kv : records_) {
            if (!kv.second.splats.empty() || kv.second.cum.hasAny() ||
                kv.second.creampie.active || kv.second.analCreampie.active ||
                kv.second.creampie.hangVisible || kv.second.analCreampie.hangVisible) {
                return true;
            }
            if (cfgEnableSweat_ && kv.second.sb.sweat01 > 0.05f) {
                return true;
            }
        }
        return false;
    }

    int findFastActorSlotLocked(Ped ped) const {
        const uint64_t pk = pedKey(ped);
        for (const auto& fa : activeActorsFast_) {
            if (fa.key == pk) return fa.slotIdx;
        }
        auto it = records_.find(pk);
        return (it != records_.end()) ? it->second.actorSlotIdx : -1;
    }

    bool isPedAliveCachedLocked(Ped ped) const {
        if (!ped.valid()) return false;
        const uint64_t pk = pedKey(ped);
        for (const auto& fa : activeActorsFast_) {
            if (fa.key == pk) return true;
        }
        auto it = records_.find(pk);
        return (it != records_.end() && it->second.pedExistsCached);
    }

    void collectDirtyCumLogsLocked(PedPhysRecord& rec, std::vector<std::string>& outLogs) {
        for (size_t i = 0; i < static_cast<size_t>(phys::CumZone::COUNT); ++i) {
            if (!rec.cum.dirtyDecalApply[i]) continue;
            rec.cum.dirtyDecalApply[i] = false;
            char buf[192];
            std::snprintf(buf, sizeof(buf),
                          "[OStimGTA] OCum 3D skin fluid layer committed: ped=%016llX zone=%zu layers=%d intensity=%.2f",
                          static_cast<unsigned long long>(rec.ped.a), i,
                          rec.cum.zones[i].layers, rec.cum.zones[i].intensity);
            outLogs.emplace_back(buf);
        }
    }

    // Pure-C++ full-render-FPS fluid physics step (ZERO GTA natives, ZERO disk I/O).
    template <typename QueryZoneFn>
    void stepFastFluidPhysicsLocked(float dt, QueryZoneFn&& queryZone) {
        if (dt <= 0.0f) return;

        // 1. Sub-stepped 3D ballistic stream & falling drop integration + 13-zone 3D bone & floor collision
        for (size_t i = 0; i < droplets_.size();) {
            auto& d = droplets_[i];
            float dtRem = dt;
            if (d.delaySec > 0.0f) {
                if (d.delaySec >= dtRem) {
                    d.delaySec -= dtRem;
                    if (d.emitterActorIdx >= 0 && d.emitterActorIdx < ppa::kMaxActors) {
                        ppa::PenisTipTelemetry liveTip{};
                        if (ppa::readPenisTip(d.emitterActorIdx, liveTip)) {
                            d.pos[0] = d.prevPos[0] = liveTip.tipPos[0] - liveTip.tipDir[0] * 0.012f;
                            d.pos[1] = d.prevPos[1] = liveTip.tipPos[1] - liveTip.tipDir[1] * 0.012f;
                            d.pos[2] = d.prevPos[2] = liveTip.tipPos[2] - liveTip.tipDir[2] * 0.012f;
                        }
                    }
                    ++i;
                    continue;
                }
                dtRem = dt - d.delaySec;
                d.delaySec = 0.0f;
            }
            d.age += dtRem;
            if (d.age >= d.maxLife) {
                droplets_.erase(droplets_.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }

            const int nSub = std::clamp(static_cast<int>(std::ceil(dtRem / 0.004f)), 1, 24);
            const float subDt = dtRem / static_cast<float>(nSub);
            bool collided = false;

            for (int sub = 0; sub < nSub && !collided; ++sub) {
                d.prevPos[0] = d.pos[0];
                d.prevPos[1] = d.pos[1];
                d.prevPos[2] = d.pos[2];

                const float drag = std::max(0.0f, 1.0f - 0.25f * subDt);
                d.vel[0] *= drag;
                d.vel[1] *= drag;
                d.vel[2] = d.vel[2] * drag - 9.81f * subDt;
                d.pos[0] += d.vel[0] * subDt;
                d.pos[1] += d.vel[1] * subDt;
                d.pos[2] += d.vel[2] * subDt;

                if (d.age >= 0.002f) {
                    static constexpr int kTestOrder[static_cast<size_t>(phys::CumZone::COUNT)] = {
                        0, 9, 6, 1, 2, 5, 3, 13, 7, 8, 14, 15, 4, 10, 16, 17, 18, 19, 11, 12
                    };
                    Ped  candPeds[8]{};
                    bool candIsEmitter[8]{};
                    int  candCount = 0;
                    if (d.hasTarget && isPedAliveCachedLocked(d.targetPed)) {
                        candPeds[candCount]      = d.targetPed;
                        candIsEmitter[candCount] = (findFastActorSlotLocked(d.targetPed) == d.emitterActorIdx && d.emitterActorIdx >= 0);
                        ++candCount;
                    }
                    for (size_t ai = 0; ai < activeActorsFast_.size() && candCount < 8; ++ai) {
                        const Ped ap = activeActorsFast_[ai].ped;
                        if (!ap.valid()) continue;
                        const bool isEm = (d.emitterActorIdx >= 0 && activeActorsFast_[ai].slotIdx == d.emitterActorIdx);
                        bool dup = false;
                        for (int ci = 0; ci < candCount; ++ci) {
                            if (pedKey(candPeds[ci]) == pedKey(ap)) {
                                if (isEm) candIsEmitter[ci] = true;
                                dup = true;
                                break;
                            }
                        }
                        if (!dup) {
                            candPeds[candCount]      = ap;
                            candIsEmitter[candCount] = isEm;
                            ++candCount;
                        }
                    }

                    struct ImpactCandidate {
                        bool         valid = false;
                        float        score = 1e9f;
                        Ped          ped{};
                        int          zIdx  = -1;
                        ZonePoseInfo zp{};
                        float        locX  = 0.0f;
                        float        locY  = 0.0f;
                        float        hitT  = 0.0f;
                        float        hitB  = 0.0f;
                        float        hitN  = 0.0f;
                        float        lT[3] = {1.0f, 0.0f, 0.0f};
                        float        lB[3] = {0.0f, 1.0f, 0.0f};
                        float        lN[3] = {0.0f, 0.0f, 1.0f};
                        float        wT[3] = {1.0f, 0.0f, 0.0f};
                        float        wB[3] = {0.0f, 1.0f, 0.0f};
                    } best{};

                    const float spd = std::sqrt(d.vel[0]*d.vel[0] + d.vel[1]*d.vel[1] + d.vel[2]*d.vel[2]);

                    for (int ci = 0; ci < candCount; ++ci) {
                        const Ped  hitPed         = candPeds[ci];
                        const bool isEmitterPed   = candIsEmitter[ci];
                        const bool isSelfReceiver = (d.hasTarget && pedKey(hitPed) == pedKey(d.targetPed));
                        const float pedBias       = isSelfReceiver ? 0.0f : 0.015f;

                        for (int oi = 0; oi < static_cast<int>(phys::CumZone::COUNT); ++oi) {
                            const int zIdx = kTestOrder[oi];
                            // Skip emitter's own body for the first 12ms and groin/pubis for 45ms so close-up
                            // partner hits register immediately from 2ms while emitter never self-hits at launch!
                            if (!d.fromVulvaDrip && isEmitterPed && d.age < 0.012f) continue;
                            if (!d.fromVulvaDrip && isEmitterPed && d.age < 0.045f &&
                                (zIdx == 5 || zIdx == 11 || zIdx == 12)) continue;
                            if (d.fromVulvaDrip && isSelfReceiver && (zIdx == 11 || zIdx == 12)) continue;
                            // External ballistic droplets use the 360-deg femur-roll-locked cylinders (zones 14/15)
                            // for ALL sides of the thighs so decals rotate 1:1 with femur twist/roll!
                            if (!d.fromVulvaDrip && (zIdx == 4 || zIdx == 10)) continue;
                            ZonePoseInfo zp{};
                            if (!queryZone(hitPed, zIdx, zp)) continue;
                            const auto& zspec = kZoneSpecs_[zIdx];
                            const float nSign = zspec.invertNormal ? -1.0f : 1.0f;
                            const float N[3]  = {zp.fwd.x * nSign,   zp.fwd.y * nSign,   zp.fwd.z * nSign};
                            const float T[3]  = {zp.right.x * nSign, zp.right.y * nSign, zp.right.z * nSign};
                            const float B[3]  = {zp.up.x,            zp.up.y,            zp.up.z};

                            const float fwdDist = (zIdx == 0) ? zp.faceFwdDist : zspec.fwdOff;
                            const float surfCx = zp.pos.x + zp.fwd.x * fwdDist + zp.up.x * zspec.upOff;
                            const float surfCy = zp.pos.y + zp.fwd.y * fwdDist + zp.up.y * zspec.upOff;
                            const float surfCz = zp.pos.z + zp.fwd.z * fwdDist + zp.up.z * zspec.upOff;

                            const float rx = d.pos[0] - surfCx;
                            const float ry = d.pos[1] - surfCy;
                            const float rz = d.pos[2] - surfCz;
                            const float locX = rx * T[0] + ry * T[1] + rz * T[2];
                            const float locY = rx * B[0] + ry * B[1] + rz * B[2];
                            const float locZ = rx * N[0] + ry * N[1] + rz * N[2];

                            if (zspec.isCylinder) {
                                // 360-degree bone-locked limb cylinder (front/outer/top/back of thighs, calves & forearms!)
                                if (std::fabs(locY) > zspec.halfV) continue;
                                const float rad = std::sqrt(locX * locX + locZ * locZ);
                                const float limbR = zspec.Rx;
                                if (rad > limbR + zspec.frontPad) continue;

                                float nx = 0.0f, nz = 1.0f;
                                if (rad > 0.006f) {
                                    nx = locX / rad;
                                    nz = locZ / rad;
                                } else if (spd > 0.05f) {
                                    const float vx = -(d.vel[0]*T[0] + d.vel[1]*T[1] + d.vel[2]*T[2]);
                                    const float vz = -(d.vel[0]*N[0] + d.vel[1]*N[1] + d.vel[2]*N[2]);
                                    const float vn = std::sqrt(vx*vx + vz*vz);
                                    if (vn > 1e-4f) { nx = vx / vn; nz = vz / vn; }
                                }
                                const float wOutN[3] = {T[0]*nx + N[0]*nz, T[1]*nx + N[1]*nz, T[2]*nx + N[2]*nz};
                                const float vDotOut  = d.vel[0]*wOutN[0] + d.vel[1]*wOutN[1] + d.vel[2]*wOutN[2];
                                if (spd > 0.25f && vDotOut > 0.48f * spd && rad < limbR * 0.65f) continue;

                                const float candScore = std::fabs(rad - limbR) + pedBias;
                                if (candScore >= best.score) continue;

                                const float rHit = std::clamp(rad, limbR * 0.55f, limbR + zspec.frontPad * 0.65f);
                                best.valid = true;
                                best.score = candScore;
                                best.ped   = hitPed;
                                best.zIdx  = zIdx;
                                best.zp    = zp;
                                best.locX  = locX;
                                best.locY  = locY;
                                best.hitT  = nx * rHit;
                                best.hitB  = std::clamp(locY, -zspec.halfV * 0.92f, zspec.halfV * 0.92f);
                                best.hitN  = nz * rHit;
                                // lT = lB x lN = (0,1,0) x (nx,0,nz) = (nz,0,-nx) -> det_local=+1 -> det_world=-1!
                                best.lN[0] = nx;   best.lN[1] = 0.0f; best.lN[2] = nz;
                                best.lB[0] = 0.0f; best.lB[1] = 1.0f; best.lB[2] = 0.0f;
                                best.lT[0] = nz;   best.lT[1] = 0.0f; best.lT[2] = -nx;
                                for (int k = 0; k < 3; ++k) {
                                    best.wT[k] = T[k]*best.lT[0] + N[k]*best.lT[2];
                                    best.wB[k] = B[k];
                                }
                                continue;
                            }

                            if (std::fabs(locX) > zspec.halfU || std::fabs(locY) > zspec.halfV) continue;

                            if (zIdx == 9) {
                                if (std::fabs(locX) < 0.056f && locY > -0.075f && locY < 0.062f) continue;
                            }

                            const float jawTaper = (zIdx == 0) ? (1.0f - 0.28f * std::clamp(-locY / 0.090f, 0.0f, 1.0f)) : 1.0f;
                            const float Rx = std::max(0.035f, zspec.Rx * jawTaper);
                            const float Ry = std::max(0.045f, zspec.Ry);
                            const float ax = std::clamp(locX / Rx, -1.18f, 1.18f);
                            const float ay = std::clamp(locY / Ry, -0.95f, 0.95f);
                            const float surfN = -(Rx * (1.0f - std::cos(ax)) + Ry * (1.0f - std::cos(ay)) * 0.45f);

                            const bool isGroinCleft = (zIdx == 11 || zIdx == 12);
                            const float frontTol = (isGroinCleft && !d.fromVulvaDrip) ? 0.016f : zspec.frontPad;
                            const float backTol  = (isGroinCleft && !d.fromVulvaDrip) ? 0.048f : 0.132f;
                            if (locZ > surfN + frontTol || locZ < surfN - backTol) continue;

                            const float vDotN = d.vel[0]*N[0] + d.vel[1]*N[1] + d.vel[2]*N[2];
                            if (isGroinCleft && !d.fromVulvaDrip && spd > 0.20f && vDotN > 0.30f * spd) continue;
                            if ((zIdx == 1 || zIdx == 2 || zIdx == 3 || zIdx == 5 || zIdx == 13) &&
                                spd > 0.25f && vDotN > 0.45f * spd && locZ < surfN - 0.020f) continue;

                            const float cleftPenalty = (isGroinCleft && !d.fromVulvaDrip) ? 0.045f : 0.0f;
                            // On front torso (Chest/Belly/Pelvis), prefer the anatomically closest spine segment
                            // so navel/lower-belly hits never get stolen by a higher bone 10+ cm away!
                            float torsoVertBias = 0.0f;
                            if (zIdx == 1 || zIdx == 2 || zIdx == 5) {
                                const float yn = locY / std::max(zspec.halfV, 0.04f);
                                torsoVertBias = 0.035f * yn * yn;
                            }
                            const float candScore = std::fabs(locZ - surfN) + cleftPenalty + torsoVertBias + pedBias;
                            if (candScore >= best.score) continue;

                            const float sx = std::sin(ax), cxA = std::cos(ax);
                            const float sy = std::sin(ay), cyA = std::cos(ay);
                            float lN[3] = {sx, sy * 0.50f + zspec.upNormalTilt, cxA * cyA};
                            const float lnLen = std::sqrt(lN[0]*lN[0] + lN[1]*lN[1] + lN[2]*lN[2]);
                            if (lnLen > 1e-4f) { lN[0] /= lnLen; lN[1] /= lnLen; lN[2] /= lnLen; }
                            else               { lN[0] = 0.0f; lN[1] = 0.0f; lN[2] = 1.0f; }

                            float lB[3] = {-lN[1]*lN[0], 1.0f - lN[1]*lN[1], -lN[1]*lN[2]};
                            const float lbLen = std::sqrt(lB[0]*lB[0] + lB[1]*lB[1] + lB[2]*lB[2]);
                            if (lbLen > 1e-4f) { lB[0] /= lbLen; lB[1] /= lbLen; lB[2] /= lbLen; }
                            else               { lB[0] = 0.0f; lB[1] = 1.0f; lB[2] = 0.0f; }

                            float lT[3] = {
                                lB[1]*lN[2] - lB[2]*lN[1],
                                lB[2]*lN[0] - lB[0]*lN[2],
                                lB[0]*lN[1] - lB[1]*lN[0]
                            };
                            const float ltLen = std::sqrt(lT[0]*lT[0] + lT[1]*lT[1] + lT[2]*lT[2]);
                            if (ltLen > 1e-4f) { lT[0] /= ltLen; lT[1] /= ltLen; lT[2] /= ltLen; }
                            else               { lT[0] = 1.0f; lT[1] = 0.0f; lT[2] = 0.0f; }

                            // For curved torso/breast/belly/buttock/shoulder zones, anchor at actual impact depth
                            // so protruding breasts/glutes/bellies sit right inside the deferred OBB!
                            const bool useImpactDepth = (zIdx == 1 || zIdx == 2 || zIdx == 3 ||
                                                         zIdx == 5 || zIdx == 7 || zIdx == 8 || zIdx == 13);
                            const float hitN = useImpactDepth
                                                   ? std::clamp(locZ, surfN - 0.032f, surfN + zspec.frontPad * 0.85f)
                                                   : surfN;

                            best.valid = true;
                            best.score = candScore;
                            best.ped   = hitPed;
                            best.zIdx  = zIdx;
                            best.zp    = zp;
                            best.locX  = locX;
                            best.locY  = locY;
                            best.hitT  = std::clamp(locX, -zspec.halfU * 0.92f, zspec.halfU * 0.92f);
                            best.hitB  = std::clamp(locY, -zspec.halfV * 0.92f, zspec.halfV * 0.92f);
                            best.hitN  = hitN;
                            std::memcpy(best.lT, lT, 12);
                            std::memcpy(best.lB, lB, 12);
                            std::memcpy(best.lN, lN, 12);
                            for (int k = 0; k < 3; ++k) {
                                best.wT[k] = T[k]*lT[0] + B[k]*lT[1] + N[k]*lT[2];
                                best.wB[k] = T[k]*lB[0] + B[k]*lB[1] + N[k]*lB[2];
                            }
                        }
                    }

                    if (best.valid) {
                        const phys::CumZone hitZone = static_cast<phys::CumZone>(best.zIdx);
                        if (cfgEnableCumDecals_) {
                            float sDirU = d.vel[0] * best.wT[0] + d.vel[1] * best.wT[1] + d.vel[2] * best.wT[2];
                            float sDirV = d.vel[0] * best.wB[0] + d.vel[1] * best.wB[1] + d.vel[2] * best.wB[2];
                            const float sLen = std::sqrt(sDirU * sDirU + sDirV * sDirV);
                            if (sLen > 1e-3f) { sDirU /= sLen; sDirV /= sLen; }
                            else              { sDirU = 0.0f;  sDirV = -1.0f; }

                            const float dropMass = (d.streamId == 0)
                                                       ? 0.18f
                                                       : std::clamp(0.55f + d.radius * 55.0f, 0.58f, 1.15f);

                            auto ensureHitRec = [&](Ped hp) -> PedPhysRecord& {
                                PedPhysRecord& r = getOrCreate(hp);
                                r.ped             = hp;
                                r.pedExistsCached = true;
                                if (r.actorSlotIdx < 0) {
                                    r.actorSlotIdx = findFastActorSlotLocked(hp);
                                }
                                return r;
                            };

                            bool wentInsideMouth = false;
                            if (hitZone == phys::CumZone::Face && best.zp.mouthOpen01 > 0.10f && best.zp.mouthOpenRadM > 0.008f) {
                                const float mdx = d.pos[0] - best.zp.mouthWorldPos.x;
                                const float mdy = d.pos[1] - best.zp.mouthWorldPos.y;
                                const float mdz = d.pos[2] - best.zp.mouthWorldPos.z;
                                const float mDist = std::sqrt(mdx*mdx + mdy*mdy + mdz*mdz);
                                if (mDist < best.zp.mouthOpenRadM * 1.15f) {
                                    wentInsideMouth = true;
                                    if ((d.segIdx % 3) == 1) {
                                        PedPhysRecord& rec = ensureHitRec(best.ped);
                                        const float lipY = std::clamp(best.zp.mouthLocalV * 0.088f - best.zp.mouthOpenRadM * 1.10f, -0.078f, 0.01f);
                                        const float lipX = std::clamp(best.locX * 0.65f, -0.025f, 0.025f);
                                        const float idT[3] = {1.0f, 0.0f, 0.0f}, idB[3] = {0.0f, 1.0f, 0.0f}, idN[3] = {0.0f, 0.0f, 1.0f};
                                        addRealImpactSplat(rec, phys::CumZone::Face, lipX, lipY, -0.004f,
                                                           idT, idB, idN, 0.0052f, 0.0f, -1.0f,
                                                           1.0f, best.zp.mouthOpen01, 0.68f, d.streamId);
                                        rec.cum.addDeposit(hitZone, 0.14f * cfgCumStrength_, cfgCumDurationSec_);
                                    }
                                }
                            }

                            if (!wentInsideMouth) {
                                PedPhysRecord& rec = ensureHitRec(best.ped);
                                if (d.fromVulvaDrip) {
                                    addCreampieFlowSplat(rec, hitZone, best.hitT, best.hitB, best.hitN,
                                                         sDirU, sDirV,
                                                         std::clamp(d.radius * 1.45f, 0.0052f, 0.0085f),
                                                         std::clamp(0.95f * cfgCumStrength_, 0.65f, 1.65f),
                                                         0.22f);
                                    rec.cum.addDeposit(hitZone, 0.24f * cfgCumStrength_, cfgCumDurationSec_);
                                } else {
                                    const float mouthYM = best.zp.mouthLocalV * 0.088f;
                                    const float jawW = (hitZone == phys::CumZone::Face && best.hitB < mouthYM - 0.004f)
                                                           ? std::clamp((mouthYM - best.hitB) * 35.0f, 0.0f, 1.0f)
                                                           : 0.0f;
                                    addRealImpactSplat(rec, hitZone, best.hitT, best.hitB, best.hitN,
                                                       best.lT, best.lB, best.lN, d.radius,
                                                       sDirU, sDirV, jawW, best.zp.mouthOpen01, dropMass, d.streamId);
                                    rec.cum.addDeposit(hitZone, 0.18f * cfgCumStrength_, cfgCumDurationSec_);
                                }
                            }
                        }
                        collided = true;
                        break;
                    }
                }

                // Real 3D Floor / Ground Impact -> ALL droplets (creampie drips AND external ballistic jets) form 3D HDR puddles!
                if (!collided && cfgEnableCumDecals_ &&
                    d.groundZ > -9000.0f && d.pos[2] <= d.groundZ + 0.014f) {
                    const float hitPos[3] = {d.pos[0], d.pos[1], d.groundZ};
                    addOrMergeGroundPuddle(hitPos, d.groundNorm, d.radius);
                    collided = true;
                    break;
                }
            }
            if (collided) {
                droplets_.erase(droplets_.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            ++i;
        }

        // 2. Age & expire 3D world-space floor puddles (smooth landing spread & 28 rad/s impact ripple at full render FPS!)
        for (size_t i = 0; i < groundPuddles_.size();) {
            groundPuddles_[i].ageSec       += dt;
            groundPuddles_[i].impactAgeSec += dt;
            if (groundPuddles_[i].ageSec >= groundPuddles_[i].maxLifeSec) {
                groundPuddles_.erase(groundPuddles_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        // 3. Per-ped OSweat rollers, viscoelastic hanging creampie filaments, drying & on-body gravity rivulets
        for (auto& kv : records_) {
            PedPhysRecord& rec = kv.second;
            if (!rec.pedExistsCached || !rec.ped.valid()) continue;

            if (cfgEnableSweat_ && rec.sb.sweat01 > 0.48f) {
                stepSweatRollers(rec, dt, queryZone);
            }

            if (rec.creampie.active) {
                stepVaginalCreampie(rec, dt, rec.inSceneCached, queryZone);
            }
            if (rec.analCreampie.active) {
                stepAnalCreampie(rec, dt, rec.inSceneCached, queryZone);
            }
            if (rec.cum.tickDecay(dt)) {
                clearPedCumMemoryLocked(rec);
                rec.pendingNativeCumClear = true;
            }
            if (!rec.splats.empty()) {
                ZonePoseInfo cachedZp[static_cast<size_t>(phys::CumZone::COUNT)]{};
                bool         hasZp[static_cast<size_t>(phys::CumZone::COUNT)]{};
                bool         spawnPerineumHandoff = false;
                float        handoffU = 0.0f;
                for (size_t si = 0; si < rec.splats.size();) {
                    auto& s = rec.splats[si];
                    s.ageSec += dt;
                    if (s.ageSec >= s.maxLifeSec) {
                        rec.splats.erase(rec.splats.begin() + static_cast<ptrdiff_t>(si));
                        continue;
                    }
                    const int zIdx = static_cast<int>(s.zone);
                    if (!hasZp[zIdx]) {
                        hasZp[zIdx] = queryZone(rec.ped, zIdx, cachedZp[zIdx]);
                    }
                    if (hasZp[zIdx] && s.ageSec > 0.10f && (s.flags & ocum_gfx::kFluidFlagHair) == 0u) {
                        const auto& zp    = cachedZp[zIdx];
                        const auto& zspec = kZoneSpecs_[zIdx];
                        const float nSign = zspec.invertNormal ? -1.0f : 1.0f;
                        const float zN[3] = {zp.fwd.x * nSign,   zp.fwd.y * nSign,   zp.fwd.z * nSign};
                        const float zT[3] = {zp.right.x * nSign, zp.right.y * nSign, zp.right.z * nSign};
                        const float zB[3] = {zp.up.x,            zp.up.y,            zp.up.z};
                        const float wT[3] = {
                            zT[0]*s.locT[0] + zB[0]*s.locT[1] + zN[0]*s.locT[2],
                            zT[1]*s.locT[0] + zB[1]*s.locT[1] + zN[1]*s.locT[2],
                            zT[2]*s.locT[0] + zB[2]*s.locT[1] + zN[2]*s.locT[2]
                        };
                        const float wB[3] = {
                            zT[0]*s.locB[0] + zB[0]*s.locB[1] + zN[0]*s.locB[2],
                            zT[1]*s.locB[0] + zB[1]*s.locB[1] + zN[1]*s.locB[2],
                            zT[2]*s.locB[0] + zB[2]*s.locB[1] + zN[2]*s.locB[2]
                        };
                        const float gU = -wT[2];
                        const float gV = -wB[2];
                        const float gSlope = std::sqrt(gU * gU + gV * gV);
                        const bool  isCreampieFlow = (s.flags & ocum_gfx::kFluidFlagCreampieFlow) != 0u;
                        const bool  isCreampiePool = (s.flags & ocum_gfx::kFluidFlagCreampiePool) != 0u;

                        if (isCreampieFlow && s.ageSec < 18.0f) {
                            auto& srcRes = (s.zone == phys::CumZone::Perineum && rec.analCreampie.active)
                                               ? rec.analCreampie
                                               : (rec.creampie.active ? rec.creampie : rec.analCreampie);
                            if (srcRes.active && srcRes.reservoirVol > 0.04f) {
                                const float feed = std::min(srcRes.reservoirVol, 0.24f * dt);
                                s.mass = std::min(2.4f, s.mass + feed * 1.45f);
                                srcRes.reservoirVol = std::max(0.0f, srcRes.reservoirVol - feed * 0.12f);
                            }
                        }

                        if (!isCreampiePool && gSlope > 0.16f && zspec.maxDripM > 0.005f) {
                            const float yieldMass = (isCreampieFlow ? 0.24f : 0.34f) * std::sqrt(cfgCumViscosity_) / std::max(gSlope, 0.25f);
                            float zoneMaxDrip = zspec.maxDripM;
                            if (zIdx == 0) {
                                const float availDown = std::clamp(s.anchorB - (-0.082f), 0.012f, zspec.maxDripM);
                                zoneMaxDrip = std::min(zoneMaxDrip, availDown);
                            } else if (zIdx == 11) {
                                zoneMaxDrip = std::min(zoneMaxDrip, 0.056f);
                            } else if ((zIdx == 4 || zIdx == 10) && std::fabs(wB[2]) < 0.45f) {
                                zoneMaxDrip = std::min(zoneMaxDrip, 0.032f);
                            }
                            if (s.mass > yieldMass && s.dripDistM < zoneMaxDrip) {
                                s.flags |= ocum_gfx::kFluidFlagHasDrip;
                                const float excess = s.mass - yieldMass;
                                float dirU = gU / gSlope;
                                float dirV = gV / gSlope;
                                if (zIdx == 4 || zIdx == 10) {
                                    if (std::fabs(wB[2]) >= 0.45f) {
                                        dirU = std::clamp(dirU * 0.28f, -0.26f, 0.26f);
                                    } else {
                                        dirV = std::clamp(dirV * 0.45f, -0.38f, 0.38f);
                                    }
                                    const float dn = std::sqrt(dirU * dirU + dirV * dirV);
                                    if (dn > 1e-4f) { dirU /= dn; dirV /= dn; }
                                }
                                const float maxSpd = (isCreampieFlow ? 0.042f : 0.055f) / cfgCumViscosity_;
                                const float spdMps = std::min(maxSpd, (isCreampieFlow ? 0.030f : 0.036f) * excess * gSlope / cfgCumViscosity_);
                                const float ds     = spdMps * dt;
                                s.dripEndU  += dirU * ds;
                                s.dripEndV  += dirV * ds;
                                if (zIdx == 4 || zIdx == 10) {
                                    if (std::fabs(wB[2]) >= 0.45f) {
                                        s.dripEndU = std::clamp(s.dripEndU, -0.026f, 0.026f);
                                    } else {
                                        s.dripEndU = std::clamp(s.dripEndU, -0.026f, 0.026f);
                                        s.dripEndV = std::clamp(s.dripEndV, -0.024f, 0.024f);
                                    }
                                }
                                s.dripDistM += ds;
                                const float curveOff = std::sin(s.seed * 3.7f) * std::min(s.dripDistM * 0.16f, 0.008f);
                                s.dripMidU = 0.5f * (s.p0U + s.dripEndU) - dirV * curveOff;
                                s.dripMidV = 0.5f * (s.p0V + s.dripEndV) + dirU * curveOff;
                                const float trailCostPerMeter = isCreampieFlow
                                                                    ? (4.2f + 95.0f * s.coreRadM)
                                                                    : (8.2f + 160.0f * s.coreRadM);
                                s.mass = std::max(0.0f, s.mass - ds * trailCostPerMeter);
                                s.hx = std::max(s.hx, std::fabs(s.dripEndU) + 0.034f);
                                s.hy = std::max(s.hy, std::fabs(s.dripEndV) + 0.038f);
                                const float maxHz = (zIdx == 4 || zIdx == 10) ? 0.046f : zspec.baseHz;
                                s.hz = std::min(maxHz, std::max(s.hz, 0.026f + s.dripDistM * 0.18f));
                            }
                            if (zIdx == 11 && isCreampieFlow && !s.handedOff && (s.anchorB + s.dripEndV) < -0.026f) {
                                s.handedOff = true;
                                spawnPerineumHandoff = true;
                                handoffU = std::clamp(s.anchorT + s.dripEndU, -0.022f, 0.022f);
                            }
                        }
                    }
                    ++si;
                }
                if (spawnPerineumHandoff) {
                    addCreampieFlowSplat(rec, phys::CumZone::Perineum, handoffU, 0.044f, 0.0f,
                                         0.0f, -1.0f, 0.0068f, std::clamp(1.35f * cfgCumStrength_, 0.90f, 2.2f), 0.70f);
                    rec.cum.addDeposit(phys::CumZone::Perineum, 0.45f * cfgCumStrength_, cfgCumDurationSec_);
                }
            }
        }
    }

#if !defined(OSTIM_PENGVIN)
    // Pure-C++ Frame-K FluidFrameCB packer (ZERO GTA natives, ZERO disk I/O).
    template <typename QueryZoneFn>
    void packD3D12PrimitivesLocked(const ocum_gfx::FluidCamState& cam, float timeSec,
                                   QueryZoneFn&& queryZone,
                                   ocum_gfx::FluidFrameCB& cb, int& outCount,
                                   ocum_gfx::FluidPrimSyncMeta* syncMeta) const {
        cb = ocum_gfx::FluidFrameCB{};
        cb.fluidTint[0]  = cfgCumColorRed_;
        cb.fluidTint[1]  = cfgCumColorGreen_;
        cb.fluidTint[2]  = cfgCumColorBlue_;
        cb.fluidTint[3]  = cfgCumOpacity_;
        cb.fluidShape[0] = cfgCumThickness_;
        cb.camPosCount[0] = cam.pos[0];   cb.camPosCount[1] = cam.pos[1];   cb.camPosCount[2] = cam.pos[2];
        cb.camRightFov[0] = cam.right[0]; cb.camRightFov[1] = cam.right[1]; cb.camRightFov[2] = cam.right[2];
        cb.camRightFov[3] = (cam.aspect > 0.1f) ? cam.aspect : (16.0f / 9.0f);
        cb.camUpTime[0]   = cam.up[0];    cb.camUpTime[1]   = cam.up[1];    cb.camUpTime[2]   = cam.up[2];
        cb.camUpTime[3]   = timeSec;
        std::memcpy(cb.lightDirInt,   renderLight_.lightDirInt,   16);
        std::memcpy(cb.skyColor,      renderLight_.skyColor,      16);
        std::memcpy(cb.groundColor,   renderLight_.groundColor,   16);
        std::memcpy(cb.sceneLightPos, renderLight_.sceneLightPos, 16);

        // Publish active exposed male shaft capsule so partner Face/Mouth/Chest decals NEVER project onto it
        // and slide with the partner's head during oral scenes!
        int shaftOwnerSlot = -1;
        for (int a = 0; a < ppa::kMaxActors; ++a) {
            ppa::PenisTipTelemetry tip{};
            if (ppa::readPenisTip(a, tip) && tip.valid && tip.hasBasePos) {
                cb.oralShaftA[0] = tip.basePos[0];
                cb.oralShaftA[1] = tip.basePos[1];
                cb.oralShaftA[2] = tip.basePos[2];
                cb.oralShaftA[3] = 0.032f;  // 3.2 cm capsule radius covering full shaft & glans
                cb.oralShaftB[0] = tip.tipPos[0] + tip.tipDir[0] * 0.015f;
                cb.oralShaftB[1] = tip.tipPos[1] + tip.tipDir[1] * 0.015f;
                cb.oralShaftB[2] = tip.tipPos[2] + tip.tipDir[2] * 0.015f;
                cb.oralShaftB[3] = 1.0f;
                shaftOwnerSlot   = a;
                break;
            }
        }

        int count = 0;

        // 0. Pack OSweat v2.0 3D Bone-Locked Anatomical Sweat OBBs FIRST (`kind = 3.0`, drawn UNDER OCum!)
        float maxActiveSweat01 = 0.0f;
        if (cfgEnableSweat_) {
            for (const auto& kv : records_) {
                const auto& rec = kv.second;
                if (rec.sb.sweat01 <= 0.05f || !rec.pedExistsCached || !rec.ped.valid()) continue;
                maxActiveSweat01 = std::max(maxActiveSweat01, rec.sb.sweat01);

                for (int sz = 0; sz < kSweatZoneCount; ++sz) {
                    if (count >= 64 || count >= ocum_gfx::kMaxFluidPrimitives) break;
                    const auto& sw = kSweatZoneTable_[sz];
                    if (sw.reqUpper && !rec.upperUndressed) continue;
                    if (sw.reqOuter && !rec.outerStripped && !rec.upperUndressed) continue;
                    if (sw.reqLower && !rec.lowerUndressed) continue;

                    const float zoneSw = std::clamp(rec.sb.sweat01 * sw.regionWeight, 0.0f, 1.0f);
                    if (zoneSw <= 0.05f) continue;

                    const int zIdx = static_cast<int>(sw.zone);
                    const auto& zspec = kZoneSpecs_[zIdx];
                    ZonePoseInfo zp{};
                    if (!queryZone(rec.ped, zIdx, zp)) continue;
                    if (zIdx == 0 && zp.mouthOpenRadM > 0.002f && cb.faceMouth[3] <= 0.0f) {
                        cb.faceMouth[0] = zp.mouthWorldPos.x;
                        cb.faceMouth[1] = zp.mouthWorldPos.y;
                        cb.faceMouth[2] = zp.mouthWorldPos.z;
                        cb.faceMouth[3] = zp.mouthOpenRadM;
                    }

                    const float nSign = zspec.invertNormal ? -1.0f : 1.0f;
                    const float zN[3] = {zp.fwd.x * nSign,   zp.fwd.y * nSign,   zp.fwd.z * nSign};
                    const float zT[3] = {zp.right.x * nSign, zp.right.y * nSign, zp.right.z * nSign};
                    const float zB[3] = {zp.up.x,            zp.up.y,            zp.up.z};

                    const float fwdDist = (zIdx == 0) ? zp.faceFwdDist : zspec.fwdOff;
                    const float obbCx = zp.pos.x + zp.fwd.x * fwdDist + zp.up.x * zspec.upOff + zB[0] * sw.offB + zN[0] * sw.offN;
                    const float obbCy = zp.pos.y + zp.fwd.y * fwdDist + zp.up.y * zspec.upOff + zB[1] * sw.offB + zN[1] * sw.offN;
                    const float obbCz = zp.pos.z + zp.fwd.z * fwdDist + zp.up.z * zspec.upOff + zB[2] * sw.offB + zN[2] * sw.offN;

                    const float ddx = obbCx - cam.pos[0], ddy = obbCy - cam.pos[1], ddz = obbCz - cam.pos[2];
                    const float dist = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
                    if (dist > 6.5f || dist < 0.015f) continue;

                    const int primIdx = count++;
                    auto& g = cb.prims[primIdx];
                    g.posRadius[0] = obbCx; g.posRadius[1] = obbCy; g.posRadius[2] = obbCz; g.posRadius[3] = sw.hx;
                    g.rightKind[0] = zT[0]; g.rightKind[1] = zT[1]; g.rightKind[2] = zT[2]; g.rightKind[3] = 3.0f;
                    g.upAge[0]     = zB[0]; g.upAge[1]     = zB[1]; g.upAge[2]     = zB[2]; g.upAge[3]     = sw.hy;
                    g.normAlpha[0] = zN[0]; g.normAlpha[1] = zN[1]; g.normAlpha[2] = zN[2]; g.normAlpha[3] = sw.hz;

                    g.params[0] = zoneSw;
                    g.params[1] = static_cast<float>(zIdx);
                    g.params[2] = rec.sweatSeed + static_cast<float>(sz) * 7.3f;
                    g.params[3] = sw.beadScale;

                    const auto& r0 = rec.sweatRollers[sz][0];
                    if (r0.active && r0.travelM > 0.002f) {
                        const float r0FadeIn  = std::clamp(r0.ageSec / 0.45f, 0.0f, 1.0f);
                        const float r0FadeOut = std::clamp((r0.maxAgeSec - r0.ageSec) / std::max(0.8f, r0.maxAgeSec * 0.25f), 0.0f, 1.0f);
                        g.extra[0]  = r0.startU; g.extra[1]  = r0.startV;
                        g.extra[2]  = r0.curU;   g.extra[3]  = r0.curV;
                        g.extra2[0] = r0.midU;   g.extra2[1] = r0.midV;
                        g.extra2[2] = r0.radM;
                        g.extra2[3] = std::clamp(r0FadeIn * r0FadeOut, 0.0f, 1.0f);
                    }
                    const auto& r1 = rec.sweatRollers[sz][1];
                    if (r1.active && r1.travelM > 0.002f) {
                        g.extra3[0] = r1.startU; g.extra3[1] = r1.startV;
                        g.extra3[2] = r1.curU;   g.extra3[3] = r1.curV;
                    }

                    if (syncMeta) {
                        auto& sm = syncMeta[primIdx];
                        sm.actorSlotIdx   = static_cast<int8_t>(rec.actorSlotIdx);
                        sm.zoneIdx        = static_cast<int8_t>(zIdx);
                        sm.invertNormal   = zspec.invertNormal ? 1u : 0u;
                        sm.isHair         = 0u;
                        sm.baseFwdOff     = zspec.fwdOff;
                        sm.baseUpOff      = zspec.upOff;
                        sm.localAnchorT   = 0.0f;
                        sm.localAnchorB   = sw.offB;
                        sm.localAnchorN   = sw.offN;
                        sm.locT[0] = 1.0f; sm.locT[1] = 0.0f; sm.locT[2] = 0.0f;
                        sm.locB[0] = 0.0f; sm.locB[1] = 1.0f; sm.locB[2] = 0.0f;
                        sm.locN[0] = 0.0f; sm.locN[1] = 0.0f; sm.locN[2] = 1.0f;
                    }
                }
            }
        }
        const int sweatPrimCount = count;
        cb.sweatInfo[0] = static_cast<float>(sweatPrimCount);
        cb.sweatInfo[2] = maxActiveSweat01;

        // 1. Pack 3D volumetric liquid streams (kind=2 rounded capsules) + falling/satellite droplets (kind=0)
        // Reserve at least 80 primitives for skin splats & floor puddles so high spurt counts never hide landed fluid!
        const int dropletPackLimit = std::min(ocum_gfx::kMaxFluidPrimitives - 80, sweatPrimCount + 84);
        for (size_t i = 0; i < droplets_.size(); ++i) {
            if (count >= dropletPackLimit) break;
            const auto& d = droplets_[i];
            if (d.delaySec > 0.0f) continue;

            const float lifeFade = std::clamp(1.0f - (d.age / std::max(0.1f, d.maxLife)), 0.0f, 1.0f);
            const float alpha    = 0.96f * std::sqrt(lifeFade);

            if (d.streamId != 0) {
                const BallisticDroplet3D* nextSeg = nullptr;
                bool hasPrevSeg = false;
                bool nextIsQueued = false;
                for (size_t j = 0; j < droplets_.size(); ++j) {
                    const auto& o = droplets_[j];
                    if (o.streamId != d.streamId) continue;
                    if (o.segIdx == d.segIdx - 1 && o.delaySec <= 0.0f) {
                        hasPrevSeg = true;
                    }
                    if (o.segIdx == d.segIdx + 1) {
                        nextSeg = &o;
                        nextIsQueued = (o.delaySec > 0.0f);
                    }
                }
                if (nextSeg) {
                    const float segX = nextSeg->pos[0] - d.pos[0];
                    const float segY = nextSeg->pos[1] - d.pos[1];
                    const float segZ = nextSeg->pos[2] - d.pos[2];
                    const float slen = std::sqrt(segX * segX + segY * segY + segZ * segZ);
                    if (slen > 0.0012f && slen < 0.185f) {
                        bool nextHasNext = false;
                        if (!nextIsQueued) {
                            for (size_t k2 = 0; k2 < droplets_.size(); ++k2) {
                                const auto& o2 = droplets_[k2];
                                if (o2.streamId == d.streamId && o2.segIdx == nextSeg->segIdx + 1) {
                                    nextHasNext = true;
                                    break;
                                }
                            }
                        }
                        const float capFlags = (!hasPrevSeg ? 1.0f : 0.0f) + (!nextHasNext ? 2.0f : 0.0f);
                        auto& g = cb.prims[count++];
                        g.posRadius[0] = d.pos[0];        g.posRadius[1] = d.pos[1];        g.posRadius[2] = d.pos[2];        g.posRadius[3] = d.radius;
                        g.rightKind[0] = nextSeg->pos[0]; g.rightKind[1] = nextSeg->pos[1]; g.rightKind[2] = nextSeg->pos[2]; g.rightKind[3] = 2.0f;
                        g.upAge[0]     = nextSeg->radius; g.upAge[1]     = static_cast<float>(d.segIdx) * 0.22f; g.upAge[2] = d.seed; g.upAge[3] = d.age;
                        g.normAlpha[3] = alpha;
                        g.params[0]    = d.seed;
                        g.params[1]    = capFlags;
                        continue;
                    }
                }
            }

            auto& g = cb.prims[count++];
            g.posRadius[0] = d.pos[0]; g.posRadius[1] = d.pos[1]; g.posRadius[2] = d.pos[2]; g.posRadius[3] = d.radius;
            g.rightKind[0] = d.vel[0]; g.rightKind[1] = d.vel[1]; g.rightKind[2] = d.vel[2]; g.rightKind[3] = 0.0f;
            g.upAge[2]     = d.fromVulvaDrip ? 2.0f : 1.0f; g.upAge[3] = d.age;
            g.normAlpha[3] = alpha;
            const float spd = std::sqrt(d.vel[0]*d.vel[0] + d.vel[1]*d.vel[1] + d.vel[2]*d.vel[2]);
            g.params[0] = d.seed;
            if (d.viscoRecoil) {
                const float osc         = 1.12f + 1.32f * std::exp(-d.age * 11.0f) * std::cos(d.age * 32.0f);
                const float fallStretch = std::clamp((spd - 0.75f) * 0.22f, 0.0f, 0.58f);
                g.params[2] = std::clamp(osc + fallStretch, 0.88f, 2.45f);
            } else {
                g.params[2] = std::clamp(1.35f + spd * 0.55f, 1.35f, 3.0f);
            }
        }

        // 1b. Pack live 3D viscoelastic hanging vaginal & anal creampie pendants / spinnbarkeit filaments + BOAS / elastic recoil!
        auto packHangingReservoir = [&](const PedPhysRecord& recH, const VaginalCreampieState& crm, phys::CumZone anchorZone) {
            if (!crm.active || !crm.hangVisible || crm.hangCurLenM < 0.0025f) return;
            if (count + 2 >= ocum_gfx::kMaxFluidPrimitives) return;

            ZonePoseInfo zpRef{};
            const bool hasZoneRef = (syncMeta != nullptr && recH.actorSlotIdx >= 0 &&
                                     queryZone(recH.ped, static_cast<int>(anchorZone), zpRef));
            auto fillHangMeta = [&](int pIdx, const float posA[3], const float posB[3]) {
                if (!hasZoneRef || pIdx < 0 || pIdx >= ocum_gfx::kMaxFluidPrimitives) return;
                auto& sm = syncMeta[pIdx];
                sm.actorSlotIdx   = static_cast<int8_t>(recH.actorSlotIdx);
                sm.zoneIdx        = static_cast<int8_t>(anchorZone);
                sm.isHangingKind2 = 1u;
                sm.locT[0] = posA[0] - zpRef.pos.x; sm.locT[1] = posA[1] - zpRef.pos.y; sm.locT[2] = posA[2] - zpRef.pos.z;
                sm.locB[0] = posB[0] - zpRef.pos.x; sm.locB[1] = posB[1] - zpRef.pos.y; sm.locB[2] = posB[2] - zpRef.pos.z;
            };

            if (crm.hangPhase == HangAccumulating) {
                const float t01  = std::clamp(crm.hangPhaseT, 0.0f, 1.0f);
                const float radA = 0.0052f * (0.65f + 0.35f * t01);
                const float radB = crm.hangBulbRadM;
                const int pIdx = count++;
                auto& g = cb.prims[pIdx];
                g.posRadius[0] = crm.hangWorldTop[0]; g.posRadius[1] = crm.hangWorldTop[1]; g.posRadius[2] = crm.hangWorldTop[2]; g.posRadius[3] = radA;
                g.rightKind[0] = crm.hangWorldTip[0]; g.rightKind[1] = crm.hangWorldTip[1]; g.rightKind[2] = crm.hangWorldTip[2]; g.rightKind[3] = 2.0f;
                g.upAge[0]     = radB; g.upAge[1] = 0.0f; g.upAge[2] = crm.hangSeed; g.upAge[3] = t01;
                g.normAlpha[3] = std::clamp(0.55f + 0.43f * t01, 0.0f, 0.98f);
                g.params[0]    = crm.hangSeed;
                g.params[1]    = 3.0f;
                fillHangMeta(pIdx, crm.hangWorldTop, crm.hangWorldTip);
            } else if (crm.hangPhase == HangStretching) {
                const float s01     = std::clamp(crm.hangPhaseT, 0.0f, 1.0f);
                const float rootR   = 0.0050f * (1.0f - 0.14f * s01);
                const float neckR   = std::clamp(0.0030f * (1.0f - 0.38f * std::sqrt(s01)), 0.00185f, 0.0032f);
                const float bulbR   = crm.hangBulbRadM;
                const int pIdxA = count++;
                auto& gA = cb.prims[pIdxA];
                gA.posRadius[0] = crm.hangWorldTop[0]; gA.posRadius[1] = crm.hangWorldTop[1]; gA.posRadius[2] = crm.hangWorldTop[2]; gA.posRadius[3] = rootR;
                gA.rightKind[0] = crm.hangWorldMid[0]; gA.rightKind[1] = crm.hangWorldMid[1]; gA.rightKind[2] = crm.hangWorldMid[2]; gA.rightKind[3] = 2.0f;
                gA.upAge[0]     = neckR; gA.upAge[1] = 0.0f; gA.upAge[2] = crm.hangSeed; gA.upAge[3] = s01;
                gA.normAlpha[3] = 0.96f;
                gA.params[0]    = crm.hangSeed;
                gA.params[1]    = 4.0f;
                fillHangMeta(pIdxA, crm.hangWorldTop, crm.hangWorldMid);
                const int pIdxB = count++;
                auto& gB = cb.prims[pIdxB];
                gB.posRadius[0] = crm.hangWorldMid[0]; gB.posRadius[1] = crm.hangWorldMid[1]; gB.posRadius[2] = crm.hangWorldMid[2]; gB.posRadius[3] = neckR;
                gB.rightKind[0] = crm.hangWorldTip[0]; gB.rightKind[1] = crm.hangWorldTip[1]; gB.rightKind[2] = crm.hangWorldTip[2]; gB.rightKind[3] = 2.0f;
                gB.upAge[0]     = bulbR; gB.upAge[1] = 0.65f; gB.upAge[2] = crm.hangSeed + 3.1f; gB.upAge[3] = s01;
                gB.normAlpha[3] = 0.98f;
                gB.params[0]    = crm.hangSeed + 3.1f;
                gB.params[1]    = 5.0f;
                fillHangMeta(pIdxB, crm.hangWorldMid, crm.hangWorldTip);
            } else if (crm.hangPhase == HangRecoiling) {
                const float r01  = std::clamp(crm.hangPhaseT, 0.0f, 1.0f);
                const float volBoost = std::clamp(std::sqrt(std::max(0.012f, crm.hangRecoilStartLenM) / std::max(0.010f, crm.hangCurLenM)), 1.0f, 1.38f);
                const float radA = 0.0044f * (1.0f - 0.25f * r01);
                const float radB = std::clamp(0.0036f * (1.0f - 0.34f * r01) * volBoost, 0.0024f, 0.0046f);
                const int pIdx = count++;
                auto& g = cb.prims[pIdx];
                g.posRadius[0] = crm.hangWorldTop[0]; g.posRadius[1] = crm.hangWorldTop[1]; g.posRadius[2] = crm.hangWorldTop[2]; g.posRadius[3] = radA;
                g.rightKind[0] = crm.hangWorldTip[0]; g.rightKind[1] = crm.hangWorldTip[1]; g.rightKind[2] = crm.hangWorldTip[2]; g.rightKind[3] = 2.0f;
                g.upAge[0]     = radB; g.upAge[1] = 0.0f; g.upAge[2] = crm.hangSeed + 7.3f; g.upAge[3] = r01;
                g.normAlpha[3] = std::clamp(0.95f * (1.0f - 0.45f * r01 * r01), 0.25f, 0.96f);
                g.params[0]    = crm.hangSeed + 7.3f;
                g.params[1]    = 6.0f;
                fillHangMeta(pIdx, crm.hangWorldTop, crm.hangWorldTip);
            }
        };
        for (const auto& kv : records_) {
            if (!kv.second.pedExistsCached || !kv.second.ped.valid()) continue;
            packHangingReservoir(kv.second, kv.second.creampie,     phys::CumZone::Vulva);
            packHangingReservoir(kv.second, kv.second.analCreampie, phys::CumZone::Perineum);
        }
        const int dropPrimCount = count - sweatPrimCount;
        cb.sweatInfo[3] = static_cast<float>(dropPrimCount);

        // 2. Pack Deferred 3D OBB Fluid Deposits (kind=1) across all 13 anatomical zones!
        bool faceMouthPublished = (cb.faceMouth[3] > 0.0f);
        for (const auto& kv : records_) {
            const auto& rec = kv.second;
            if (rec.splats.empty() || !rec.pedExistsCached || !rec.ped.valid()) continue;

            ZonePoseInfo cachedZp[static_cast<size_t>(phys::CumZone::COUNT)]{};
            bool         hasZp[static_cast<size_t>(phys::CumZone::COUNT)]{};

            for (size_t si = 0; si < rec.splats.size(); ++si) {
                if (count >= ocum_gfx::kMaxFluidPrimitives) break;
                const auto& s = rec.splats[si];
                const int zIdx = static_cast<int>(s.zone);
                if (zIdx < 0 || zIdx >= static_cast<int>(phys::CumZone::COUNT)) continue;
                const auto& zspec = kZoneSpecs_[zIdx];

                if (!hasZp[zIdx]) {
                    if (!queryZone(rec.ped, zIdx, cachedZp[zIdx])) continue;
                    hasZp[zIdx] = true;
                    if (zIdx == 0 && !faceMouthPublished && cachedZp[0].mouthOpenRadM > 0.002f) {
                        cb.faceMouth[0] = cachedZp[0].mouthWorldPos.x;
                        cb.faceMouth[1] = cachedZp[0].mouthWorldPos.y;
                        cb.faceMouth[2] = cachedZp[0].mouthWorldPos.z;
                        cb.faceMouth[3] = cachedZp[0].mouthOpenRadM;
                        faceMouthPublished = true;
                    }
                }
                const auto& zp = cachedZp[zIdx];

                const float nSign = zspec.invertNormal ? -1.0f : 1.0f;
                const float zN[3] = {zp.fwd.x * nSign,   zp.fwd.y * nSign,   zp.fwd.z * nSign};
                const float zT[3] = {zp.right.x * nSign, zp.right.y * nSign, zp.right.z * nSign};
                const float zB[3] = {zp.up.x,            zp.up.y,            zp.up.z};

                const float wT[3] = {
                    zT[0]*s.locT[0] + zB[0]*s.locT[1] + zN[0]*s.locT[2],
                    zT[1]*s.locT[0] + zB[1]*s.locT[1] + zN[1]*s.locT[2],
                    zT[2]*s.locT[0] + zB[2]*s.locT[1] + zN[2]*s.locT[2]
                };
                const float wB[3] = {
                    zT[0]*s.locB[0] + zB[0]*s.locB[1] + zN[0]*s.locB[2],
                    zT[1]*s.locB[0] + zB[1]*s.locB[1] + zN[1]*s.locB[2],
                    zT[2]*s.locB[0] + zB[2]*s.locB[1] + zN[2]*s.locB[2]
                };
                const float wN[3] = {
                    zT[0]*s.locN[0] + zB[0]*s.locN[1] + zN[0]*s.locN[2],
                    zT[1]*s.locN[0] + zB[1]*s.locN[1] + zN[1]*s.locN[2],
                    zT[2]*s.locN[0] + zB[2]*s.locN[1] + zN[2]*s.locN[2]
                };

                const float midU  = 0.5f * s.dripEndU;
                const float midV  = 0.5f * s.dripEndV;
                const float pullN = -std::min(s.dripDistM * 0.08f, 0.007f);

                const float jawDeltaM = (zIdx == 0 && s.jawWeight > 0.01f)
                                            ? (-s.jawWeight * (zp.mouthOpen01 - s.spawnMouthOpen) * 0.020f)
                                            : 0.0f;
                const float shT = s.anchorT + s.locT[0]*midU + s.locB[0]*midV + s.locN[0]*pullN;
                const float shB = s.anchorB + s.locT[1]*midU + s.locB[1]*midV + s.locN[1]*pullN;
                const float shN = s.anchorN + s.locT[2]*midU + s.locB[2]*midV + s.locN[2]*pullN;

                const float fwdDist = (zIdx == 0) ? zp.faceFwdDist : zspec.fwdOff;
                const float zoneCx = zp.pos.x + zp.fwd.x * fwdDist + zp.up.x * zspec.upOff;
                const float zoneCy = zp.pos.y + zp.fwd.y * fwdDist + zp.up.y * zspec.upOff;
                const float zoneCz = zp.pos.z + zp.fwd.z * fwdDist + zp.up.z * zspec.upOff;

                const float obbCx = zoneCx + zT[0]*shT + zB[0]*(shB + jawDeltaM) + zN[0]*shN;
                const float obbCy = zoneCy + zT[1]*shT + zB[1]*(shB + jawDeltaM) + zN[1]*shN;
                const float obbCz = zoneCz + zT[2]*shT + zB[2]*(shB + jawDeltaM) + zN[2]*shN;

                const float ddx = obbCx - cam.pos[0], ddy = obbCy - cam.pos[1], ddz = obbCz - cam.pos[2];
                const float dist = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
                if (dist > 9.5f || dist < 0.015f) continue;

                const float life = std::max(15.0f, s.maxLifeSec);
                const float fadeStart = life * 0.55f;
                float fade = 1.0f;
                if (s.ageSec > fadeStart) {
                    fade = std::clamp(1.0f - (s.ageSec - fadeStart) / (life - fadeStart), 0.0f, 1.0f);
                }
                const float grow01 = (s.growDurSec > 0.01f) ? phys::smoothstep01(s.ageSec / s.growDurSec) : 1.0f;
                const float alpha = std::clamp(s.intensity * fade * grow01, 0.0f, 0.96f);
                if (alpha <= 0.01f) continue;

                const int primIdx = count++;
                auto& g = cb.prims[primIdx];
                g.posRadius[0] = obbCx; g.posRadius[1] = obbCy; g.posRadius[2] = obbCz;
                g.posRadius[3] = s.hx + std::fabs(midU) + 0.012f;
                g.rightKind[0] = wT[0]; g.rightKind[1] = wT[1]; g.rightKind[2] = wT[2]; g.rightKind[3] = 1.0f;
                g.upAge[0]     = wB[0]; g.upAge[1]     = wB[1]; g.upAge[2]     = wB[2];
                g.upAge[3]     = s.hy + std::fabs(midV) + 0.012f;
                g.normAlpha[0] = wN[0]; g.normAlpha[1] = wN[1]; g.normAlpha[2] = wN[2];
                g.normAlpha[3] = s.hz + 0.002f;

                g.params[0] = alpha;
                g.params[1] = s.wetHalo;
                g.params[2] = s.coreRadM * (0.42f + 0.58f * grow01);
                g.params[3] = std::clamp(s.mass, 0.0f, 1.8f);

                g.extra[0]  = s.p0U - midU;      g.extra[1]  = s.p0V - midV;
                g.extra[2]  = s.p1U - midU;      g.extra[3]  = s.p1V - midV;
                g.extra2[0] = s.p2U - midU;      g.extra2[1] = s.p2V - midV;
                g.extra2[2] = s.dripMidU - midU; g.extra2[3] = s.dripMidV - midV;
                g.extra3[0] = s.dripEndU - midU; g.extra3[1] = s.dripEndV - midV;
                g.extra3[2] = s.seed;
                uint32_t packFlags = s.flags;
                if (rec.inSceneCached && shaftOwnerSlot >= 0 && rec.actorSlotIdx != shaftOwnerSlot) {
                    packFlags |= ocum_gfx::kFluidFlagExcludeShaft;
                }
                g.extra3[3] = static_cast<float>(packFlags);

                if (syncMeta) {
                    auto& sm = syncMeta[primIdx];
                    sm.actorSlotIdx   = static_cast<int8_t>(rec.actorSlotIdx);
                    sm.zoneIdx        = static_cast<int8_t>(zIdx);
                    sm.invertNormal   = zspec.invertNormal ? 1u : 0u;
                    sm.isHair         = zspec.isHair ? 1u : 0u;
                    sm.baseFwdOff     = zspec.fwdOff;
                    sm.baseUpOff      = zspec.upOff;
                    sm.localAnchorT   = shT;
                    sm.localAnchorB   = shB;
                    sm.localAnchorN   = shN;
                    std::memcpy(sm.locT, s.locT, 12);
                    std::memcpy(sm.locB, s.locB, 12);
                    std::memcpy(sm.locN, s.locN, 12);
                    sm.jawWeight      = s.jawWeight;
                    sm.spawnMouthOpen = s.spawnMouthOpen;
                }
            }
        }

        // 2b. Pack World-Anchored 3D Linear HDR Floor/Surface Puddles from fallen viscoelastic drips (kind=1 OBB)!
        for (size_t pi = 0; pi < groundPuddles_.size(); ++pi) {
            if (count >= ocum_gfx::kMaxFluidPrimitives) break;
            const auto& gp = groundPuddles_[pi];
            const float ddx = gp.pos[0] - cam.pos[0], ddy = gp.pos[1] - cam.pos[1], ddz = gp.pos[2] - cam.pos[2];
            const float dist = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
            if (dist > 8.5f || dist < 0.04f) continue;

            const float life = std::max(15.0f, gp.maxLifeSec);
            const float fadeStart = life * 0.60f;
            float fade = 1.0f;
            if (gp.ageSec > fadeStart) {
                fade = std::clamp(1.0f - (gp.ageSec - fadeStart) / (life - fadeStart), 0.0f, 1.0f);
            }
            const float spread01  = (gp.growDurSec > 0.01f) ? phys::smoothstep01(gp.ageSec / gp.growDurSec) : 1.0f;
            const float impRipple = 1.0f + 0.08f * std::exp(-gp.impactAgeSec * 9.0f) * std::sin(gp.impactAgeSec * 28.0f);
            const float curRad    = gp.coreRadM * (0.40f + 0.60f * spread01) * impRipple;
            const float alpha     = std::clamp(gp.intensity * fade * std::clamp(0.55f + 0.45f * spread01, 0.0f, 1.0f), 0.0f, 0.94f);
            if (alpha <= 0.01f) continue;

            const int primIdx = count++;
            auto& g = cb.prims[primIdx];
            const float ext = std::max(0.088f, curRad * 3.4f);
            g.posRadius[0] = gp.pos[0];   g.posRadius[1] = gp.pos[1];   g.posRadius[2] = gp.pos[2];   g.posRadius[3] = ext;
            g.rightKind[0] = gp.tan[0];   g.rightKind[1] = gp.tan[1];   g.rightKind[2] = gp.tan[2];   g.rightKind[3] = 1.0f;
            g.upAge[0]     = gp.bitan[0]; g.upAge[1]     = gp.bitan[1]; g.upAge[2]     = gp.bitan[2]; g.upAge[3]     = ext;
            g.normAlpha[0] = gp.norm[0];  g.normAlpha[1] = gp.norm[1];  g.normAlpha[2] = gp.norm[2];  g.normAlpha[3] = 0.024f;

            g.params[0] = alpha;
            g.params[1] = 0.86f;
            g.params[2] = curRad;
            g.params[3] = 0.95f;

            const float lobeSc = 0.42f + 0.58f * spread01;
            g.extra[0]  = gp.p0U * lobeSc; g.extra[1]  = gp.p0V * lobeSc;
            g.extra[2]  = gp.p1U * lobeSc; g.extra[3]  = gp.p1V * lobeSc;
            g.extra2[0] = gp.p2U * lobeSc; g.extra2[1] = gp.p2V * lobeSc;
            g.extra2[2] = 0.0f;            g.extra2[3] = 0.0f;
            g.extra3[0] = 0.0f;            g.extra3[1] = 0.0f;
            g.extra3[2] = gp.seed;
            g.extra3[3] = static_cast<float>(ocum_gfx::kFluidFlagCreampiePool | ocum_gfx::kFluidFlagFloorPuddle);

            if (syncMeta) {
                syncMeta[primIdx].actorSlotIdx = -1;
            }
        }

        // Thickness slider: width of marks, drips, droplets and streams (their paths stay where they are). Decal boxes
        // grow with the liquid so that nothing is cut off. 1 = original.
        const float widthSc = std::pow(std::clamp(cfgCumThickness_, 0.2f, 3.0f), 0.55f);
        cb.fluidShape[1] = widthSc;
        if (std::fabs(widthSc - 1.0f) > 1e-3f) {
            for (int i = sweatPrimCount; i < count; ++i) {
                auto&       g    = cb.prims[i];
                const float kind = g.rightKind[3];
                if (kind > 2.5f) continue;
                if (kind > 0.5f && kind < 1.5f) {
                    const float grow = std::max(0.0f, widthSc - 1.0f) * (g.params[2] * 3.7f + 0.0075f);
                    g.params[2]    *= widthSc;
                    g.posRadius[3] += grow;
                    g.upAge[3]     += grow;
                } else {
                    g.posRadius[3] *= widthSc;
                    if (kind > 1.5f) g.upAge[0] *= widthSc;
                }
            }
        }

        cb.sweatInfo[1]   = static_cast<float>(count - sweatPrimCount);
        cb.camPosCount[3] = static_cast<float>(count);
        outCount          = count;
    }
#endif

private:
    struct SweatZoneSpec {
        phys::CumZone zone;
        float         regionWeight; // physiological eccrine gland weighting
        float         beadScale;    // anatomical sweat bead size multiplier
        float         hx, hy, hz;   // OBB half-extents (meters)
        float         offB, offN;   // local center bias along bone B / N (meters)
        bool          reqUpper;     // requires upper body undressed (chest/belly/back)
        bool          reqOuter;     // requires outerwear off (shoulders/deltoids)
        bool          reqLower;     // requires lower body undressed (thighs)
        bool          allowRollers; // whether sparse gravity-rolling sweat beads can form here
    };
    static constexpr SweatZoneSpec kSweatZoneTable_[kSweatZoneCount] = {
        {phys::CumZone::Face,          1.00f, 0.96f, 0.088f, 0.110f, 0.075f,  0.008f, -0.010f, false, false, false, true }, // 0: Face
        {phys::CumZone::Neck,          0.96f, 0.98f, 0.070f, 0.064f, 0.062f,  0.000f, -0.006f, false, false, false, true }, // 1: Neck & suprasternal notch
        {phys::CumZone::Chest,         1.00f, 1.04f, 0.175f, 0.155f, 0.102f,  0.005f, -0.008f, true,  false, false, true }, // 2: Chest / cleavage / clavicles / breasts
        {phys::CumZone::Belly,         0.82f, 0.92f, 0.165f, 0.145f, 0.084f,  0.000f, -0.006f, true,  false, false, true }, // 3: Belly / abdomen
        {phys::CumZone::Back,          0.98f, 1.04f, 0.180f, 0.195f, 0.094f,  0.000f, -0.008f, true,  false, false, true }, // 4: Upper & lower back / spine
        {phys::CumZone::LeftShoulder,  0.90f, 0.94f, 0.096f, 0.096f, 0.072f,  0.008f, -0.008f, false, true,  false, true }, // 5: Left shoulder / clavicle
        {phys::CumZone::RightShoulder, 0.90f, 0.94f, 0.096f, 0.096f, 0.072f,  0.008f, -0.008f, false, true,  false, true }, // 6: Right shoulder / clavicle
        {phys::CumZone::Thighs,        0.62f, 0.84f, 0.092f, 0.160f, 0.036f,  0.000f, -0.004f, false, false, true,  false}, // 7: Left inner/upper thigh
        {phys::CumZone::RightThigh,    0.62f, 0.84f, 0.092f, 0.160f, 0.036f,  0.000f, -0.004f, false, false, true,  false}, // 8: Right inner/upper thigh
    };

    template <typename QueryZoneFn>
    void stepSweatRollers(PedPhysRecord& rec, float dt, QueryZoneFn&& queryZone) {
        const float sw01 = rec.sb.sweat01;
        for (int sz = 0; sz < kSweatZoneCount; ++sz) {
            const auto& spec = kSweatZoneTable_[sz];
            if (!spec.allowRollers ||
                (spec.reqUpper && !rec.upperUndressed) ||
                (spec.reqOuter && !rec.outerStripped && !rec.upperUndressed) ||
                (spec.reqLower && !rec.lowerUndressed)) {
                rec.sweatRollers[sz][0].active = false;
                rec.sweatRollers[sz][1].active = false;
                continue;
            }
            const float zoneSw = std::clamp(sw01 * spec.regionWeight, 0.0f, 1.0f);
            if (zoneSw < 0.52f) {
                rec.sweatRollers[sz][0].active = false;
                rec.sweatRollers[sz][1].active = false;
                continue;
            }

            const int zIdx = static_cast<int>(spec.zone);
            ZonePoseInfo zp{};
            if (!queryZone(rec.ped, zIdx, zp)) continue;
            const auto& zspec = kZoneSpecs_[zIdx];
            const float nSign = zspec.invertNormal ? -1.0f : 1.0f;
            const float zT[3] = {zp.right.x * nSign, zp.right.y * nSign, zp.right.z * nSign};
            const float zB[3] = {zp.up.x,            zp.up.y,            zp.up.z};
            const float gU = -zT[2];
            const float gV = -zB[2];
            const float gSlope = std::sqrt(gU * gU + gV * gV);
            const float dirU = (gSlope > 0.10f) ? (gU / gSlope) : 0.0f;
            const float dirV = (gSlope > 0.10f) ? (gV / gSlope) : -1.0f;

            const int maxSlots = (zoneSw > 0.78f) ? 2 : 1;
            for (int rIdx = 0; rIdx < 2; ++rIdx) {
                auto& r = rec.sweatRollers[sz][rIdx];
                if (rIdx >= maxSlots) {
                    if (r.active) {
                        r.ageSec += dt * 2.5f;
                        if (r.ageSec >= r.maxAgeSec) r.active = false;
                    }
                    continue;
                }
                if (!r.active) {
                    r.cooldownSec -= dt;
                    if (r.cooldownSec <= 0.0f && gSlope > 0.28f) {
                        r.active = true;
                        r.ageSec = 0.0f;
                        r.travelM = 0.0f;
                        r.seed = nextRng01() * 100.0f;
                        r.maxAgeSec = 5.5f + 3.5f * nextRng01();
                        r.maxTravelM = std::min(spec.hy * 1.15f, 0.055f + 0.048f * nextRng01());
                        r.radM = (0.00105f + 0.00050f * nextRng01()) * spec.beadScale;
                        if (zIdx == 0) {
                            // Face: spawn strictly at lateral temple (|u|>=0.048m) or upper forehead (v>=0.048m), NEVER below the eye!
                            const float side = (nextRng01() > 0.5f) ? 1.0f : -1.0f;
                            if (nextRng01() < 0.62f) {
                                r.startU = side * (0.049f + 0.011f * nextRng01()); // lateral temple -> outer cheek curve
                                r.startV = 0.022f + 0.022f * nextRng01();
                            } else {
                                r.startU = side * (0.012f + 0.026f * nextRng01()); // forehead hairline -> brow arch
                                r.startV = 0.048f + 0.022f * nextRng01();
                                r.maxTravelM = std::min(r.maxTravelM, 0.032f);
                            }
                        } else {
                            r.startU = (nextRng01() - 0.5f) * spec.hx * 0.85f;
                            r.startV = (0.10f + 0.45f * nextRng01()) * spec.hy;
                        }
                        r.curU = r.midU = r.startU;
                        r.curV = r.midV = r.startV;
                    }
                    continue;
                }

                r.ageSec += dt;
                if (r.ageSec >= r.maxAgeSec) {
                    r.active = false;
                    r.cooldownSec = (zoneSw > 0.82f ? 1.2f : 2.8f) + 2.6f * nextRng01();
                    continue;
                }
                if (gSlope > 0.22f && r.travelM < r.maxTravelM) {
                    // Organic stick-slip sweat glide (slowly pauses on skin friction then slips downhill!)
                    const float stickSlip = 0.45f + 0.55f * std::max(0.0f, std::sin(r.ageSec * 2.8f + r.seed));
                    const float spd = (0.011f + 0.014f * zoneSw) * gSlope * stickSlip;
                    const float ds = spd * dt;
                    r.curU = std::clamp(r.curU + dirU * ds, -spec.hx * 0.82f, spec.hx * 0.82f);
                    r.curV = std::clamp(r.curV + dirV * ds, -spec.hy * 0.82f, spec.hy * 0.82f);
                    r.travelM += ds;
                    const float curve = std::sin(r.seed * 3.1f) * std::min(r.travelM * 0.14f, 0.0045f);
                    r.midU = 0.5f * (r.startU + r.curU) - dirV * curve;
                    r.midV = 0.5f * (r.startV + r.curV) + dirU * curve;
                }
            }
        }
    }
    struct ZoneBoneSpec {
        const char* boneName;
        int         boneId;
        float       fwdOff;       // meters forward along bone facing normal
        float       upOff;        // meters along bone up
        float       halfU;        // meters collision half-width along T
        float       halfV;        // meters collision half-height along B (or cylinder half-length)
        float       Rx;           // ellipsoid radius X (or cylinder limb radius) (meters)
        float       Ry;           // ellipsoid radius Y (meters)
        float       baseHz;       // max OBB depth half-extent (meters)
        float       maxDripM;     // max rivulet length on this zone (meters)
        float       upNormalTilt; // upward normal bias (e.g. top of shoulders)
        float       frontPad;     // outward surface protrusion margin for droplet impact (meters)
        bool        invertNormal;
        bool        isHair;
        bool        isCylinder;   // true = 360-degree bone-axis cylinder (thighs/calves/forearms)
    };
    static constexpr ZoneBoneSpec kZoneSpecs_[static_cast<size_t>(phys::CumZone::COUNT)] = {
        // boneName           id     fwdOff   upOff   halfU   halfV   Rx      Ry      baseHz  maxDrip upTilt frontPad inv    hair   cyl
        {"SKEL_Head",       31086,  0.074f,  0.014f, 0.088f, 0.106f, 0.074f, 0.102f, 0.028f, 0.068f, 0.00f, 0.034f, false, false, false}, // 0: Face
        {"SKEL_Spine4",     24818,  0.098f,  0.025f, 0.178f, 0.135f, 0.155f, 0.195f, 0.078f, 0.145f, 0.08f, 0.078f, false, false, false}, // 1: Chest & Breasts
        {"SKEL_Spine1",     24816,  0.082f,  0.042f, 0.165f, 0.082f, 0.150f, 0.280f, 0.056f, 0.145f, 0.00f, 0.050f, false, false, false}, // 2: Belly / Navel (SKEL_Spine1 + BM_Stomach)
        {"SKEL_Spine4",     24817, -0.098f,  0.000f, 0.175f, 0.185f, 0.160f, 0.205f, 0.064f, 0.145f, 0.00f, 0.048f, true,  false, false}, // 3: Back
        {"SKEL_L_Thigh",    58271,  0.082f, -0.155f, 0.088f, 0.165f, 0.078f, 0.220f, 0.024f, 0.260f, 0.00f, 0.026f, false, false, false}, // 4: LeftInnerThigh (creampie flow)
        {"SKEL_Pelvis",     11816,  0.092f, -0.022f, 0.158f, 0.095f, 0.145f, 0.260f, 0.052f, 0.125f, 0.00f, 0.048f, false, false, false}, // 5: Lower Belly & Pelvis (SKEL_Pelvis + BM_Stomach_low)
        {"SKEL_Neck_1",     39317,  0.055f,  0.010f, 0.064f, 0.068f, 0.058f, 0.080f, 0.038f, 0.085f, 0.00f, 0.024f, false, false, false}, // 6: Neck
        {"SKEL_L_UpperArm", 45509,  0.044f,  0.040f, 0.120f, 0.145f, 0.084f, 0.120f, 0.054f, 0.115f, 0.42f, 0.046f, false, false, false}, // 7: LeftShoulder / UpperArm
        {"SKEL_R_UpperArm", 40269,  0.044f,  0.040f, 0.120f, 0.145f, 0.084f, 0.120f, 0.054f, 0.115f, 0.42f, 0.046f, false, false, false}, // 8: RightShoulder / UpperArm
        {"SKEL_Head",       31086,  0.042f,  0.030f, 0.115f, 0.125f, 0.095f, 0.115f, 0.046f, 0.000f, 0.00f, 0.028f, false, true,  false}, // 9: Hair
        {"SKEL_R_Thigh",    51826,  0.082f, -0.155f, 0.088f, 0.165f, 0.078f, 0.220f, 0.024f, 0.260f, 0.00f, 0.026f, false, false, false}, // 10: RightInnerThigh (creampie flow)
        {"SKEL_Pelvis",     11816,  0.000f,  0.000f, 0.058f, 0.072f, 0.056f, 0.072f, 0.048f, 0.068f, 0.00f, 0.022f, false, false, false}, // 11: Vulva (introitus)
        {"SKEL_Pelvis",     11816,  0.000f,  0.000f, 0.080f, 0.088f, 0.082f, 0.095f, 0.052f, 0.115f, 0.00f, 0.024f, false, false, false}, // 12: Perineum (gluteal bridge)
        {"SKEL_Pelvis",     11816,  0.115f, -0.025f, 0.178f, 0.148f, 0.150f, 0.165f, 0.068f, 0.145f, 0.06f, 0.058f, false, false, false}, // 13: Buttocks (posterior glutes)
        {"SKEL_L_Thigh",    58271,  0.000f,  0.000f, 0.105f, 0.240f, 0.088f, 0.240f, 0.044f, 0.175f, 0.00f, 0.036f, false, false, true }, // 14: LeftThighOuter (360-deg cylinder)
        {"SKEL_R_Thigh",    51826,  0.000f,  0.000f, 0.105f, 0.240f, 0.088f, 0.240f, 0.044f, 0.175f, 0.00f, 0.036f, false, false, true }, // 15: RightThighOuter (360-deg cylinder)
        {"SKEL_L_Calf",     63931,  0.000f,  0.000f, 0.075f, 0.248f, 0.058f, 0.248f, 0.038f, 0.155f, 0.00f, 0.032f, false, false, true }, // 16: LeftCalf+Foot (360-deg cylinder)
        {"SKEL_R_Calf",     36864,  0.000f,  0.000f, 0.075f, 0.248f, 0.058f, 0.248f, 0.038f, 0.155f, 0.00f, 0.032f, false, false, true }, // 17: RightCalf+Foot (360-deg cylinder)
        {"SKEL_L_Forearm",  61163,  0.000f,  0.000f, 0.060f, 0.195f, 0.048f, 0.195f, 0.036f, 0.105f, 0.00f, 0.032f, false, false, true }, // 18: LeftArm+Hand (360-deg cylinder)
        {"SKEL_R_Forearm",  28252,  0.000f,  0.000f, 0.060f, 0.195f, 0.048f, 0.195f, 0.036f, 0.105f, 0.00f, 0.032f, false, false, true }, // 19: RightArm+Hand (360-deg cylinder)
    };

    struct WorldDecalEntry {
        int   handle = 0;
        float remSec = 0.0f;
    };
    struct LoopedPtfxEntry {
        int      handle = 0;
        float    remSec = 0.0f;
        uint64_t pedKey = 0;  // 0 = transient burst, non-zero = persistent skin drip on ped
    };
    struct BallisticDroplet3D {
        float    pos[3]          = {};
        float    prevPos[3]      = {};
        float    vel[3]          = {};
        Ped      targetPed{};
        int      emitterActorIdx = -1; // skeleton_engine actor slot for live urethra tracking while delaySec > 0
        bool     hasTarget       = false;
        bool     fromVulvaDrip   = false; // detached hanging creampie drop (never self-collides with Vulva/Perineum!)
        bool     viscoRecoil     = false; // damped mid-air capillary recoil oscillation + glossy floor puddle impact
        float    groundZ         = -9999.0f;
        float    groundNorm[3]   = {0.0f, 0.0f, 1.0f};
        uint32_t streamId        = 0;  // >0 = part of a continuous 3D liquid stream; 0 = satellite droplet
        int      segIdx          = 0;  // segment index inside stream (0 = leading head)
        float    delaySec        = 0.0f;
        float    radius          = 0.005f;
        float    age             = 0.0f;
        float    maxLife         = 0.90f;
        float    seed            = 1.0f;
    };

    // World-anchored 3D Linear HDR puddle on ground/floor formed by fallen viscoelastic creampie drops
    struct GroundPuddle3D {
        float pos[3]       = {};
        float norm[3]      = {0.0f, 0.0f, 1.0f};
        float tan[3]       = {1.0f, 0.0f, 0.0f};
        float bitan[3]     = {0.0f, 1.0f, 0.0f};
        float coreRadM     = 0.012f;
        float p0U          = 0.0f, p0V = -0.010f;
        float p1U          = 0.0f, p1V =  0.0f;
        float p2U          = 0.0f, p2V =  0.010f;
        float ageSec       = 0.0f;
        float impactAgeSec = 0.0f;
        float growDurSec   = 0.24f;
        float maxLifeSec   = 180.0f;
        float intensity    = 0.90f;
        float seed         = 1.0f;
        int   dropsMerged  = 1;
    };

    // Verified GTA VI 1.0.2.1 PTFX asset hashes from data.rpf/ptfxassetinfo + fxlists.rpf:
    static constexpr uint32_t kPtfxAssetCodeCore  = 0xC0FE6B9Au;  // code_core (water_splash_obj_*, ped_blood_drips)
    static constexpr uint32_t kPtfxAssetSubstance = 0x20D7C96Eu;  // anm_csc_eco_monk_substance_{throw_splash,contact_splash,drips}
    static constexpr uint32_t kPtfxAssetSaliva    = 0x2448F191u;  // anm_css_rmbdp_saliva_spit (squirt + drops)

    bool  cfgEnableCumEffects_     = true;
    bool  cfgEnableCumDecals_      = true;
    float cfgCumStrength_          = 1.0f;
    float cfgCumJetIntensity_      = 1.0f;
    float cfgCumSprayHeightDeg_    = 0.0f;
    float cfgCumSpraySideDeg_      = 0.0f;
    float cfgCumSprayWidthDeg_     = 0.0f;
    float cfgCumColorRed_          = 1.0f;
    float cfgCumColorGreen_        = 1.0f;
    float cfgCumColorBlue_         = 1.0f;
    float cfgCumOpacity_           = 1.0f;
    float cfgCumThickness_         = 1.0f;
    float cfgCumViscosity_         = 1.0f;
    int   cfgCumSpurtCount_        = 0;
    float cfgCumDurationSec_       = 180.0f;
    bool  cfgEnableSweat_          = true;
    float cfgSweatStrength_        = 1.0f;
    bool  cfgEnableBlush_          = true;
    float cfgBlushStrength_        = 1.0f;
    bool  cfgEnableInflation_      = false;
    float cfgInflationStrength_    = 1.0f;
    float cfgInflationDurationSec_ = 120.0f;

    bool  loggedNativeSupport_     = false;
    bool  ptfxRequested_           = false;

    phys::ClimaxSpurtTracker              spurts_[ppa::kMaxActors]{};
    Ped                                   spurtEmitterPed_[ppa::kMaxActors]{};
    Ped                                   spurtReceiverPed_[ppa::kMaxActors]{};
    std::unordered_map<uint64_t, PedPhysRecord> records_;
    std::vector<WorldDecalEntry>          worldDecals_;
    std::vector<LoopedPtfxEntry>          loopedPtfx_;
    std::vector<BallisticDroplet3D>       droplets_;
    std::vector<GroundPuddle3D>           groundPuddles_;
    std::vector<FastActorRef>             activeActorsFast_;
    RenderLightingState                   renderLight_{};
    phys::FluidSimClock                   simClock_{};
    double                                simEpochQpc_   = 0.0;
    mutable std::mutex                    fluidMtx_;
    std::atomic<uint32_t>                 renderFluidSteps_{0u};

    static constexpr int kMaxPostRigEntries = 4;
    struct PostRigEntry {
        uint64_t         pedKey         = 0;
        uint32_t         activeZoneMask = 0u;
        PostSceneZoneRig rig{};
    };
    mutable std::atomic<uint32_t>         postRigSeq_{0u};
    mutable std::atomic<int>              postRigCountFast_{0};
    int                                   postRigCount_ = 0;
    PostRigEntry                          postRigEntries_[kMaxPostRigEntries]{};
    std::atomic<uint32_t>                 renderDropSteps_{0u};
    std::atomic<uint32_t>                 renderHangSteps_{0u};
    std::atomic<uint32_t>                 scriptFallbackSteps_{0u};
    uint32_t                              dropRng_      = 0x51A7F3C9u;
    uint32_t                              nextStreamId_ = 1u;

    void addOrMergeGroundPuddle(const float hitPos[3], const float hitNorm[3], float dropRadM) {
        if (!cfgEnableCumDecals_) return;
        // 1. Coalesce into an existing floor puddle within 11 cm (viscous puddle builds up organically drop by drop!)
        for (auto& gp : groundPuddles_) {
            const float dx = hitPos[0] - gp.pos[0];
            const float dy = hitPos[1] - gp.pos[1];
            const float dz = hitPos[2] - gp.pos[2];
            if (dx * dx + dy * dy + dz * dz < 0.11f * 0.11f) {
                const float addR = std::clamp(dropRadM * 3.1f, 0.015f, 0.024f);
                gp.coreRadM     = std::min(0.056f, std::sqrt(gp.coreRadM * gp.coreRadM + addR * addR * 0.65f));
                gp.intensity    = std::min(0.96f, gp.intensity + 0.06f);
                gp.impactAgeSec = 0.0f;
                gp.maxLifeSec   = std::max(gp.maxLifeSec, gp.ageSec + cfgCumDurationSec_ * 0.85f);
                gp.dropsMerged += 1;
                const float span = gp.coreRadM * 1.15f;
                gp.p0V = -span;
                gp.p2V =  span;
                // Occasionally leave a small discrete satellite bead 3.5..6.5 cm from the main puddle
                if (groundPuddles_.size() < 32 && nextRng01() < 0.42f) {
                    const float ang = nextRng01() * phys::kTau;
                    const float dist = 0.036f + 0.028f * nextRng01();
                    float spPos[3] = {
                        hitPos[0] + gp.tan[0] * (std::cos(ang) * dist) + gp.bitan[0] * (std::sin(ang) * dist),
                        hitPos[1] + gp.tan[1] * (std::cos(ang) * dist) + gp.bitan[1] * (std::sin(ang) * dist),
                        hitPos[2]
                    };
                    GroundPuddle3D sat = gp;
                    sat.pos[0] = spPos[0]; sat.pos[1] = spPos[1]; sat.pos[2] = spPos[2];
                    sat.coreRadM = 0.014f + 0.006f * nextRng01();
                    sat.p0U = 0.0f; sat.p0V = -sat.coreRadM * 0.85f;
                    sat.p1U = (nextRng01() - 0.5f) * 0.005f; sat.p1V = 0.0f;
                    sat.p2U = 0.0f; sat.p2V =  sat.coreRadM * 0.85f;
                    sat.ageSec = 0.0f; sat.impactAgeSec = 0.0f; sat.growDurSec = 0.18f;
                    sat.seed = nextRng01() * 100.0f;
                    sat.dropsMerged = 1;
                    groundPuddles_.push_back(sat);
                }
                return;
            }
        }
        if (groundPuddles_.size() >= 32) groundPuddles_.erase(groundPuddles_.begin());

        float N[3] = {hitNorm[0], hitNorm[1], hitNorm[2]};
        const float nLen = std::sqrt(N[0]*N[0] + N[1]*N[1] + N[2]*N[2]);
        if (nLen > 1e-4f) { N[0] /= nLen; N[1] /= nLen; N[2] /= nLen; }
        else              { N[0] = 0.0f; N[1] = 0.0f; N[2] = 1.0f; }

        // Random horizontal orientation + strict det(T, B, N) = -1 (T = cross(N, B) -> cross(T, B) = -N!)
        const float yaw = nextRng01() * phys::kTau;
        float refB[3] = {std::cos(yaw), std::sin(yaw), 0.0f};
        if (std::fabs(N[0]*refB[0] + N[1]*refB[1] + N[2]*refB[2]) > 0.92f) {
            refB[0] = 0.0f; refB[1] = 1.0f; refB[2] = 0.0f;
        }
        const float bDot = refB[0]*N[0] + refB[1]*N[1] + refB[2]*N[2];
        float B[3] = {refB[0] - N[0]*bDot, refB[1] - N[1]*bDot, refB[2] - N[2]*bDot};
        const float bLen = std::sqrt(B[0]*B[0] + B[1]*B[1] + B[2]*B[2]);
        if (bLen > 1e-4f) { B[0] /= bLen; B[1] /= bLen; B[2] /= bLen; }
        else              { B[0] = 0.0f; B[1] = 1.0f; B[2] = 0.0f; }
        float T[3] = {
            N[1]*B[2] - N[2]*B[1],
            N[2]*B[0] - N[0]*B[2],
            N[0]*B[1] - N[1]*B[0]
        };
        const float tLen = std::sqrt(T[0]*T[0] + T[1]*T[1] + T[2]*T[2]);
        if (tLen > 1e-4f) { T[0] /= tLen; T[1] /= tLen; T[2] /= tLen; }

        GroundPuddle3D gp{};
        std::memcpy(gp.pos,   hitPos, 12);
        std::memcpy(gp.norm,  N,      12);
        std::memcpy(gp.tan,   T,      12);
        std::memcpy(gp.bitan, B,      12);
        gp.coreRadM     = std::clamp(dropRadM * 3.85f, 0.023f, 0.032f);
        const float bend = (nextRng01() - 0.5f) * 0.010f;
        const float span = gp.coreRadM * 1.15f;
        gp.p0U = -bend * 0.5f; gp.p0V = -span;
        gp.p1U =  bend;        gp.p1V =  0.0f;
        gp.p2U = -bend * 0.3f; gp.p2V =  span;
        gp.ageSec       = 0.0f;
        gp.impactAgeSec = 0.0f;
        gp.growDurSec   = 0.24f;
        gp.maxLifeSec   = cfgCumDurationSec_;
        gp.intensity    = std::clamp(0.94f * cfgCumStrength_, 0.72f, 0.96f);
        gp.seed         = nextRng01() * 100.0f;
        gp.dropsMerged  = 1;
        groundPuddles_.push_back(gp);
    }

    float nextRng01() {
        dropRng_ ^= dropRng_ << 13;
        dropRng_ ^= dropRng_ >> 17;
        dropRng_ ^= dropRng_ << 5;
        return static_cast<float>(dropRng_ & 0xFFFFu) / 65535.0f;
    }

    // Spawns or enriches an anatomically sculpted vaginal introitus / vulvar cleft meniscus pool (ZERO spray dots!).
    void addCreampiePoolSplat(PedPhysRecord& rec, phys::CumZone zone,
                              float anchorT, float anchorB, float anchorN,
                              float coreRadM, float cleftHalfLenM,
                              float growDurSec, float intensity) {
        const auto& zspec = kZoneSpecs_[static_cast<size_t>(zone)];
        for (auto& ex : rec.splats) {
            if (ex.zone == zone && (ex.flags & ocum_gfx::kFluidFlagCreampiePool) != 0u) {
                ex.coreRadM   = std::min(ex.coreRadM + 0.0014f, 0.0115f);
                ex.intensity  = std::min(0.96f, std::max(ex.intensity, intensity));
                ex.wetHalo    = std::min(0.95f, ex.wetHalo + 0.12f);
                ex.ageSec     = std::min(ex.ageSec, ex.growDurSec);
                ex.maxLifeSec = cfgCumDurationSec_;
                return;
            }
        }
        if (rec.splats.size() >= 44) rec.splats.erase(rec.splats.begin());
        SkinSplat3D s{};
        s.zone       = zone;
        s.anchorT    = anchorT;
        s.anchorB    = anchorB;
        s.anchorN    = anchorN;
        s.coreRadM   = std::clamp(coreRadM, 0.0055f, 0.0110f);
        s.wetHalo    = 0.84f;
        s.mass       = 0.90f;
        s.initMass   = 0.90f;
        s.flags      = ocum_gfx::kFluidFlagCreampiePool;
        s.seed       = nextRng01() * 100.0f;
        s.streamId   = rec.creampie.nextFlowId++;
        s.ageSec     = 0.0f;
        s.growDurSec = growDurSec;
        s.maxLifeSec = cfgCumDurationSec_;
        s.intensity  = std::clamp(intensity * cfgCumStrength_, 0.62f, 0.96f);
        // Sculpted along the vulvar cleft (-B posterior fourchette -> 0 introitus -> +B anterior labia)
        const float bend = (nextRng01() - 0.5f) * 0.0045f;
        s.p0U = -bend * 0.5f; s.p0V = -cleftHalfLenM;
        s.p1U =  bend;        s.p1V =  0.0f;
        s.p2U = -bend * 0.4f; s.p2V =  cleftHalfLenM;
        s.hx  = std::max(0.036f, s.coreRadM * 3.8f);
        s.hy  = std::max(0.044f, cleftHalfLenM + 0.026f);
        s.hz  = zspec.baseHz;
        rec.splats.push_back(s);
    }

    // Spawns a seamless pose-aware creampie outflow rivulet (ZERO spray dots; glides downhill under live 3D gravity!).
    void addCreampieFlowSplat(PedPhysRecord& rec, phys::CumZone zone,
                              float anchorT, float anchorB, float anchorN,
                              float initDirU, float initDirV,
                              float coreRadM, float initMass, float growDurSec,
                              float tiltNormalAlongT = 0.0f) {
        const auto& zspec = kZoneSpecs_[static_cast<size_t>(zone)];
        // Cap simultaneous creampie rivulets per zone to keep composition organic and clean
        int flowCount = 0;
        for (const auto& ex : rec.splats) {
            if (ex.zone == zone && (ex.flags & ocum_gfx::kFluidFlagCreampieFlow) != 0u) ++flowCount;
        }
        if (flowCount >= 3) return;
        if (rec.splats.size() >= 44) rec.splats.erase(rec.splats.begin());

        SkinSplat3D s{};
        s.zone       = zone;
        s.anchorT    = anchorT;
        s.anchorB    = anchorB;
        s.anchorN    = anchorN;
        if (std::fabs(tiltNormalAlongT) > 0.01f) {
            // Optional gentle normal wrap around curved medial-anterior / medial-posterior thigh cylinder!
            const float ca = std::cos(tiltNormalAlongT), sa = std::sin(tiltNormalAlongT);
            s.locT[0] = ca;  s.locT[1] = 0.0f; s.locT[2] = -sa;
            s.locB[0] = 0.0f; s.locB[1] = 1.0f; s.locB[2] = 0.0f;
            s.locN[0] = sa;  s.locN[1] = 0.0f; s.locN[2] = ca;
        }
        s.coreRadM   = std::clamp(coreRadM, 0.0044f, 0.0088f);
        s.wetHalo    = 0.72f;
        s.mass       = std::clamp(initMass, 0.65f, 2.4f);
        s.initMass   = s.mass;
        s.flags      = ocum_gfx::kFluidFlagCreampieFlow | ocum_gfx::kFluidFlagHasDrip;
        s.seed       = nextRng01() * 100.0f;
        s.streamId   = rec.creampie.nextFlowId++;
        s.ageSec     = 0.0f;
        s.growDurSec = growDurSec;
        s.maxLifeSec = cfgCumDurationSec_;
        s.intensity  = std::clamp(0.93f * cfgCumStrength_, 0.65f, 0.96f);

        float du = initDirU, dv = initDirV;
        const float dl = std::sqrt(du * du + dv * dv);
        if (dl > 1e-4f) { du /= dl; dv /= dl; } else { du = 0.0f; dv = -1.0f; }
        const float initLen = 0.0085f;
        s.p0U      = 0.0f;              s.p0V      = 0.0f;
        s.p1U      = du * 0.006f;       s.p1V      = dv * 0.006f;
        s.p2U      = du * 0.010f;       s.p2V      = dv * 0.010f;
        s.dripMidU = du * (initLen * 0.5f);
        s.dripMidV = dv * (initLen * 0.5f);
        s.dripEndU = du * initLen;
        s.dripEndV = dv * initLen;
        s.dripDistM = initLen;
        s.hx       = 0.036f;
        s.hy       = 0.044f;
        s.hz       = zspec.baseHz;
        rec.splats.push_back(s);
    }

    // Continuous pose-aware vaginal creampie physics:
    //   - Adapts dynamically to live 3D world gravity in Supine/Missionary, Doggy/Bent-over, Standing/Cowgirl & Side-lying!
    //   - Throttles subtly while penis is deeply inserted and surges naturally on withdrawal / scene end.
    //   - Forms a real 3D stretching hanging teardrop beneath the vulva when opening faces downward, pinching off ballistic drops!
    template <typename QueryZoneFn>
    void stepVaginalCreampie(PedPhysRecord& rec, float dt, bool inScene, QueryZoneFn&& queryZone) {
        auto& cp = rec.creampie;
        if (!cp.active) return;

        cp.elapsedSec += dt;
        if (cp.elapsedSec > cfgCumDurationSec_ || (cp.reservoirVol <= 0.01f && !cp.hangVisible && cp.elapsedSec > 25.0f)) {
            cp.active      = false;
            cp.hangVisible = false;
            return;
        }

        ZonePoseInfo zpVulva{};
        if (!queryZone(rec.ped, static_cast<int>(phys::CumZone::Vulva), zpVulva)) {
            cp.hangVisible = false;
            return;
        }

        // Check live penetration plugging & withdrawal surge from PPA telemetry
        float curDepth01 = 0.0f;
        bool  isPlugged  = false;
        if (inScene && cp.emitterActorIdx >= 0 && cp.emitterActorIdx < ppa::kMaxActors) {
            ppa::PenisTipTelemetry tip{};
            if (ppa::readPenisTip(cp.emitterActorIdx, tip) && tip.valid && tip.isPenetrating) {
                curDepth01 = std::clamp(tip.depth01, 0.0f, 1.0f);
                isPlugged  = (curDepth01 > 0.62f);
            }
        }
        // Detect withdrawal / unplugging -> immediate natural outflow surge!
        if (!cp.unpluggedSurge && cp.elapsedSec > 0.65f &&
            ((cp.prevDepth01 > 0.45f && curDepth01 < 0.32f) || !inScene)) {
            cp.unpluggedSurge = true;
            cp.nextWaveSec    = std::min(cp.nextWaveSec, cp.elapsedSec + 0.18f);
            cp.reservoirVol   = std::min(3.0f, cp.reservoirVol + 0.28f * cfgCumStrength_);
        }
        cp.prevDepth01 = curDepth01;

        const float flowRate = isPlugged ? 0.42f : 1.0f;

        // Live 3D gravity (0, 0, -1) projected into the female's live Vulva frame:
        //   gOut  = -fwd.z   (>0: gravity pulls straight OUT of vaginal canal -> Standing/Cowgirl/Doggy)
        //   gAnt  = -up.z    (>0: gravity pulls ANTERIOR toward clitoris -> Doggy/Prone; <0: POSTERIOR toward perineum -> Missionary/Supine)
        //   gSide = -right.z (>0: toward Right thigh, <0: toward Left thigh -> Side-lying/Spoon)
        const float gOut  = -zpVulva.fwd.z;
        const float gAnt  = -zpVulva.up.z;
        const float gSide = -zpVulva.right.z;

        ZonePoseInfo zpLThigh{};
        const bool hasThighPose = queryZone(rec.ped, static_cast<int>(phys::CumZone::Thighs), zpLThigh);
        const bool legsVertical = hasThighPose && (zpLThigh.up.z > 0.78f);

        // Hysteresis deadbands prevent rhythmic pelvic thrusting (e.g. anubsafadultstool-5) from thrashing mode 2 <-> 3 every 0.6s!
        const bool wasSupine = (cp.lastPoseMode == 1);
        const bool wasDoggy  = (cp.lastPoseMode == 2);
        const bool isSupine  = wasSupine
                                   ? ((gAnt < -0.10f) || (gOut < -0.14f && gAnt < 0.20f))
                                   : ((gAnt < -0.24f) || (gOut < -0.26f && gAnt < 0.12f));
        const bool isDoggy   = !isSupine && !legsVertical && (wasDoggy ? (gAnt > 0.16f) : (gAnt > 0.30f));
        const bool isSideLie = (std::fabs(gSide) > 0.55f);
        const int  curPoseMode = isSupine ? 1 : (isDoggy ? 2 : 3);
        if (cp.lastPoseMode != 0 && curPoseMode != cp.lastPoseMode && cp.reservoirVol > 0.10f &&
            (cp.elapsedSec - cp.lastPoseSwitchSec) > 3.0f && cp.poseReroutes < 2) {
            // Genuine pose switch (e.g. Missionary -> Standing/Doggy): re-route remaining fluid along NEW gravity!
            cp.wavesSpawned      = std::min(cp.wavesSpawned, 1);
            cp.nextWaveSec       = std::min(cp.nextWaveSec, cp.elapsedSec + 0.35f);
            cp.lastPoseSwitchSec = cp.elapsedSec;
            cp.poseReroutes     += 1;
        }
        cp.lastPoseMode = curPoseMode;

        auto logThighDiag = [&](phys::CumZone, float, float, float) {
            // Zero disk I/O inside render-FPS physics step (kept as no-op to preserve zero latency on Submit Thread).
        };

        // Places a creampie outflow rivulet EXACTLY on the curved medial-inferior thigh cylinder surface in horizontal Doggy!
        // Uses live `zt.right.z` sign so `downSign * T` ALWAYS points downward (-Z) on BOTH left & right thighs,
        // offsets (anchorT, anchorN) onto the R=0.082m cylinder surface at angle `theta`, and directs flow along -Z!
        auto spawnDoggyInnerThigh = [&](phys::CumZone tz, float bOff, float theta, float coreR, float mass, float growSec) {
            ZonePoseInfo zt{};
            const float R = 0.082f;
            float downSign = (tz == phys::CumZone::Thighs) ? 1.0f : -1.0f;
            bool horizThigh = true;
            if (queryZone(rec.ped, static_cast<int>(tz), zt)) {
                if (std::fabs(zt.right.z) > 0.25f) {
                    downSign = (zt.right.z >= 0.0f) ? -1.0f : 1.0f;
                }
                horizThigh = (std::fabs(zt.up.z) < 0.45f);
            }
            const float aT  = R * std::sin(theta) * downSign;
            const float aN  = R * (std::cos(theta) - 1.0f);
            // Tilt OBB normal slightly further downward (+0.18 rad) so projection stays perpendicular to the steep lower-medial curve (ZERO horizontal smear!)
            const float tlt = (theta + 0.18f) * downSign;
            const float dU  = horizThigh ? downSign : 0.0f;
            const float dV  = horizThigh ? -0.22f   : -1.0f;
            addCreampieFlowSplat(rec, tz, aT, bOff, aN, dU, dV, coreR, mass, growSec, tlt);
            logThighDiag(tz, aT, bOff, tlt);
        };

        // Staged organic creampie outflow waves (zero sudden pop; reacts dynamically if pose changes mid-outflow!)
        if (cp.reservoirVol > 0.08f && cp.elapsedSec >= cp.nextWaveSec && cp.wavesSpawned < 5) {
            const float str = std::clamp(cfgCumStrength_, 0.35f, 2.0f);
            if (cp.wavesSpawned == 0) {
                // Wave 0: Rich creamy introitus & labial cleft well-up pool (ZERO spray dots!)
                const float vBias = isSupine ? -0.005f : (isDoggy ? +0.005f : 0.0f);
                addCreampiePoolSplat(rec, phys::CumZone::Vulva, 0.0f, vBias, 0.0f,
                                     0.0094f * std::clamp(0.85f + 0.15f * str, 0.8f, 1.25f),
                                     0.028f, 1.10f, 0.96f);
                cp.nextWaveSec = cp.elapsedSec + (isPlugged ? 0.95f : 0.55f);
            } else if (cp.wavesSpawned == 1) {
                // Wave 1: Primary pose-driven outflow rivulet from the vaginal opening!
                if (isSupine) {
                    // Missionary / Supine: ooze posteriorly across fourchette -> perineum -> gluteal cleft IMMEDIATELY!
                    const float sideU = (nextRng01() - 0.5f) * 0.006f;
                    addCreampieFlowSplat(rec, phys::CumZone::Vulva, sideU, -0.010f, 0.0f,
                                         gSide * 0.3f, -1.0f, 0.0074f, 1.65f * str, 0.75f);
                    addCreampieFlowSplat(rec, phys::CumZone::Perineum, sideU * 0.8f, 0.046f, 0.0f,
                                         gSide * 0.25f, -1.0f, 0.0072f, 1.75f * str, 0.95f);
                    rec.cum.addDeposit(phys::CumZone::Perineum, 0.52f * str, cfgCumDurationSec_);
                } else if (isDoggy) {
                    // Doggy / Hands-and-Knees: ooze along vulvar cleft (+B) + inner-lower thigh cylinder right beside vulva!
                    addCreampieFlowSplat(rec, phys::CumZone::Vulva, 0.0f, 0.005f, 0.0f,
                                         gSide * 0.3f, +1.0f, 0.0070f, 1.35f * str, 0.85f);
                    const phys::CumZone thighZ = (gSide >= 0.0f) ? phys::CumZone::RightThigh : phys::CumZone::Thighs;
                    spawnDoggyInnerThigh(thighZ, 0.095f, 0.24f, 0.0066f, 1.55f * str, 0.85f);
                    rec.cum.addDeposit(thighZ, 0.48f * str, cfgCumDurationSec_);
                } else {
                    // Standing / Bent-Over Standing / Cowgirl: ooze straight down TRUE MEDIAL inner thigh between legs!
                    const phys::CumZone firstThigh = (gSide < -0.08f) ? phys::CumZone::Thighs
                                                   : (gSide >  0.08f) ? phys::CumZone::RightThigh
                                                   : ((nextRng01() > 0.5f) ? phys::CumZone::Thighs : phys::CumZone::RightThigh);
                    const float tSign = (firstThigh == phys::CumZone::Thighs) ? -1.0f : 1.0f;
                    const float antT  = (0.006f + (nextRng01() - 0.5f) * 0.006f) * tSign;
                    const float tlt   = 0.14f * tSign;
                    addCreampieFlowSplat(rec, firstThigh, antT, 0.085f, 0.0f,
                                         0.0f, -1.0f, 0.0072f, 2.05f * str, 0.90f, tlt);
                    logThighDiag(firstThigh, antT, 0.085f, tlt);
                    rec.cum.addDeposit(firstThigh, 0.50f * str, cfgCumDurationSec_);
                }
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.22f);
                cp.nextWaveSec  = cp.elapsedSec + (isPlugged ? 1.65f : 0.95f);
            } else if (cp.wavesSpawned == 2) {
                // Wave 2: Secondary pose-aware stream (Secondary Perineum wrap in Supine / Opposite inner thigh in Standing & Doggy)
                if (isSupine) {
                    const float sideU = (nextRng01() > 0.5f ? 0.011f : -0.011f);
                    addCreampieFlowSplat(rec, phys::CumZone::Perineum, sideU, 0.036f, 0.0f,
                                         gSide * 0.25f, -1.0f, 0.0062f, 1.45f * str, 1.00f);
                    rec.cum.addDeposit(phys::CumZone::Perineum, 0.42f * str, cfgCumDurationSec_);
                } else if (isDoggy) {
                    const phys::CumZone otherThigh = (gSide >= 0.0f) ? phys::CumZone::Thighs : phys::CumZone::RightThigh;
                    spawnDoggyInnerThigh(otherThigh, 0.092f, 0.22f, 0.0062f, 1.45f * str, 0.95f);
                    rec.cum.addDeposit(otherThigh, 0.44f * str, cfgCumDurationSec_);
                } else if (!isSideLie) {
                    const bool leftHas = std::any_of(rec.splats.begin(), rec.splats.end(), [](const SkinSplat3D& s) {
                        return s.zone == phys::CumZone::Thighs && (s.flags & ocum_gfx::kFluidFlagCreampieFlow) != 0u;
                    });
                    const phys::CumZone otherThigh = leftHas ? phys::CumZone::RightThigh : phys::CumZone::Thighs;
                    const float tSign = (otherThigh == phys::CumZone::Thighs) ? -1.0f : 1.0f;
                    const float antT  = (0.005f + (nextRng01() - 0.5f) * 0.006f) * tSign;
                    const float tlt   = 0.12f * tSign;
                    addCreampieFlowSplat(rec, otherThigh, antT, 0.080f, 0.0f,
                                         0.0f, -1.0f, 0.0066f, 1.75f * str, 1.00f, tlt);
                    logThighDiag(otherThigh, antT, 0.080f, tlt);
                    rec.cum.addDeposit(otherThigh, 0.42f * str, cfgCumDurationSec_);
                } else {
                    const phys::CumZone lowThigh = (gSide > 0.0f) ? phys::CumZone::RightThigh : phys::CumZone::Thighs;
                    const float tSign = (lowThigh == phys::CumZone::Thighs) ? -1.0f : 1.0f;
                    addCreampieFlowSplat(rec, lowThigh, -0.010f * tSign, 0.082f, 0.0f,
                                         -0.20f * tSign, -1.0f, 0.0064f, 1.65f * str, 1.00f, -0.18f * tSign);
                }
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.20f);
                cp.nextWaveSec  = cp.elapsedSec + (isPlugged ? 2.40f : 1.75f);
            } else {
                // Wave 3..4: Late lingering secondary bead / withdrawal overflow trickle
                if (isSupine) {
                    const float sideU = (cp.wavesSpawned == 3 ? 0.013f : -0.013f);
                    addCreampieFlowSplat(rec, phys::CumZone::Vulva, sideU, -0.008f, 0.0f,
                                         sideU * 8.0f, -1.0f, 0.0054f, 1.15f * str, 1.15f);
                } else if (isDoggy) {
                    const phys::CumZone tz = (cp.wavesSpawned == 3) ? phys::CumZone::Thighs : phys::CumZone::RightThigh;
                    spawnDoggyInnerThigh(tz, 0.078f, 0.20f, 0.0054f, 1.25f * str, 1.10f);
                } else {
                    const phys::CumZone tz = (cp.wavesSpawned == 3) ? phys::CumZone::Thighs : phys::CumZone::RightThigh;
                    const float tSign = (tz == phys::CumZone::Thighs) ? -1.0f : 1.0f;
                    const float tOff  = 0.006f * tSign;
                    const float bOff  = 0.062f;
                    addCreampieFlowSplat(rec, tz, tOff, bOff, 0.0f,
                                         0.0f, -1.0f, 0.0056f, 1.40f * str, 1.15f, 0.14f * tSign);
                }
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.16f);
                cp.nextWaveSec  = cp.elapsedSec + 3.00f;
            }
            ++cp.wavesSpawned;
        }

        // Dynamic IRL Viscoelastic Hanging Vulvar Drop -> Elasto-Capillary Spinnbarkeit Filament + BOAS
        // -> Pinch-Off (or Floor Bridge Contact!) -> Elastic Upper-Strand Recoil + Falling Oscillating Drop!
        // Ground Z & normal (cp.hangGroundZ / cp.hangGroundNorm) are refreshed every 0.45s on scriptMain outside fluidMtx_.
        const float downPull = std::max(gOut, gAnt * 0.80f);
        const bool  canHang  = !isPlugged && !isSupine && downPull > 0.22f && cp.elapsedSec > 0.35f;

        if (canHang && (cp.reservoirVol > 0.08f || cp.hangPhase == HangStretching || cp.hangPhase == HangRecoiling)) {
            // Live attachment anchor flush at the exposed lower labial rim so filament hangs cleanly in view!
            cp.hangWorldTop[0] = zpVulva.pos.x + zpVulva.right.x * cp.hangSideU + zpVulva.up.x * cp.hangFwdV + zpVulva.fwd.x * 0.011f;
            cp.hangWorldTop[1] = zpVulva.pos.y + zpVulva.right.y * cp.hangSideU + zpVulva.up.y * cp.hangFwdV + zpVulva.fwd.y * 0.011f;
            cp.hangWorldTop[2] = zpVulva.pos.z + zpVulva.right.z * cp.hangSideU + zpVulva.up.z * cp.hangFwdV + zpVulva.fwd.z * 0.011f;

            const float strScale = std::clamp(cfgCumStrength_, 0.55f, 1.65f);
            auto detachViscoDrop = [&](float initVz, bool spawnSatellite) {
                if (droplets_.size() >= 115) droplets_.erase(droplets_.begin());
                BallisticDroplet3D drop{};
                drop.pos[0] = drop.prevPos[0] = cp.hangWorldTip[0];
                drop.pos[1] = drop.prevPos[1] = cp.hangWorldTip[1];
                drop.pos[2] = drop.prevPos[2] = cp.hangWorldTip[2];
                drop.vel[0] = std::clamp(cp.hangTipVel[0] * 0.65f, -0.35f, 0.35f) + (nextRng01() - 0.5f) * 0.03f;
                drop.vel[1] = std::clamp(cp.hangTipVel[1] * 0.65f, -0.35f, 0.35f) + (nextRng01() - 0.5f) * 0.03f;
                drop.vel[2] = initVz;
                drop.targetPed       = rec.ped;
                drop.hasTarget       = true;
                drop.fromVulvaDrip   = true;
                drop.viscoRecoil     = true;
                drop.groundZ         = cp.hangGroundZ;
                std::memcpy(drop.groundNorm, cp.hangGroundNorm, 12);
                drop.emitterActorIdx = -1;
                drop.streamId        = 0u;
                drop.segIdx          = 0;
                drop.delaySec        = 0.0f;
                drop.radius          = std::clamp(cp.hangBulbRadM * 0.96f, 0.0056f, 0.0072f);
                drop.age             = 0.0f;
                drop.maxLife         = 1.25f;
                drop.seed            = nextRng01() * 100.0f;
                droplets_.push_back(drop);

                // Optional glossy BOAS satellite droplet pinched off right behind the primary bulb!
                if (spawnSatellite && droplets_.size() < 115) {
                    BallisticDroplet3D sat = drop;
                    sat.pos[2] = sat.prevPos[2] = cp.hangWorldTip[2] + 0.020f;
                    sat.vel[2] = initVz * 0.55f;
                    sat.radius = 0.0030f + 0.0008f * nextRng01();
                    sat.seed   = nextRng01() * 100.0f;
                    droplets_.push_back(sat);
                }
            };

            if (cp.hangPhase == HangIdle) {
                cp.hangVisible = false;
                cp.hangIdleRemSec -= dt;
                if (cp.hangIdleRemSec <= 0.0f && cp.reservoirVol > 0.08f) {
                    cp.hangPhase       = HangAccumulating;
                    cp.hangPhaseT      = 0.0f;
                    cp.hangCurLenM     = 0.007f;
                    cp.hangSideU       = (nextRng01() - 0.5f) * 0.008f;
                    cp.hangFwdV        = isDoggy ? (0.012f + 0.008f * nextRng01()) : ((nextRng01() - 0.5f) * 0.010f);
                    // Realistic viscoelastic spinnbarkeit stretch: 7.5 .. 12.2 cm (longer when fresh/thick!)
                    const float freshBonus = std::clamp(cp.reservoirVol * 0.018f, 0.0f, 0.028f);
                    cp.hangRuptureLenM = 0.075f + 0.032f * nextRng01() + freshBonus;
                    cp.hangBulbRadM    = 0.0034f;
                    cp.hangSeed        = nextRng01() * 100.0f;
                    cp.hangInitTip     = false;
                    cp.hangTipVel[0]   = cp.hangTipVel[1] = cp.hangTipVel[2] = 0.0f;
                }
            } else if (cp.hangPhase == HangAccumulating) {
                // Stage 1: Slow pooling & meniscus swelling under surface tension (~0.85..1.15s)
                cp.hangVisible = true;
                const float accumRate = (0.85f + 0.28f * downPull) * flowRate * std::clamp(0.75f + 0.25f * strScale, 0.6f, 1.35f);
                cp.hangPhaseT += accumRate * dt;
                const float t01 = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float ease = t01 * t01 * (3.0f - 2.0f * t01);
                cp.hangCurLenM  = 0.007f + 0.017f * ease;
                cp.hangBulbRadM = 0.0034f + 0.0032f * std::sqrt(t01);
                cp.hangWorldTip[0] = cp.hangWorldTop[0];
                cp.hangWorldTip[1] = cp.hangWorldTop[1];
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                cp.hangInitTip = true;

                if (cp.hangPhaseT >= 1.0f) {
                    cp.hangPhase  = HangStretching;
                    cp.hangPhaseT = 0.0f;
                }
            } else if (cp.hangPhase == HangStretching) {
                // Stage 2: Elasto-capillary viscoelastic stretching filament + BOAS pearls + damped 3D pendulum sway (~1.35s)!
                cp.hangVisible = true;
                const float stretchRate = (0.64f + 0.24f * downPull) * flowRate;
                cp.hangPhaseT += stretchRate * dt;
                const float s01  = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float ease = s01 * s01 * (0.45f + 0.55f * s01);
                cp.hangCurLenM   = 0.024f + (cp.hangRuptureLenM - 0.024f) * ease;
                cp.hangBulbRadM  = 0.0064f + 0.0010f * std::sin(s01 * phys::kPi * 0.65f);

                if (!cp.hangInitTip) {
                    cp.hangWorldTip[0] = cp.hangWorldTop[0];
                    cp.hangWorldTip[1] = cp.hangWorldTop[1];
                    cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                    cp.hangInitTip = true;
                }
                // Damped 3D pendulum inertia on horizontal XY so hip movement sways the viscoelastic filament organically!
                const float tgtX = cp.hangWorldTop[0];
                const float tgtY = cp.hangWorldTop[1];
                const float ax   = (tgtX - cp.hangWorldTip[0]) * 30.0f - cp.hangTipVel[0] * 7.5f;
                const float ay   = (tgtY - cp.hangWorldTip[1]) * 30.0f - cp.hangTipVel[1] * 7.5f;
                const float prevTipZ = cp.hangWorldTip[2];
                cp.hangTipVel[0] += ax * dt;
                cp.hangTipVel[1] += ay * dt;
                cp.hangWorldTip[0] += cp.hangTipVel[0] * dt;
                cp.hangWorldTip[1] += cp.hangTipVel[1] * dt;
                // Clamp max lateral sway so filament never detaches unrealistically sideways
                const float dxS = cp.hangWorldTip[0] - tgtX;
                const float dyS = cp.hangWorldTip[1] - tgtY;
                const float maxSway = std::min(cp.hangCurLenM * 0.38f, 0.032f);
                const float sLen = std::sqrt(dxS * dxS + dyS * dyS);
                if (sLen > maxSway && sLen > 1e-5f) {
                    cp.hangWorldTip[0] = tgtX + dxS * (maxSway / sLen);
                    cp.hangWorldTip[1] = tgtY + dyS * (maxSway / sLen);
                }
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                cp.hangTipVel[2]   = (dt > 1e-4f) ? std::clamp((cp.hangWorldTip[2] - prevTipZ) / dt, -1.2f, 0.4f) : -0.18f;

                // Smooth catenary/bowed midpoint at 74% down the strand (separates glassy thread from heavy bulb!)
                const float midFrac = 0.74f;
                cp.hangWorldMid[0] = cp.hangWorldTop[0] + (cp.hangWorldTip[0] - cp.hangWorldTop[0]) * (midFrac * 0.85f);
                cp.hangWorldMid[1] = cp.hangWorldTop[1] + (cp.hangWorldTip[1] - cp.hangWorldTop[1]) * (midFrac * 0.85f);
                cp.hangWorldMid[2] = cp.hangWorldTop[2] + (cp.hangWorldTip[2] - cp.hangWorldTop[2]) * midFrac;

                // Check early contact bridge to floor OR full elasto-capillary rupture!
                const bool touchedFloor = (cp.hangGroundZ > -9000.0f && cp.hangWorldTip[2] <= cp.hangGroundZ + 0.015f);
                if (touchedFloor || cp.hangPhaseT >= 1.0f) {
                    if (touchedFloor) {
                        const float hitP[3] = {cp.hangWorldTip[0], cp.hangWorldTip[1], cp.hangGroundZ};
                        addOrMergeGroundPuddle(hitP, cp.hangGroundNorm, cp.hangBulbRadM);
                    } else {
                        const float dropVz = std::min(-0.28f, cp.hangTipVel[2] - 0.14f);
                        detachViscoDrop(dropVz, nextRng01() < 0.60f);
                    }
                    // Stage 3 trigger: severed upper filament snaps elastically back UP toward vulva!
                    cp.hangRecoilStartLenM = std::clamp(cp.hangCurLenM * 0.46f, 0.014f, 0.058f);
                    cp.hangPhase           = HangRecoiling;
                    cp.hangPhaseT          = 0.0f;
                    cp.dropsPinched       += 1;
                    cp.reservoirVol        = std::max(0.0f, cp.reservoirVol - 0.11f);
                }
            } else if (cp.hangPhase == HangRecoiling) {
                // Stage 3: Viscoelastic upper-strand recoil snapping back into vulva over ~0.38s!
                cp.hangVisible = true;
                cp.hangPhaseT += 2.65f * dt;
                const float r01 = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float snap = std::max(0.0f, std::exp(-r01 * 4.8f) * std::cos(r01 * 4.4f));
                cp.hangCurLenM = 0.005f + (cp.hangRecoilStartLenM - 0.005f) * snap;
                const float dampXY = std::exp(-14.0f * dt);
                cp.hangWorldTip[0] = cp.hangWorldTop[0] + (cp.hangWorldTip[0] - cp.hangWorldTop[0]) * dampXY;
                cp.hangWorldTip[1] = cp.hangWorldTop[1] + (cp.hangWorldTip[1] - cp.hangWorldTop[1]) * dampXY;
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;

                if (cp.hangPhaseT >= 1.0f) {
                    cp.hangPhase = HangIdle;
                    // Shorter pauses early when reservoir is full; naturally longer intervals as it empties!
                    const float emptySlowdown = std::clamp(0.95f - cp.reservoirVol * 0.35f, 0.28f, 0.95f);
                    cp.hangIdleRemSec = emptySlowdown * (0.45f + 0.40f * nextRng01());
                    cp.hangVisible = false;
                }
            }
        } else {
            cp.hangVisible = false;
            cp.hangPhase   = HangIdle;
            cp.hangPhaseT  = 0.0f;
            cp.hangCurLenM = 0.0f;
            cp.hangInitTip = false;
        }
    }

    // Continuous pose-aware internal ANAL creampie physics (anchored at exact kAnalSite inside CumZone::Perineum!):
    //   - Never spawns anything on the anterior Vulva!
    //   - Adapts dynamically to live 3D gravity across Doggy, Standing/ReverseCowgirl & Supine/Missionary.
    //   - Forms real 3D viscoelastic hanging filament + BOAS pearls + recoil + falling drops + floor puddles right from kAnalSite!
    template <typename QueryZoneFn>
    void stepAnalCreampie(PedPhysRecord& rec, float dt, bool inScene, QueryZoneFn&& queryZone) {
        auto& cp = rec.analCreampie;
        if (!cp.active) return;

        cp.elapsedSec += dt;
        if (cp.elapsedSec > cfgCumDurationSec_ || (cp.reservoirVol <= 0.01f && !cp.hangVisible && cp.elapsedSec > 25.0f)) {
            cp.active      = false;
            cp.hangVisible = false;
            return;
        }

        ZonePoseInfo zpPeri{};
        if (!queryZone(rec.ped, static_cast<int>(phys::CumZone::Perineum), zpPeri)) {
            cp.hangVisible = false;
            return;
        }

        // Exact kAnalSite = (0, -0.085, -0.020) projected into CumZone::Perineum (center (-0.058, -0.046)):
        // anchorB = -0.0375m along Perineum.up (+B points anteriorly toward Vulva, -B posteriorly into gluteal cleft).
        constexpr float kAnalAnchorB = -0.0375f;

        float curDepth01 = 0.0f;
        bool  isPlugged  = false;
        if (inScene && cp.emitterActorIdx >= 0 && cp.emitterActorIdx < ppa::kMaxActors) {
            ppa::PenisTipTelemetry tip{};
            if (ppa::readPenisTip(cp.emitterActorIdx, tip) && tip.valid && tip.isPenetrating) {
                curDepth01 = std::clamp(tip.depth01, 0.0f, 1.0f);
                isPlugged  = (curDepth01 > 0.62f);
            }
        }
        if (!cp.unpluggedSurge && cp.elapsedSec > 0.65f &&
            ((cp.prevDepth01 > 0.45f && curDepth01 < 0.32f) || !inScene)) {
            cp.unpluggedSurge = true;
            cp.nextWaveSec    = std::min(cp.nextWaveSec, cp.elapsedSec + 0.18f);
            cp.reservoirVol   = std::min(3.0f, cp.reservoirVol + 0.26f * cfgCumStrength_);
        }
        cp.prevDepth01 = curDepth01;

        const float flowRate = isPlugged ? 0.42f : 1.0f;

        // Gravity (0,0,-1) projected into live Perineum frame:
        //   gOut         = -fwd.z   (>0: gravity pulls straight OUT of anal opening -> Standing/Supine)
        //   gTowardVulva = -up.z    (>0: gravity pulls down along +B across perineum -> Doggy/Standing; <0: down gluteal cleft -> Supine)
        //   gSide        = -right.z (>0: Right thigh/glute, <0: Left thigh/glute)
        const float gOut         = -zpPeri.fwd.z;
        const float gTowardVulva = -zpPeri.up.z;
        const float gSide        = -zpPeri.right.z;

        const bool wasSupine = (cp.lastPoseMode == 1);
        const bool wasDoggy  = (cp.lastPoseMode == 2);
        const bool isSupine  = wasSupine ? (gTowardVulva < -0.10f) : (gTowardVulva < -0.24f);
        const bool isDoggy   = !isSupine && (wasDoggy ? (gOut < 0.12f && gTowardVulva > 0.35f) : (gOut < 0.0f && gTowardVulva > 0.50f));
        const int  curPoseMode = isSupine ? 1 : (isDoggy ? 2 : 3);
        if (cp.lastPoseMode != 0 && curPoseMode != cp.lastPoseMode && cp.reservoirVol > 0.10f &&
            (cp.elapsedSec - cp.lastPoseSwitchSec) > 3.0f && cp.poseReroutes < 2) {
            cp.wavesSpawned      = std::min(cp.wavesSpawned, 1);
            cp.nextWaveSec       = std::min(cp.nextWaveSec, cp.elapsedSec + 0.35f);
            cp.lastPoseSwitchSec = cp.elapsedSec;
            cp.poseReroutes     += 1;
        }
        cp.lastPoseMode = curPoseMode;

        // Staged organic anal creampie outflow waves starting strictly at kAnalSite (Perineum anchorB = -0.0375m)
        if (cp.reservoirVol > 0.08f && cp.elapsedSec >= cp.nextWaveSec && cp.wavesSpawned < 4) {
            const float str = std::clamp(cfgCumStrength_, 0.35f, 2.0f);
            if (cp.wavesSpawned == 0) {
                // Wave 0: Glossy translucent anal rim pool centered strictly at kAnalSite (ZERO anterior Vulva splat!)
                addCreampiePoolSplat(rec, phys::CumZone::Perineum, 0.0f, kAnalAnchorB, 0.0f,
                                     0.0086f * std::clamp(0.85f + 0.15f * str, 0.8f, 1.25f),
                                     0.018f, 1.05f, 0.95f);
                cp.nextWaveSec = cp.elapsedSec + (isPlugged ? 0.95f : 0.55f);
            } else if (cp.wavesSpawned == 1) {
                // Wave 1: Primary gravity rivulet from anal opening along Perineum/gluteal cleft
                const float dirB = isSupine ? -1.0f : +1.0f;
                const float sideU = (nextRng01() - 0.5f) * 0.006f;
                addCreampieFlowSplat(rec, phys::CumZone::Perineum, sideU, kAnalAnchorB + dirB * 0.004f, 0.0f,
                                     gSide * 0.30f, dirB, 0.0068f, 1.65f * str, 0.85f);
                rec.cum.addDeposit(phys::CumZone::Perineum, 0.50f * str, cfgCumDurationSec_);
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.22f);
                cp.nextWaveSec  = cp.elapsedSec + (isPlugged ? 1.65f : 0.95f);
            } else if (cp.wavesSpawned == 2) {
                // Wave 2: Secondary trickle (gluteal cleft flank in Supine, or rear-medial inner thigh in Standing/Doggy)
                if (isSupine) {
                    const float sideU = (nextRng01() > 0.5f ? 0.011f : -0.011f);
                    addCreampieFlowSplat(rec, phys::CumZone::Perineum, sideU, kAnalAnchorB - 0.004f, 0.0f,
                                         gSide * 0.25f, -1.0f, 0.0058f, 1.35f * str, 1.00f);
                } else {
                    const phys::CumZone tz = (gSide >= 0.0f) ? phys::CumZone::RightThigh : phys::CumZone::Thighs;
                    const float tSign = (tz == phys::CumZone::Thighs) ? -1.0f : 1.0f;
                    // Negative tSign tilts slightly toward POSTERIOR medial thigh (under buttocks, never front pubis!)
                    addCreampieFlowSplat(rec, tz, -0.014f * tSign, 0.072f, 0.0f,
                                         0.0f, -1.0f, 0.0062f, 1.55f * str, 1.00f, -0.18f * tSign);
                    rec.cum.addDeposit(tz, 0.42f * str, cfgCumDurationSec_);
                }
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.18f);
                cp.nextWaveSec  = cp.elapsedSec + (isPlugged ? 2.40f : 1.75f);
            } else {
                const float sideU = (nextRng01() > 0.5f ? 0.010f : -0.010f);
                const float dirB  = isSupine ? -1.0f : +1.0f;
                addCreampieFlowSplat(rec, phys::CumZone::Perineum, sideU, kAnalAnchorB + dirB * 0.006f, 0.0f,
                                     sideU * 6.0f, dirB, 0.0054f, 1.20f * str, 1.15f);
                cp.reservoirVol = std::max(0.0f, cp.reservoirVol - 0.15f);
                cp.nextWaveSec  = cp.elapsedSec + 3.00f;
            }
            ++cp.wavesSpawned;
        }

        // Dynamic 3D Viscoelastic Hanging Anal Filament + BOAS Pearls + Elastic Recoil + Falling Drops + Floor Puddles!
        // Ground Z & normal (cp.hangGroundZ / cp.hangGroundNorm) are refreshed every 0.45s on scriptMain outside fluidMtx_.
        const float downPull = std::max(gOut, gTowardVulva * 0.85f);
        const bool  canHang  = !isPlugged && !isSupine && downPull > 0.22f && cp.elapsedSec > 0.35f;

        // Live world coordinates of anal rim (kAnalSite + 12mm outward along Perineum.fwd)
        const float analPos[3] = {
            zpPeri.pos.x + zpPeri.right.x * cp.hangSideU + zpPeri.up.x * (kAnalAnchorB + cp.hangFwdV) + zpPeri.fwd.x * 0.012f,
            zpPeri.pos.y + zpPeri.right.y * cp.hangSideU + zpPeri.up.y * (kAnalAnchorB + cp.hangFwdV) + zpPeri.fwd.y * 0.012f,
            zpPeri.pos.z + zpPeri.right.z * cp.hangSideU + zpPeri.up.z * (kAnalAnchorB + cp.hangFwdV) + zpPeri.fwd.z * 0.012f,
        };

        if (canHang && (cp.reservoirVol > 0.08f || cp.hangPhase == HangStretching || cp.hangPhase == HangRecoiling)) {
            cp.hangWorldTop[0] = analPos[0];
            cp.hangWorldTop[1] = analPos[1];
            cp.hangWorldTop[2] = analPos[2];

            const float strScale = std::clamp(cfgCumStrength_, 0.55f, 1.65f);
            auto detachAnalDrop = [&](float initVz, bool spawnSatellite) {
                if (droplets_.size() >= 115) droplets_.erase(droplets_.begin());
                BallisticDroplet3D drop{};
                drop.pos[0] = drop.prevPos[0] = cp.hangWorldTip[0];
                drop.pos[1] = drop.prevPos[1] = cp.hangWorldTip[1];
                drop.pos[2] = drop.prevPos[2] = cp.hangWorldTip[2];
                drop.vel[0] = std::clamp(cp.hangTipVel[0] * 0.65f, -0.35f, 0.35f) + (nextRng01() - 0.5f) * 0.03f;
                drop.vel[1] = std::clamp(cp.hangTipVel[1] * 0.65f, -0.35f, 0.35f) + (nextRng01() - 0.5f) * 0.03f;
                drop.vel[2] = initVz;
                drop.targetPed       = rec.ped;
                drop.hasTarget       = true;
                drop.fromVulvaDrip   = true;
                drop.viscoRecoil     = true;
                drop.groundZ         = cp.hangGroundZ;
                std::memcpy(drop.groundNorm, cp.hangGroundNorm, 12);
                drop.emitterActorIdx = -1;
                drop.streamId        = 0u;
                drop.segIdx          = 0;
                drop.delaySec        = 0.0f;
                drop.radius          = std::clamp(cp.hangBulbRadM * 0.96f, 0.0054f, 0.0070f);
                drop.age             = 0.0f;
                drop.maxLife         = 1.25f;
                drop.seed            = nextRng01() * 100.0f;
                droplets_.push_back(drop);

                if (spawnSatellite && droplets_.size() < 115) {
                    BallisticDroplet3D sat = drop;
                    sat.pos[2] = sat.prevPos[2] = cp.hangWorldTip[2] + 0.020f;
                    sat.vel[2] = initVz * 0.55f;
                    sat.radius = 0.0030f + 0.0008f * nextRng01();
                    sat.seed   = nextRng01() * 100.0f;
                    droplets_.push_back(sat);
                }
            };

            if (cp.hangPhase == HangIdle) {
                cp.hangVisible = false;
                cp.hangIdleRemSec -= dt;
                if (cp.hangIdleRemSec <= 0.0f && cp.reservoirVol > 0.08f) {
                    cp.hangPhase       = HangAccumulating;
                    cp.hangPhaseT      = 0.0f;
                    cp.hangCurLenM     = 0.007f;
                    cp.hangSideU       = (nextRng01() - 0.5f) * 0.006f;
                    cp.hangFwdV        = isDoggy ? (0.008f + 0.006f * nextRng01()) : ((nextRng01() - 0.5f) * 0.006f);
                    const float freshBonus = std::clamp(cp.reservoirVol * 0.016f, 0.0f, 0.024f);
                    cp.hangRuptureLenM = 0.072f + 0.030f * nextRng01() + freshBonus;
                    cp.hangBulbRadM    = 0.0034f;
                    cp.hangSeed        = nextRng01() * 100.0f;
                    cp.hangInitTip     = false;
                    cp.hangTipVel[0]   = cp.hangTipVel[1] = cp.hangTipVel[2] = 0.0f;
                }
            } else if (cp.hangPhase == HangAccumulating) {
                cp.hangVisible = true;
                const float accumRate = (0.85f + 0.28f * downPull) * flowRate * std::clamp(0.75f + 0.25f * strScale, 0.6f, 1.35f);
                cp.hangPhaseT += accumRate * dt;
                const float t01 = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float ease = t01 * t01 * (3.0f - 2.0f * t01);
                cp.hangCurLenM  = 0.007f + 0.017f * ease;
                cp.hangBulbRadM = 0.0034f + 0.0031f * std::sqrt(t01);
                cp.hangWorldTip[0] = cp.hangWorldTop[0];
                cp.hangWorldTip[1] = cp.hangWorldTop[1];
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                cp.hangInitTip = true;
                if (cp.hangPhaseT >= 1.0f) {
                    cp.hangPhase  = HangStretching;
                    cp.hangPhaseT = 0.0f;
                }
            } else if (cp.hangPhase == HangStretching) {
                cp.hangVisible = true;
                const float stretchRate = (0.64f + 0.24f * downPull) * flowRate;
                cp.hangPhaseT += stretchRate * dt;
                const float s01  = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float ease = s01 * s01 * (0.45f + 0.55f * s01);
                cp.hangCurLenM   = 0.024f + (cp.hangRuptureLenM - 0.024f) * ease;
                cp.hangBulbRadM  = 0.0062f + 0.0010f * std::sin(s01 * phys::kPi * 0.65f);
                if (!cp.hangInitTip) {
                    cp.hangWorldTip[0] = cp.hangWorldTop[0];
                    cp.hangWorldTip[1] = cp.hangWorldTop[1];
                    cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                    cp.hangInitTip = true;
                }
                const float tgtX = cp.hangWorldTop[0];
                const float tgtY = cp.hangWorldTop[1];
                const float ax   = (tgtX - cp.hangWorldTip[0]) * 30.0f - cp.hangTipVel[0] * 7.5f;
                const float ay   = (tgtY - cp.hangWorldTip[1]) * 30.0f - cp.hangTipVel[1] * 7.5f;
                const float prevTipZ = cp.hangWorldTip[2];
                cp.hangTipVel[0] += ax * dt;
                cp.hangTipVel[1] += ay * dt;
                cp.hangWorldTip[0] += cp.hangTipVel[0] * dt;
                cp.hangWorldTip[1] += cp.hangTipVel[1] * dt;
                const float dxS = cp.hangWorldTip[0] - tgtX;
                const float dyS = cp.hangWorldTip[1] - tgtY;
                const float maxSway = std::min(cp.hangCurLenM * 0.38f, 0.032f);
                const float sLen = std::sqrt(dxS * dxS + dyS * dyS);
                if (sLen > maxSway && sLen > 1e-5f) {
                    cp.hangWorldTip[0] = tgtX + dxS * (maxSway / sLen);
                    cp.hangWorldTip[1] = tgtY + dyS * (maxSway / sLen);
                }
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                cp.hangTipVel[2]   = (dt > 1e-4f) ? std::clamp((cp.hangWorldTip[2] - prevTipZ) / dt, -1.2f, 0.4f) : -0.18f;

                const float midFrac = 0.74f;
                cp.hangWorldMid[0] = cp.hangWorldTop[0] + (cp.hangWorldTip[0] - cp.hangWorldTop[0]) * (midFrac * 0.85f);
                cp.hangWorldMid[1] = cp.hangWorldTop[1] + (cp.hangWorldTip[1] - cp.hangWorldTop[1]) * (midFrac * 0.85f);
                cp.hangWorldMid[2] = cp.hangWorldTop[2] + (cp.hangWorldTip[2] - cp.hangWorldTop[2]) * midFrac;

                const bool touchedFloor = (cp.hangGroundZ > -9000.0f && cp.hangWorldTip[2] <= cp.hangGroundZ + 0.015f);
                if (touchedFloor || cp.hangPhaseT >= 1.0f) {
                    if (touchedFloor) {
                        const float hitP[3] = {cp.hangWorldTip[0], cp.hangWorldTip[1], cp.hangGroundZ};
                        addOrMergeGroundPuddle(hitP, cp.hangGroundNorm, cp.hangBulbRadM);
                    } else {
                        const float dropVz = std::min(-0.28f, cp.hangTipVel[2] - 0.14f);
                        detachAnalDrop(dropVz, nextRng01() < 0.60f);
                    }
                    cp.hangRecoilStartLenM = std::clamp(cp.hangCurLenM * 0.46f, 0.014f, 0.058f);
                    cp.hangPhase           = HangRecoiling;
                    cp.hangPhaseT          = 0.0f;
                    cp.dropsPinched       += 1;
                    cp.reservoirVol        = std::max(0.0f, cp.reservoirVol - 0.11f);
                }
            } else if (cp.hangPhase == HangRecoiling) {
                cp.hangVisible = true;
                cp.hangPhaseT += 2.65f * dt;
                const float r01 = std::clamp(cp.hangPhaseT, 0.0f, 1.0f);
                const float snap = std::max(0.0f, std::exp(-r01 * 4.8f) * std::cos(r01 * 4.4f));
                cp.hangCurLenM = 0.005f + (cp.hangRecoilStartLenM - 0.005f) * snap;
                const float dampXY = std::exp(-14.0f * dt);
                cp.hangWorldTip[0] = cp.hangWorldTop[0] + (cp.hangWorldTip[0] - cp.hangWorldTop[0]) * dampXY;
                cp.hangWorldTip[1] = cp.hangWorldTop[1] + (cp.hangWorldTip[1] - cp.hangWorldTop[1]) * dampXY;
                cp.hangWorldTip[2] = cp.hangWorldTop[2] - cp.hangCurLenM;
                if (cp.hangPhaseT >= 1.0f) {
                    cp.hangPhase = HangIdle;
                    const float emptySlowdown = std::clamp(0.95f - cp.reservoirVol * 0.35f, 0.28f, 0.95f);
                    cp.hangIdleRemSec = emptySlowdown * (0.45f + 0.40f * nextRng01());
                    cp.hangVisible = false;
                }
            }
        } else {
            cp.hangVisible = false;
            cp.hangPhase   = HangIdle;
            cp.hangPhaseT  = 0.0f;
            cp.hangCurLenM = 0.0f;
            cp.hangInitTip = false;
        }
    }

    void addRealImpactSplat(PedPhysRecord& rec, phys::CumZone zone,
                            float anchorT, float anchorB, float anchorN,
                            const float locT[3], const float locB[3], const float locN[3],
                            float dropRadM,
                            float splashDirU, float splashDirV,
                            float jawWeight, float curMouthOpen01,
                            float addedMass = 0.65f, uint32_t streamId = 0u) {
        const auto& zspec = kZoneSpecs_[static_cast<size_t>(zone)];
        const bool isHair = zspec.isHair;

        // 1. Extend sweeping curved Bezier ribbon if consecutive segments from the SAME stream land nearby on smooth skin!
        int zoneCount = 0;
        SkinSplat3D* nearest = nullptr;
        float nearestD2 = 1e9f;
        for (auto& ex : rec.splats) {
            if (ex.zone != zone) continue;
            ++zoneCount;
            const float dx = anchorT - ex.anchorT;
            const float dy = anchorB - ex.anchorB;
            const float dz = anchorN - ex.anchorN;
            const float d2 = dx*dx + dy*dy + dz*dz;
            const float dist = std::sqrt(d2);
            if (streamId != 0u && ex.streamId == streamId && dist < 0.085f && !isHair) {
                const float nAlign = locN[0]*ex.locN[0] + locN[1]*ex.locN[1] + locN[2]*ex.locN[2];
                if (nAlign > 0.68f && dist < 0.058f) {
                    const float lu = dx*ex.locT[0] + dy*ex.locT[1] + dz*ex.locT[2];
                    const float lv = dx*ex.locB[0] + dy*ex.locB[1] + dz*ex.locB[2];
                    const float newLen2 = lu*lu + lv*lv;
                    const float curLen2 = ex.p2U*ex.p2U + ex.p2V*ex.p2V;
                    ex.flags |= ocum_gfx::kFluidFlagHasRibbon;
                    // Only grow the sweeping Bezier ribbon — NEVER shrink an existing splash streak!
                    if (newLen2 > curLen2) {
                        ex.p1U = 0.5f * (ex.p0U + lu) + (nextRng01() - 0.5f) * 0.008f;
                        ex.p1V = 0.5f * (ex.p0V + lv) + (nextRng01() - 0.5f) * 0.007f;
                        ex.p2U = lu;
                        ex.p2V = lv;
                        ex.hx  = std::max(ex.hx, std::fabs(lu) + 0.034f);
                        ex.hy  = std::max(ex.hy, std::fabs(lv) + 0.038f);
                    }
                }
                ex.coreRadM = std::min(ex.coreRadM + 0.00045f, 0.0112f);
                ex.mass     = std::min(ex.mass + 0.16f * cfgCumStrength_, 2.6f);
                ex.initMass = std::max(ex.initMass, ex.mass);
                return;
            }
            if (d2 < nearestD2) {
                nearestD2 = d2;
                nearest   = &ex;
            }
        }

        // 2. Coalesce repeated hits onto the exact same spot -> builds fluid mass so heavy pools drip farther!
        const float mergeRad = isHair ? 0.028f : 0.019f;
        if (nearest && (nearestD2 < (mergeRad * mergeRad) || zoneCount >= 10)) {
            nearest->coreRadM  = std::min(nearest->coreRadM + 0.0009f, 0.0112f);
            nearest->intensity = std::min(nearest->intensity + 0.07f, 0.96f);
            nearest->mass      = std::min(nearest->mass + (streamId ? 0.30f : 0.10f) * cfgCumStrength_, 2.6f);
            nearest->initMass  = std::max(nearest->initMass, nearest->mass);
            return;
        }
        if (rec.splats.size() >= 64) {
            rec.splats.erase(rec.splats.begin());
        }

        SkinSplat3D s{};
        s.zone           = zone;
        s.anchorT        = anchorT;
        s.anchorB        = anchorB;
        s.anchorN        = anchorN;
        std::memcpy(s.locT, locT, 12);
        std::memcpy(s.locB, locB, 12);
        std::memcpy(s.locN, locN, 12);
        s.seed           = nextRng01() * 100.0f;
        s.streamId       = streamId;
        s.jawWeight      = jawWeight;
        s.spawnMouthOpen = curMouthOpen01;
        s.ageSec         = 0.0f;
        s.maxLifeSec     = cfgCumDurationSec_;
        s.intensity      = std::clamp(0.92f * cfgCumStrength_, 0.55f, 0.96f);

        if (isHair) {
            s.flags    = ocum_gfx::kFluidFlagHair;
            s.coreRadM = std::clamp(0.0042f + dropRadM * 0.45f, 0.0038f, 0.0068f);
            s.wetHalo  = 0.85f;
            s.mass     = 0.26f;
            s.initMass = s.mass;
            s.p0U = 0.0f; s.p0V = 0.016f;
            s.p1U = splashDirU * 0.008f; s.p1V = -0.026f;
            s.hx  = 0.026f; s.hy = 0.044f; s.hz = zspec.baseHz;
        } else if (streamId == 0u) {
            // Discrete satellite micro-droplet: pinned by capillary tension (ZERO drip!)
            s.flags    = ocum_gfx::kFluidFlagPool;
            s.coreRadM = std::clamp(0.0024f + dropRadM * 0.55f, 0.0022f, 0.0044f);
            s.wetHalo  = 0.52f;
            s.mass     = 0.18f;
            s.initMass = s.mass;
            s.p0U = 0.0f; s.p0V = 0.0f;
            s.p1U = splashDirU * 0.005f; s.p1V = splashDirV * 0.005f;
            s.hx  = 0.024f; s.hy = 0.026f;
            const bool deepZone = zspec.isCylinder ||
                                  zone == phys::CumZone::Chest || zone == phys::CumZone::Belly ||
                                  zone == phys::CumZone::Back  || zone == phys::CumZone::Buttocks ||
                                  zone == phys::CumZone::Pelvis;
            s.hz  = std::min(zspec.baseHz, deepZone ? 0.044f : (zone == phys::CumZone::Face ? 0.024f : 0.028f));
        } else {
            // Main arterial stream impact: lush whipped viscoelastic ribbon + coalesced pool + gravity rivulet!
            s.flags    = ocum_gfx::kFluidFlagHasRibbon | ocum_gfx::kFluidFlagPool | ocum_gfx::kFluidFlagHasDrip;
            s.coreRadM = std::clamp(0.0058f + dropRadM * 0.78f, 0.0058f, 0.0102f);
            s.wetHalo  = 0.62f;
            s.mass     = std::clamp((addedMass + 0.35f + 0.30f * nextRng01()) * cfgCumStrength_, 0.65f, 2.6f);
            s.initMass = s.mass;
            const float ribLen = 0.024f + 0.018f * nextRng01();
            const float bend   = (nextRng01() - 0.5f) * 0.014f;
            s.p0U = 0.0f; s.p0V = 0.0f;
            s.p1U = splashDirU * (ribLen * 0.52f) - splashDirV * bend;
            s.p1V = splashDirV * (ribLen * 0.52f) + splashDirU * bend;
            s.p2U = splashDirU * ribLen;
            s.p2V = splashDirV * ribLen;
            s.hx  = std::max(0.048f, std::fabs(s.p2U) + 0.032f);
            s.hy  = std::max(0.056f, std::fabs(s.p2V) + 0.036f);
            s.hz  = zspec.baseHz;
        }
        rec.splats.push_back(s);
    }

    PedPhysRecord& getOrCreate(Ped ped) {
        return records_[pedKey(ped)];
    }

    void logNativeSupportOnce() {
        if (loggedNativeSupport_) return;
        loggedNativeSupport_ = true;
        const auto sup = nat::queryPhysiologyNativeSupport();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[OStimGTA] Physiology natives: sweat=%d wetness=%d water=%d ptfx=%d pedDecal=%d worldDecal=%d blush=%d",
                      sup.sweat ? 1 : 0, sup.wetness ? 1 : 0, sup.water ? 1 : 0,
                      sup.ptfx ? 1 : 0, sup.pedDecal ? 1 : 0, sup.worldDecal ? 1 : 0,
                      sup.blush ? 1 : 0);
        logLine(buf);
        if (cfgEnableCumEffects_ && sup.ptfx) {
            ensurePtfxAssetRequested();
        }
    }

    void ensurePtfxAssetRequested() {
        if (ptfxRequested_) return;
        ptfxRequested_ = true;
        nat::requestNamedPtfxAssetHash(kPtfxAssetSaliva);
        nat::requestNamedPtfxAssetHash(kPtfxAssetSubstance);
        nat::requestNamedPtfxAssetHash(kPtfxAssetCodeCore);
    }

    void emitCumPtfxBurstLocked(Vector3 pos, const float dir[3], float scale, float decayFactor,
                                float groundZ, const float groundNorm[3],
                                int emitterActorIdx, int spurtOrdinal, Ped targetPed,
                                const ZonePoseInfo* recvFace,
                                const ZonePoseInfo* recvChest,
                                const ZonePoseInfo* recvBelly,
                                std::vector<std::string>& outLogs) {
        // Launch along `dir` (live MH_C_PenisTip axis) with real gravity, plus gentle symmetric ballistic
        // aim-assist when already aimed toward partner's face/chest/belly so streams don't miss or skew left!
        float dx = dir[0], dy = dir[1], dz = dir[2];
        const float dlen = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (dlen > 1e-4f) { dx /= dlen; dy /= dlen; dz /= dlen; }
        else              { dx = 0.0f; dy = 1.0f; dz = 0.15f; }

        auto nextRand01 = [&]() -> float {
            dropRng_ ^= dropRng_ << 13;
            dropRng_ ^= dropRng_ >> 17;
            dropRng_ ^= dropRng_ << 5;
            return static_cast<float>(dropRng_ & 0xFFFFu) / 65535.0f;
        };

        const uint32_t sid = nextStreamId_++;
        if (nextStreamId_ == 0u) nextStreamId_ = 1u;

        const float jetInt   = std::clamp(cfgCumJetIntensity_, 0.2f, 2.5f);
        const float decayClp = std::clamp(decayFactor, 0.35f, 1.0f);
        const float radScale = std::clamp(0.72f + 0.28f * jetInt, 0.72f, 1.48f) *
                               std::clamp(0.76f + 0.24f * std::max(cfgCumStrength_, scale), 0.65f, 1.35f);

        // 1. Continuous coherent 3D Volumetric Liquid Stream exiting straight out of the urethra along `dir`
        const int streamSegs = std::clamp(
            static_cast<int>(std::lround(14.0f * (0.65f + 0.35f * jetInt) * (0.72f + 0.28f * decayClp))), 8, 22);
        // Natural arterial ejection velocity scaling smoothly with OCum Jet Intensity (1.0x -> ~1.55..2.00 m/s on 1st shot)
        const float baseSpd = (1.55f + 0.45f * nextRand01()) *
                              (0.56f + 0.44f * decayClp) *
                              (0.48f + 0.52f * jetInt);

        // Symmetric ballistic aim-assist when urethra is in front of partner's face/chest/belly.
        // Eliminates off-axis misses and anim-induced left-side face bias by distributing spurts evenly L/R!
        const char* aimTag  = "none";
        int         aimIdx  = -1;
        float       aimOffR = 0.0f;
        float       aimCos  = 0.0f;
        float       aimW    = 0.0f;
        auto tryAimAssist = [&](const char* tag, const ZonePoseInfo* zp, float fwdOff, float upOff,
                                float maxDist, float minDot, float blendClose, float blendFar,
                                bool isFace) -> bool {
            if (!zp) return false;
            const float cx = zp->pos.x + zp->fwd.x * fwdOff + zp->up.x * upOff;
            const float cy = zp->pos.y + zp->fwd.y * fwdOff + zp->up.y * upOff;
            const float cz = zp->pos.z + zp->fwd.z * fwdOff + zp->up.z * upOff;
            const float vx = cx - pos.x, vy = cy - pos.y, vz = cz - pos.z;
            const float dist = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (dist < 0.03f || dist > maxDist) return false;
            // Must be on the front side of the target surface (never aim through back of head/torso)
            const float frontDot = -(vx * zp->fwd.x + vy * zp->fwd.y + vz * zp->fwd.z);
            if (frontDot < -0.02f) return false;
            const float invD = 1.0f / dist;
            const float cosA = (vx * dx + vy * dy + vz * dz) * invD;
            if (cosA < minDot) return false;

            float offR = 0.0f, offU = 0.0f;
            int idx = (spurtOrdinal >= 0 ? spurtOrdinal : 0);
            if (isFace) {
                static constexpr float kFacePattern[7][2] = {
                    { 0.044f,  0.008f},  // right cheek
                    {-0.042f,  0.006f},  // left cheek
                    { 0.002f, -0.008f},  // center / nose & lips
                    { 0.032f,  0.036f},  // right forehead / brow
                    {-0.030f, -0.032f},  // left chin / jaw
                    { 0.032f, -0.028f},  // right chin / jaw
                    {-0.032f,  0.034f},  // left forehead / brow
                };
                idx = idx % 7;
                offR = kFacePattern[idx][0] + (nextRand01() - 0.5f) * 0.012f;
                offU = kFacePattern[idx][1] + (nextRand01() - 0.5f) * 0.012f;
            } else {
                const float sgn = ((idx & 1) == 0) ? 1.0f : -1.0f;
                idx = idx & 1;
                offR = sgn * (0.022f + 0.042f * nextRand01());
                offU = (nextRand01() - 0.5f) * 0.055f;
            }
            const float tFlight = dist / std::max(baseSpd, 0.85f);
            const float gravLead = std::min(0.5f * 9.81f * tFlight * tFlight, 0.18f);
            float tx = cx + zp->right.x * offR + zp->up.x * offU - pos.x;
            float ty = cy + zp->right.y * offR + zp->up.y * offU - pos.y;
            float tz = cz + zp->right.z * offR + zp->up.z * offU + gravLead - pos.z;
            const float tLen = std::sqrt(tx * tx + ty * ty + tz * tz);
            if (tLen <= 1e-4f) return false;
            tx /= tLen; ty /= tLen; tz /= tLen;
            const float w = (dist < 0.45f) ? blendClose : blendFar;
            dx = dx * (1.0f - w) + tx * w;
            dy = dy * (1.0f - w) + ty * w;
            dz = dz * (1.0f - w) + tz * w;
            const float nLen = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (nLen > 1e-4f) { dx /= nLen; dy /= nLen; dz /= nLen; }
            aimTag  = tag;
            aimIdx  = idx;
            aimOffR = offR;
            aimCos  = cosA;
            aimW    = w;
            return true;
        };

        if (!tryAimAssist("face", recvFace, recvFace ? recvFace->faceFwdDist : 0.074f, 0.014f,
                          0.80f, 0.15f, 0.96f, 0.86f, true)) {
            if (!tryAimAssist("chest", recvChest, 0.098f, 0.025f, 0.78f, 0.25f, 0.84f, 0.72f, false)) {
                tryAimAssist("belly", recvBelly, 0.082f, 0.042f, 0.78f, 0.25f, 0.80f, 0.68f, false);
            }
        }

        // User aim sliders: raise/lower, left/right (relative to the ground, not the body), and burst spread.
        // Applied after the aim-assist, which would otherwise steer the stream straight back to its target.
        constexpr float kDegToRad = phys::kPi / 180.0f;
        const float widthTan = std::tan(std::clamp(cfgCumSprayWidthDeg_, 0.0f, 45.0f) * kDegToRad);
        {
            float upDeg   = cfgCumSprayHeightDeg_;
            float sideDeg = cfgCumSpraySideDeg_;
            if (widthTan > 0.0f) {
                upDeg   += (nextRng01() * 2.0f - 1.0f) * cfgCumSprayWidthDeg_ * 0.35f;
                sideDeg += (nextRng01() * 2.0f - 1.0f) * cfgCumSprayWidthDeg_;
            }
            if (upDeg != 0.0f || sideDeg != 0.0f) {
                const float hLen = std::sqrt(dx * dx + dy * dy);
                const float hx0  = (hLen > 1e-4f) ? dx / hLen : 0.0f;
                const float hy0  = (hLen > 1e-4f) ? dy / hLen : 1.0f;
                const float sa   = std::sin(sideDeg * kDegToRad);
                const float ca   = std::cos(sideDeg * kDegToRad);
                const float hx1  = hx0 * ca + hy0 * sa;  // positive side = to the right
                const float hy1  = hy0 * ca - hx0 * sa;
                const float e0   = std::asin(std::clamp(dz, -1.0f, 1.0f));
                const float lim  = 85.0f * kDegToRad;
                const float e1   = std::clamp(e0 + upDeg * kDegToRad, std::min(-lim, e0), std::max(lim, e0));
                dx = hx1 * std::cos(e1);
                dy = hy1 * std::cos(e1);
                dz = std::sin(e1);
            }
        }

        // Orthonormal basis around urethra axis for tiny natural hydraulic cone jitter
        float ux = 0.0f, uy = 0.0f, uz = 1.0f;
        if (std::fabs(dz) > 0.92f) { ux = 1.0f; uy = 0.0f; uz = 0.0f; }
        float rx = dy * uz - dz * uy;
        float ry = dz * ux - dx * uz;
        float rz = dx * uy - dy * ux;
        const float rlen = std::sqrt(rx * rx + ry * ry + rz * rz);
        if (rlen > 1e-4f) { rx /= rlen; ry /= rlen; rz /= rlen; }
        const float bx = ry * dz - rz * dy;
        const float by = rz * dx - rx * dz;
        const float bz = rx * dy - ry * dx;

        const float streamVel[3] = {dx * baseSpd, dy * baseSpd, dz * baseSpd};
        const float streamSeed   = nextRand01() * 100.0f;
        // One smooth C1 pulse-level sweep vector (ZERO per-segment random lateral jitter -> ZERO zigzag kinks!)
        const float pulseSweepX  = (nextRand01() - 0.5f) * 0.048f;
        const float pulseSweepY  = (nextRand01() - 0.5f) * 0.030f;
        const float dropLife     = std::clamp(1.10f + 0.35f * jetInt, 1.05f, 2.00f);

        for (int k = 0; k < streamSegs; ++k) {
            if (droplets_.size() >= 320) {
                droplets_.erase(droplets_.begin());
            }
            const float tFrac = static_cast<float>(k) / static_cast<float>(std::max(1, streamSegs - 1));
            const float velScale = 1.0f - 0.14f * tFrac;
            const float sweepX   = (tFrac - 0.5f) * pulseSweepX;
            const float sweepY   = (tFrac - 0.5f) * pulseSweepY;

            BallisticDroplet3D d{};
            d.pos[0] = d.prevPos[0] = pos.x - dx * 0.012f;
            d.pos[1] = d.prevPos[1] = pos.y - dy * 0.012f;
            d.pos[2] = d.prevPos[2] = pos.z - dz * 0.012f;
            d.vel[0] = streamVel[0] * velScale + (rx * sweepX + bx * sweepY) * baseSpd;
            d.vel[1] = streamVel[1] * velScale + (ry * sweepX + by * sweepY) * baseSpd;
            d.vel[2] = streamVel[2] * velScale + (rz * sweepX + bz * sweepY) * baseSpd;
            d.streamId        = sid;
            d.segIdx          = k;
            d.delaySec        = 0.001f + static_cast<float>(k) * 0.0082f;
            d.emitterActorIdx = emitterActorIdx;
            d.hasTarget       = targetPed.valid();
            d.targetPed       = targetPed;
            d.groundZ         = groundZ;
            if (groundNorm) {
                d.groundNorm[0] = groundNorm[0];
                d.groundNorm[1] = groundNorm[1];
                d.groundNorm[2] = groundNorm[2];
            }
            d.maxLife         = dropLife;
            const float headBoost = 1.0f - 0.34f * tFrac;
            d.radius = (0.0052f * headBoost) * radScale;
            d.age    = 0.0f;
            d.seed   = streamSeed + static_cast<float>(k) * 0.37f;
            droplets_.push_back(d);
        }

        // 2. Fine satellite spray droplets along the same urethra cone
        const int satCount = std::clamp(static_cast<int>(std::lround(4.0f * jetInt)), 2, 9);
        for (int i = 0; i < satCount; ++i) {
            if (droplets_.size() >= 315) {
                droplets_.erase(droplets_.begin());
            }
            const float u1 = nextRand01();
            const float u2 = nextRand01();
            const float spread = (0.055f + 0.018f * std::min(jetInt, 2.0f) + 0.35f * widthTan) * std::sqrt(u1);
            const float phi    = u2 * phys::kTau;
            const float sx     = std::cos(phi) * spread;
            const float sy     = std::sin(phi) * spread;

            BallisticDroplet3D d{};
            d.pos[0] = d.prevPos[0] = pos.x - dx * 0.012f;
            d.pos[1] = d.prevPos[1] = pos.y - dy * 0.012f;
            d.pos[2] = d.prevPos[2] = pos.z - dz * 0.012f;
            d.vel[0] = streamVel[0] + (rx * sx + bx * sy) * baseSpd;
            d.vel[1] = streamVel[1] + (ry * sx + by * sy) * baseSpd;
            d.vel[2] = streamVel[2] + (rz * sx + bz * sy) * baseSpd;
            d.streamId        = 0;
            d.segIdx          = 0;
            d.delaySec        = 0.012f + 0.05f * nextRand01();
            d.emitterActorIdx = emitterActorIdx;
            d.hasTarget       = targetPed.valid();
            d.targetPed       = targetPed;
            d.groundZ         = groundZ;
            if (groundNorm) {
                d.groundNorm[0] = groundNorm[0];
                d.groundNorm[1] = groundNorm[1];
                d.groundNorm[2] = groundNorm[2];
            }
            d.maxLife         = dropLife * 0.92f;
            d.radius          = (0.0026f + 0.0020f * nextRand01()) * radScale;
            d.age             = 0.0f;
            d.seed            = nextRand01() * 100.0f;
            droplets_.push_back(d);
        }

        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "[OStimGTA] OCum 3D urethra stream: segs=%d sat=%d spd=%.2f jet=%.2f dir=(%.2f,%.2f,%.2f) aim=%s(%d,offR=%.3f,cos=%.2f,w=%.2f)",
                      streamSegs, satCount, baseSpd, jetInt, dx, dy, dz, aimTag, aimIdx, aimOffR, aimCos, aimW);
        outLogs.emplace_back(buf);
    }

    static void normalizeManual3(float v[3], float fx, float fy, float fz) {
        const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (len > 1e-4f) { v[0] /= len; v[1] /= len; v[2] /= len; }
        else             { v[0] = fx;   v[1] = fy;   v[2] = fz; }
    }

    void clearZoneLocked(PedPhysRecord& rec, phys::CumZone zone) {
        const size_t zi = static_cast<size_t>(zone);
        rec.cum.zones[zi]           = phys::CumZoneLayer{};
        rec.cum.dirtyDecalApply[zi] = false;
        for (size_t i = 0; i < rec.splats.size();) {
            if (rec.splats[i].zone == zone) {
                rec.splats.erase(rec.splats.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    void clearPedCumMemoryLocked(PedPhysRecord& rec) {
        rec.cum.clearAll();
        rec.splats.clear();
        rec.creampie.reset();
        rec.analCreampie.reset();
    }

    void clearPedNativeCumOnly(Ped ped) {
        const uint64_t pk = pedKey(ped);
        for (size_t i = 0; i < loopedPtfx_.size();) {
            if (loopedPtfx_[i].pedKey == pk) {
                nat::stopParticleFxLooped(loopedPtfx_[i].handle);
                loopedPtfx_.erase(loopedPtfx_.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        if (ped.valid() && nat::doesEntityExist(ped)) {
            for (int z = 0; z <= 5; ++z) {
                nat::clearPedDamageDecalByZone(ped, z, "splash");
            }
        }
    }

    void spawnGroundCumDecal(Vector3 pos) {
        const int h = nat::addWorldDecal(
            1010 /*splatter*/, pos,
            Vector3{0.0f, 0.0f, -1.0f}, Vector3{1.0f, 0.0f, 0.0f},
            0.22f * cfgCumStrength_, 0.22f * cfgCumStrength_,
            0.96f, 0.95f, 0.92f, 0.85f, cfgCumDurationSec_);
        if (h > 0) {
            if (worldDecals_.size() >= 24) {
                nat::removeWorldDecal(worldDecals_.front().handle);
                worldDecals_.erase(worldDecals_.begin());
            }
            worldDecals_.push_back(WorldDecalEntry{h, cfgCumDurationSec_});
        }
    }
};

}  // namespace ostim::phys_rt

#endif  // OSTIM_PHYS_PURE_ONLY
