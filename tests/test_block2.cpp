// tests/test_block2.cpp — Deterministic unit tests for Block 2:
//   - PhotoMode pure math (Roll clamping/stepping, DoF plane monotonicity & autofocus, ManualExprPreset mapping)
//   - SceneLighting pure math (AutoDarkness day/dusk/night/interior/shade curve, 3-point AutoLightRig geometry, palettes)
#define OSTIM_PHOTO_MATH_ONLY
#define OSTIM_LIGHT_MATH_ONLY

#include "photomode.h"
#include "scene_lighting.h"
#include "saved_characters.h"
#include "ocum_d3d12.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace ostim;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (cond) {                                                            \
            ++g_pass;                                                          \
        } else {                                                               \
            ++g_fail;                                                          \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg); \
        }                                                                      \
    } while (0)

static void testPhotoRollAndExpr() {
    using namespace photo_math;
    CHECK(std::fabs(clampRollDeg(0.0f)) < 1e-5f, "roll 0 stays 0");
    CHECK(std::fabs(clampRollDeg(90.0f) - kMaxRollDeg) < 1e-5f, "roll +90 clamps to +45");
    CHECK(std::fabs(clampRollDeg(-90.0f) + kMaxRollDeg) < 1e-5f, "roll -90 clamps to -45");
    CHECK(std::fabs(clampRollDeg(std::numeric_limits<float>::quiet_NaN())) < 1e-5f, "NaN roll -> 0");
    CHECK(std::fabs(stepRollDeg(42.0f, 5.0f) - 45.0f) < 1e-5f, "stepRollDeg clamps upper");

    CHECK(clampExprPreset(-1) == ManualExprPreset::Auto, "negative preset clamps to Auto");
    CHECK(clampExprPreset(999) == ManualExprPreset::Auto, "overflow preset clamps to Auto");

    const auto autoMap = mapManualExpr(ManualExprPreset::Auto, true);
    CHECK(!autoMap.isOverride, "Auto preset is not an override");

    const auto ahegao = mapManualExpr(ManualExprPreset::Ahegao, true);
    CHECK(ahegao.isOverride && ahegao.enableAhegao && ahegao.faceMoodId == 3, "Ahegao enables ahegao + climax mood");

    const auto openF = mapManualExpr(ManualExprPreset::OpenMouth, true);
    const auto openM = mapManualExpr(ManualExprPreset::OpenMouth, false);
    CHECK(openF.faceMoodId == 4 && openF.oralJawExtra > openM.oralJawExtra, "OpenMouth female vs male jaw");
    CHECK(openM.faceMoodId == 5 && openM.oralOpen > 0.5f, "OpenMouth male mood");
}

static void testPhotoDof() {
    using namespace photo_math;
    const Vec3 cam{0.0f, 0.0f, 1.5f};
    const Vec3 eye{0.0f, 2.0f, 1.5f};

    const DofComputed off = computeDofParams(cam, eye, true, false, true, 1.6f, 0.65f, 55.0f);
    CHECK(!off.active && std::fabs(off.focusDist - 2.0f) < 1e-4f, "DoF off still reports autofocus dist");

    const DofComputed on = computeDofParams(cam, eye, true, true, true, 1.6f, 0.70f, 55.0f);
    CHECK(on.active && on.shallowMode, "DoF on with 0.70 strength enables shallowMode");
    CHECK(on.nearOutOfFocus < on.nearInFocus, "nearOut < nearIn");
    CHECK(on.nearInFocus < on.focusDist && on.focusDist < on.farInFocus, "focusDist inside sharp band");
    CHECK(on.farInFocus < on.farOutOfFocus, "farIn < farOut");

    const DofComputed manual = computeDofParams(cam, eye, true, true, false, 4.5f, 0.30f, 55.0f);
    CHECK(manual.active && !manual.shallowMode && std::fabs(manual.focusDist - 4.5f) < 1e-4f, "Manual DoF uses manualDist");

    const DofComputed tele = computeDofParams(cam, eye, true, true, true, 1.6f, 0.70f, 25.0f);
    CHECK((tele.farInFocus - tele.nearInFocus) < (on.farInFocus - on.nearInFocus), "Telephoto narrows sharp zone");
}

static void testSceneLighting() {
    using namespace light_math;
    CHECK(computeAutoDarkness(12, 0, false, true) == 0.0f, "Outdoor midday darkness = 0");
    CHECK(computeAutoDarkness(23, 0, false, true) == 1.0f, "Outdoor midnight darkness = 1");
    CHECK(computeAutoDarkness(2, 30, false, true) == 1.0f, "Outdoor 02:30 darkness = 1");
    const float dusk = computeAutoDarkness(19, 30, false, true);
    CHECK(dusk > 0.2f && dusk < 0.8f, "Dusk 19:30 smooth transition");
    CHECK(computeAutoDarkness(12, 0, true, true) >= 0.78f, "Interior midday >= 0.78");
    CHECK(computeAutoDarkness(12, 0, false, false) >= 0.48f, "Covered outdoor midday >= 0.48");

    RigInput in{};
    in.focusEye         = {10.0f, 20.0f, 1.6f};
    in.focusFwd         = {0.0f, 1.0f, 0.0f};
    in.hasFocusFace     = true;
    in.sceneMidHip      = {10.0f, 20.0f, 0.9f};
    in.sceneCenter      = {10.0f, 20.0f, 0.0f};
    in.camPos           = {10.0f, 22.0f, 1.6f};
    in.camFwd           = {0.0f, -1.0f, 0.0f};
    in.hasCam           = true;
    in.preset           = LightColorPreset::ViceNeon;
    in.masterFactor     = 1.0f;
    in.intensity        = 1.5f;
    in.range            = 5.0f;
    in.rimStrength      = 0.8f;
    in.enableCrotchFill = true;

    const AutoLightRig rig = computeAutoLightRig(in);
    CHECK(rig.faceKey.enabled && rig.rimBack.enabled && rig.sceneFill.enabled, "All 3 rig lights enabled");
    CHECK(rig.faceKey.pos.y > in.focusEye.y, "Face key light placed in front of face");
    CHECK(rig.rimBack.pos.y < in.focusEye.y, "Rim light placed behind face");
    CHECK(rig.faceKey.color.r == 255 && rig.rimBack.color.b == 255, "ViceNeon palette applied");

    in.masterFactor = 0.0f;
    const AutoLightRig offRig = computeAutoLightRig(in);
    CHECK(!offRig.faceKey.enabled && !offRig.rimBack.enabled && !offRig.sceneFill.enabled, "Zero master disables rig");
}

static void testSavedCharToggleGender() {
    SavedCharacterStore store;
    SavedCharacter sc{};
    sc.name      = "Partner";
    sc.isFemale  = true;
    sc.modelKey  = 0x8F1DD017599745F8ULL;
    sc.keyGender = 0u;
    const int idx = store.add(std::move(sc));
    CHECK(idx == 0, "SavedCharacter added at idx 0");

    bool newFem = true;
    CHECK(store.toggleGender(0, &newFem) && !newFem, "toggleGender F->M flips isFemale");
    CHECK(store.get(0)->keyGender == 0u, "toggleGender F->M preserves keyGender=0");
    CHECK(store.toggleGender(0, &newFem) && newFem, "toggleGender M->F flips isFemale");
    CHECK(store.get(0)->keyGender == 0u, "toggleGender M->F preserves keyGender=0 (MetaPed human DB slot)");
}

static int64_t STDMETHODCALLTYPE stubOrigTarget(void* a, int b, int c, int d, int e, double f) {
    return static_cast<int64_t>(reinterpret_cast<uintptr_t>(a)) + b * 10 + c * 100 + d * 1000 + e * 10000 + static_cast<int64_t>(f);
}
static int64_t STDMETHODCALLTYPE stubHookTarget1(void* a, int b, int c, int d, int e, double f) {
    return stubOrigTarget(a, b, c, d, e, f) + 1000000;
}
static int64_t STDMETHODCALLTYPE stubHookTarget2(void* a, int b, int c, int d, int e, double f) {
    return stubOrigTarget(a, b, c, d, e, f) + 2000000;
}

static void testOcD3D12PersistentStub() {
    using Fn = int64_t(STDMETHODCALLTYPE*)(void*, int, int, int, int, double);
    void* mem = VirtualAlloc(nullptr, 0x1000u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(mem != nullptr, "VirtualAlloc RWX page for OcD3D12StubPage");
    if (!mem) return;
    auto* page = reinterpret_cast<ocum_gfx::OcD3D12StubPage*>(mem);
    ocum_gfx::initOcD3D12StubEntry(page->entries[ocum_gfx::kStubCmdEnhBarrier]);
    FlushInstructionCache(GetCurrentProcess(), page, 0x1000u);

    auto& e = page->entries[ocum_gfx::kStubCmdEnhBarrier];
    e.origFn.store(reinterpret_cast<void*>(&stubOrigTarget), std::memory_order_release);
    auto fn = reinterpret_cast<Fn>(page->codePtr(ocum_gfx::kStubCmdEnhBarrier));
    void* tag = reinterpret_cast<void*>(static_cast<uintptr_t>(7));

    // 1. Disarmed (activeHook == nullptr): must fall through directly to origFn with all 6 args intact
    const int64_t expectedOrig = stubOrigTarget(tag, 1, 2, 3, 4, 5.0);
    CHECK(fn(tag, 1, 2, 3, 4, 5.0) == expectedOrig, "Disarmed stub forwards 6 args (incl. stack + XMM) to origFn");

    // 2. Armed (activeHook == hook1): must route to hook1
    e.activeHook.store(reinterpret_cast<void*>(&stubHookTarget1), std::memory_order_release);
    CHECK(fn(tag, 1, 2, 3, 4, 5.0) == expectedOrig + 1000000, "Armed stub routes 6 args to activeHook #1");

    // 3. Unloaded (activeHook == nullptr again): must fall back to origFn safely
    e.activeHook.store(nullptr, std::memory_order_release);
    CHECK(fn(tag, 1, 2, 3, 4, 5.0) == expectedOrig, "Unloaded stub reverts cleanly to origFn");

    // 4. Hot-reloaded (activeHook == hook2): must route to hook2
    e.activeHook.store(reinterpret_cast<void*>(&stubHookTarget2), std::memory_order_release);
    CHECK(fn(tag, 1, 2, 3, 4, 5.0) == expectedOrig + 2000000, "Reloaded stub routes 6 args to activeHook #2");

    VirtualFree(mem, 0, MEM_RELEASE);
}

int main() {
    testPhotoRollAndExpr();
    testPhotoDof();
    testSceneLighting();
    testSavedCharToggleGender();
    testOcD3D12PersistentStub();
    std::printf("test_block2: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
