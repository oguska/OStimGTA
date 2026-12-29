// tests/test_voice_lipsync.cpp — Unit tests for 50 Hz audio lip-sync envelope extraction,
// acoustic speech-vs-moan classification, lock-free ActorLipSyncSlot interpolation,
// and dual-mode (moan vs speech) FacePose articulation.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>

#include "audio_engine.h"
#include "facial_engine.h"

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);       \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

static bool loadSimpleWavMono(const char* path, std::vector<float>& outMono, uint32_t& outSr) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (buf.size() < 44) return false;
    uint16_t ch = 0, bps = 0;
    uint32_t sr = 0;
    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        uint32_t sz = 0;
        std::memcpy(&sz, buf.data() + pos + 4, 4);
        if (std::memcmp(buf.data() + pos, "fmt ", 4) == 0 && pos + 24 <= buf.size()) {
            std::memcpy(&ch, buf.data() + pos + 10, 2);
            std::memcpy(&sr, buf.data() + pos + 12, 4);
            std::memcpy(&bps, buf.data() + pos + 22, 2);
        } else if (std::memcmp(buf.data() + pos, "data", 4) == 0 && bps == 16 && (ch == 1 || ch == 2)) {
            const size_t dataStart = pos + 8;
            const size_t dataBytes = std::min<size_t>(sz, buf.size() - dataStart);
            const size_t frames = dataBytes / (ch * 2u);
            outMono.resize(frames);
            for (size_t i = 0; i < frames; ++i) {
                int16_t l = 0, r = 0;
                std::memcpy(&l, buf.data() + dataStart + i * ch * 2u, 2);
                if (ch == 2) {
                    std::memcpy(&r, buf.data() + dataStart + i * 4u + 2u, 2);
                    outMono[i] = 0.5f * (l + r) / 32768.0f;
                } else {
                    outMono[i] = l / 32768.0f;
                }
            }
            outSr = sr;
            return !outMono.empty();
        }
        pos += 8 + sz + (sz & 1u);
    }
    return false;
}

int main() {
    using namespace ostim;
    using namespace ostim::face_driver;

    constexpr uint32_t kRate  = 44100;
    constexpr float    kTwoPi = 6.28318530717958647692f;

    // 1. Pure sustained moan with a 300ms short breath gap in the middle:
    //    must classify as moan AND keep mouth open across the short breath (peak-hold)!
    std::vector<float> moanMono(kRate * 2u, 0.0f);
    for (uint32_t i = kRate * 2 / 10; i < kRate * 8 / 10; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kRate);
        moanMono[i] = 0.75f * (std::sin(kTwoPi * 320.0f * t) + 0.35f * std::sin(kTwoPi * 640.0f * t));
    }
    // 300ms short breath gap: 0.80s..1.10s (frames 40..55) is silent!
    for (uint32_t i = kRate * 11 / 10; i < kRate * 17 / 10; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kRate);
        moanMono[i] = 0.75f * (std::sin(kTwoPi * 320.0f * t) + 0.35f * std::sin(kTwoPi * 640.0f * t));
    }
    const LipSyncClip moanEnv = buildLipSyncEnvelopeFromMono(moanMono, kRate);
    CHECK(moanEnv.frames.size() == 100u);
    CHECK(moanEnv.speechiness < 40);  // must classify as pure moan
    CHECK(moanEnv.frames[30].amp > 160);
    // Mid-breath at 0.96s (frame 48): jaw MUST stay open (> 140), NOT drop toward 0!
    CHECK(moanEnv.frames[48].amp > 140);

    // 2. Articulated speech (rapid 5 Hz vowel/sibilant consonant alternation with sharp dips)
    std::vector<float> speechMono(kRate * 2u, 0.0f);
    uint32_t rng = 0x12345678u;
    for (uint32_t i = 0; i < kRate * 2u; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kRate);
        const float phase = std::fmod(t, 0.20f);  // 5 syllables/sec
        if (phase < 0.045f) {
            // Unvoiced high-freq sibilant/fricative consonant burst (/s/, /t/)
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            const float white = (static_cast<float>(rng & 0xFFFFu) / 32768.0f) - 1.0f;
            speechMono[i] = 0.55f * white;
        } else if (phase < 0.145f) {
            // Voiced vowel (low F0 + F1)
            speechMono[i] = 0.80f * std::sin(kTwoPi * 260.0f * t);
        } else {
            // Brief consonant closure gap (55 ms)
            speechMono[i] = 0.0f;
        }
    }
    const LipSyncClip speechEnv = buildLipSyncEnvelopeFromMono(speechMono, kRate);
    CHECK(speechEnv.frames.size() == 100u);
    CHECK(speechEnv.speechiness > 140);  // must classify as speech!

    // 3. Real OStim moan & climax WAVs from dist/ must classify as non-verbal moans (low speechiness)
    {
        std::vector<float> realMono;
        uint32_t realSr = 0;
        if (loadSimpleWavMono("dist/OStimGTA/sounds/actor/moan/female/moanfemale_0.wav", realMono, realSr)) {
            const LipSyncClip rc = buildLipSyncEnvelopeFromMono(realMono, realSr);
            CHECK(rc.speechiness < 50);
        }
        if (loadSimpleWavMono("dist/OStimGTA/sounds/actor/climax/female/climaxfemale_0.wav", realMono, realSr)) {
            const LipSyncClip rc = buildLipSyncEnvelopeFromMono(realMono, realSr);
            CHECK(rc.speechiness < 60);
        }
    }

    // 4. Int16 PCM overload matches mono float extraction
    std::vector<uint8_t> pcm16(moanMono.size() * 2u);
    for (size_t i = 0; i < moanMono.size(); ++i) {
        const int16_t s = static_cast<int16_t>(std::lround(std::clamp(moanMono[i], -1.0f, 1.0f) * 32767.0f));
        std::memcpy(pcm16.data() + i * 2u, &s, 2u);
    }
    const LipSyncClip moan16 = buildLipSyncEnvelopeFromInt16(pcm16.data(), pcm16.size(), 1, kRate);
    CHECK(moan16.frames.size() == moanEnv.frames.size());
    CHECK(moan16.speechiness == moanEnv.speechiness);

    // 5. Dual-mode FacePose verification: Moan vs Speech kinematics
    setLipSyncConfig(true, 1.0f);
    const uint64_t t0 = 100000ULL;

    ActorFaceParams p{};
    p.isFemale     = true;
    p.curMood      = FaceMood::Slow;
    p.prevMood     = FaceMood::Slow;
    p.excitement01 = 0.6f;
    p.intensity    = 1.0f;
    p.sceneStartMs = t0;
    ActorFaceSlot slot{};

    // Moan mode: heavy relaxed jaw swell + upper-face lid/brow coupling, NO mouth_stretch chattering
    onVocalAudioStart(0, VocalKind::Moan,
                      &moanEnv.frames[0].amp, &moanEnv.frames[0].funnel,
                      sizeof(LipSyncFrame), static_cast<uint32_t>(moanEnv.frames.size()),
                      20.0f, false, moanEnv.speechiness, t0);

    float amp = 0.0f, fun = 0.0f, sp = 1.0f;
    VocalKind vk = VocalKind::None;
    bool muffled = true;
    CHECK(sampleLipSync(0, t0 + 1000ULL, amp, fun, sp, vk, muffled));
    CHECK(amp > 0.65f);
    CHECK(sp < 0.20f);
    CHECK(vk == VocalKind::Moan);
    CHECK(!muffled);

    const FacePose moanPeak = evaluateActorPose(0, slot, p, t0 + 1000ULL);
    // Compare with speech mode at same amplitude: moan should have heavier lids & less lip pucker/stretch chatter
    FacePose basePose = evalMoodPose(p, p.curMood, 0.0f, 1.0f, 0.8f, VocalKind::Moan);
    FacePose asMoan   = basePose;
    FacePose asSpeech = basePose;
    applyAudioLipSync(asMoan,   FaceMood::Slow, true, 0.85f, 0.10f, 0.0f, VocalKind::Moan, false, 1.0f);
    applyAudioLipSync(asSpeech, FaceMood::Slow, true, 0.85f, 0.10f, 1.0f, VocalKind::Moan, false, 1.0f);
    CHECK(asMoan.eye_lid < asSpeech.eye_lid - 0.05f);           // moan couples upper-face lids
    CHECK(asMoan.mouth_stretch_l < asSpeech.mouth_stretch_l);   // moan does NOT stretch mouth corners like speech
    // On a brief dip (amp=0.05), moan keeps jaw softly parted, whereas speech snaps jaw closer to closed
    FacePose dipMoan   = basePose;
    FacePose dipSpeech = basePose;
    applyAudioLipSync(dipMoan,   FaceMood::Slow, true, 0.05f, 0.50f, 0.0f, VocalKind::Moan, false, 1.0f);
    applyAudioLipSync(dipSpeech, FaceMood::Slow, true, 0.05f, 0.50f, 1.0f, VocalKind::Moan, false, 1.0f);
    CHECK(dipMoan.jaw_y < dipSpeech.jaw_y - 0.08f);             // moan does NOT snap jaw shut on dips!
    CHECK(moanPeak.jaw_y < -0.18f);

    // Oral giver mouth geometry must NOT be overwritten by lip-sync
    p.curMood = p.prevMood = FaceMood::OralFemaleGiver;
    p.curOralOpen = p.prevOralOpen = 1.0f;
    const FacePose poseOral = evaluateActorPose(0, slot, p, t0 + 1000ULL);
    CHECK(poseOral.jaw_y <= -0.95f);

    // Post-clip moan tail (500ms after 2000ms clip end) -> stays softly open with gentle ease-out melt
    CHECK(sampleLipSync(0, t0 + 2500ULL, amp, fun, sp, vk, muffled));
    CHECK(amp > 0.15f);

    // Past end of clip + 1150ms moan tail -> returns false
    CHECK(!sampleLipSync(0, t0 + 3250ULL, amp, fun, sp, vk, muffled));

    // Rapid consecutive moans (short moan interval): Clip B starts at t0+1000ms (while Clip A is at peak amp > 0.65)
    // with 200ms of leading silence. Carry-over must prevent ANY instant mouth snap-shut!
    LipSyncClip clipB{};
    clipB.speechiness = 0;
    clipB.frames.resize(50);  // 1000ms clip
    for (size_t i = 0; i < 10; ++i) { clipB.frames[i].amp = 0;   clipB.frames[i].funnel = 128; }  // 200ms leading silence
    for (size_t i = 10; i < 50; ++i){ clipB.frames[i].amp = 220; clipB.frames[i].funnel = 110; }
    float ampBefore = 0.0f;
    CHECK(sampleLipSync(0, t0 + 1000ULL, ampBefore, fun, sp, vk, muffled));
    CHECK(ampBefore > 0.65f);
    onVocalAudioStart(0, VocalKind::Moan,
                      &clipB.frames[0].amp, &clipB.frames[0].funnel,
                      sizeof(LipSyncFrame), static_cast<uint32_t>(clipB.frames.size()),
                      20.0f, false, clipB.speechiness, t0 + 1000ULL);
    float ampAt0 = 0.0f, ampAt40 = 0.0f, ampAt140 = 0.0f;
    CHECK(sampleLipSync(0, t0 + 1000ULL, ampAt0,   fun, sp, vk, muffled));
    CHECK(sampleLipSync(0, t0 + 1040ULL, ampAt40,  fun, sp, vk, muffled));
    CHECK(sampleLipSync(0, t0 + 1140ULL, ampAt140, fun, sp, vk, muffled));
    CHECK(std::fabs(ampAt0 - ampBefore) < 0.01f);  // zero discontinuity at exact overlap instant
    CHECK(ampAt40  > ampBefore * 0.90f);           // smooth release, never snaps shut
    CHECK(ampAt140 > ampBefore * 0.75f);           // still softly open through 140ms of leading silence

    // Disabled lip-sync -> sampleLipSync returns false
    setLipSyncConfig(false, 1.0f);
    CHECK(!sampleLipSync(0, t0 + 1000ULL, amp, fun, sp, vk, muffled));

    clearActorLipSync(0);
    std::printf("PASS: all dual-mode (moan vs speech) voice & audio lip-sync tests passed!\n");
    return 0;
}
