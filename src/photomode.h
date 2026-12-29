// src/photomode.h — OStimGTA PhotoMode: Freeze-Frame, Depth of Field (DoF),
// Camera Roll (Dutch Angle), Frame-Stepping, and Live Manual Facial Expression Override.
//
// Inspired by OPhotomode / Skyrim PhotoMode addons, engineered cleanly for GTA VI
// (1.0.2.1 / ViceHook) without ever freezing the game engine or camera fiber.
//
// Pure-math core (`ostim::photo_math`) can be compiled standalone with
// `#define OSTIM_PHOTO_MATH_ONLY` for deterministic unit tests.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ostim {

namespace photo_math {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

static constexpr float kMaxRollDeg     = 45.0f;
static constexpr float kMinDofDist     = 0.15f;
static constexpr float kMaxDofDist     = 35.0f;
static constexpr float kFrameStepSec   = 0.05f;
static constexpr int   kMaxPhotoActors = 8;

struct FocusCapsule {
    Vec3  a{};
    Vec3  b{};
    float radius = 0.12f;
};

// Exact analytical ray-sphere entry distance (t >= minT), returns false on miss.
inline bool intersectRaySphere(Vec3 orig, Vec3 dir, Vec3 center, float radius, float minT, float& outT) {
    const float ocx = orig.x - center.x;
    const float ocy = orig.y - center.y;
    const float ocz = orig.z - center.z;
    const float b   = ocx * dir.x + ocy * dir.y + ocz * dir.z;
    const float c   = (ocx * ocx + ocy * ocy + ocz * ocz) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f) return false;
    const float t = -b - std::sqrt(disc);
    if (t >= minT && std::isfinite(t)) {
        outT = t;
        return true;
    }
    return false;
}

// Exact analytical ray-capsule entry distance (union of finite cylinder + 2 hemispherical caps, t >= minT).
inline bool intersectRayCapsule(Vec3 orig, Vec3 dir, const FocusCapsule& cap, float minT, float& outT) {
    if (!(cap.radius > 1e-4f) || !std::isfinite(cap.radius)) return false;
    bool  hit   = false;
    float bestT = 1e30f;

    float tA = 0.0f;
    if (intersectRaySphere(orig, dir, cap.a, cap.radius, minT, tA) && tA < bestT) {
        bestT = tA;
        hit   = true;
    }

    const float bax = cap.b.x - cap.a.x;
    const float bay = cap.b.y - cap.a.y;
    const float baz = cap.b.z - cap.a.z;
    const float l2  = bax * bax + bay * bay + baz * baz;
    if (l2 > 1e-6f) {
        float tB = 0.0f;
        if (intersectRaySphere(orig, dir, cap.b, cap.radius, minT, tB) && tB < bestT) {
            bestT = tB;
            hit   = true;
        }
        const float oax  = orig.x - cap.a.x;
        const float oay  = orig.y - cap.a.y;
        const float oaz  = orig.z - cap.a.z;
        const float baD  = bax * dir.x + bay * dir.y + baz * dir.z;
        const float baOA = bax * oax   + bay * oay   + baz * oaz;
        const float oaD  = oax * dir.x + oay * dir.y + oaz * dir.z;
        const float oa2  = oax * oax   + oay * oay   + oaz * oaz;

        const float a    = l2 - baD * baD;
        const float b    = l2 * oaD - baOA * baD;
        const float c    = l2 * oa2 - baOA * baOA - cap.radius * cap.radius * l2;
        const float disc = b * b - a * c;
        if (a > 1e-8f && disc >= 0.0f) {
            const float tCyl = (-b - std::sqrt(disc)) / a;
            if (tCyl >= minT && tCyl < bestT && std::isfinite(tCyl)) {
                const float y = baOA + tCyl * baD;
                if (y >= 0.0f && y <= l2) {
                    bestT = tCyl;
                    hit   = true;
                }
            }
        }
    }

    if (hit) {
        outT = bestT;
        return true;
    }
    return false;
}

inline float clampRollDeg(float deg) {
    return std::isfinite(deg) ? std::clamp(deg, -kMaxRollDeg, kMaxRollDeg) : 0.0f;
}

inline float stepRollDeg(float curDeg, float deltaDeg) {
    return clampRollDeg(curDeg + (std::isfinite(deltaDeg) ? deltaDeg : 0.0f));
}

enum class ManualExprPreset : int {
    Auto      = 0,
    Neutral   = 1,
    Pleasure  = 2,
    Intense   = 3,
    Climax    = 4,
    Ahegao    = 5,
    Afterglow = 6,
    Kiss      = 7,
    OpenMouth = 8,
    Shy       = 9,
    Smile     = 10,
    COUNT     = 11
};

inline ManualExprPreset clampExprPreset(int raw) {
    if (raw < 0 || raw >= static_cast<int>(ManualExprPreset::COUNT)) {
        return ManualExprPreset::Auto;
    }
    return static_cast<ManualExprPreset>(raw);
}

// Pure mapping of PhotoMode facial expression presets to FacialEngine + FaceDriver parameters.
// faceMoodId corresponds directly to face_driver::FaceMood:
//   0=Idle, 1=Slow, 2=Fast, 3=Climax, 4=OralFemaleGiver, 5=OralMaleGiver,
//   6=OralReceiver, 7=Kiss, 8=Afterglow
struct ManualExprMapping {
    bool        isOverride         = false;
    const char* facialToken        = "";
    int         faceMoodId         = 0;
    float       excitement         = 35.0f;
    float       speed              = 1.0f;
    float       oralOpen           = 0.0f;
    float       oralJawExtra       = 0.0f;
    float       climaxProgress01   = -1.0f;
    bool        enableAhegao       = false;
};

inline ManualExprMapping mapManualExpr(ManualExprPreset preset, bool isFemale) {
    ManualExprMapping m{};
    if (preset == ManualExprPreset::Auto) {
        return m;
    }
    m.isOverride = true;
    switch (preset) {
        case ManualExprPreset::Neutral:
            m.facialToken      = "neutral";
            m.faceMoodId       = 0;  // Idle
            m.excitement       = 5.0f;
            m.speed            = 0.6f;
            break;
        case ManualExprPreset::Pleasure:
            m.facialToken      = "pleasure";
            m.faceMoodId       = 1;  // Slow
            m.excitement       = 58.0f;
            m.speed            = 1.1f;
            break;
        case ManualExprPreset::Intense:
            m.facialToken      = "intense";
            m.faceMoodId       = 2;  // Fast
            m.excitement       = 88.0f;
            m.speed            = 2.1f;
            break;
        case ManualExprPreset::Climax:
            m.facialToken      = "climax";
            m.faceMoodId       = 3;  // Climax
            m.excitement       = 100.0f;
            m.speed            = 2.4f;
            m.climaxProgress01 = 0.42f;
            m.enableAhegao     = false;
            break;
        case ManualExprPreset::Ahegao:
            m.facialToken      = "climax";
            m.faceMoodId       = 3;  // Climax + full eye-roll & tongue peek
            m.excitement       = 100.0f;
            m.speed            = 2.5f;
            m.climaxProgress01 = 0.46f;
            m.enableAhegao     = true;
            break;
        case ManualExprPreset::Afterglow:
            m.facialToken      = "afterglow";
            m.faceMoodId       = 8;  // Afterglow
            m.excitement       = 28.0f;
            m.speed            = 0.7f;
            break;
        case ManualExprPreset::Kiss:
            m.facialToken      = "kissing";
            m.faceMoodId       = 7;  // Kiss
            m.excitement       = 48.0f;
            m.speed            = 0.9f;
            break;
        case ManualExprPreset::OpenMouth:
            m.facialToken      = "openmouth";
            m.faceMoodId       = isFemale ? 4 : 5;  // OralFemaleGiver / OralMaleGiver
            m.excitement       = 55.0f;
            m.speed            = 1.1f;
            m.oralOpen         = 1.0f;
            m.oralJawExtra     = isFemale ? 0.92f : 0.38f;
            break;
        case ManualExprPreset::Shy:
            m.facialToken      = "shy";
            m.faceMoodId       = 0;  // Idle soft
            m.excitement       = 22.0f;
            m.speed            = 0.7f;
            break;
        case ManualExprPreset::Smile:
            m.facialToken      = "smile";
            m.faceMoodId       = 1;  // Warm sensual smile
            m.excitement       = 36.0f;
            m.speed            = 0.85f;
            break;
        default:
            m.isOverride = false;
            break;
    }
    return m;
}

struct DofComputed {
    bool  active         = false;
    float focusDist      = 1.6f;
    float nearOutOfFocus = 0.12f;
    float nearInFocus    = 0.90f;
    float farInFocus     = 2.40f;
    float farOutOfFocus  = 6.50f;
    float strength       = 0.0f;
    bool  shallowMode    = false;
};

// Computes physically grounded photographic DoF planes from camera position, focus target,
// aperture blur strength (0..1), and vertical FOV. Guarantees strict monotonic planes and NaN safety.
inline DofComputed computeDofParams(Vec3 camPos,
                                    Vec3 targetPos,
                                    bool hasTarget,
                                    bool enabled,
                                    bool autoFocus,
                                    float manualDist,
                                    float strength01,
                                    float fovDeg) {
    DofComputed out{};
    const float str = std::isfinite(strength01) ? std::clamp(strength01, 0.0f, 1.0f) : 0.0f;
    const float man = std::isfinite(manualDist) ? std::clamp(manualDist, kMinDofDist, kMaxDofDist) : 1.6f;

    float dist = man;
    if (autoFocus && hasTarget &&
        std::isfinite(camPos.x + camPos.y + camPos.z + targetPos.x + targetPos.y + targetPos.z)) {
        const float dx = targetPos.x - camPos.x;
        const float dy = targetPos.y - camPos.y;
        const float dz = targetPos.z - camPos.z;
        const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::isfinite(d) && d >= 0.05f) {
            dist = std::clamp(d, kMinDofDist, kMaxDofDist);
        }
    }

    out.focusDist = dist;
    if (!enabled || str <= 0.01f) {
        out.active   = false;
        out.strength = 0.0f;
        return out;
    }

    // Narrower telephoto FOV compresses depth of field; stronger aperture tightens sharp zone
    const float safeFov   = std::isfinite(fovDeg) ? std::clamp(fovDeg, 20.0f, 100.0f) : 52.0f;
    const float fovFactor = std::clamp(safeFov / 55.0f, 0.45f, 1.45f);
    const float sharpHalf = std::max(0.10f, dist * (0.42f - 0.30f * str) * fovFactor);
    const float transBand = std::max(0.25f, dist * (1.25f - 0.72f * str) * fovFactor);

    const float nearIn  = std::max(0.08f, dist - sharpHalf);
    const float nearOut = std::max(0.02f, nearIn - transBand * 0.55f);
    const float farIn   = std::max(nearIn + 0.12f, dist + sharpHalf);
    const float farOut  = std::max(farIn + 0.35f, farIn + transBand * 1.45f);

    out.active         = true;
    out.nearOutOfFocus = nearOut;
    out.nearInFocus    = nearIn;
    out.farInFocus     = farIn;
    out.farOutOfFocus  = farOut;
    out.strength       = str;
    out.shallowMode    = (str >= 0.45f);
    return out;
}

}  // namespace photo_math

#ifndef OSTIM_PHOTO_MATH_ONLY

#include "cinematic_cam.h"
#include "config.h"
#include "natives.h"

class PhotoMode {
public:
    enum class PrevCamKind : int {
        None     = 0,
        FreeCam  = 1,
        Director = 2,
        Pov      = 3
    };

    void applyConfig(const OStimConfig& cfg) {
        dofEnabled_         = cfg.dofEnabled;
        dofAutoFocus_       = cfg.dofAutoFocus;
        dofStrength_        = std::clamp(cfg.dofStrength, 0.0f, 1.0f);
        dofDirectorEnabled_ = cfg.dofDirectorEnabled;
        rollStepDeg_        = std::clamp(cfg.photoModeRollStepDeg, 1.0f, 15.0f);
    }

    void writeToConfig(OStimConfig& cfg) const {
        cfg.dofEnabled           = dofEnabled_;
        cfg.dofAutoFocus         = dofAutoFocus_;
        cfg.dofStrength          = dofStrength_;
        cfg.dofDirectorEnabled   = dofDirectorEnabled_;
        cfg.photoModeRollStepDeg = rollStepDeg_;
    }

    bool isFrozen() const { return frozen_; }
    void setFrozen(bool f) { frozen_ = f; }

    PrevCamKind prevCamKind() const { return prevCamKind_; }
    int prevPovActor() const { return prevPovActor_; }
    void rememberPrevCam(PrevCamKind kind, int povIdx = 0) {
        prevCamKind_  = kind;
        prevPovActor_ = povIdx;
    }

    bool dofEnabled() const { return dofEnabled_; }
    bool dofAutoFocus() const { return dofAutoFocus_; }
    float dofManualDist() const { return dofManualDist_; }
    float dofStrength() const { return dofStrength_; }
    bool dofDirectorEnabled() const { return dofDirectorEnabled_; }
    float lastFocusDist() const { return lastFocusDist_; }
    float rollStepDeg() const { return rollStepDeg_; }
    int focusActorIdx() const { return focusActorIdx_; }

    void setDofEnabled(bool v) { dofEnabled_ = v; }
    void setDofAutoFocus(bool v) { dofAutoFocus_ = v; }
    void setDofManualDist(float d) {
        dofManualDist_ = std::clamp(d, photo_math::kMinDofDist, photo_math::kMaxDofDist);
    }
    void setDofStrength(float s) { dofStrength_ = std::clamp(s, 0.0f, 1.0f); }
    void setDofDirectorEnabled(bool v) { dofDirectorEnabled_ = v; }
    void setFocusActorIdx(int idx) { focusActorIdx_ = idx; }

    photo_math::ManualExprPreset actorExpr(int slot) const {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return photo_math::ManualExprPreset::Auto;
        return actorExpr_[slot];
    }
    void setActorExpr(int slot, photo_math::ManualExprPreset p) {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return;
        actorExpr_[slot] = p;
    }
    void stepActorExpr(int slot, int delta) {
        if (slot < 0 || slot >= photo_math::kMaxPhotoActors) return;
        const int n = static_cast<int>(photo_math::ManualExprPreset::COUNT);
        actorExpr_[slot] = static_cast<photo_math::ManualExprPreset>(
            (static_cast<int>(actorExpr_[slot]) + delta + n) % n);
    }
    void clearAllExprOverrides() {
        for (int i = 0; i < photo_math::kMaxPhotoActors; ++i) {
            actorExpr_[i] = photo_math::ManualExprPreset::Auto;
        }
    }
    bool hasAnyExprOverride() const {
        for (int i = 0; i < photo_math::kMaxPhotoActors; ++i) {
            if (actorExpr_[i] != photo_math::ManualExprPreset::Auto) return true;
        }
        return false;
    }

    void resetOnSceneEnd() {
        frozen_              = false;
        prevCamKind_         = PrevCamKind::None;
        prevPovActor_        = 0;
        focusActorIdx_       = -1;
        wasDofApplied_       = false;
        lastDofCamHandle_    = 0;
        lastFocusCamHandle_  = 0;
        povFocusDistSmooth_  = 0.0f;
        wasPovMode_          = false;
        freeFocusDistSmooth_ = 0.0f;
        wasFreeMode_         = false;
        clearAllExprOverrides();
    }

    // Applies live optical focus + DoF + motion-blur suppression to the active script camera handle.
    // Runs strictly on scriptMain fiber.
    void applyToActiveCam(Cam camHandle,
                          bool isFreeOrPhotoCam,
                          bool isDirectorCam,
                          bool isPovCam,
                          int povActorIdx,
                          int directorFocusActorIdx,
                          Vector3 camPos,
                          Vector3 camFwd,
                          float fovDeg,
                          float dtSec,
                          const cine_math::ShotContext& ctx,
                          const photo_math::FocusCapsule* actorCapsules = nullptr,
                          int actorCapsuleCount = 0) {
        if (camHandle <= 0 || !nat::doesCamExist(camHandle)) {
            wasPovMode_         = false;
            wasFreeMode_        = false;
            wasDofApplied_      = false;
            lastDofCamHandle_   = 0;
            lastFocusCamHandle_ = 0;
            return;
        }

        // Zero camera motion blur during Freeze-Frame so stills are tack-sharp
        if (frozen_) {
            nat::setCamMotionBlurStrength(camHandle, 0.0f);
        }

        const bool wantDof = dofEnabled_ &&
                             (isFreeOrPhotoCam || ((isDirectorCam || isPovCam) && dofDirectorEnabled_));

        // Normalize gaze direction once for both 1P POV and FreeCam center-gaze autofocus
        float fx = camFwd.x, fy = camFwd.y, fz = camFwd.z;
        const float fLen = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (std::isfinite(fLen) && fLen > 1e-4f) {
            fx /= fLen; fy /= fLen; fz /= fLen;
        } else {
            fx = 0.0f; fy = 1.0f; fz = 0.0f;
        }
        const Vector3 gazeDir{fx, fy, fz};

        const bool useFreeCamGaze = isFreeOrPhotoCam && dofAutoFocus_ && (focusActorIdx_ < 0);

        photo_math::Vec3 targetPos{};
        bool hasTarget = false;
        float freeGazeDist = dofManualDist_;
        if (useFreeCamGaze) {
            freeGazeDist = resolveFreeCamGazeDistance(
                camPos, gazeDir, ctx, actorCapsules, actorCapsuleCount);
            targetPos = {
                camPos.x + gazeDir.x * freeGazeDist,
                camPos.y + gazeDir.y * freeGazeDist,
                camPos.z + gazeDir.z * freeGazeDist
            };
            hasTarget = true;
        } else if (isPovCam) {
            hasTarget = resolvePovPartnerTarget(ctx, povActorIdx, camPos, gazeDir, targetPos);
        } else if (isDirectorCam && focusActorIdx_ < 0 &&
                   directorFocusActorIdx >= 0 && directorFocusActorIdx < ctx.actorCount &&
                   ctx.actors[directorFocusActorIdx].valid) {
            const auto& a = ctx.actors[directorFocusActorIdx];
            targetPos = {a.eyePos.x, a.eyePos.y, a.eyePos.z};
            hasTarget = true;
        } else {
            const int focusIdx = resolveFocusActor(ctx, camPos);
            if (focusIdx >= 0 && focusIdx < ctx.actorCount && ctx.actors[focusIdx].valid) {
                const auto& a = ctx.actors[focusIdx];
                targetPos = {a.eyePos.x, a.eyePos.y, a.eyePos.z};
                hasTarget = true;
            }
        }
        if (!hasTarget) {
            targetPos = {ctx.sceneCenter.x, ctx.sceneCenter.y, ctx.sceneCenter.z + 0.5f};
            hasTarget = true;
        }

        // In First-Person POV, smoothly pull autofocus onto the looked-at partner body part.
        // In FreeCam, smoothly pull autofocus onto the exact world/body surface under the center of view!
        const bool effAutoFocus = isPovCam ? true : dofAutoFocus_;
        float rawDist = dofManualDist_;
        if (useFreeCamGaze) {
            rawDist = std::clamp(freeGazeDist, photo_math::kMinDofDist, photo_math::kMaxDofDist);
        } else if (effAutoFocus && hasTarget &&
                   std::isfinite(camPos.x + camPos.y + camPos.z + targetPos.x + targetPos.y + targetPos.z)) {
            const float dx = targetPos.x - camPos.x;
            const float dy = targetPos.y - camPos.y;
            const float dz = targetPos.z - camPos.z;
            const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(d) && d >= 0.06f) {
                rawDist = std::clamp(d, photo_math::kMinDofDist, photo_math::kMaxDofDist);
            }
        }

        float focusDistUse = rawDist;
        const float dt = std::clamp(dtSec, 0.001f, 0.15f);
        if (isPovCam) {
            if (!wasPovMode_ || povFocusDistSmooth_ <= 0.01f || std::fabs(rawDist - povFocusDistSmooth_) > 1.5f) {
                povFocusDistSmooth_ = rawDist;
            } else {
                const float a = 1.0f - std::exp(-dt * 12.0f);
                povFocusDistSmooth_ += (rawDist - povFocusDistSmooth_) * a;
            }
            focusDistUse = std::clamp(povFocusDistSmooth_, photo_math::kMinDofDist, photo_math::kMaxDofDist);
            freeFocusDistSmooth_ = 0.0f;
        } else if (useFreeCamGaze) {
            // Smooth cinema-lens focus pull in log-distance space so foreground<->background rack-focus
            // feels equally responsive at 0.35m macro AND 15m distant buildings!
            if (!wasFreeMode_ || freeFocusDistSmooth_ <= 0.01f) {
                freeFocusDistSmooth_ = rawDist;
            } else {
                const float a = 1.0f - std::exp(-dt * 12.0f);
                const float logCur = std::log(std::max(freeFocusDistSmooth_, 0.05f));
                const float logTgt = std::log(std::max(rawDist, 0.05f));
                freeFocusDistSmooth_ = std::exp(logCur + (logTgt - logCur) * a);
            }
            focusDistUse = std::clamp(freeFocusDistSmooth_, photo_math::kMinDofDist, photo_math::kMaxDofDist);
            targetPos = {
                camPos.x + gazeDir.x * focusDistUse,
                camPos.y + gazeDir.y * focusDistUse,
                camPos.z + gazeDir.z * focusDistUse
            };
            povFocusDistSmooth_ = 0.0f;
        } else {
            povFocusDistSmooth_  = 0.0f;
            freeFocusDistSmooth_ = 0.0f;
        }
        wasPovMode_  = isPovCam;
        wasFreeMode_ = useFreeCamGaze;

        photo_math::DofComputed dof = photo_math::computeDofParams(
            {camPos.x, camPos.y, camPos.z}, targetPos, hasTarget,
            wantDof, (isPovCam || useFreeCamGaze) ? false : dofAutoFocus_, focusDistUse, dofStrength_, fovDeg);

        if (isPovCam && dof.active) {
            // Keep the close-up partner's entire face/body tack-sharp in 1st-person POV (no foreground blur)
            const float safeFov   = std::isfinite(fovDeg) ? std::clamp(fovDeg, 20.0f, 100.0f) : 68.0f;
            const float fovFactor = std::clamp(safeFov / 55.0f, 0.45f, 1.45f);
            const float sharpHalf = std::max(0.18f, focusDistUse * (0.48f - 0.26f * dof.strength) * fovFactor);
            const float transBand = std::max(0.28f, focusDistUse * (1.25f - 0.70f * dof.strength) * fovFactor);
            dof.nearInFocus    = std::max(0.03f, focusDistUse - sharpHalf);
            dof.nearOutOfFocus = std::max(0.01f, dof.nearInFocus - transBand * 0.45f);
            dof.farInFocus     = std::max(dof.nearInFocus + 0.14f, focusDistUse + sharpHalf);
            dof.farOutOfFocus  = std::max(dof.farInFocus + 0.40f, dof.farInFocus + transBand * 1.45f);
        }

        lastFocusDist_ = dof.focusDist;

        if (dof.active) {
            nat::setCamFocusDistanceSafe(camHandle, dof.focusDist);
            lastFocusCamHandle_ = camHandle;
            nat::setCamDofParamsSafe(camHandle,
                                     dof.nearOutOfFocus, dof.nearInFocus,
                                     dof.farInFocus, dof.farOutOfFocus,
                                     dof.strength, dof.shallowMode);
            wasDofApplied_    = true;
            lastDofCamHandle_ = camHandle;
        } else {
            // NEVER call _SET_CAM_DOF_PARAMS when DoF is disabled: GTA VI allocates/attaches a custom DoF
            // override object at cam +0x280 whenever _SET_CUSTOM_CAM_DOF_PARAMS is invoked, causing
            // persistent blur even with strength=0. Use _CLEAR_CAM_DOF_PARAMS to delete & null cam +0x280!
            if (wasDofApplied_ || lastDofCamHandle_ == camHandle) {
                nat::clearCamDofParamsSafe(camHandle);
                wasDofApplied_    = false;
                lastDofCamHandle_ = 0;
            }

            if (isPovCam) {
                // In 1st-person POV (nearClip = 0.02m), keep optical focus pulled onto the close-up partner
                // so their face stays sharp without attaching any custom DoF block.
                nat::setCamFocusDistanceSafe(camHandle, dof.focusDist);
                lastFocusCamHandle_ = camHandle;
            } else if (lastFocusCamHandle_ == camHandle) {
                // One-shot release of any previous close-up focus distance (e.g. toggling DoF OFF live in
                // FreeCam, or switching POV -> Director on the reused CinematicCam handle) back to infinity.
                nat::setCamFocusDistanceSafe(camHandle, 100.0f);
                lastFocusCamHandle_ = 0;
            }
        }
    }

private:
    // Center-gaze FreeCam autofocus: combines exact live skeletal body-capsule intersection
    // (for animated OStim actors whose posed bones diverge from upright ped physics capsules)
    // with GTA VI's synchronous LOS shape test against world geometry, vehicles, props (and peds outside scenes).
    float resolveFreeCamGazeDistance(Vector3 camPos,
                                     Vector3 gazeDir,
                                     const cine_math::ShotContext& ctx,
                                     const photo_math::FocusCapsule* actorCapsules,
                                     int actorCapsuleCount) const {
        if (!std::isfinite(camPos.x + camPos.y + camPos.z + gazeDir.x + gazeDir.y + gazeDir.z)) {
            return dofManualDist_;
        }
        constexpr float kMinHitT = 0.08f;
        const float     maxT     = photo_math::kMaxDofDist;
        float           bestT    = maxT;
        bool            hasHit   = false;

        const photo_math::Vec3 rayOrig{camPos.x, camPos.y, camPos.z};
        const photo_math::Vec3 rayDir{gazeDir.x, gazeDir.y, gazeDir.z};

        // 1. Exact analytical ray-capsule intersection against live animated actor bones
        if (actorCapsules && actorCapsuleCount > 0) {
            for (int i = 0; i < actorCapsuleCount; ++i) {
                float tHit = 0.0f;
                if (photo_math::intersectRayCapsule(rayOrig, rayDir, actorCapsules[i], kMinHitT, tHit) &&
                    tHit < bestT) {
                    bestT  = tHit;
                    hasHit = true;
                }
            }
        } else {
            // Lightweight fallback proxy from ShotContext (head sphere + torso capsule)
            for (int i = 0; i < ctx.actorCount; ++i) {
                if (!ctx.actors[i].valid) continue;
                const auto& a = ctx.actors[i];
                const photo_math::FocusCapsule headCap{
                    {a.eyePos.x, a.eyePos.y, a.eyePos.z},
                    {a.eyePos.x, a.eyePos.y, a.eyePos.z},
                    0.115f
                };
                const photo_math::Vec3 topTorso = a.hasNeck
                    ? photo_math::Vec3{a.neckPos.x, a.neckPos.y, a.neckPos.z}
                    : photo_math::Vec3{a.eyePos.x, a.eyePos.y, a.eyePos.z - 0.14f};
                const photo_math::FocusCapsule torsoCap{
                    {a.hipPos.x, a.hipPos.y, a.hipPos.z},
                    topTorso,
                    0.155f
                };
                float tHit = 0.0f;
                if (photo_math::intersectRayCapsule(rayOrig, rayDir, headCap, kMinHitT, tHit) && tHit < bestT) {
                    bestT  = tHit;
                    hasHit = true;
                }
                if (photo_math::intersectRayCapsule(rayOrig, rayDir, torsoCap, kMinHitT, tHit) && tHit < bestT) {
                    bestT  = tHit;
                    hasHit = true;
                }
            }
        }

        // 2. Synchronous GTA VI world/vehicle/prop raycast along the exact center gaze ray.
        //    During active OStim scenes we exclude flags 4|8 (ped physics capsules) because OStim overrides
        //    skeleton poses directly while ped physics capsules stay upright; outside scenes we include peds too!
        const bool sceneActive = (ctx.actorCount > 0);
        const int  losFlags    = sceneActive ? (1 | 2 | 16) : (1 | 2 | 4 | 8 | 16);
        const float probeFar   = std::min(bestT + 0.05f, maxT);
        if (probeFar > kMinHitT + 0.02f) {
            const Vector3 from{
                camPos.x + gazeDir.x * kMinHitT,
                camPos.y + gazeDir.y * kMinHitT,
                camPos.z + gazeDir.z * kMinHitT
            };
            const Vector3 to{
                camPos.x + gazeDir.x * probeFar,
                camPos.y + gazeDir.y * probeFar,
                camPos.z + gazeDir.z * probeFar
            };
            const int handle = nat::startSyncLosProbe(from, to, losFlags, Entity{}, 7);
            if (handle != 0) {
                bool    hit = false;
                Vector3 endPos{}, surfNorm{};
                Entity  hitEnt{};
                if (nat::getShapeTestResult(handle, hit, endPos, surfNorm, hitEnt, false) == 2 &&
                    hit && std::isfinite(endPos.x + endPos.y + endPos.z)) {
                    const float tWorld = (endPos.x - camPos.x) * gazeDir.x +
                                         (endPos.y - camPos.y) * gazeDir.y +
                                         (endPos.z - camPos.z) * gazeDir.z;
                    if (std::isfinite(tWorld) && tWorld >= kMinHitT && tWorld < bestT) {
                        bestT  = tWorld;
                        hasHit = true;
                    }
                }
            }
        }

        return hasHit
            ? std::clamp(bestT, photo_math::kMinDofDist, photo_math::kMaxDofDist)
            : photo_math::kMaxDofDist;
    }

    bool resolvePovPartnerTarget(const cine_math::ShotContext& ctx,
                                 int povActorIdx,
                                 Vector3 camPos,
                                 Vector3 camFwd,
                                 photo_math::Vec3& outTarget) const {
        // Normalize gaze direction
        float fx = camFwd.x, fy = camFwd.y, fz = camFwd.z;
        const float fLen = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (std::isfinite(fLen) && fLen > 1e-4f) {
            fx /= fLen; fy /= fLen; fz /= fLen;
        } else {
            fx = 0.0f; fy = 1.0f; fz = 0.0f;
        }

        bool  foundCone    = false;
        float bestScore    = -1e30f;
        photo_math::Vec3 bestConePt{};

        bool  foundFallback = false;
        float bestFbDistSq  = 1e30f;
        photo_math::Vec3 bestFbPt{};

        auto evalPoint = [&](const cine_math::Vec3& p, float priorityBias) {
            if (!std::isfinite(p.x + p.y + p.z)) return;
            const float dx = p.x - camPos.x;
            const float dy = p.y - camPos.y;
            const float dz = p.z - camPos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (!std::isfinite(d2) || d2 < 0.0064f) return;  // >= 0.08m
            const float d = std::sqrt(d2);
            const float cosAng = (dx * fx + dy * fy + dz * fz) / d;
            if (cosAng >= 0.40f) {
                // Favor the partner point closest to center gaze, with slight eye preference and near bias
                const float score = cosAng + priorityBias - 0.04f * std::clamp(d / 3.0f, 0.0f, 1.0f);
                if (score > bestScore) {
                    bestScore  = score;
                    bestConePt = {p.x, p.y, p.z};
                    foundCone  = true;
                }
            }
            if (d2 < bestFbDistSq) {
                bestFbDistSq  = d2;
                bestFbPt      = {p.x, p.y, p.z};
                foundFallback = true;
            }
        };

        for (int i = 0; i < ctx.actorCount; ++i) {
            if (i == povActorIdx || !ctx.actors[i].valid) continue;
            const auto& a = ctx.actors[i];
            const cine_math::Vec3 chest{
                a.hipPos.x + (a.eyePos.x - a.hipPos.x) * 0.62f,
                a.hipPos.y + (a.eyePos.y - a.hipPos.y) * 0.62f,
                a.hipPos.z + (a.eyePos.z - a.hipPos.z) * 0.62f
            };
            const cine_math::Vec3 belly{
                a.hipPos.x + (a.eyePos.x - a.hipPos.x) * 0.30f,
                a.hipPos.y + (a.eyePos.y - a.hipPos.y) * 0.30f,
                a.hipPos.z + (a.eyePos.z - a.hipPos.z) * 0.30f
            };
            evalPoint(a.eyePos, 0.035f);
            evalPoint(chest,    0.015f);
            evalPoint(belly,    0.005f);
            evalPoint(a.hipPos, 0.010f);
        }

        if (foundCone) {
            outTarget = bestConePt;
            return true;
        }
        if (foundFallback) {
            outTarget = bestFbPt;
            return true;
        }

        // Solo 1P POV fallback: own lower body if looking down, else 0.65m ahead along gaze
        if (povActorIdx >= 0 && povActorIdx < ctx.actorCount && ctx.actors[povActorIdx].valid) {
            const auto& self = ctx.actors[povActorIdx];
            const float dx = self.hipPos.x - camPos.x;
            const float dy = self.hipPos.y - camPos.y;
            const float dz = self.hipPos.z - camPos.z;
            const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (std::isfinite(d) && d >= 0.15f && ((dx * fx + dy * fy + dz * fz) / d) >= 0.35f) {
                outTarget = {self.hipPos.x, self.hipPos.y, self.hipPos.z};
                return true;
            }
        }
        outTarget = {camPos.x + fx * 0.65f, camPos.y + fy * 0.65f, camPos.z + fz * 0.65f};
        return true;
    }

    int resolveFocusActor(const cine_math::ShotContext& ctx, Vector3 camPos) const {
        if (focusActorIdx_ >= 0 && focusActorIdx_ < ctx.actorCount && ctx.actors[focusActorIdx_].valid) {
            return focusActorIdx_;
        }
        // Auto focus picks the actor closest to camera (natural portrait autofocus!)
        int bestIdx = -1;
        float bestDistSq = 1e30f;
        for (int i = 0; i < ctx.actorCount; ++i) {
            if (!ctx.actors[i].valid) continue;
            const float dx = ctx.actors[i].eyePos.x - camPos.x;
            const float dy = ctx.actors[i].eyePos.y - camPos.y;
            const float dz = ctx.actors[i].eyePos.z - camPos.z;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < bestDistSq) {
                bestDistSq = d2;
                bestIdx    = i;
            }
        }
        return bestIdx;
    }

    bool                         frozen_             = false;
    PrevCamKind                  prevCamKind_        = PrevCamKind::None;
    int                          prevPovActor_       = 0;
    bool                         dofEnabled_         = false;
    bool                         dofAutoFocus_       = true;
    float                        dofManualDist_      = 1.60f;
    float                        dofStrength_        = 0.65f;
    bool                         dofDirectorEnabled_ = false;
    float                        lastFocusDist_      = 1.60f;
    float                        rollStepDeg_        = 3.0f;
    int                          focusActorIdx_      = -1;  // -1 = Auto nearest
    bool                         wasDofApplied_      = false;
    Cam                          lastDofCamHandle_   = 0;
    Cam                          lastFocusCamHandle_ = 0;
    float                        povFocusDistSmooth_  = 0.0f;
    bool                         wasPovMode_          = false;
    float                        freeFocusDistSmooth_ = 0.0f;
    bool                         wasFreeMode_         = false;
    photo_math::ManualExprPreset actorExpr_[photo_math::kMaxPhotoActors]{};
};

#endif  // OSTIM_PHOTO_MATH_ONLY

}  // namespace ostim
