// src/audio_engine.h — Zero-external-lib XAudio2 3D-panned WAV sound engine for OStimGTA.
// Dynamically loads xaudio2_9.dll (fallback xaudio2_8.dll) via LoadLibraryW + GetProcAddress
// into a process-persistent PersistentXAudioCtx (published via __OSTIMGTA_XAUDIO_CTX_V1) with
// process-heap active PCM buffers. NEVER touches XAudio2/COM or calls FreeLibrary under
// DllMain Loader Lock, eliminating 100% of ViceHook Insert reload deadlocks and audio UAFs.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "natives.h"

namespace ostim {

// Compact 50 Hz (20 ms hop) precomputed audio envelope for real-time mouth/lip-sync.
struct LipSyncFrame {
    uint8_t amp    = 0;  // 0..255 noise-gated normalized loudness (slow-release for moans, crisp for speech)
    uint8_t funnel = 0;  // 0..255 vowel rounding / muffled hint (0=wide open "ah", 255=rounded "oo")
};

struct LipSyncClip {
    static constexpr int    kFrameMs   = 20;   // 50 Hz
    static constexpr size_t kMaxFrames = 512;  // up to 10.24 seconds per vocal clip
    uint8_t                   speechiness = 0; // 0=pure moan/non-verbal vocalization, 255=articulated speech/dirty talk
    std::vector<LipSyncFrame> frames;
};

// Shared pure-math envelope extractor & speech-vs-moan classifier
// (used by both Windows XAudio2 and Linux PengVIn WAV loaders).
inline LipSyncClip buildLipSyncEnvelopeFromMono(const std::vector<float>& mono, uint32_t sampleRate) {
    LipSyncClip out{};
    if (mono.empty() || sampleRate < 8000u) return out;

    const size_t hop = std::max<size_t>(1u, static_cast<size_t>(sampleRate) * LipSyncClip::kFrameMs / 1000u);
    const size_t numFrames = std::min<size_t>((mono.size() + hop - 1u) / hop, LipSyncClip::kMaxFrames);
    if (numFrames == 0) return out;

    // Sample-rate-invariant 1-pole filters for spectral tilt:
    //   HPF > 2800 Hz captures unvoiced consonants/sibilants; LPF < 700 Hz captures voiced F0+F1 vowels.
    constexpr float kTwoPi = 6.28318530717958647692f;
    const float dt   = 1.0f / static_cast<float>(sampleRate);
    const float rcHi = 1.0f / (kTwoPi * 2800.0f);
    const float aHi  = rcHi / (rcHi + dt);
    const float rcLo = 1.0f / (kTwoPi * 700.0f);
    const float aLo  = dt / (rcLo + dt);

    std::vector<float> rms(numFrames, 0.0f);
    std::vector<float> funRaw(numFrames, 0.5f);
    std::vector<float> tilt(numFrames, 0.0f);
    float maxRms = 0.0f;
    float hp     = 0.0f;
    float lp     = 0.0f;
    float prevX  = mono[0];

    for (size_t f = 0; f < numFrames; ++f) {
        const size_t start = f * hop;
        const size_t end   = std::min<size_t>(start + hop, mono.size());
        const size_t n     = end - start;
        if (n == 0) continue;

        double sumSq = 0.0;
        double sumHi = 0.0;
        double sumLo = 0.0;
        size_t zc    = 0;
        float  prev  = mono[start];
        for (size_t i = start; i < end; ++i) {
            const float s = mono[i];
            hp    = aHi * (hp + s - prevX);
            lp    = lp + aLo * (s - lp);
            prevX = s;
            sumSq += static_cast<double>(s) * static_cast<double>(s);
            sumHi += static_cast<double>(hp) * static_cast<double>(hp);
            sumLo += static_cast<double>(lp) * static_cast<double>(lp);
            if ((s >= 0.0f && prev < 0.0f) || (s < 0.0f && prev >= 0.0f)) {
                ++zc;
            }
            prev = s;
        }
        const float r = static_cast<float>(std::sqrt(sumSq / static_cast<double>(n)));
        const float h = static_cast<float>(std::sqrt(sumHi / static_cast<double>(n)));
        const float l = static_cast<float>(std::sqrt(sumLo / static_cast<double>(n)));
        rms[f]  = r;
        tilt[f] = h / std::max(h + l, 1e-6f);
        if (r > maxRms) maxRms = r;

        // Effective zero-crossing frequency: lower (<450 Hz) -> rounded "oo"/"mm" funnel;
        // higher (>1100 Hz) -> wide open "ah" / breathy gasp.
        const float zcrHz = (static_cast<float>(zc) / static_cast<float>(n)) * static_cast<float>(sampleRate) * 0.5f;
        const float open01 = std::clamp((zcrHz - 260.0f) / 1150.0f, 0.0f, 1.0f);
        funRaw[f] = 1.0f - open01;
    }

    if (maxRms < 1e-4f) return out;
    const float gate  = std::max(0.010f, maxRms * 0.08f);
    const float denom = std::max(1e-4f, maxRms - gate);

    std::vector<float> norm(numFrames, 0.0f);
    for (size_t f = 0; f < numFrames; ++f) {
        if (rms[f] > gate) {
            const float lin = std::clamp((rms[f] - gate) / denom, 0.0f, 1.0f);
            norm[f] = std::pow(lin, 0.72f);
        }
    }

    // Crisp 3-tap syllable envelope (speech)
    std::vector<float> ampSpeech(numFrames, 0.0f);
    for (size_t f = 0; f < numFrames; ++f) {
        const float aPrev = (f > 0) ? norm[f - 1] : norm[f];
        const float aNext = (f + 1 < numFrames) ? norm[f + 1] : norm[f];
        ampSpeech[f] = std::clamp(0.25f * aPrev + 0.50f * norm[f] + 0.25f * aNext, 0.0f, 1.0f);
    }

    // Acoustic speech-vs-moan classification:
    //   Moans/gasps/climax: sustained vocalic swells, steady spectral tilt (low tSpan & |dT|), slow modulation.
    //   Spoken dirty talk:  rapid vowel<->consonant alternation (high tSpan & |dT|), 3-8 Hz syllable dips.
    std::vector<float> activeTilts;
    activeTilts.reserve(numFrames);
    double sumDt = 0.0;
    size_t cntDt = 0;
    double sumFastMod = 0.0;
    size_t cntActive = 0;

    for (size_t f = 0; f < numFrames; ++f) {
        if (ampSpeech[f] > 0.10f) {
            activeTilts.push_back(tilt[f]);
            ++cntActive;
            const size_t lo = (f > 6) ? (f - 6) : 0;
            const size_t hi = std::min(numFrames, f + 7);
            float avg = 0.0f;
            for (size_t k = lo; k < hi; ++k) avg += ampSpeech[k];
            avg /= static_cast<float>(hi - lo);
            sumFastMod += std::fabs(ampSpeech[f] - avg);
        }
        if (f > 0 && ampSpeech[f] > 0.12f && ampSpeech[f - 1] > 0.12f) {
            sumDt += std::fabs(tilt[f] - tilt[f - 1]);
            ++cntDt;
        }
    }

    float tSpan = 0.0f;
    if (activeTilts.size() >= 5u) {
        std::sort(activeTilts.begin(), activeTilts.end());
        const size_t i95 = std::min(activeTilts.size() - 1u, (activeTilts.size() * 95u) / 100u);
        const size_t i10 = (activeTilts.size() * 10u) / 100u;
        tSpan = activeTilts[i95] - activeTilts[i10];
    }
    const float meanDt  = (cntDt > 0) ? static_cast<float>(sumDt / static_cast<double>(cntDt)) : 0.0f;
    const float fastMod = (cntActive > 0) ? static_cast<float>(sumFastMod / static_cast<double>(cntActive)) : 0.0f;

    // Sharp consonant/syllable valley closures per active second
    size_t closures = 0;
    size_t lastC    = 0;
    for (size_t f = 2; f + 2 < numFrames; ++f) {
        if (closures > 0 && f < lastC + 4u) continue;
        float leftPk = 0.0f, rightPk = 0.0f;
        const size_t lStart = (f > 4u) ? (f - 4u) : 0u;
        for (size_t k = lStart; k < f; ++k) leftPk = std::max(leftPk, ampSpeech[k]);
        const size_t rEnd = std::min(numFrames, f + 5u);
        for (size_t k = f + 1u; k < rEnd; ++k) rightPk = std::max(rightPk, ampSpeech[k]);
        const float minPk = std::min(leftPk, rightPk);
        if (minPk > 0.35f && ampSpeech[f] < minPk - 0.22f) {
            ++closures;
            lastC = f;
        }
    }
    const float activeDurSec = std::max(static_cast<float>(cntActive) * 0.02f, 0.25f);
    const float closureRate  = static_cast<float>(closures) / activeDurSec;

    const float sTspan = std::clamp((tSpan - 0.34f) / 0.30f, 0.0f, 1.0f);
    const float sDt    = std::clamp((meanDt - 0.038f) / 0.024f, 0.0f, 1.0f);
    const float sMod   = std::clamp((fastMod - 0.125f) / 0.065f, 0.0f, 1.0f);
    const float sCr    = std::clamp((closureRate - 1.2f) / 2.0f, 0.0f, 1.0f);
    const float speech01 = std::clamp(0.40f * sTspan + 0.30f * sDt + 0.15f * sMod + 0.15f * sCr, 0.0f, 1.0f);
    out.speechiness = static_cast<uint8_t>(std::lround(speech01 * 255.0f));

    // Slow sustained moan envelope with peak-hold (~480ms):
    //   When moaning, the mouth opens smoothly (~90ms) and STAYS open across short breaths (<480ms)
    //   instead of partially closing and reopening (which creates a "talking" effect).
    //   Only after a genuine pause (>480ms) does it gently relax (~800ms).
    std::vector<float> ampMoanRaw(numFrames, 0.0f);
    float env = 0.0f;
    int   holdLeft = 0;
    constexpr int kMoanHoldFrames = 24;  // 480 ms peak-hold across short breaths
    for (size_t f = 0; f < numFrames; ++f) {
        const float target = norm[f];
        if (target >= env) {
            env += 0.22f * (target - env);
            if (target > 0.18f) holdLeft = kMoanHoldFrames;
        } else if (holdLeft > 0) {
            // Short breath / micro-dip: keep mouth open with only tiny natural breath float (<8% over 200ms)
            --holdLeft;
            env += 0.008f * (target - env);
        } else {
            // Genuine pause / end of vocalization: gentle slow melt
            env += 0.025f * (target - env);
        }
        ampMoanRaw[f] = env;
    }
    std::vector<float> ampMoan(numFrames, 0.0f);
    for (size_t f = 0; f < numFrames; ++f) {
        auto at = [&](int idx) {
            return ampMoanRaw[static_cast<size_t>(std::clamp(idx, 0, static_cast<int>(numFrames) - 1))];
        };
        const int fi = static_cast<int>(f);
        ampMoan[f] = std::clamp(
            0.12f * at(fi - 2) + 0.22f * at(fi - 1) + 0.32f * at(fi) + 0.22f * at(fi + 1) + 0.12f * at(fi + 2),
            0.0f, 1.0f);
    }

    // Smooth vowel rounding:
    //   Speech: 5-tap smooth tracks crisp vowel shifts (oo vs ah).
    //   Moan:   15-tap (~300ms) heavy low-pass prevents rapid lip-shape flapping during sustained moans.
    out.frames.resize(numFrames);
    for (size_t f = 0; f < numFrames; ++f) {
        const float aFinal = std::clamp(ampMoan[f] + (ampSpeech[f] - ampMoan[f]) * speech01, 0.0f, 1.0f);

        // Speech funnel (5-tap)
        const size_t sLo = (f > 2u) ? (f - 2u) : 0u;
        const size_t sHi = std::min(numFrames, f + 3u);
        float fSpeech = 0.0f;
        for (size_t k = sLo; k < sHi; ++k) fSpeech += funRaw[k];
        fSpeech /= static_cast<float>(sHi - sLo);

        // Moan funnel (15-tap, gently centered toward soft relaxed rounding)
        const size_t mLo = (f > 7u) ? (f - 7u) : 0u;
        const size_t mHi = std::min(numFrames, f + 8u);
        float fMoan = 0.0f;
        for (size_t k = mLo; k < mHi; ++k) fMoan += funRaw[k];
        fMoan /= static_cast<float>(mHi - mLo);
        fMoan = 0.35f + 0.35f * fMoan;

        const float fFinal = std::clamp(fMoan + (fSpeech - fMoan) * speech01, 0.0f, 1.0f);

        out.frames[f].amp    = static_cast<uint8_t>(std::lround(aFinal * 255.0f));
        out.frames[f].funnel = static_cast<uint8_t>(std::lround(fFinal * 255.0f));
    }
    return out;
}

inline LipSyncClip buildLipSyncEnvelopeFromInt16(const uint8_t* pcmBytes,
                                                 size_t byteCount,
                                                 uint16_t channels,
                                                 uint32_t sampleRate) {
    if (!pcmBytes || byteCount < 2u || channels == 0u || channels > 2u) return {};
    const size_t frameBytes = static_cast<size_t>(channels) * 2u;
    const size_t numSamples = byteCount / frameBytes;
    if (numSamples == 0) return {};

    std::vector<float> mono(numSamples);
    constexpr float kInv32768 = 1.0f / 32768.0f;
    if (channels == 1u) {
        for (size_t i = 0; i < numSamples; ++i) {
            int16_t s = 0;
            std::memcpy(&s, pcmBytes + i * 2u, 2u);
            mono[i] = static_cast<float>(s) * kInv32768;
        }
    } else {
        for (size_t i = 0; i < numSamples; ++i) {
            int16_t l = 0, r = 0;
            std::memcpy(&l, pcmBytes + i * 4u, 2u);
            std::memcpy(&r, pcmBytes + i * 4u + 2u, 2u);
            mono[i] = 0.5f * (static_cast<float>(l) + static_cast<float>(r)) * kInv32768;
        }
    }
    return buildLipSyncEnvelopeFromMono(mono, sampleRate);
}

inline LipSyncClip buildLipSyncEnvelopeFromFloat(const float* samples,
                                                 size_t sampleCount,
                                                 uint16_t channels,
                                                 uint32_t sampleRate) {
    if (!samples || sampleCount == 0u || channels == 0u || channels > 2u) return {};
    const size_t numFrames = sampleCount / channels;
    if (numFrames == 0) return {};
    std::vector<float> mono(numFrames);
    if (channels == 1u) {
        std::memcpy(mono.data(), samples, numFrames * sizeof(float));
    } else {
        for (size_t i = 0; i < numFrames; ++i) {
            mono[i] = 0.5f * (samples[i * 2u] + samples[i * 2u + 1u]);
        }
    }
    return buildLipSyncEnvelopeFromMono(mono, sampleRate);
}

#ifndef OSTIM_PENGVIN

class AudioEngine {
public:
    static constexpr int         kMaxVoices         = 16;
    static constexpr float       kPi                = 3.14159265358979323846f;
    static constexpr uint32_t    kPersistentMagic   = 0x4F534155u;  // "OSAU"
    static constexpr uint32_t    kPersistentVersion = 1u;
    static constexpr const char* kPersistentEnvVar  = "__OSTIMGTA_XAUDIO_CTX_V1";

    struct PersistentVoiceSlot {
        IXAudio2SourceVoice* voice;
        uint16_t             channels;
        uint32_t             sampleRate;
        uint16_t             bitsPerSample;
        ULONGLONG            startedTick;
        uint8_t*             activePcm;
        size_t               activePcmCap;
    };

    struct PersistentXAudioCtx {
        uint32_t                magic;
        uint32_t                version;
        HMODULE                 xaudioMod;
        IXAudio2*               xaudio;
        IXAudio2MasteringVoice* masterVoice;
        uint32_t                masterChannels;
        uint32_t                voiceCount;
        PersistentVoiceSlot     voices[kMaxVoices];
    };
    static_assert(std::is_trivially_copyable_v<PersistentXAudioCtx>,
                  "PersistentXAudioCtx must be trivially copyable for SEH peek");

    AudioEngine() = default;
    // Safe no-op with respect to XAudio2/COM: NEVER calls any XAudio2 method, FreeLibrary,
    // or HeapFree on PersistentXAudioCtx / activePcm (may run under DllMain Loader Lock).
    ~AudioEngine() = default;

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Initializes or reattaches to process-persistent XAudio2 (MUST run on script thread,
    // NEVER under Loader Lock) and caches all .wav clips under `<baseDir>\sounds\`.
    bool init(const std::wstring& baseDir) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (ready_ && ctx_) return true;

        // Best-effort COM init via dynamic ole32.dll lookup (no ole32.lib static link needed)
        initComDynamic();

        PersistentXAudioCtx* ctx = findPersistentCtx();
        if (ctx) {
            // Reattach to existing process-persistent XAudio2 instance; stop any voices
            // safely OUTSIDE Loader Lock before loading new clips.
            stopAllCtxVoices(ctx);
        } else {
            // First load in this process: load XAudio2 (2.9 on Win10/11, fallback 2.8)
            HMODULE xaudioMod = LoadLibraryW(L"xaudio2_9.dll");
            if (!xaudioMod) xaudioMod = LoadLibraryW(L"xaudio2_8.dll");
            if (!xaudioMod) return false;

            using XAudio2CreateFn = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
            auto createFn = reinterpret_cast<XAudio2CreateFn>(
                GetProcAddress(xaudioMod, "XAudio2Create"));
            if (!createFn) {
                FreeLibrary(xaudioMod);
                return false;
            }

            IXAudio2* xa = nullptr;
            if (FAILED(createFn(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR)) || !xa) {
                FreeLibrary(xaudioMod);
                return false;
            }

            IXAudio2MasteringVoice* mv = nullptr;
            if (FAILED(xa->CreateMasteringVoice(&mv)) || !mv) {
                guardedReleaseXAudio(xa);
                FreeLibrary(xaudioMod);
                return false;
            }

            // Pin xaudio2 DLL for process lifetime so it NEVER unloads under Loader Lock
            HMODULE pinnedMod = nullptr;
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                reinterpret_cast<LPCWSTR>(createFn),
                &pinnedMod);

            ctx = static_cast<PersistentXAudioCtx*>(
                HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(PersistentXAudioCtx)));
            if (!ctx) {
                guardedDestroyMasteringVoice(mv);
                guardedReleaseXAudio(xa);
                return false;
            }

            XAUDIO2_VOICE_DETAILS masterDetails{};
            mv->GetVoiceDetails(&masterDetails);
            const uint32_t dstCh = std::max<uint32_t>(1u, std::min<uint32_t>(masterDetails.InputChannels, 8u));

            ctx->magic          = kPersistentMagic;
            ctx->version        = kPersistentVersion;
            ctx->xaudioMod      = pinnedMod ? pinnedMod : xaudioMod;
            ctx->xaudio         = xa;
            ctx->masterVoice    = mv;
            ctx->masterChannels = dstCh;
            ctx->voiceCount     = kMaxVoices;

            char envBuf[48] = {};
            std::snprintf(envBuf, sizeof(envBuf), "%llX",
                          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ctx)));
            SetEnvironmentVariableA(kPersistentEnvVar, envBuf);
        }

        ctx_            = ctx;
        masterChannels_ = std::max<uint32_t>(1u, std::min<uint32_t>(ctx_->masterChannels, 8u));
        ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);

        // Resolve sounds root (supports passing either `...\OStimGTA` or `...\OStimGTA\sounds`)
        categories_.clear();
        voicePacks_.clear();
        voicePackOrder_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;

        std::wstring soundsRoot = trimTrailingSlash(baseDir);
        if (!endsWithInsensitive(soundsRoot, L"\\sounds")) {
            soundsRoot += L"\\sounds";
        }
        soundsRoot_ = soundsRoot;

        loadCategoryLocked(categories_, "moan_f",         soundsRoot + L"\\actor\\moan\\female");
        loadCategoryLocked(categories_, "moan_m",         soundsRoot + L"\\actor\\moan\\male");
        loadCategoryLocked(categories_, "moan_muffled_f", soundsRoot + L"\\actor\\moan_muffled\\female");
        loadCategoryLocked(categories_, "moan_muffled_m", soundsRoot + L"\\actor\\moan_muffled\\male");
        loadCategoryLocked(categories_, "moan_intense_f", soundsRoot + L"\\actor\\moan_intense\\female");
        loadCategoryLocked(categories_, "moan_intense_m", soundsRoot + L"\\actor\\moan_intense\\male");
        loadCategoryLocked(categories_, "climax_f",       soundsRoot + L"\\actor\\climax\\female");
        loadCategoryLocked(categories_, "climax_m",       soundsRoot + L"\\actor\\climax\\male");
        loadCategoryLocked(categories_, "kiss",           soundsRoot + L"\\actor\\kiss");
        loadCategoryLocked(categories_, "laugh",          soundsRoot + L"\\actor\\laugh");
        loadCategoryLocked(categories_, "thrust",         soundsRoot + L"\\effects\\thrust");
        loadCategoryLocked(categories_, "suck",           soundsRoot + L"\\effects\\suck");
        loadCategoryLocked(categories_, "suck_stop",      soundsRoot + L"\\effects\\suck_stop");
        loadCategoryLocked(categories_, "spank",          soundsRoot + L"\\effects\\spank");
        loadCategoryLocked(categories_, "hj",             soundsRoot + L"\\effects\\HJ");

        // Auto-discover custom drop-in voice addons under `sounds\voices\<PackName>\`
        discoverVoicePacksLocked(soundsRoot + L"\\voices");

        rngState_ = static_cast<uint32_t>(GetTickCount64() & 0xFFFFFFFFULL) | 1u;
        ready_    = true;
        return true;
    }

    // UTF-8 overload for callers holding std::string paths
    bool init(const std::string& baseDirUtf8) {
        return init(utf8ToWide(baseDirUtf8));
    }

    // Loader-lock-safe detach: NEVER calls any XAudio2 method, NEVER calls FreeLibrary,
    // and NEVER frees PersistentXAudioCtx or activePcm (which live for the process lifetime).
    void shutdown(bool /*processTerminating*/ = false) {
        std::lock_guard<std::mutex> lock(mtx_);
        ready_ = false;
        ctx_   = nullptr;
        categories_.clear();
        voicePacks_.clear();
        voicePackOrder_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;
    }

    void setVoicePackFemale(const std::string& packName) {
        std::lock_guard<std::mutex> lock(mtx_);
        voicePackFemale_ = packName.empty() ? "default" : packName;
    }

    std::string getVoicePackFemale() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return voicePackFemale_;
    }

    void setVoicePackMale(const std::string& packName) {
        std::lock_guard<std::mutex> lock(mtx_);
        voicePackMale_ = packName.empty() ? "default" : packName;
    }

    std::string getVoicePackMale() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return voicePackMale_;
    }

    // Returns selectable voice pack names for the requested gender:
    // ["default", <custom packs having clips for gender>..., ("random" if >=1 custom pack)]
    std::vector<std::string> listVoicePacks(bool isFemale) const {
        std::lock_guard<std::mutex> lock(mtx_);
        std::vector<std::string> out;
        out.push_back("default");
        size_t customCount = 0;
        for (const auto& key : voicePackOrder_) {
            auto it = voicePacks_.find(key);
            if (it == voicePacks_.end()) continue;
            if ((isFemale && it->second.hasFemale) || (!isFemale && it->second.hasMale)) {
                out.push_back(it->second.displayName);
                ++customCount;
            }
        }
        if (customCount >= 1) {
            out.push_back("random");
        }
        return out;
    }

    size_t customVoicePackCount() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return voicePackOrder_.size();
    }

    void setVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        volume_ = std::clamp(vol, 0.0f, 1.0f);
        if (ctx_ && ctx_->masterVoice) {
            ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);
        }
    }

    float getVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return volume_;
    }

    void setMoanVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        moanVolume_ = std::clamp(vol, 0.0f, 1.0f);
    }

    float getMoanVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return moanVolume_;
    }

    void setSfxVolume(float vol) {
        std::lock_guard<std::mutex> lock(mtx_);
        sfxVolume_ = std::clamp(vol, 0.0f, 1.0f);
    }

    float getSfxVolume() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return sfxVolume_;
    }

    void setMuted(bool muted) {
        std::lock_guard<std::mutex> lock(mtx_);
        muted_ = muted;
        if (ctx_ && ctx_->masterVoice) {
            ctx_->masterVoice->SetVolume(muted_ ? 0.0f : volume_);
        }
    }

    bool isMuted() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return muted_;
    }

    bool isReady() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return ready_ && ctx_ != nullptr;
    }

    size_t totalClipsLoaded() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return totalClips_;
    }

    // Script-thread playback stop (NEVER call from DllMain!).
    void stopAll() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (ctx_) {
            stopAllCtxVoices(ctx_);
        }
        for (int i = 0; i < kMaxVoices; ++i) {
            slotTrack_[i] = SlotTrack{};
        }
    }

    void stop() { stopAll(); }

    // Per-frame script-thread tick: smoothly fades out any outgoing overlapping vocal voices
    // for the same actor (~180ms quadratic ease-out) so short moan intervals never stack
    // two voices from one throat and never click/pop abruptly.
    void tick() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!ready_ || !ctx_) return;
        const ULONGLONG nowMs = GetTickCount64();
        const uint32_t count = std::min<uint32_t>(ctx_->voiceCount, static_cast<uint32_t>(kMaxVoices));
        for (uint32_t i = 0; i < count; ++i) {
            SlotTrack& tr = slotTrack_[i];
            if (!tr.fadingOut) continue;
            PersistentVoiceSlot& slot = ctx_->voices[i];
            if (!slot.voice) {
                tr = SlotTrack{};
                continue;
            }
            const float elapsedMs = (nowMs >= tr.fadeStartMs) ? static_cast<float>(nowMs - tr.fadeStartMs) : 0.0f;
            const float u = std::clamp(elapsedMs / std::max(20.0f, tr.fadeDurMs), 0.0f, 1.0f);
            if (u >= 1.0f) {
                guardedStopVoice(slot.voice);
                tr = SlotTrack{};
            } else {
                const float rem = 1.0f - u;
                slot.voice->SetVolume(tr.fadeStartVol * rem * rem);
            }
        }
    }

    // Plays a random cached WAV clip from `cat` with 3D stereo panning & distance attenuation.
    // Copies PCM bytes into the voice slot's process-persistent HeapAlloc buffer BEFORE
    // submitting so unloading OStimGTA.asi mid-playback cannot cause a use-after-free.
    // If `outLipSync` is non-null, fills it with the clip's precomputed 50 Hz mouth-sync envelope.
    bool playCategory(const std::string& cat,
                      Vector3 soundPos,
                      Vector3 camPos,
                      float camYawRad,
                      float pitchScale = 1.0f,
                      LipSyncClip* outLipSync = nullptr,
                      const std::string& packOverride = "",
                      float volumeScale = 1.0f,
                      int actorKey = -1) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (outLipSync) outLipSync->frames.clear();
        if (!ready_ || !ctx_ || !ctx_->xaudio || !ctx_->masterVoice || muted_ || volume_ <= 0.001f) {
            return false;
        }

        const bool  isVocal = isVocalCategory(cat);
        const float catVol  = (isVocal ? moanVolume_ : sfxVolume_) * std::clamp(volumeScale, 0.0f, 2.0f);
        if (catVol <= 0.001f) return false;

        std::string resolvedKey;
        float effPitch = pitchScale;
        const std::vector<WavClip>* clipsPtr = resolveClipsLocked(cat, packOverride, resolvedKey, effPitch);
        if (!clipsPtr || clipsPtr->empty()) return false;
        const auto& clips = *clipsPtr;

        // Pick random clip avoiding immediate back-to-back repeat when > 1 clip exists
        size_t idx = nextRand() % clips.size();
        auto lastIt = lastPlayedIdx_.find(resolvedKey);
        if (clips.size() > 1 && lastIt != lastPlayedIdx_.end() && lastIt->second == idx) {
            idx = (idx + 1 + (nextRand() % (clips.size() - 1))) % clips.size();
        }
        lastPlayedIdx_[resolvedKey] = idx;
        const WavClip& clip = clips[idx];
        if (clip.pcm.empty()) return false;

        // Compute distance attenuation & stereo panning from (soundPos - camPos) and camRight
        const float dx   = soundPos.x - camPos.x;
        const float dy   = soundPos.y - camPos.y;
        const float dz   = soundPos.z - camPos.z;
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        constexpr float kRefDist = 1.25f;
        constexpr float kMaxDist = 28.0f;
        if (dist >= kMaxDist) return false;

        float atten = 1.0f;
        if (dist > kRefDist) {
            atten = 1.0f / (1.0f + 0.24f * (dist - kRefDist));
            const float edgeFade = std::clamp((kMaxDist - dist) / 4.0f, 0.0f, 1.0f);
            atten *= edgeFade;
        }
        atten = std::clamp(atten, 0.0f, 1.0f);
        if (atten <= 0.005f) return false;

        // GTA VI camera right vector from yaw: right = (cos(yaw), sin(yaw), 0)
        float pan = 0.0f;
        if (dist > 0.05f) {
            const float rx = std::cos(camYawRad);
            const float ry = std::sin(camYawRad);
            pan = std::clamp((dx * rx + dy * ry) / dist, -1.0f, 1.0f);
        }

        // Constant-power stereo pan law
        const float panAngle  = (pan + 1.0f) * 0.25f * kPi;
        const float leftGain  = std::cos(panAngle) * atten;
        const float rightGain = std::sin(panAngle) * atten;

        // If this is a vocal clip for a specific actor, smoothly fade out (~180ms) any still-playing
        // vocal voice owned by the same actor so rapid moan intervals never stack two voices on top
        // of each other while avoiding an abrupt click/cut.
        const ULONGLONG nowMs = GetTickCount64();
        if (isVocal && actorKey >= 0) {
            const uint32_t vCount = std::min<uint32_t>(ctx_->voiceCount, static_cast<uint32_t>(kMaxVoices));
            for (uint32_t i = 0; i < vCount; ++i) {
                SlotTrack& tr = slotTrack_[i];
                if (tr.actorKey != actorKey || tr.fadingOut) continue;
                PersistentVoiceSlot& oldSlot = ctx_->voices[i];
                if (!oldSlot.voice) {
                    tr = SlotTrack{};
                    continue;
                }
                XAUDIO2_VOICE_STATE vs{};
                oldSlot.voice->GetState(&vs, XAUDIO2_VOICE_NOSAMPLESPLAYED);
                if (vs.BuffersQueued > 0) {
                    tr.fadingOut    = true;
                    tr.fadeStartVol = tr.baseVol;
                    tr.fadeStartMs  = nowMs;
                    tr.fadeDurMs    = 180.0f;
                } else {
                    tr = SlotTrack{};
                }
            }
        }

        // Acquire an idle voice (preferring matching channel/rate/bits) or steal oldest voice
        PersistentVoiceSlot* slot = acquireVoiceSlotLocked(clip.wfx);
        if (!slot || !slot->voice) return false;
        const int slotIdx = static_cast<int>(slot - ctx_->voices);

        // Stop & flush BEFORE touching slot->activePcm so XAudio2 is not reading it
        guardedStopVoice(slot->voice);

        const size_t needBytes = clip.pcm.size();
        if (!ensureSlotPcmCapacity(*slot, needBytes)) {
            return false;
        }
        std::memcpy(slot->activePcm, clip.pcm.data(), needBytes);

        const float clampedPitch = std::clamp(std::isfinite(effPitch) ? effPitch : 1.0f, 0.5f, 2.0f);
        slot->voice->SetFrequencyRatio(clampedPitch);
        slot->voice->SetVolume(catVol);

        // Apply stereo output matrix (supports both mono and stereo WAV clips onto 1..8 channel output)
        const uint32_t srcCh = clip.wfx.nChannels;
        const uint32_t dstCh = masterChannels_;
        float matrix[16] = {};  // max 2 * 8 = 16 floats
        if (dstCh == 1) {
            if (srcCh == 1) {
                matrix[0] = atten;
            } else {
                matrix[0] = atten * 0.5f;
                matrix[1] = atten * 0.5f;
            }
        } else {
            // Element layout: matrix[dstChannel * srcChannels + srcChannel]
            if (srcCh == 1) {
                matrix[0] = leftGain;   // dst 0 (FL) <- src 0
                matrix[1] = rightGain;  // dst 1 (FR) <- src 0
            } else {
                constexpr float kInvSqrt2 = 0.70710678f;
                matrix[0] = leftGain  * kInvSqrt2;  // dst 0 <- src 0
                matrix[1] = leftGain  * kInvSqrt2;  // dst 0 <- src 1
                matrix[2] = rightGain * kInvSqrt2;  // dst 1 <- src 0
                matrix[3] = rightGain * kInvSqrt2;  // dst 1 <- src 1
            }
        }
        slot->voice->SetOutputMatrix(ctx_->masterVoice, srcCh, dstCh, matrix);

        XAUDIO2_BUFFER buf{};
        buf.AudioBytes = static_cast<UINT32>(needBytes);
        buf.pAudioData = slot->activePcm;
        buf.Flags      = XAUDIO2_END_OF_STREAM;

        if (FAILED(slot->voice->SubmitSourceBuffer(&buf))) {
            return false;
        }
        if (FAILED(slot->voice->Start(0))) {
            return false;
        }

        slot->startedTick = nowMs;
        if (slotIdx >= 0 && slotIdx < kMaxVoices) {
            SlotTrack& tr = slotTrack_[slotIdx];
            tr.actorKey     = (isVocal && actorKey >= 0) ? actorKey : -1;
            tr.fadingOut    = false;
            tr.fadeStartVol = catVol;
            tr.fadeStartMs  = 0;
            tr.fadeDurMs    = 180.0f;
            tr.baseVol      = catVol;
        }
        if (outLipSync) {
            *outLipSync = clip.lipSync;
        }
        return true;
    }

private:
    struct WavClip {
        WAVEFORMATEX         wfx{};
        std::vector<uint8_t> pcm;
        LipSyncClip          lipSync{};
    };

    struct VoicePack {
        std::string                                           displayName;
        std::unordered_map<std::string, std::vector<WavClip>> categories;
        bool                                                  hasFemale = false;
        bool                                                  hasMale   = false;
    };

    static std::string toLowerAscii(std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    }

    static std::string wideToUtf8(const std::wstring& ws) {
        if (ws.empty()) return {};
        const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return {};
        std::string out(static_cast<size_t>(needed), '\0');
        WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
        return out;
    }

    static bool isVocalCategory(const std::string& cat) {
        return (cat.rfind("moan", 0) == 0 || cat.rfind("climax", 0) == 0 ||
                cat == "kiss" || cat == "laugh");
    }

    static bool isFemaleCategory(const std::string& cat) {
        return (cat.size() >= 2 && cat.compare(cat.size() - 2, 2, "_f") == 0);
    }

    static bool isMaleCategory(const std::string& cat) {
        return (cat.size() >= 2 && cat.compare(cat.size() - 2, 2, "_m") == 0);
    }

    static const std::vector<WavClip>* findCatNonEmpty(
        const std::unordered_map<std::string, std::vector<WavClip>>& cats,
        const std::string& key) {
        auto it = cats.find(key);
        return (it != cats.end() && !it->second.empty()) ? &it->second : nullptr;
    }

    // Resolves vocal category with fallback chain (e.g. moan_muffled_f -> moan_f with 0.88x pitch,
    // moan_intense_f -> moan_f) inside the selected voicepack, then falling back to default pack.
    const std::vector<WavClip>* resolveInMap(
        const std::unordered_map<std::string, std::vector<WavClip>>& cats,
        const std::string& cat,
        std::string& outMatchedCat,
        float& ioPitch) const {
        if (const auto* v = findCatNonEmpty(cats, cat)) {
            outMatchedCat = cat;
            return v;
        }
        if (cat == "moan_muffled_f") {
            if (const auto* v = findCatNonEmpty(cats, "moan_f")) {
                outMatchedCat = "moan_f";
                ioPitch *= 0.88f;
                return v;
            }
        } else if (cat == "moan_muffled_m") {
            if (const auto* v = findCatNonEmpty(cats, "moan_m")) {
                outMatchedCat = "moan_m";
                ioPitch *= 0.88f;
                return v;
            }
        } else if (cat == "moan_intense_f") {
            if (const auto* v = findCatNonEmpty(cats, "moan_f")) {
                outMatchedCat = "moan_f";
                return v;
            }
        } else if (cat == "moan_intense_m") {
            if (const auto* v = findCatNonEmpty(cats, "moan_m")) {
                outMatchedCat = "moan_m";
                return v;
            }
        }
        return nullptr;
    }

    const std::vector<WavClip>* resolveClipsLocked(const std::string& cat,
                                                   const std::string& packOverride,
                                                   std::string& outKey,
                                                   float& ioPitch) {
        std::string matchedCat;
        if (!isVocalCategory(cat)) {
            if (const auto* v = findCatNonEmpty(categories_, cat)) {
                outKey = "default:" + cat;
                return v;
            }
            return nullptr;
        }

        const bool wantFemale = isFemaleCategory(cat);
        const bool wantMale   = isMaleCategory(cat);
        std::string sel = !packOverride.empty() ? packOverride
                        : (wantMale ? voicePackMale_ : voicePackFemale_);
        std::string selLow = toLowerAscii(sel);

        if (selLow == "random") {
            std::vector<std::string> candidates;
            candidates.push_back("default");
            for (const auto& k : voicePackOrder_) {
                auto it = voicePacks_.find(k);
                if (it == voicePacks_.end()) continue;
                if ((wantFemale && it->second.hasFemale) ||
                    (wantMale && it->second.hasMale) ||
                    (!wantFemale && !wantMale)) {
                    candidates.push_back(k);
                }
            }
            if (!candidates.empty()) {
                selLow = candidates[nextRand() % candidates.size()];
            }
        }

        if (!selLow.empty() && selLow != "default") {
            auto pit = voicePacks_.find(selLow);
            if (pit != voicePacks_.end()) {
                float tmpPitch = ioPitch;
                if (const auto* v = resolveInMap(pit->second.categories, cat, matchedCat, tmpPitch)) {
                    ioPitch = tmpPitch;
                    outKey  = selLow + ":" + matchedCat;
                    return v;
                }
            }
        }

        if (const auto* v = resolveInMap(categories_, cat, matchedCat, ioPitch)) {
            outKey = "default:" + matchedCat;
            return v;
        }
        return nullptr;
    }

    // Pure-C SEH helpers (ZERO C++ objects with destructors inside __try!)
    static bool guardedPeekCtx(uintptr_t addr, PersistentXAudioCtx* out) {
        if (addr < 0x10000 || !out) return false;
        __try {
            std::memcpy(out, reinterpret_cast<const void*>(addr), sizeof(PersistentXAudioCtx));
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    static void guardedStopVoice(IXAudio2SourceVoice* v) {
        if (!v) return;
        __try {
            v->Stop(0);
            v->FlushSourceBuffers();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedDestroySourceVoice(IXAudio2SourceVoice* v) {
        if (!v) return;
        __try {
            v->Stop(0);
            v->FlushSourceBuffers();
            v->DestroyVoice();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedDestroyMasteringVoice(IXAudio2MasteringVoice* mv) {
        if (!mv) return;
        __try {
            mv->DestroyVoice();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static void guardedReleaseXAudio(IXAudio2* xa) {
        if (!xa) return;
        __try {
            xa->StopEngine();
            xa->Release();
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }

    static PersistentXAudioCtx* findPersistentCtx() {
        char envBuf[48] = {};
        const DWORD n = GetEnvironmentVariableA(kPersistentEnvVar, envBuf, static_cast<DWORD>(sizeof(envBuf)));
        if (n == 0 || n >= sizeof(envBuf)) return nullptr;
        const uintptr_t addr = static_cast<uintptr_t>(_strtoui64(envBuf, nullptr, 16));
        if (addr < 0x10000) return nullptr;

        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) ||
            mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            return nullptr;
        }
        if (addr + sizeof(PersistentXAudioCtx) >
            reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
            return nullptr;
        }

        PersistentXAudioCtx probe{};
        if (!guardedPeekCtx(addr, &probe)) return nullptr;
        if (probe.magic != kPersistentMagic || probe.version != kPersistentVersion ||
            !probe.xaudio || !probe.masterVoice) {
            return nullptr;
        }
        return reinterpret_cast<PersistentXAudioCtx*>(addr);
    }

    static void stopAllCtxVoices(PersistentXAudioCtx* ctx) {
        if (!ctx) return;
        for (int i = 0; i < kMaxVoices; ++i) {
            if (ctx->voices[i].voice) {
                guardedStopVoice(ctx->voices[i].voice);
                ctx->voices[i].startedTick = 0;
            }
        }
    }

    static bool ensureSlotPcmCapacity(PersistentVoiceSlot& slot, size_t needBytes) {
        if (needBytes == 0) return false;
        if (slot.activePcm && slot.activePcmCap >= needBytes) return true;
        const size_t newCap = std::max<size_t>(needBytes, std::max<size_t>(slot.activePcmCap * 2u, 65536u));
        HANDLE heap = GetProcessHeap();
        void* mem = slot.activePcm
                        ? HeapReAlloc(heap, 0, slot.activePcm, newCap)
                        : HeapAlloc(heap, 0, newCap);
        if (!mem) return false;
        slot.activePcm    = static_cast<uint8_t*>(mem);
        slot.activePcmCap = newCap;
        return true;
    }

    static void initComDynamic() {
        HMODULE ole = GetModuleHandleW(L"ole32.dll");
        if (!ole) ole = LoadLibraryW(L"ole32.dll");
        if (!ole) return;
        using CoInitExFn = HRESULT(WINAPI*)(LPVOID, DWORD);
        auto fn = reinterpret_cast<CoInitExFn>(GetProcAddress(ole, "CoInitializeEx"));
        if (fn) {
            // COINIT_MULTITHREADED = 0x0; ignore RPC_E_CHANGED_MODE if already initialized on thread
            (void)fn(nullptr, 0x0u);
        }
    }

    static std::wstring utf8ToWide(const std::string& s) {
        if (s.empty()) return {};
        // Try strict UTF-8 first; fall back to CP_ACP for localized Windows
        // ANSI paths (e.g. Cyrillic folders returned by GetModuleFileNameA).
        UINT  cp     = CP_UTF8;
        DWORD flags  = MB_ERR_INVALID_CHARS;
        int   needed = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (needed <= 0) {
            cp     = CP_ACP;
            flags  = 0;
            needed = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
            if (needed <= 0) return {};
        }
        std::wstring out(static_cast<size_t>(needed), L'\0');
        MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), out.data(), needed);
        return out;
    }

    static std::wstring trimTrailingSlash(std::wstring p) {
        while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) {
            p.pop_back();
        }
        return p;
    }

    static bool endsWithInsensitive(const std::wstring& s, const std::wstring& suffix) {
        if (s.size() < suffix.size()) return false;
        const size_t off = s.size() - suffix.size();
        for (size_t i = 0; i < suffix.size(); ++i) {
            if (towlower(s[off + i]) != towlower(suffix[i])) return false;
        }
        return true;
    }

    static bool parseWavFile(const std::wstring& filePath, WavClip& outClip) {
        std::ifstream f(filePath, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const std::streamoff sz = f.tellg();
        if (sz < 44 || sz > 32 * 1024 * 1024) return false;

        std::vector<uint8_t> raw(static_cast<size_t>(sz));
        f.seekg(0, std::ios::beg);
        if (!f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;

        if (std::memcmp(raw.data(), "RIFF", 4) != 0 || std::memcmp(raw.data() + 8, "WAVE", 4) != 0) {
            return false;
        }

        bool haveFmt  = false;
        bool haveData = false;
        WAVEFORMATEX wfx{};
        std::vector<uint8_t> pcm;

        size_t pos = 12;
        while (pos + 8 <= raw.size()) {
            const uint8_t* hdr = raw.data() + pos;
            uint32_t chunkSize = 0;
            std::memcpy(&chunkSize, hdr + 4, 4);
            pos += 8;
            if (pos + chunkSize > raw.size()) break;

            if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16) {
                uint16_t formatTag     = 0;
                uint16_t channels      = 0;
                uint32_t sampleRate    = 0;
                uint32_t avgBytesPerS  = 0;
                uint16_t blockAlign    = 0;
                uint16_t bitsPerSample = 0;
                std::memcpy(&formatTag,     raw.data() + pos + 0,  2);
                std::memcpy(&channels,      raw.data() + pos + 2,  2);
                std::memcpy(&sampleRate,    raw.data() + pos + 4,  4);
                std::memcpy(&avgBytesPerS,  raw.data() + pos + 8,  4);
                std::memcpy(&blockAlign,    raw.data() + pos + 12, 2);
                std::memcpy(&bitsPerSample, raw.data() + pos + 14, 2);

                bool isPcm = (formatTag == WAVE_FORMAT_PCM);
                // Also accept WAVE_FORMAT_EXTENSIBLE when SubFormat GUID is KSDATAFORMAT_SUBTYPE_PCM
                if (formatTag == 0xFFFEu && chunkSize >= 40) {
                    static constexpr uint8_t kPcmGuid[16] = {
                        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
                        0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
                    };
                    if (std::memcmp(raw.data() + pos + 24, kPcmGuid, 16) == 0) {
                        isPcm = true;
                    }
                }

                if (isPcm && (channels == 1 || channels == 2) &&
                    bitsPerSample == 16 && sampleRate >= 8000 && sampleRate <= 192000) {
                    wfx.wFormatTag      = WAVE_FORMAT_PCM;
                    wfx.nChannels       = channels;
                    wfx.nSamplesPerSec  = sampleRate;
                    wfx.wBitsPerSample  = bitsPerSample;
                    wfx.nBlockAlign     = (blockAlign != 0) ? blockAlign : static_cast<uint16_t>(channels * (bitsPerSample / 8));
                    wfx.nAvgBytesPerSec = (avgBytesPerS != 0) ? avgBytesPerS : (sampleRate * wfx.nBlockAlign);
                    wfx.cbSize          = 0;
                    haveFmt             = true;
                }
            } else if (std::memcmp(hdr, "data", 4) == 0 && chunkSize > 0) {
                pcm.assign(raw.data() + pos, raw.data() + pos + chunkSize);
                haveData = true;
            }

            // RIFF chunks are 2-byte word-aligned
            pos += (static_cast<size_t>(chunkSize) + 1u) & ~static_cast<size_t>(1u);
        }

        if (!haveFmt || !haveData || pcm.empty()) return false;
        outClip.wfx     = wfx;
        outClip.lipSync = buildLipSyncEnvelopeFromInt16(pcm.data(), pcm.size(), wfx.nChannels, wfx.nSamplesPerSec);
        outClip.pcm     = std::move(pcm);
        return true;
    }

    void loadCategoryLocked(std::unordered_map<std::string, std::vector<WavClip>>& targetMap,
                            const std::string& catName,
                            const std::wstring& dirPath) {
        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = dirPath + L"\\*.wav";
        HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) return;

        auto& vec = targetMap[catName];
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            WavClip clip{};
            if (parseWavFile(dirPath + L"\\" + fd.cFileName, clip)) {
                vec.push_back(std::move(clip));
                ++totalClips_;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    void discoverVoicePacksLocked(const std::wstring& voicesDir) {
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((voicesDir + L"\\*").c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) return;

        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

            const std::wstring packDir = voicesDir + L"\\" + fd.cFileName;
            const std::string  disp    = wideToUtf8(fd.cFileName);
            const std::string  key     = toLowerAscii(disp);
            if (key.empty() || key == "default" || key == "random") continue;

            VoicePack vp{};
            vp.displayName = disp;

            // Standard OStim/PPA layout + gender-first alternative layout
            loadCategoryLocked(vp.categories, "moan_f",         packDir + L"\\moan\\female");
            loadCategoryLocked(vp.categories, "moan_f",         packDir + L"\\female\\moan");
            loadCategoryLocked(vp.categories, "moan_m",         packDir + L"\\moan\\male");
            loadCategoryLocked(vp.categories, "moan_m",         packDir + L"\\male\\moan");

            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + L"\\moan_muffled\\female");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + L"\\muffled\\female");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + L"\\female\\moan_muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + L"\\female\\muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + L"\\moan_muffled\\male");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + L"\\muffled\\male");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + L"\\male\\moan_muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + L"\\male\\muffled");

            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + L"\\moan_intense\\female");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + L"\\intense\\female");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + L"\\female\\moan_intense");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + L"\\female\\intense");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + L"\\moan_intense\\male");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + L"\\intense\\male");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + L"\\male\\moan_intense");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + L"\\male\\intense");

            loadCategoryLocked(vp.categories, "climax_f",       packDir + L"\\climax\\female");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + L"\\orgasm\\female");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + L"\\female\\climax");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + L"\\female\\orgasm");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + L"\\climax\\male");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + L"\\orgasm\\male");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + L"\\male\\climax");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + L"\\male\\orgasm");

            loadCategoryLocked(vp.categories, "kiss",           packDir + L"\\kiss");
            loadCategoryLocked(vp.categories, "laugh",          packDir + L"\\laugh");

            // Simplified flat drop-in fallback: `<pack>\female\*.wav` or `<pack>\male\*.wav` or `<pack>\*.wav`
            if (!findCatNonEmpty(vp.categories, "moan_f")) {
                loadCategoryLocked(vp.categories, "moan_f", packDir + L"\\female");
            }
            if (!findCatNonEmpty(vp.categories, "moan_m")) {
                loadCategoryLocked(vp.categories, "moan_m", packDir + L"\\male");
            }

            const bool hasShared = findCatNonEmpty(vp.categories, "kiss") != nullptr ||
                                   findCatNonEmpty(vp.categories, "laugh") != nullptr;
            vp.hasFemale = hasShared ||
                           findCatNonEmpty(vp.categories, "moan_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "climax_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_muffled_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_intense_f") != nullptr;
            vp.hasMale   = hasShared ||
                           findCatNonEmpty(vp.categories, "moan_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "climax_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_muffled_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_intense_m") != nullptr;

            if (!vp.hasFemale && !vp.hasMale) {
                loadCategoryLocked(vp.categories, "moan_f", packDir);
                vp.hasFemale = findCatNonEmpty(vp.categories, "moan_f") != nullptr;
            }

            if (vp.hasFemale || vp.hasMale) {
                voicePacks_[key] = std::move(vp);
                voicePackOrder_.push_back(key);
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);

        std::sort(voicePackOrder_.begin(), voicePackOrder_.end());
    }

    void destroyVoiceSlot(PersistentVoiceSlot& s) {
        if (s.voice) {
            guardedDestroySourceVoice(s.voice);
            s.voice = nullptr;
        }
        s.channels      = 0;
        s.sampleRate    = 0;
        s.bitsPerSample = 0;
        s.startedTick   = 0;
        // Keep s.activePcm / s.activePcmCap allocated in process heap for reuse
    }

    PersistentVoiceSlot* acquireVoiceSlotLocked(const WAVEFORMATEX& wfx) {
        if (!ctx_ || !ctx_->xaudio) return nullptr;

        int exactIdle  = -1;
        int emptySlot  = -1;
        int anyIdle    = -1;
        int oldestBusy = 0;
        ULONGLONG oldestTick = UINT64_MAX;

        for (int i = 0; i < kMaxVoices; ++i) {
            PersistentVoiceSlot& s = ctx_->voices[i];
            if (!s.voice) {
                if (emptySlot < 0) emptySlot = i;
                continue;
            }
            XAUDIO2_VOICE_STATE vst{};
            s.voice->GetState(&vst, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (vst.BuffersQueued == 0) {
                if (s.channels == wfx.nChannels &&
                    s.sampleRate == wfx.nSamplesPerSec &&
                    s.bitsPerSample == wfx.wBitsPerSample) {
                    exactIdle = i;
                    break;
                }
                if (anyIdle < 0) anyIdle = i;
            } else if (s.startedTick < oldestTick) {
                oldestTick = s.startedTick;
                oldestBusy = i;
            }
        }

        if (exactIdle >= 0) return &ctx_->voices[exactIdle];

        const int target = (emptySlot >= 0) ? emptySlot : ((anyIdle >= 0) ? anyIdle : oldestBusy);
        PersistentVoiceSlot& slot = ctx_->voices[target];

        // Reuse existing voice if channel count & bit depth match (just update sample rate)
        if (slot.voice &&
            slot.channels == wfx.nChannels &&
            slot.bitsPerSample == wfx.wBitsPerSample) {
            if (slot.sampleRate != wfx.nSamplesPerSec) {
                guardedStopVoice(slot.voice);
                if (SUCCEEDED(slot.voice->SetSourceSampleRate(wfx.nSamplesPerSec))) {
                    slot.sampleRate = wfx.nSamplesPerSec;
                    return &slot;
                }
            } else {
                return &slot;
            }
        }

        // Otherwise recreate source voice cleanly for the new channel layout (script thread only)
        destroyVoiceSlot(slot);
        IXAudio2SourceVoice* v = nullptr;
        if (FAILED(ctx_->xaudio->CreateSourceVoice(&v, &wfx, 0, 2.0f, nullptr, nullptr, nullptr)) || !v) {
            return nullptr;
        }
        slot.voice         = v;
        slot.channels      = wfx.nChannels;
        slot.sampleRate    = wfx.nSamplesPerSec;
        slot.bitsPerSample = wfx.wBitsPerSample;
        slot.startedTick   = 0;
        return &slot;
    }

    uint32_t nextRand() {
        rngState_ ^= rngState_ << 13;
        rngState_ ^= rngState_ >> 17;
        rngState_ ^= rngState_ << 5;
        return rngState_;
    }

    struct SlotTrack {
        int       actorKey     = -1;
        bool      fadingOut    = false;
        float     fadeStartVol = 0.0f;
        ULONGLONG fadeStartMs  = 0;
        float     fadeDurMs    = 180.0f;
        float     baseVol      = 1.0f;
    };

    mutable std::mutex                                     mtx_;
    PersistentXAudioCtx*                                   ctx_            = nullptr;
    SlotTrack                                              slotTrack_[kMaxVoices]{};
    uint32_t                                               masterChannels_ = 2;
    std::wstring                                           soundsRoot_;
    std::unordered_map<std::string, std::vector<WavClip>>  categories_;
    std::unordered_map<std::string, VoicePack>             voicePacks_;
    std::vector<std::string>                               voicePackOrder_;
    std::unordered_map<std::string, size_t>                lastPlayedIdx_;
    std::string                                            voicePackFemale_ = "default";
    std::string                                            voicePackMale_   = "default";
    size_t                                                 totalClips_     = 0;
    float                                                  volume_         = 0.85f;
    float                                                  moanVolume_     = 1.0f;
    float                                                  sfxVolume_      = 1.0f;
    bool                                                   muted_          = false;
    bool                                                   ready_          = false;
    uint32_t                                               rngState_       = 0x6D2B79F5u;
};

#else  // defined(OSTIM_PENGVIN)

// Native PengVIn spatial 3D WAV engine backed by host->audio.spatial_* (zero external libs).
class AudioEngine {
public:
    static constexpr int kMaxVoices = 16;

    AudioEngine() = default;
    ~AudioEngine() = default;
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    bool init(const std::string& baseDirUtf8) {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
        categories_.clear();
        voicePacks_.clear();
        voicePackOrder_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;

        std::string soundsRoot = ostim::pv::normPath(baseDirUtf8);
        while (!soundsRoot.empty() && soundsRoot.back() == '/') soundsRoot.pop_back();
        if (soundsRoot.size() < 7 ||
            _stricmp(soundsRoot.c_str() + soundsRoot.size() - 7, "/sounds") != 0) {
            soundsRoot += "/sounds";
        }

        loadCategoryLocked(categories_, "moan_f",         soundsRoot + "/actor/moan/female");
        loadCategoryLocked(categories_, "moan_m",         soundsRoot + "/actor/moan/male");
        loadCategoryLocked(categories_, "moan_muffled_f", soundsRoot + "/actor/moan_muffled/female");
        loadCategoryLocked(categories_, "moan_muffled_m", soundsRoot + "/actor/moan_muffled/male");
        loadCategoryLocked(categories_, "moan_intense_f", soundsRoot + "/actor/moan_intense/female");
        loadCategoryLocked(categories_, "moan_intense_m", soundsRoot + "/actor/moan_intense/male");
        loadCategoryLocked(categories_, "climax_f",       soundsRoot + "/actor/climax/female");
        loadCategoryLocked(categories_, "climax_m",       soundsRoot + "/actor/climax/male");
        loadCategoryLocked(categories_, "kiss",           soundsRoot + "/actor/kiss");
        loadCategoryLocked(categories_, "laugh",          soundsRoot + "/actor/laugh");
        loadCategoryLocked(categories_, "thrust",         soundsRoot + "/effects/thrust");
        loadCategoryLocked(categories_, "suck",           soundsRoot + "/effects/suck");
        loadCategoryLocked(categories_, "suck_stop",      soundsRoot + "/effects/suck_stop");
        loadCategoryLocked(categories_, "spank",          soundsRoot + "/effects/spank");
        loadCategoryLocked(categories_, "hj",             soundsRoot + "/effects/HJ");

        discoverVoicePacksLocked(soundsRoot + "/voices");

        rngState_ = static_cast<uint32_t>(GetTickCount64() & 0xFFFFFFFFULL) | 1u;
        ready_    = true;
        return true;
    }

    bool init(const std::wstring& baseDir) {
        char buf[MAX_PATH] = {};
        if (!baseDir.empty()) {
            WideCharToMultiByte(CP_UTF8, 0, baseDir.c_str(), -1, buf, sizeof(buf), nullptr, nullptr);
        }
        return init(std::string(buf));
    }

    void shutdown(bool /*processTerminating*/ = false) {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
        ready_ = false;
        categories_.clear();
        voicePacks_.clear();
        voicePackOrder_.clear();
        lastPlayedIdx_.clear();
        totalClips_ = 0;
    }

    void setVoicePackFemale(const std::string& packName) {
        std::lock_guard<std::mutex> lk(mtx_);
        voicePackFemale_ = packName.empty() ? "default" : packName;
    }
    std::string getVoicePackFemale() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return voicePackFemale_;
    }
    void setVoicePackMale(const std::string& packName) {
        std::lock_guard<std::mutex> lk(mtx_);
        voicePackMale_ = packName.empty() ? "default" : packName;
    }
    std::string getVoicePackMale() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return voicePackMale_;
    }
    std::vector<std::string> listVoicePacks(bool isFemale) const {
        std::lock_guard<std::mutex> lk(mtx_);
        std::vector<std::string> out;
        out.push_back("default");
        size_t customCount = 0;
        for (const auto& key : voicePackOrder_) {
            auto it = voicePacks_.find(key);
            if (it == voicePacks_.end()) continue;
            if ((isFemale && it->second.hasFemale) || (!isFemale && it->second.hasMale)) {
                out.push_back(it->second.displayName);
                ++customCount;
            }
        }
        if (customCount >= 1) out.push_back("random");
        return out;
    }
    size_t customVoicePackCount() const {
        std::lock_guard<std::mutex> lk(mtx_);
        return voicePackOrder_.size();
    }

    void setVolume(float vol)     { std::lock_guard<std::mutex> lk(mtx_); volume_     = std::clamp(vol, 0.0f, 1.0f); }
    float getVolume() const       { std::lock_guard<std::mutex> lk(mtx_); return volume_; }
    void setMoanVolume(float vol) { std::lock_guard<std::mutex> lk(mtx_); moanVolume_ = std::clamp(vol, 0.0f, 1.0f); }
    float getMoanVolume() const   { std::lock_guard<std::mutex> lk(mtx_); return moanVolume_; }
    void setSfxVolume(float vol)  { std::lock_guard<std::mutex> lk(mtx_); sfxVolume_  = std::clamp(vol, 0.0f, 1.0f); }
    float getSfxVolume() const    { std::lock_guard<std::mutex> lk(mtx_); return sfxVolume_; }
    void setMuted(bool muted)     { std::lock_guard<std::mutex> lk(mtx_); muted_      = muted; }
    bool isMuted() const          { std::lock_guard<std::mutex> lk(mtx_); return muted_; }
    bool isReady() const          { std::lock_guard<std::mutex> lk(mtx_); return ready_; }
    size_t totalClipsLoaded() const { std::lock_guard<std::mutex> lk(mtx_); return totalClips_; }

    void stopAll() {
        std::lock_guard<std::mutex> lock(mtx_);
        stopAllLocked();
    }
    void stop() { stopAll(); }
    void tick() {}

    bool playCategory(const std::string& cat,
                      Vector3 soundPos,
                      Vector3 camPos,
                      float camYawRad,
                      float pitchScale = 1.0f,
                      LipSyncClip* outLipSync = nullptr,
                      const std::string& packOverride = "",
                      float volumeScale = 1.0f,
                      int actorKey = -1) {
        (void)actorKey;
        std::lock_guard<std::mutex> lock(mtx_);
        if (outLipSync) outLipSync->frames.clear();
        if (!ready_ || muted_ || volume_ <= 0.001f) return false;

        const bool  isVocal = isVocalCategory(cat);
        const float catVol  = (isVocal ? moanVolume_ : sfxVolume_) * std::clamp(volumeScale, 0.0f, 2.0f);
        const float effVol  = std::clamp(volume_ * catVol, 0.0f, 1.0f);
        if (effVol <= 0.001f) return false;

        std::string resolvedKey;
        float effPitch = pitchScale;
        const std::vector<WavClip>* clipsPtr = resolveClipsLocked(cat, packOverride, resolvedKey, effPitch);
        if (!clipsPtr || clipsPtr->empty()) return false;
        const auto& clips = *clipsPtr;

        size_t idx = nextRand() % clips.size();
        auto lastIt = lastPlayedIdx_.find(resolvedKey);
        if (clips.size() > 1 && lastIt != lastPlayedIdx_.end() && lastIt->second == idx) {
            idx = (idx + 1 + (nextRand() % (clips.size() - 1))) % clips.size();
        }
        lastPlayedIdx_[resolvedKey] = idx;
        const WavClip& clip = clips[idx];
        if (clip.samples.empty()) return false;

        pv_audio_set_listener(camPos.x, camPos.y, camPos.z, camYawRad);
        const float clampedPitch = std::clamp(std::isfinite(effPitch) ? effPitch : 1.0f, 0.5f, 2.0f);
        const uint32_t effRate   = std::max<uint32_t>(8000u, static_cast<uint32_t>(clip.sampleRate * clampedPitch + 0.5f));
        const uint32_t voice     = pv_audio_play_spatial(
            clip.samples.data(), clip.samples.size(), effRate, clip.channels,
            soundPos.x, soundPos.y, soundPos.z, 1.25f, 28.0f, effVol);
        if (voice == 0) return false;

        if (activeVoices_.size() >= kMaxVoices) {
            pv_audio_stop_voice(activeVoices_.front());
            activeVoices_.erase(activeVoices_.begin());
        }
        activeVoices_.push_back(voice);
        if (outLipSync) {
            *outLipSync = clip.lipSync;
        }
        return true;
    }

private:
    struct WavClip {
        uint32_t           sampleRate = 44100;
        uint16_t           channels   = 1;
        std::vector<float> samples;
        LipSyncClip        lipSync{};
    };

    struct VoicePack {
        std::string                                           displayName;
        std::unordered_map<std::string, std::vector<WavClip>> categories;
        bool                                                  hasFemale = false;
        bool                                                  hasMale   = false;
    };

    static std::string toLowerAscii(std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    }

    static bool isVocalCategory(const std::string& cat) {
        return (cat.rfind("moan", 0) == 0 || cat.rfind("climax", 0) == 0 ||
                cat == "kiss" || cat == "laugh");
    }

    static bool isFemaleCategory(const std::string& cat) {
        return (cat.size() >= 2 && cat.compare(cat.size() - 2, 2, "_f") == 0);
    }

    static bool isMaleCategory(const std::string& cat) {
        return (cat.size() >= 2 && cat.compare(cat.size() - 2, 2, "_m") == 0);
    }

    static const std::vector<WavClip>* findCatNonEmpty(
        const std::unordered_map<std::string, std::vector<WavClip>>& cats,
        const std::string& key) {
        auto it = cats.find(key);
        return (it != cats.end() && !it->second.empty()) ? &it->second : nullptr;
    }

    const std::vector<WavClip>* resolveInMap(
        const std::unordered_map<std::string, std::vector<WavClip>>& cats,
        const std::string& cat,
        std::string& outMatchedCat,
        float& ioPitch) const {
        if (const auto* v = findCatNonEmpty(cats, cat)) {
            outMatchedCat = cat;
            return v;
        }
        if (cat == "moan_muffled_f") {
            if (const auto* v = findCatNonEmpty(cats, "moan_f")) {
                outMatchedCat = "moan_f";
                ioPitch *= 0.88f;
                return v;
            }
        } else if (cat == "moan_muffled_m") {
            if (const auto* v = findCatNonEmpty(cats, "moan_m")) {
                outMatchedCat = "moan_m";
                ioPitch *= 0.88f;
                return v;
            }
        } else if (cat == "moan_intense_f") {
            if (const auto* v = findCatNonEmpty(cats, "moan_f")) {
                outMatchedCat = "moan_f";
                return v;
            }
        } else if (cat == "moan_intense_m") {
            if (const auto* v = findCatNonEmpty(cats, "moan_m")) {
                outMatchedCat = "moan_m";
                return v;
            }
        }
        return nullptr;
    }

    const std::vector<WavClip>* resolveClipsLocked(const std::string& cat,
                                                   const std::string& packOverride,
                                                   std::string& outKey,
                                                   float& ioPitch) {
        std::string matchedCat;
        if (!isVocalCategory(cat)) {
            if (const auto* v = findCatNonEmpty(categories_, cat)) {
                outKey = "default:" + cat;
                return v;
            }
            return nullptr;
        }
        const bool wantFemale = isFemaleCategory(cat);
        const bool wantMale   = isMaleCategory(cat);
        std::string sel = !packOverride.empty() ? packOverride
                        : (wantMale ? voicePackMale_ : voicePackFemale_);
        std::string selLow = toLowerAscii(sel);
        if (selLow == "random") {
            std::vector<std::string> candidates;
            candidates.push_back("default");
            for (const auto& k : voicePackOrder_) {
                auto it = voicePacks_.find(k);
                if (it == voicePacks_.end()) continue;
                if ((wantFemale && it->second.hasFemale) ||
                    (wantMale && it->second.hasMale) ||
                    (!wantFemale && !wantMale)) {
                    candidates.push_back(k);
                }
            }
            if (!candidates.empty()) selLow = candidates[nextRand() % candidates.size()];
        }
        if (!selLow.empty() && selLow != "default") {
            auto pit = voicePacks_.find(selLow);
            if (pit != voicePacks_.end()) {
                float tmpPitch = ioPitch;
                if (const auto* v = resolveInMap(pit->second.categories, cat, matchedCat, tmpPitch)) {
                    ioPitch = tmpPitch;
                    outKey  = selLow + ":" + matchedCat;
                    return v;
                }
            }
        }
        if (const auto* v = resolveInMap(categories_, cat, matchedCat, ioPitch)) {
            outKey = "default:" + matchedCat;
            return v;
        }
        return nullptr;
    }

    static bool loadWavFile(const std::string& path, WavClip& out) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        if (!f.is_open()) return false;
        const std::streamsize fileSize = f.tellg();
        if (fileSize < 44 || fileSize > 32 * 1024 * 1024) return false;
        f.seekg(0, std::ios::beg);
        std::vector<uint8_t> buf(static_cast<size_t>(fileSize));
        if (!f.read(reinterpret_cast<char*>(buf.data()), fileSize)) return false;

        if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
            return false;
        }
        uint16_t audioFmt = 0, channels = 0, bitsPerSample = 0;
        uint32_t sampleRate = 0;
        const uint8_t* dataPtr = nullptr;
        uint32_t       dataLen = 0;

        size_t pos = 12;
        while (pos + 8 <= buf.size()) {
            const uint8_t* hdr = buf.data() + pos;
            uint32_t chunkSize = 0;
            std::memcpy(&chunkSize, hdr + 4, 4);
            pos += 8;
            if (pos + chunkSize > buf.size()) break;

            if (std::memcmp(hdr, "fmt ", 4) == 0 && chunkSize >= 16) {
                std::memcpy(&audioFmt,      buf.data() + pos + 0, 2);
                std::memcpy(&channels,      buf.data() + pos + 2, 2);
                std::memcpy(&sampleRate,    buf.data() + pos + 4, 4);
                std::memcpy(&bitsPerSample, buf.data() + pos + 14, 2);
            } else if (std::memcmp(hdr, "data", 4) == 0) {
                dataPtr = buf.data() + pos;
                dataLen = chunkSize;
            }
            pos += chunkSize + (chunkSize & 1u);
        }
        if (!dataPtr || dataLen == 0 || channels == 0 || channels > 2 || sampleRate < 8000) {
            return false;
        }

        out.sampleRate = sampleRate;
        out.channels   = channels;
        out.samples.clear();

        if (audioFmt == 1 && bitsPerSample == 16) {
            const size_t n = dataLen / 2;
            out.samples.resize(n);
            for (size_t i = 0; i < n; ++i) {
                int16_t s = 0;
                std::memcpy(&s, dataPtr + i * 2, 2);
                out.samples[i] = static_cast<float>(s) / 32768.0f;
            }
            if (!out.samples.empty()) {
                out.lipSync = buildLipSyncEnvelopeFromFloat(out.samples.data(), out.samples.size(), channels, sampleRate);
                return true;
            }
            return false;
        }
        if (audioFmt == 1 && bitsPerSample == 8) {
            out.samples.resize(dataLen);
            for (size_t i = 0; i < dataLen; ++i) {
                out.samples[i] = (static_cast<float>(dataPtr[i]) - 128.0f) / 128.0f;
            }
            if (!out.samples.empty()) {
                out.lipSync = buildLipSyncEnvelopeFromFloat(out.samples.data(), out.samples.size(), channels, sampleRate);
                return true;
            }
            return false;
        }
        if (audioFmt == 3 && bitsPerSample == 32) {
            const size_t n = dataLen / 4;
            out.samples.resize(n);
            std::memcpy(out.samples.data(), dataPtr, n * sizeof(float));
            if (!out.samples.empty()) {
                out.lipSync = buildLipSyncEnvelopeFromFloat(out.samples.data(), out.samples.size(), channels, sampleRate);
                return true;
            }
            return false;
        }
        return false;
    }

    void loadCategoryLocked(std::unordered_map<std::string, std::vector<WavClip>>& targetMap,
                            const std::string& cat,
                            const std::string& dirPath) {
        WIN32_FIND_DATAA fd{};
        const std::string pattern = dirPath + "/*.wav";
        HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        auto& vec = targetMap[cat];
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            WavClip clip{};
            if (loadWavFile(dirPath + "/" + fd.cFileName, clip)) {
                vec.push_back(std::move(clip));
                ++totalClips_;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    void discoverVoicePacksLocked(const std::string& voicesDir) {
        WIN32_FIND_DATAA fd{};
        HANDLE h = FindFirstFileA((voicesDir + "/*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (std::strcmp(fd.cFileName, ".") == 0 || std::strcmp(fd.cFileName, "..") == 0) continue;
            const std::string disp    = fd.cFileName;
            const std::string key     = toLowerAscii(disp);
            if (key.empty() || key == "default" || key == "random") continue;
            const std::string packDir = voicesDir + "/" + disp;

            VoicePack vp{};
            vp.displayName = disp;
            loadCategoryLocked(vp.categories, "moan_f",         packDir + "/moan/female");
            loadCategoryLocked(vp.categories, "moan_f",         packDir + "/female/moan");
            loadCategoryLocked(vp.categories, "moan_m",         packDir + "/moan/male");
            loadCategoryLocked(vp.categories, "moan_m",         packDir + "/male/moan");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + "/moan_muffled/female");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + "/muffled/female");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + "/female/moan_muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_f", packDir + "/female/muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + "/moan_muffled/male");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + "/muffled/male");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + "/male/moan_muffled");
            loadCategoryLocked(vp.categories, "moan_muffled_m", packDir + "/male/muffled");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + "/moan_intense/female");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + "/intense/female");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + "/female/moan_intense");
            loadCategoryLocked(vp.categories, "moan_intense_f", packDir + "/female/intense");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + "/moan_intense/male");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + "/intense/male");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + "/male/moan_intense");
            loadCategoryLocked(vp.categories, "moan_intense_m", packDir + "/male/intense");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + "/climax/female");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + "/orgasm/female");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + "/female/climax");
            loadCategoryLocked(vp.categories, "climax_f",       packDir + "/female/orgasm");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + "/climax/male");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + "/orgasm/male");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + "/male/climax");
            loadCategoryLocked(vp.categories, "climax_m",       packDir + "/male/orgasm");
            loadCategoryLocked(vp.categories, "kiss",           packDir + "/kiss");
            loadCategoryLocked(vp.categories, "laugh",          packDir + "/laugh");

            if (!findCatNonEmpty(vp.categories, "moan_f")) {
                loadCategoryLocked(vp.categories, "moan_f", packDir + "/female");
            }
            if (!findCatNonEmpty(vp.categories, "moan_m")) {
                loadCategoryLocked(vp.categories, "moan_m", packDir + "/male");
            }
            const bool hasShared = findCatNonEmpty(vp.categories, "kiss") != nullptr ||
                                   findCatNonEmpty(vp.categories, "laugh") != nullptr;
            vp.hasFemale = hasShared ||
                           findCatNonEmpty(vp.categories, "moan_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "climax_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_muffled_f") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_intense_f") != nullptr;
            vp.hasMale   = hasShared ||
                           findCatNonEmpty(vp.categories, "moan_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "climax_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_muffled_m") != nullptr ||
                           findCatNonEmpty(vp.categories, "moan_intense_m") != nullptr;
            if (!vp.hasFemale && !vp.hasMale) {
                loadCategoryLocked(vp.categories, "moan_f", packDir);
                vp.hasFemale = findCatNonEmpty(vp.categories, "moan_f") != nullptr;
            }
            if (vp.hasFemale || vp.hasMale) {
                voicePacks_[key] = std::move(vp);
                voicePackOrder_.push_back(key);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
        std::sort(voicePackOrder_.begin(), voicePackOrder_.end());
    }

    void stopAllLocked() {
        for (uint32_t v : activeVoices_) {
            pv_audio_stop_voice(v);
        }
        activeVoices_.clear();
    }

    uint32_t nextRand() {
        rngState_ ^= rngState_ << 13;
        rngState_ ^= rngState_ >> 17;
        rngState_ ^= rngState_ << 5;
        return rngState_;
    }

    mutable std::mutex                                    mtx_;
    std::unordered_map<std::string, std::vector<WavClip>> categories_;
    std::unordered_map<std::string, VoicePack>            voicePacks_;
    std::vector<std::string>                              voicePackOrder_;
    std::unordered_map<std::string, size_t>               lastPlayedIdx_;
    std::string                                           voicePackFemale_ = "default";
    std::string                                           voicePackMale_   = "default";
    std::vector<uint32_t>                                 activeVoices_;
    size_t                                                totalClips_ = 0;
    float                                                 volume_     = 0.85f;
    float                                                 moanVolume_ = 1.0f;
    float                                                 sfxVolume_  = 1.0f;
    bool                                                  muted_      = false;
    bool                                                  ready_      = false;
    uint32_t                                              rngState_   = 0x6D2B79F5u;
};

#endif  // OSTIM_PENGVIN

}  // namespace ostim
