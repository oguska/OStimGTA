// src/ostim_sequence.h — Sequence packs: timed lists of scenes with events & excitement curves, plus a recorder.
//
// Files: <data>/sequences/**/*.json. The original OStim format works as is ("scenes": [{"id", "duration"}]).
//   {
//     "name": "Slow Build",            optional, default = file name
//     "loop": false,                   optional
//     "scenes": [
//       {
//         "id": "scene_id",
//         "duration": 20,              real seconds, 0 / missing = one pass of the clip
//         "speed": 1,                  optional 0-based speed index
//         "excitement": [25, 30],      optional per-actor excitement (0..100) at step start
//         "excitementEnd": [60, 72],   optional per-actor excitement (0..100) at step end
//         "events": [                  optional timed events within the step
//           {"at": 4.2, "type": "cloth", "actor": 1, "slot": 1, "strip": true},
//           {"at": 14.0, "type": "climax", "actor": 0, "pullout": true}
//         ]
//       },
//       {"id": "scene_id", "until": "climax"}   waits for a climax; "duration" is then the longest wait
//     ]
//   }
// A pack may hold several sequences in one file: {"pack": "My Pack", "sequences": [ {...}, {...} ]}
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "json_mini.h"

namespace ostim::seq {

enum class EventKind : uint8_t {
    Climax = 0,     // actor (0..N-1), flag = pullout
    SwapRoles,      // value = delta (+1 / -1)
    ToggleUndress,  // toggle all undress
    ClothSlot,      // actor, zone = slotIdx (0..9), flag = strip (true=strip, false=wear)
    UndressMask,    // actor, value = stripMask (uint16_t)
    FluidApply,     // actor, zone = CumZone (0..19), value = amount (0..2)
    FluidClear,     // actor (-1=all+floor), zone (-1=all)
    CleanActors,    // full clean (cum, sweat, blush, inflation)
    FacialExpr,     // actor (-1=clear all), value = presetIdx
};

struct StepEvent {
    float     atSec = 0.0f;  // offset from step start in seconds (>= 0)
    EventKind kind  = EventKind::Climax;
    int       actor = 0;     // actor index (or -1 for all)
    int       zone  = -1;    // CumZone or ClothSlot
    int       value = 0;     // amount / mask / preset / delta
    bool      flag  = false; // pullout (Climax) or strip (ClothSlot)
};

inline const char* eventKindToStr(EventKind k) {
    switch (k) {
        case EventKind::Climax:        return "climax";
        case EventKind::SwapRoles:     return "swap";
        case EventKind::ToggleUndress: return "undress";
        case EventKind::ClothSlot:     return "cloth";
        case EventKind::UndressMask:   return "undress_mask";
        case EventKind::FluidApply:    return "fluid_apply";
        case EventKind::FluidClear:    return "fluid_clear";
        case EventKind::CleanActors:   return "clean";
        case EventKind::FacialExpr:    return "facial";
    }
    return "climax";
}

inline bool eventKindFromStr(const std::string& s, EventKind& out) {
    if (s == "climax")       { out = EventKind::Climax;        return true; }
    if (s == "swap")         { out = EventKind::SwapRoles;     return true; }
    if (s == "undress")      { out = EventKind::ToggleUndress; return true; }
    if (s == "cloth")        { out = EventKind::ClothSlot;     return true; }
    if (s == "undress_mask") { out = EventKind::UndressMask;   return true; }
    if (s == "fluid_apply")  { out = EventKind::FluidApply;    return true; }
    if (s == "fluid_clear")  { out = EventKind::FluidClear;    return true; }
    if (s == "clean")        { out = EventKind::CleanActors;   return true; }
    if (s == "facial")       { out = EventKind::FacialExpr;    return true; }
    return false;
}

struct Step {
    std::string            sceneId;
    float                  durationSec = 0.0f;   // 0 = one pass of the clip (untilClimax: no time limit)
    int                    speed       = -1;     // 0-based, -1 = the scene's default
    bool                   untilClimax = false;
    std::vector<float>     excitement;           // optional per-actor excitement (0..100) at step start
    std::vector<float>     excitementEnd;        // optional per-actor excitement (0..100) at step end
    std::vector<StepEvent> events;               // timed events within this step (sorted by atSec)
    bool                   playable    = false;  // scene is installed and fits the rest of the sequence (set by resolve())
};

struct Sequence {
    std::string       name;
    std::string       pack;
    std::string       path;
    bool              loop        = false;
    bool              multiInFile = false;  // true if loaded from {"sequences": [...]} pack
    std::vector<Step> steps;
    int               actorCount  = 0;      // from the first installed step
    int               playable    = 0;      // steps that can be played
    std::string       furniture;            // furniture needed by any playable step ("" = none)
    float             totalSec    = 0.0f;
};

inline void parseFloatList(const JsonValue* arr, std::vector<float>& out) {
    if (arr == nullptr || !arr->isArray()) return;
    out.clear();
    for (const JsonValue& v : arr->asArray()) {
        if (out.size() >= 16) break;
        const float f = v.asFloat(0.0f);
        out.push_back(std::isfinite(f) ? std::clamp(f, 0.0f, 100.0f) : 0.0f);
    }
}

inline void parseEvents(const JsonValue* arr, std::vector<StepEvent>& out) {
    if (arr == nullptr || !arr->isArray()) return;
    out.clear();
    for (const JsonValue& ej : arr->asArray()) {
        if (!ej.isObject() || out.size() >= 128) continue;
        const JsonValue* tj = ej.find("type");
        if (tj == nullptr) continue;
        StepEvent ev{};
        if (!eventKindFromStr(tj->asString(), ev.kind)) continue;
        if (const JsonValue* v = ej.find("at"))      ev.atSec = v->asFloat(0.0f);
        if (!std::isfinite(ev.atSec) || ev.atSec < 0.0f) ev.atSec = 0.0f;
        ev.atSec = std::min(ev.atSec, 3600.0f);
        if (const JsonValue* v = ej.find("actor"))   ev.actor = v->asInt(0);
        if (const JsonValue* v = ej.find("zone"))    ev.zone  = v->asInt(-1);
        if (const JsonValue* v = ej.find("slot"))    ev.zone  = v->asInt(-1);
        if (const JsonValue* v = ej.find("value"))   ev.value = v->asInt(0);
        if (const JsonValue* v = ej.find("amount"))  ev.value = v->asInt(0);
        if (const JsonValue* v = ej.find("mask"))    ev.value = v->asInt(0);
        if (const JsonValue* v = ej.find("preset"))  ev.value = v->asInt(0);
        if (const JsonValue* v = ej.find("delta"))   ev.value = v->asInt(1);
        if (const JsonValue* v = ej.find("pullout")) ev.flag  = v->asBool(false);
        if (const JsonValue* v = ej.find("strip"))   ev.flag  = v->asBool(true);
        out.push_back(ev);
    }
    std::stable_sort(out.begin(), out.end(), [](const StepEvent& a, const StepEvent& b) {
        return a.atSec < b.atSec;
    });
}

inline bool parseSequence(const JsonValue& root, Sequence& out) {
    const JsonValue* scenes = root.find("scenes");
    if (scenes == nullptr || !scenes->isArray()) return false;
    if (const JsonValue* n = root.find("name")) { if (!n->asString().empty()) out.name = n->asString(); }
    if (const JsonValue* l = root.find("loop")) out.loop = l->asBool(false);
    for (const JsonValue& s : scenes->asArray()) {
        if (out.steps.size() >= 500) break;
        Step st{};
        if (s.isString()) {
            st.sceneId = s.asString();
        } else if (s.isObject()) {
            if (const JsonValue* v = s.find("id"))       st.sceneId     = v->asString();
            if (const JsonValue* v = s.find("duration")) st.durationSec = v->asFloat(0.0f);
            if (const JsonValue* v = s.find("speed"))    st.speed       = v->asInt(-1);
            if (const JsonValue* v = s.find("until"))    st.untilClimax = (v->asString() == "climax");
            parseFloatList(s.find("excitement"), st.excitement);
            parseFloatList(s.find("excitementEnd"), st.excitementEnd);
            parseEvents(s.find("events"), st.events);
        }
        if (st.sceneId.empty()) continue;
        for (char& c : st.sceneId) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;  // scene ids are lowercase
        if (!std::isfinite(st.durationSec) || st.durationSec < 0.0f) st.durationSec = 0.0f;
        st.durationSec = std::min(st.durationSec, 3600.0f);
        out.steps.push_back(std::move(st));
    }
    return !out.steps.empty();
}

// Reads every sequence file below `dir`. `errors` receives the names of files that are not valid JSON.
inline std::vector<Sequence> loadAll(const std::string& dir, std::vector<std::string>* errors = nullptr) {
    std::vector<Sequence> out;
    std::error_code ec;
    const std::filesystem::path root = json_detail::utf8Path(dir);
    if (!std::filesystem::is_directory(root, ec)) return out;
    auto toUtf8 = [](const std::filesystem::path& p) {
        const auto u = p.generic_u8string();
        return std::string(reinterpret_cast<const char*>(u.c_str()), u.size());
    };
    std::filesystem::recursive_directory_iterator it(root, std::filesystem::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code fe;
        if (!it->is_regular_file(fe)) continue;
        std::string ext = toUtf8(it->path().extension());
        for (char& c : ext) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
        if (ext != ".json") continue;
        JsonValue j;
        const std::string path = toUtf8(it->path());
        if (!loadJsonFile(path, j) || !j.isObject()) {
            if (errors) errors->push_back(toUtf8(it->path().filename()));
            continue;
        }
        std::string pack;
        const std::filesystem::path rel = it->path().lexically_relative(root);
        if (rel.has_parent_path()) pack = toUtf8(*rel.begin());
        if (const JsonValue* p = j.find("pack")) { if (!p->asString().empty()) pack = p->asString(); }
        const std::string stem = toUtf8(it->path().stem());
        if (const JsonValue* many = j.find("sequences"); many != nullptr && many->isArray()) {
            int n = 0;
            for (const JsonValue& sj : many->asArray()) {
                Sequence s{};
                s.name        = stem + " " + std::to_string(++n);
                s.pack        = pack.empty() ? stem : pack;
                s.path        = path;
                s.multiInFile = true;
                if (sj.isObject() && parseSequence(sj, s)) out.push_back(std::move(s));
            }
        } else {
            Sequence s{};
            s.name        = stem;
            s.pack        = pack;
            s.path        = path;
            s.multiInFile = false;
            if (parseSequence(j, s)) out.push_back(std::move(s));
        }
    }
    return out;
}

struct SceneInfo {
    bool        found      = false;
    int         actorCount = 0;
    float       clipSec    = 0.0f;
    std::string furniture;
};

// Marks the steps that can be played: installed, same number of actors as the first installed step, same furniture.
template <typename LookupFn>
inline void resolve(Sequence& s, LookupFn&& lookup) {
    s.actorCount = 0;
    s.playable   = 0;
    s.totalSec   = 0.0f;
    s.furniture.clear();
    for (Step& st : s.steps) {
        const SceneInfo info = lookup(st.sceneId);
        st.playable = false;
        if (!info.found || info.actorCount <= 0) continue;
        if (s.actorCount == 0) s.actorCount = info.actorCount;
        if (info.actorCount != s.actorCount) continue;
        if (!info.furniture.empty()) {
            if (s.furniture.empty()) s.furniture = info.furniture;
            if (info.furniture != s.furniture) continue;
        }
        st.playable = true;
        ++s.playable;
        s.totalSec += (st.durationSec > 0.0f || st.untilClimax) ? st.durationSec : info.clipSec;
    }
}

enum class Event : unsigned char { None, Stepped, Finished };

// Host:
//   bool change(id)
//   void setSpeed(int)
//   std::string currentId()
//   float clipSec()
//   int climaxTotal()
//   bool climaxing()
//   void setExcitement(int actorIdx, float pct)
//   void onEvent(const StepEvent& ev)
class Player {
public:
    bool            active() const { return active_; }
    bool            paused() const { return paused_; }
    int             step() const { return idx_; }
    const Sequence& sequence() const { return seq_; }
    float           elapsed() const { return elapsed_; }
    bool            loop() const { return seq_.loop; }
    void            setLoop(bool v) { seq_.loop = v; }
    float           durationScale() const { return durationScale_; }
    void            setDurationScale(float s) {
        if (std::isfinite(s)) durationScale_ = std::clamp(s, 0.25f, 3.0f);
    }
    float           currentStepDuration() const {
        if (!active_ || idx_ < 0 || idx_ >= static_cast<int>(seq_.steps.size())) return 0.0f;
        return effectiveStepDuration(seq_.steps[static_cast<size_t>(idx_)]);
    }
    bool            currentStepUntilClimax() const {
        if (!active_ || idx_ < 0 || idx_ >= static_cast<int>(seq_.steps.size())) return false;
        return seq_.steps[static_cast<size_t>(idx_)].untilClimax;
    }
    void            stop() { active_ = false; paused_ = false; idx_ = -1; nextEventIdx_ = 0; }
    void            pause() { if (active_) paused_ = true; }

    template <typename Host>
    bool start(const Sequence& s, Host& h) {
        stop();
        seq_    = s;
        active_ = true;
        if (!enterFrom(0, +1, h)) { stop(); return false; }
        return true;
    }

    // Goes back to the pose of the current step and carries on where the timer stopped.
    template <typename Host>
    void resume(Host& h) {
        if (!active_ || !paused_) return;
        paused_ = false;
        const float keep = elapsed_;
        const size_t keepEv = nextEventIdx_;
        if (enterFrom(idx_, +1, h)) {
            elapsed_      = keep;
            nextEventIdx_ = keepEv;
        } else {
            stop();
        }
    }

    template <typename Host>
    Event skip(int dir, Host& h) {
        if (!active_) return Event::None;
        paused_ = false;
        if (dir < 0) {
            if (!enterFrom(idx_ - 1, -1, h)) enterFrom(idx_, +1, h);
            return Event::Stepped;
        }
        return advance(h);
    }

    template <typename Host>
    Event tick(float dt, Host& h) {
        if (!active_ || paused_ || !(dt > 0.0f)) return Event::None;
        elapsed_ += dt;
        const Step& st = seq_.steps[static_cast<size_t>(idx_)];
        const float effDur = effectiveStepDuration(st);

        // Fire timed step events (scaled by durationScale_)
        while (nextEventIdx_ < st.events.size()) {
            const StepEvent& ev = st.events[nextEventIdx_];
            if (elapsed_ + 1e-4f < ev.atSec * durationScale_) break;
            ++nextEventIdx_;
            h.onEvent(ev);
        }

        // Smoothly drive recorded excitement curve (unless waiting for natural climax)
        if (!st.untilClimax && !st.excitement.empty() && !st.excitementEnd.empty() && effDur > 0.1f) {
            const float frac = std::clamp(elapsed_ / effDur, 0.0f, 1.0f);
            const size_t n = std::min(st.excitement.size(), st.excitementEnd.size());
            for (size_t a = 0; a < n; ++a) {
                const float v = st.excitement[a] + (st.excitementEnd[a] - st.excitement[a]) * frac;
                h.setExcitement(static_cast<int>(a), v);
            }
        }

        bool done = false;
        if (st.untilClimax) {
            done = (h.climaxTotal() > climaxBase_ && !h.climaxing()) ||
                   (st.durationSec > 0.0f && elapsed_ >= st.durationSec * durationScale_);
        } else {
            done = elapsed_ >= effDur;
        }
        if (done) {
            // Flush any trailing events that were scheduled right at the end of the step
            while (nextEventIdx_ < st.events.size()) {
                const StepEvent& ev = st.events[nextEventIdx_];
                if (st.durationSec > 0.0f && ev.atSec > st.durationSec + 0.25f) break;
                ++nextEventIdx_;
                h.onEvent(ev);
            }
            return advance(h);
        }
        return Event::None;
    }

private:
    Sequence seq_{};
    bool     active_        = false;
    bool     paused_        = false;
    int      idx_           = -1;
    int      climaxBase_    = 0;
    float    elapsed_       = 0.0f;
    float    clipSec_       = 0.0f;
    float    durationScale_ = 1.0f;
    size_t   nextEventIdx_  = 0;

    float effectiveStepDuration(const Step& st) const {
        if (st.durationSec > 0.0f) return std::max(0.25f, st.durationSec * durationScale_);
        return std::max(0.5f, clipSec_ * durationScale_);
    }

    template <typename Host>
    Event advance(Host& h) {
        if (enterFrom(idx_ + 1, +1, h)) return Event::Stepped;
        if (seq_.loop && enterFrom(0, +1, h)) return Event::Stepped;
        stop();
        return Event::Finished;
    }

    template <typename Host>
    bool enterFrom(int i, int dir, Host& h) {
        for (; i >= 0 && i < static_cast<int>(seq_.steps.size()); i += dir) {
            const Step& st = seq_.steps[static_cast<size_t>(i)];
            if (!st.playable) continue;
            // The same scene twice in a row (another speed) keeps running instead of starting over
            if (h.currentId() != st.sceneId && !h.change(st.sceneId)) continue;
            h.setSpeed(st.speed);
            if (!st.excitement.empty() && !st.untilClimax) {
                for (size_t a = 0; a < st.excitement.size(); ++a) {
                    h.setExcitement(static_cast<int>(a), st.excitement[a]);
                }
            }
            idx_          = i;
            elapsed_      = 0.0f;
            clipSec_      = h.clipSec();
            climaxBase_   = h.climaxTotal();
            nextEventIdx_ = 0;
            // Fire any at=0 events immediately upon entering the step
            while (nextEventIdx_ < st.events.size() && st.events[nextEventIdx_].atSec <= 1e-4f) {
                h.onEvent(st.events[nextEventIdx_++]);
            }
            return true;
        }
        return false;
    }
};

// Writes down what is played: a new step whenever the scene or the speed changes,
// plus excitement curves and all in-scene events (climax, swap, undress, fluids, facial).
// Supports armed auto-start and automatic trimming of inactive lead-in/lead-out periods
// (menu navigation time and empty leading/trailing idle steps).
class Recorder {
public:
    static constexpr float kMinStepSec = 0.7f;  // shorter event-free steps are only passed through

    bool  active() const { return active_; }
    bool  armed() const { return active_ && armed_; }
    int   steps() const { return static_cast<int>(steps_.size()) + (cur_.sceneId.empty() ? 0 : 1); }
    int   eventCount() const { return eventCount_; }
    float totalSec() const { return total_; }
    float lastTrimmedSec() const { return lastTrimmedSec_; }

    void start(const std::string& initialSceneId = {}, int initialSpeed = -1, bool startArmed = false) {
        *this          = Recorder{};
        active_        = true;
        armed_         = startArmed && !initialSceneId.empty();
        startSceneId_  = initialSceneId;
        startSpeed_    = initialSpeed;
    }

    void cancel() { active_ = false; armed_ = false; }

    void tick(float dt, const std::string& sceneId, int speed,
              const std::vector<float>& excitement = {},
              bool menuOpen = false, bool inSeqMenu = false, bool isIdleScene = false) {
        if (!active_ || sceneId.empty() || !(dt > 0.0f)) return;

        // Armed lead-in: do not record dead time while still inside Sequences menu or before the user
        // either switches pose/speed, triggers an event, or closes menus to watch the current pose.
        if (armed_) {
            if (inSeqMenu) {
                trimmedLeadSec_ += dt;
                return;
            }
            const bool poseOrSpeedChanged = (sceneId != startSceneId_) || (startSpeed_ >= 0 && speed != startSpeed_);
            if (!poseOrSpeedChanged && menuOpen) {
                trimmedLeadSec_ += dt;
                return;
            }
            armed_ = false;
        }

        // Pause clock while the user is inside the Sequences menu (e.g. navigating to Stop).
        if (inSeqMenu) {
            trimmedPauseSec_ += dt;
            return;
        }

        total_ += dt;
        if (cur_.sceneId != sceneId || cur_.speed != speed) {
            const float carry = close();
            cur_                   = Step{};
            cur_.sceneId           = sceneId;
            cur_.speed             = speed;
            cur_.durationSec       = carry;
            curIsIdle_             = isIdleScene;
            curHadUnobstructed_    = !menuOpen;
            trailingMenuSec_       = 0.0f;
            lastActiveExcitement_.clear();
            if (!excitement.empty()) {
                cur_.excitement    = excitement;
                cur_.excitementEnd = excitement;
                if (!menuOpen) lastActiveExcitement_ = excitement;
            }
        } else {
            if (!excitement.empty()) {
                if (cur_.excitement.empty()) cur_.excitement = excitement;
                cur_.excitementEnd = excitement;
                if (!menuOpen) lastActiveExcitement_ = excitement;
            }
            if (!menuOpen) {
                curHadUnobstructed_ = true;
                trailingMenuSec_    = 0.0f;
            } else if (curHadUnobstructed_) {
                // User was watching unobstructed and just opened a menu without making changes (e.g. to stop).
                trailingMenuSec_ += dt;
            }
        }
        cur_.durationSec += dt;
    }

    void recordEvent(EventKind kind, int actor = 0, int zone = -1, int value = 0, bool flag = false) {
        if (!active_) return;
        // Any intentional in-scene event disarms lead-in wait immediately.
        if (armed_) {
            armed_ = false;
            if (cur_.sceneId.empty() && !startSceneId_.empty()) {
                cur_             = Step{};
                cur_.sceneId     = startSceneId_;
                cur_.speed       = startSpeed_;
                cur_.durationSec = 0.0f;
            }
        }
        trailingMenuSec_ = 0.0f;
        StepEvent ev{};
        ev.atSec = std::max(0.0f, cur_.durationSec);
        ev.kind  = kind;
        ev.actor = actor;
        ev.zone  = zone;
        ev.value = value;
        ev.flag  = flag;
        if (!cur_.sceneId.empty()) {
            cur_.events.push_back(ev);
        } else if (!steps_.empty()) {
            ev.atSec = steps_.back().durationSec;
            steps_.back().events.push_back(ev);
        } else {
            return;
        }
        ++eventCount_;
    }

    std::vector<Step> finish() {
        float trimmed = trimmedLeadSec_ + trimmedPauseSec_;

        // Trim trailing menu-opening time from the active step (never cutting past its last event).
        if (!cur_.sceneId.empty() && trailingMenuSec_ > 0.0f && curHadUnobstructed_) {
            float minKeep = kMinStepSec;
            for (const StepEvent& ev : cur_.events) {
                minKeep = std::max(minKeep, ev.atSec + 0.1f);
            }
            const float newDur = std::max(minKeep, cur_.durationSec - trailingMenuSec_);
            const float cut    = std::max(0.0f, cur_.durationSec - newDur);
            if (cut > 0.0f) {
                cur_.durationSec = newDur;
                total_           = std::max(0.0f, total_ - cut);
                trimmed         += cut;
                if (!lastActiveExcitement_.empty()) cur_.excitementEnd = lastActiveExcitement_;
            }
        }

        const float carry = close();
        if (carry > 0.0f) {
            if (!steps_.empty()) steps_.back().durationSec += carry;
            else trimmed += carry;
        }

        // Trim empty leading/trailing idle steps when at least one non-idle step was recorded.
        bool hasActiveStep = false;
        for (size_t i = 0; i < steps_.size(); ++i) {
            if (!stepIsIdle_[i] || !steps_[i].events.empty()) { hasActiveStep = true; break; }
        }
        if (hasActiveStep) {
            while (!steps_.empty() && stepIsIdle_.front() && steps_.front().events.empty()) {
                trimmed += steps_.front().durationSec;
                steps_.erase(steps_.begin());
                stepIsIdle_.erase(stepIsIdle_.begin());
            }
            while (!steps_.empty() && stepIsIdle_.back() && steps_.back().events.empty()) {
                trimmed += steps_.back().durationSec;
                steps_.pop_back();
                stepIsIdle_.pop_back();
            }
        }

        lastTrimmedSec_ = trimmed;
        active_         = false;
        armed_          = false;
        cur_            = Step{};
        stepIsIdle_.clear();
        return std::move(steps_);
    }

private:
    bool               active_             = false;
    bool               armed_              = false;
    std::string        startSceneId_;
    int                startSpeed_         = -1;
    float              total_              = 0.0f;
    float              trimmedLeadSec_     = 0.0f;
    float              trimmedPauseSec_    = 0.0f;
    float              trailingMenuSec_    = 0.0f;
    float              lastTrimmedSec_     = 0.0f;
    bool               curIsIdle_          = false;
    bool               curHadUnobstructed_ = false;
    std::vector<float> lastActiveExcitement_;
    int                eventCount_         = 0;
    Step               cur_{};
    std::vector<Step>  steps_;
    std::vector<bool>  stepIsIdle_;

    float close() {
        if (cur_.sceneId.empty()) return 0.0f;
        // Never discard a step that has recorded events!
        if (cur_.durationSec < kMinStepSec && cur_.events.empty()) return cur_.durationSec;
        if (!steps_.empty() && steps_.back().sceneId == cur_.sceneId && steps_.back().speed == cur_.speed) {
            const float offset = steps_.back().durationSec;
            for (StepEvent ev : cur_.events) {
                ev.atSec += offset;
                steps_.back().events.push_back(ev);
            }
            steps_.back().durationSec += cur_.durationSec;
            if (!cur_.excitementEnd.empty()) steps_.back().excitementEnd = cur_.excitementEnd;
            stepIsIdle_.back() = stepIsIdle_.back() && curIsIdle_;
        } else {
            steps_.push_back(std::move(cur_));
            stepIsIdle_.push_back(curIsIdle_);
        }
        return 0.0f;
    }
};

inline bool save(const std::string& path, const std::string& name, const std::vector<Step>& steps, bool loop = false) {
    JsonValue root   = JsonValue::object();
    root["name"]     = name;
    root["loop"]     = loop;
    JsonValue scenes = JsonValue::array();
    for (const Step& s : steps) {
        JsonValue j   = JsonValue::object();
        j["id"]       = s.sceneId;
        j["duration"] = std::round(static_cast<double>(s.durationSec) * 10.0) / 10.0;
        if (s.speed >= 0) j["speed"] = s.speed;
        if (s.untilClimax) j["until"] = "climax";
        if (!s.excitement.empty()) {
            JsonValue ex = JsonValue::array();
            for (float f : s.excitement) ex.push_back(std::round(static_cast<double>(f) * 10.0) / 10.0);
            j["excitement"] = std::move(ex);
        }
        if (!s.excitementEnd.empty()) {
            JsonValue ex = JsonValue::array();
            for (float f : s.excitementEnd) ex.push_back(std::round(static_cast<double>(f) * 10.0) / 10.0);
            j["excitementEnd"] = std::move(ex);
        }
        if (!s.events.empty()) {
            JsonValue evs = JsonValue::array();
            for (const StepEvent& ev : s.events) {
                JsonValue ej = JsonValue::object();
                ej["at"]     = std::round(static_cast<double>(ev.atSec) * 100.0) / 100.0;
                ej["type"]   = eventKindToStr(ev.kind);
                switch (ev.kind) {
                    case EventKind::Climax:
                        ej["actor"]   = ev.actor;
                        ej["pullout"] = ev.flag;
                        break;
                    case EventKind::SwapRoles:
                        ej["delta"] = ev.value;
                        break;
                    case EventKind::ToggleUndress:
                        break;
                    case EventKind::ClothSlot:
                        ej["actor"] = ev.actor;
                        ej["slot"]  = ev.zone;
                        ej["strip"] = ev.flag;
                        break;
                    case EventKind::UndressMask:
                        ej["actor"] = ev.actor;
                        ej["mask"]  = ev.value;
                        break;
                    case EventKind::FluidApply:
                        ej["actor"]  = ev.actor;
                        ej["zone"]   = ev.zone;
                        ej["amount"] = ev.value;
                        break;
                    case EventKind::FluidClear:
                        ej["actor"] = ev.actor;
                        ej["zone"]  = ev.zone;
                        break;
                    case EventKind::CleanActors:
                        break;
                    case EventKind::FacialExpr:
                        ej["actor"]  = ev.actor;
                        ej["preset"] = ev.value;
                        break;
                }
                evs.push_back(std::move(ej));
            }
            j["events"] = std::move(evs);
        }
        scenes.push_back(std::move(j));
    }
    root["scenes"] = std::move(scenes);
    std::error_code ec;
    std::filesystem::create_directories(json_detail::utf8Path(path).parent_path(), ec);
    return saveJsonFile(path, root, 2);
}

inline bool saveSequence(const Sequence& s) {
    if (s.path.empty() || s.multiInFile) return false;
    return save(s.path, s.name, s.steps, s.loop);
}

}  // namespace ostim::seq
