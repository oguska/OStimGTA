// tests/test_gamepad.cpp — Deterministic offline unit tests for src/gamepad_input.h:
//   - Radial/1D stick deadzones, trigger thresholds, deadzone scaling & invertY
//   - Button edge detection (justPressed / held / justReleased)
//   - Accelerated auto-repeat for D-Pad, Left Stick (with hysteresis), and LT/RT
//   - Menu chord detection (LB+RB, LB+DPAD_DOWN, LB+BACK, L3+R3), single-button suppression,
//     tap vs 1.0s hold, and End-Scene chord (LB+B) / Back 0.8s hold
//   - Synthetic XINPUT_STATE injection, auto-expiry (never sticks), and JSON command parser
#define OSTIM_GAMEPAD_TEST_ONLY

#include "gamepad_input.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace ostim::gamepad;

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)                                                         \
    do {                                                                         \
        if (cond) {                                                              \
            ++g_pass;                                                            \
        } else {                                                                 \
            ++g_fail;                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, msg); \
        }                                                                        \
    } while (0)

static void testDeadzonesAndTriggers() {
    // 1D deadzone
    CHECK(applyStickDeadzone1D(0, kLeftThumbDeadzone) == 0.0f, "zero stick -> 0");
    CHECK(applyStickDeadzone1D(kLeftThumbDeadzone, kLeftThumbDeadzone) == 0.0f, "at deadzone edge -> 0");
    CHECK(applyStickDeadzone1D(-kLeftThumbDeadzone, kLeftThumbDeadzone) == 0.0f, "at neg deadzone edge -> 0");
    CHECK(std::fabs(applyStickDeadzone1D(32767, kLeftThumbDeadzone) - 1.0f) < 1e-4f, "max pos -> +1");
    CHECK(std::fabs(applyStickDeadzone1D(-32768, kLeftThumbDeadzone) + 1.0f) < 1e-4f, "min neg -> -1");

    // Radial deadzone
    float rx = 0.0f, ry = 0.0f;
    applyRadialDeadzone(4000, 4000, kLeftThumbDeadzone, rx, ry);
    CHECK(rx == 0.0f && ry == 0.0f, "inside radial deadzone -> (0,0)");

    applyRadialDeadzone(32767, 0, kLeftThumbDeadzone, rx, ry);
    CHECK(std::fabs(rx - 1.0f) < 1e-4f && std::fabs(ry) < 1e-4f, "full right -> (1,0)");

    applyRadialDeadzone(20000, 20000, kLeftThumbDeadzone, rx, ry);
    CHECK(rx > 0.5f && ry > 0.5f && std::fabs(rx - ry) < 1e-4f, "diagonal radial symmetry");

    // Trigger deadzone
    CHECK(applyTriggerDeadzone(0) == 0.0f, "trigger 0 -> 0");
    CHECK(applyTriggerDeadzone(kTriggerThreshold) == 0.0f, "trigger at threshold -> 0");
    CHECK(std::fabs(applyTriggerDeadzone(255) - 1.0f) < 1e-4f, "trigger 255 -> 1.0");
    const float mid = applyTriggerDeadzone(142);
    CHECK(mid > 0.45f && mid < 0.55f, "trigger midpoint ~0.5");

    // Invert Y check via processSample
    GamepadController ctrl;
    PadGamepad gp{};
    gp.thumbRY = 32767;
    const GamepadFrame fNorm = ctrl.processSample(gp, true, true, 100, kChordLbRb, 1.0f, false);
    const GamepadFrame fInv  = ctrl.processSample(gp, true, true, 120, kChordLbRb, 1.0f, true);
    CHECK(fNorm.ry > 0.99f, "normal RY positive");
    CHECK(fInv.ry < -0.99f, "inverted RY negative");
}

static void testEdgeDetectionAndAutoRepeat() {
    GamepadController ctrl;
    PadGamepad gp{};

    // Press A at t=100
    gp.buttons = kBtnA;
    GamepadFrame f1 = ctrl.processSample(gp, true, true, 100, kChordLbRb);
    CHECK((f1.justPressed & kBtnA) != 0, "A justPressed on rising edge");
    CHECK((f1.held & kBtnA) != 0, "A held");
    CHECK(f1.justReleased == 0, "no release yet");

    // Still held at t=150
    GamepadFrame f2 = ctrl.processSample(gp, true, true, 150, kChordLbRb);
    CHECK(f2.justPressed == 0, "A not justPressed while held");
    CHECK((f2.held & kBtnA) != 0, "A still held");

    // Release at t=200
    gp.buttons = 0;
    GamepadFrame f3 = ctrl.processSample(gp, true, true, 200, kChordLbRb);
    CHECK((f3.justReleased & kBtnA) != 0, "A justReleased on falling edge");
    CHECK(f3.held == 0, "A no longer held");

    // D-Pad Down auto-repeat timeline
    gp.buttons = kBtnDpadDown;
    GamepadFrame r0 = ctrl.processSample(gp, true, true, 1000, kChordLbRb);
    CHECK(r0.navDown, "D-Pad Down fires immediately at t=1000");

    GamepadFrame r1 = ctrl.processSample(gp, true, true, 1200, kChordLbRb);
    CHECK(!r1.navDown, "D-Pad Down does NOT repeat before 320ms initial delay");

    GamepadFrame r2 = ctrl.processSample(gp, true, true, 1320, kChordLbRb);
    CHECK(r2.navDown, "D-Pad Down repeats at t=1320 (initial delay 320ms)");

    GamepadFrame r3 = ctrl.processSample(gp, true, true, 1400, kChordLbRb);
    CHECK(!r3.navDown, "D-Pad Down waits 110ms for next repeat");

    GamepadFrame r4 = ctrl.processSample(gp, true, true, 1430, kChordLbRb);
    CHECK(r4.navDown, "D-Pad Down repeats again at t=1430 (+110ms)");

    // Release D-Pad, test Left Stick virtual digital Up with hysteresis
    gp.buttons = 0;
    ctrl.processSample(gp, true, true, 1500, kChordLbRb);

    gp.thumbLY = 26000;  // well past 0.55 normalized
    GamepadFrame s0 = ctrl.processSample(gp, true, true, 1600, kChordLbRb);
    CHECK(s0.navUp, "Left Stick Up triggers navUp");

    // Drop slightly to 0.45 (still above 0.35 release hysteresis) -> stays held, no new rising edge
    gp.thumbLY = 19000;
    GamepadFrame s1 = ctrl.processSample(gp, true, true, 1650, kChordLbRb);
    CHECK(!s1.navUp, "Left Stick hysteresis holds without re-triggering");

    // Drop below 0.35 -> releases; push back up -> fresh rising edge
    gp.thumbLY = 0;
    ctrl.processSample(gp, true, true, 1700, kChordLbRb);
    gp.thumbLY = 26000;
    GamepadFrame s2 = ctrl.processSample(gp, true, true, 1750, kChordLbRb);
    CHECK(s2.navUp, "Left Stick Up re-triggers cleanly after releasing past hysteresis");
}

static void testMenuChordsAndEndScene() {
    // Round-trip INI tokens
    for (int c = 0; c < kChordCount; ++c) {
        CHECK(parseMenuChord(menuChordIniToken(c), -1) == c, "chord token round-trip");
    }
    CHECK(parseMenuChord("LB+RB") == kChordLbRb, "parse LB+RB");
    CHECK(parseMenuChord("lb+dpad_down") == kChordLbDpadDown, "parse lowercase lb+dpad_down");
    CHECK(parseMenuChord("LB+VIEW") == kChordLbBack, "parse LB+VIEW");
    CHECK(parseMenuChord("L3+R3") == kChordL3R3, "parse L3+R3");

    GamepadController ctrl;
    PadGamepad gp{};

    // Press LB+RB chord at t=100 -> must fire menuChordJustPressed and suppress individual LB/RB
    gp.buttons = kBtnLeftShoulder | kBtnRightShoulder;
    GamepadFrame f1 = ctrl.processSample(gp, true, true, 100, kChordLbRb);
    CHECK(f1.menuChordJustPressed, "LB+RB chord rising edge");
    CHECK(f1.menuChordHeld, "LB+RB chord held");
    CHECK((f1.justPressed & (kBtnLeftShoulder | kBtnRightShoulder)) == 0,
          "individual LB/RB suppressed on chord tick");

    // Release at t=300 (< 1000ms) -> menuChordTap fires, hold does NOT fire
    gp.buttons = 0;
    GamepadFrame f2 = ctrl.processSample(gp, true, true, 300, kChordLbRb);
    CHECK(f2.menuChordTap, "LB+RB quick release fires menuChordTap");
    CHECK(!f2.menuChordHoldFired, "LB+RB quick release does NOT fire hold");

    // Hold LB+RB for >= 1000ms -> menuChordHoldFired fires once, release does NOT fire tap
    gp.buttons = kBtnLeftShoulder | kBtnRightShoulder;
    ctrl.processSample(gp, true, true, 1000, kChordLbRb);
    GamepadFrame h1 = ctrl.processSample(gp, true, true, 1950, kChordLbRb);
    CHECK(!h1.menuChordHoldFired, "hold not fired at 950ms");
    GamepadFrame h2 = ctrl.processSample(gp, true, true, 2000, kChordLbRb);
    CHECK(h2.menuChordHoldFired, "hold fires at 1000ms");
    GamepadFrame h3 = ctrl.processSample(gp, true, true, 2100, kChordLbRb);
    CHECK(!h3.menuChordHoldFired, "hold fires only once");
    gp.buttons = 0;
    GamepadFrame h4 = ctrl.processSample(gp, true, true, 2200, kChordLbRb);
    CHECK(!h4.menuChordTap, "release after hold does NOT fire tap");

    // End-Scene chord: LB+B
    gp.buttons = kBtnLeftShoulder | kBtnB;
    GamepadFrame e1 = ctrl.processSample(gp, true, true, 3000, kChordLbRb);
    CHECK(e1.endSceneChordPressed, "LB+B triggers endSceneChordPressed");
    CHECK((e1.justPressed & kBtnB) == 0, "B suppressed on LB+B end-scene chord");

    // Back/View hold >= 800ms
    gp.buttons = kBtnBack;
    ctrl.processSample(gp, true, true, 4000, kChordLbRb);
    GamepadFrame b1 = ctrl.processSample(gp, true, true, 4799, kChordLbRb);
    CHECK(!b1.backHoldFired, "Back hold not fired before 800ms");
    GamepadFrame b2 = ctrl.processSample(gp, true, true, 4800, kChordLbRb);
    CHECK(b2.backHoldFired, "Back hold fires at 800ms");
}

static void testSyntheticInjectionAndJsonParser() {
    // JSON parser tests
    const SyntheticCommand c1 = parseSyntheticJson(
        R"({"seq": 42, "buttons": ["LB", "RB", "A"], "lt": 0.5, "rt": 255, "lx": -0.5, "ly": 1.0, "rx": 0.75, "ry": -0.25, "duration_ms": 300})");
    CHECK(c1.valid && !c1.clear, "valid JSON command");
    CHECK(c1.seq == 42, "seq parsed");
    CHECK(c1.durationMs == 300, "duration_ms parsed");
    CHECK(c1.gamepad.buttons == (kBtnLeftShoulder | kBtnRightShoulder | kBtnA), "buttons array parsed");
    CHECK(c1.gamepad.leftTrigger >= 127 && c1.gamepad.leftTrigger <= 128, "normalized lt parsed");
    CHECK(c1.gamepad.rightTrigger == 255, "raw rt parsed");
    CHECK(c1.gamepad.thumbLX < -16000 && c1.gamepad.thumbLY == 32767, "lx/ly parsed");
    CHECK(c1.gamepad.thumbRX > 24000 && c1.gamepad.thumbRY < -8000, "rx/ry parsed");

    const SyntheticCommand cClear = parseSyntheticJson(R"({"seq": 43, "clear": true})");
    CHECK(cClear.valid && cClear.clear && cClear.seq == 43, "clear command parsed");

    const SyntheticCommand cBad = parseSyntheticJson("not json at all");
    CHECK(!cBad.valid, "malformed JSON rejected");

    // In-process synthetic injection + auto-expiry
    GamepadController ctrl;
    PadGamepad gp{};
    gp.buttons = kBtnX;
    gp.thumbRX = 32767;
    ctrl.injectSynthetic(gp, 200, 1000);
    CHECK(ctrl.isSyntheticActive(), "synthetic active immediately after inject");

    GamepadFrame p1 = ctrl.poll(1050, true, kChordLbRb);
    CHECK(p1.connected && p1.synthetic, "poll reports synthetic connected at t=1050");
    CHECK((p1.justPressed & kBtnX) != 0, "synthetic X justPressed");
    CHECK(p1.rx > 0.99f, "synthetic RX = +1.0");

    // At t=1200 (1000 + 200ms) -> MUST expire automatically so input never sticks!
    GamepadFrame p2 = ctrl.poll(1200, true, kChordLbRb);
    CHECK(!ctrl.isSyntheticActive(), "synthetic auto-expired at t=1200");
    CHECK(!p2.connected && p2.held == 0 && p2.rx == 0.0f, "expired synthetic returns clean neutral state");

    // Disabled config clears synthetic/connected state cleanly
    ctrl.injectSynthetic(gp, 500, 2000);
    GamepadFrame pDis = ctrl.poll(2050, false, kChordLbRb);
    CHECK(!pDis.connected && pDis.held == 0, "gamepadEnabled=false suppresses all gamepad input");
}

int main() {
    testDeadzonesAndTriggers();
    testEdgeDetectionAndAutoRepeat();
    testMenuChordsAndEndScene();
    testSyntheticInjectionAndJsonParser();
    std::printf("test_gamepad: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
