// tests/test_external_api.cpp - The external integration API against the real scene engine and a small fake world.
// Linux (PengVIn):
//   F="-std=c++20 -O1 -DOSTIM_PENGVIN -Ipengvin/compat -Ipengvin/include -Isdk -Isrc"
//   g++ $F -c tests/test_external_api.cpp -o /tmp/t.o && g++ $F -c pengvin/pengvin_host.cpp -o /tmp/h.o
//   g++ -Wl,--allow-multiple-definition /tmp/t.o /tmp/h.o -o /tmp/t -ldl -lpthread -lm && /tmp/t
// Windows (MSVC x64):
//   cl /nologo /std:c++20 /O1 /MT /EHa /utf-8 /Isrc /Isdk tests\test_external_api.cpp /Fe:test_external_api.exe /link user32.lib kernel32.lib
// It includes the whole plugin, replaces ViceHook's natives with the ones below, and runs the script loop's own
// steps by hand. Animation playback itself (the pose hook) needs the game and isn't covered.
#if defined(_WIN32) && !defined(OSTIM_PENGVIN)
#define VICEHOOK_BUILDING
#endif
#include "../src/OStimGTA.cpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>

struct FakePed { Vector3 pos{}; bool human = true, dead = false, exists = true, player = false; uint64_t model = 100; int interior = 0; uint32_t room = 0; float heading = 0; };
static std::map<uint64_t, FakePed> W;
static uint64_t                    g_id;
static std::vector<uint64_t>       g_args;
static uint64_t                    g_ret[16];
static bool                        g_los = true;
static Vector3                     g_childSize{0.4f, 0.4f, 1.2f};
static constexpr uint64_t          kChildModel = 7;

static Ped P(uint64_t n) { return Ped{n, n + 0x1000}; }
static std::string H(uint64_t n) { return extapi::entityHex(n, n + 0x1000); }

extern "C" {
void* getGameBase() { return nullptr; }
uint32_t getGameVersion() { return 0; }
uint32_t getHookVersion() { return 0; }
void logLine(const char*) {}
void showNotification(const char*) {}
void scriptWait(DWORD) {}
void scriptRegister(HMODULE, void (*)()) {}
void scriptUnregister(HMODULE) {}
void keyboardHandlerRegister(KeyboardHandler) {}
void keyboardHandlerUnregister(KeyboardHandler) {}
void blockGameInput(uint32_t) {}
BOOL getPadState(VhPad*) { return FALSE; }
BOOL gameInView() { return TRUE; }
int  getHookKey(int) { return 0; }
BOOL setHookKey(int, int) { return FALSE; }
void requestPluginReload() {}
void drawRect(float, float, float, float, uint32_t) {}
void drawText(const char*, float, float, float, uint32_t, int) {}
int  createTexture(const char*) { return -1; }
void drawImage(int, float, float, float, float, float) {}
BOOL spawnObject(uint64_t, Vector3, Object*) { return FALSE; }
BOOL spawnVehicle(uint64_t, Vector3, float, Vehicle*) { return FALSE; }
BOOL spawnPed(uint64_t, Vector3, float, Ped*) { return FALSE; }

BOOL nativeExists(uint64_t id) {
    return id == nid::GET_INTERIOR_FROM_ENTITY || id == nid::GET_MODEL_DIMENSIONS || id == extapi_engine::kNidLosEntity ||
           id == extapi_engine::kNidRoomKey;
}
void nativeInit(uint64_t id) { g_id = id; g_args.clear(); std::memset(g_ret, 0, sizeof(g_ret)); }
void nativePush64(uint64_t c) { g_args.push_back(c); }
uint64_t* nativeCall() {
    const uint64_t who = g_args.empty() ? 0 : g_args[0];
    const auto it      = W.find(who);
    FakePed* p         = it != W.end() && it->second.exists ? &it->second : nullptr;
    const auto f       = [](float v) { uint32_t u; std::memcpy(&u, &v, 4); return static_cast<uint64_t>(u); };
    switch (g_id) {
        case nid::PLAYER_PED_ID: g_ret[0] = 1; g_ret[1] = 0x1001; break;
        case nid::DOES_ENTITY_EXIST:
        case nid::IS_ENTITY_A_PED:
        case nid::IS_ENTITY_VISIBLE: g_ret[0] = p != nullptr; break;
        case nid::IS_PED_A_PLAYER: g_ret[0] = p && p->player; break;
        case nid::IS_PED_HUMAN: g_ret[0] = p && p->human; break;
        case nid::IS_PED_MALE: g_ret[0] = who % 2; break;
        case nid::IS_PED_DEAD_OR_DYING: g_ret[0] = !p || p->dead; break;
        case nid::GET_ENTITY_MODEL: g_ret[0] = p ? p->model : 0; break;
        case nid::GET_ENTITY_HEADING: g_ret[0] = f(p ? p->heading : 0); break;
        case nid::GET_INTERIOR_FROM_ENTITY: g_ret[0] = p ? static_cast<uint64_t>(p->interior) : 0; break;
        case extapi_engine::kNidRoomKey: g_ret[0] = p ? p->room : 0; break;
        case extapi_engine::kNidLosEntity: g_ret[0] = g_los; break;
        case nid::GET_ENTITY_COORDS: if (p) std::memcpy(g_ret, &p->pos, 16); break;
        case nid::GET_MODEL_DIMENSIONS: {
            const Vector3 hi = who == kChildModel ? g_childSize : Vector3{0.4f, 0.4f, 1.8f};
            std::memset(reinterpret_cast<void*>(g_args[1]), 0, 16);
            std::memcpy(reinterpret_cast<void*>(g_args[2]), &hi, 16);
            break;
        }
        case nid::GET_PED_NEARBY_PEDS: {
            static std::vector<uint64_t> arr;
            arr.assign(5, 0);
            uint64_t n = 0;
            for (auto& kv : W) if (kv.first != who && kv.second.exists) { arr.push_back(kv.first); arr.push_back(kv.first + 0x1000); ++n; }
            arr[2] = n;
            *reinterpret_cast<uint64_t*>(g_args[2]) = reinterpret_cast<uint64_t>(arr.data());
            break;
        }
        default: break;
    }
    return g_ret;
}
}

static int passed = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL " << __LINE__ << ": " #c "\n"; std::exit(1); } ++passed; } while (0)

static std::vector<JsonValue> events;
static void OSTIM_API_CALL onEvent(const char* j, uint32_t n, void*) {
    JsonValue v;
    if (!parseJson(std::string(j, n), v)) { std::cerr << "bad event JSON: " << j << "\n"; std::exit(1); }
    events.push_back(v);
}
static const JsonValue* find(const std::string& type) {
    for (auto it = events.rbegin(); it != events.rend(); ++it) if ((*it)["event"].asString() == type) return &*it;
    return nullptr;
}
static int count(const std::string& type) { int n = 0; for (auto& e : events) n += e["event"].asString() == type; return n; }

static std::string hexOfPed(const Ped& p) { return extapi::entityHex(p.a, p.b); }

static ULONGLONG g_now = 100000;
static void frame(int n = 1, float dt = 0.1f) {
    for (int i = 0; i < n; ++i) {
        extapi_engine::processCommands();
        if (g_thread.isActive()) {
            g_thread.tick(dt);
            if (!g_thread.isActive()) stopActiveScene(true);
        }
        g_now += static_cast<ULONGLONG>(dt * 1000);
        extapi_engine::publish(g_now);
    }
}
static JsonValue read(int32_t (OSTIM_API_CALL *fn)(char*, uint32_t)) {
    std::string b(static_cast<size_t>(std::max(0, fn(nullptr, 0))) + 1, '\0');
    const int32_t n = fn(b.data(), static_cast<uint32_t>(b.size()));
    JsonValue v;
    if (n < 0 || !parseJson(b.substr(0, static_cast<size_t>(n)), v)) { std::cerr << "bad JSON (" << n << ")\n"; std::exit(1); }
    return v;
}
static JsonValue outcome(uint64_t id) {
    for (auto& e : events) if (e["event"].asString() == "command.completed" && e["commandId"].asInt64() == static_cast<int64_t>(id)) return e;
    return JsonValue{};
}
static std::string code(uint64_t id) { return outcome(id)["error"]["code"].asString(); }
static std::string req(std::vector<uint64_t> who, const std::string& anim = "", bool agreed = true) {
    std::string s = "{\"participants\":[";
    for (size_t i = 0; i < who.size(); ++i) s += (i ? ",\"" : "\"") + H(who[i]) + "\"";
    return s + "],\"animation\":\"" + anim + "\",\"agreed\":" + (agreed ? "true" : "false") + ",\"origin\":\"test\"}";
}

static void scene(const std::filesystem::path& d, const std::string& id, int actors, const std::string& extra) {
    std::ofstream f(d / (id + ".json"));
    f << "{\"name\":\"" << id << "\",\"modpack\":\"TestPack\",\"length\":2,\"speeds\":[{\"animation\":\"" << id << "\"}" << (id == "Sit" ? ",{\"animation\":\"Sit\"}" : "") << "],\"actors\":[";
    for (int i = 0; i < actors; ++i) f << (i ? "," : "") << (i == 0 ? "{\"intendedSex\":\"male\"}" : "{\"intendedSex\":\"female\"}");
    f << "]" << extra << "}";
}

int main() {
    const auto dir = std::filesystem::temp_directory_path() / "ostim_extapi_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "data" / "scenes");
    const auto sc = dir / "data" / "scenes";
    scene(sc, "HugIdle", 2, R"(,"tags":["idle","intro"],"navigations":[{"destination":"HugTurn","description":"t"},{"destination":"Dance","description":"d"}])");
    scene(sc, "Dance", 2, R"(,"navigations":[{"destination":"HugIdle"}])");
    scene(sc, "Sit", 2, "");
    scene(sc, "HugTurn", 2, R"(,"destination":"Sit")");
    scene(sc, "Trio", 3, "");

    // peds: odd ids are male, even ids female; 1 is the player
    W[1].player = true;
    W[2].pos = {1, 0, 0};
    W[3].pos = {2, 0, 0};
    W[4].pos = {3, 0, 0};
    W[5].pos = {80, 0, 0};
    W[6].pos = {2, 2, 0};
    W[6].model = kChildModel;

    const OStimExternalApi* api = OStimGTA_GetExternalApi(OSTIM_EXTERNAL_API_VERSION);
    CHECK(api && api->size == sizeof(OStimExternalApi) && api->GetApiVersion() == 1);
    CHECK(OStimGTA_GetExternalApi(99) == nullptr);
    CHECK(api->GetFrameworkInfo(nullptr, 0) == OSTIM_ERR_NOT_READY);
    CHECK(api->GetSceneCatalog(nullptr, 0) == OSTIM_ERR_NOT_READY);
    CHECK(api->StartScene(req({1, 2}).c_str()) == 0);  // not loaded yet: refused, not queued
    CHECK(api->SubscribeSceneEvents(nullptr, nullptr) == 0);
    CHECK(api->UnsubscribeSceneEvents(nullptr, nullptr) == 0);
    CHECK(api->SubscribeSceneEvents(onEvent, nullptr) == 1);

    CHECK(g_graph.load(dir.string()));
    g_engineReady = g_poseHookInstalled = true;  // the pose hook needs the game
    g_cfg.autoUseFurniture = false;
    g_cfg.enableAutoModeDefault = false;
    buildSceneCatalog();
    applyAllConfigToEngines();
    extapi_engine::onLoaded();

    CHECK(find("framework.ready"));
    CHECK((api->GetCapabilities() & (OSTIM_CAP_START | OSTIM_CAP_OBSERVERS | OSTIM_CAP_PAUSE)) == (OSTIM_CAP_START | OSTIM_CAP_OBSERVERS | OSTIM_CAP_PAUSE));
    CHECK((api->GetCapabilities() & OSTIM_CAP_START_BACKGROUND) == 0);
    CHECK((api->GetCapabilities() & OSTIM_CAP_AFTERCARE) == 0);
    const JsonValue info = read(api->GetFrameworkInfo);
    CHECK(info["ready"].asBool());
    CHECK(info["maxBackgroundScenes"].asInt() == 0);
    CHECK(!info["aftercareEnabled"].asBool());
    const JsonValue cat = read(api->GetSceneCatalog);
    CHECK(cat["scenes"].size() == 4);  // the transition isn't offered as a scene
    CHECK(read(api->GetActiveScenes).size() == 0);
    CHECK(api->GetSceneState(nullptr, nullptr, 0) == OSTIM_ERR_ARGUMENT);

    // --- refusals ---
    auto refused = [&](const std::string& r) { const uint64_t id = api->ValidateSceneRequest(r.c_str()); CHECK(id != 0); frame(); return code(id); };
    CHECK(refused("nonsense") == "bad_request");
    CHECK(refused(req({1, 2}, "", false)) == "agreement_required");
    CHECK(refused(req({1})) == "bad_participants");
    CHECK(refused(req({1, 1})) == "bad_participants");
    CHECK(refused(req({1, 9})) == "actor_not_found");
    CHECK(refused(req({1, 6})) == "actor_not_eligible");  // child-sized model
    CHECK(refused(req({1, 5})) == "too_far_apart");
    CHECK(refused(req({3, 4})) == "unsupported");         // background scenes disabled without Block 5
    CHECK(refused(req({1, 2}, "nope")) == "animation_not_found");
    CHECK(refused(req({1, 2}, "hugturn")) == "animation_not_found");  // a transition can't be started
    CHECK(refused(req({1, 2}, "trio")) == "incompatible_animation");
    CHECK(refused(req({1, 3}, "dance")) == "incompatible_animation");  // needs one of each
    CHECK(refused(req({1, 2}, "dance")).empty());
    CHECK(refused("{\"participants\":[\"player\",\"" + H(2) + "\"],\"agreed\":true}").empty());
    CHECK(refused("{\"participants\":[\"player\",\"" + H(1) + "\"],\"agreed\":true}") == "bad_participants");
    W[2].dead = true;
    CHECK(refused(req({1, 2})) == "actor_not_eligible");
    W[2].dead = false;
    CHECK(count("scene.started") == 0);

    // --- start, state, transition ---
    uint64_t id = api->StartScene(req({2, 1}, "HugIdle").c_str());
    CHECK(id && count("scene.started") == 0);  // acknowledged isn't started
    frame();
    CHECK(outcome(id)["ok"].asBool());
    const std::string s1 = outcome(id)["sceneId"].asString();
    CHECK(!s1.empty() && count("scene.started") == 1);
    JsonValue st = read(api->GetActiveScenes)[size_t{0}];
    CHECK(st["sceneId"].asString() == s1 && st["state"].asString() == "active" && st["origin"].asString() == "test");
    CHECK(st["playerInvolved"].asBool() && st["participants"].size() == 2);
    CHECK(st["participants"][size_t{0}]["entity"].asString() == H(1));  // the male slot, whatever order was asked
    CHECK(st["transitionCount"].asInt() == 2);
    char tinyBuf[8];
    CHECK(api->GetSceneState(s1.c_str(), tinyBuf, sizeof(tinyBuf)) > 8 && std::strlen(tinyBuf) == 7);
    CHECK(api->GetSceneState("nope", nullptr, 0) == OSTIM_ERR_NOT_FOUND);
    CHECK(refused(req({1, 4})) == "actor_in_scene");

    id = api->TransitionScene(s1.c_str(), "trio");
    frame();
    CHECK(code(id) == "incompatible_transition");
    id = api->TransitionScene(s1.c_str(), "dance");
    frame();
    CHECK(outcome(id)["ok"].asBool() && find("scene.animation_changed"));
    CHECK((*find("scene.animation_changed"))["by"].asString() == "api");
    CHECK((*find("scene.animation_changed"))["animation"]["id"].asString() == "dance" && count("scene.started") == 1);
    g_thread.navigateTo(g_graph.findNode("hugidle"));  // as the menu does
    frame();
    CHECK((*find("scene.animation_changed"))["by"].asString() == "manual");
    id = api->TransitionScene(s1.c_str(), "sit");  // through its transition
    frame();
    CHECK(outcome(id)["ok"].asBool() ? count("scene.transition_started") == 1 : code(id) == "incompatible_transition");
    frame(40);
    CHECK(count("scene.transition_started") == count("scene.transition_completed"));

    // --- pause ---
    id = api->PauseScene(s1.c_str());
    frame(2);
    CHECK(outcome(id)["ok"].asBool() && count("scene.paused") == 1 && g_thread.isPaused());
    CHECK(read(api->GetActiveScenes)[size_t{0}]["state"].asString() == "paused");
    id = api->TransitionScene(s1.c_str(), "dance");
    frame();
    CHECK(code(id) == "scene_paused");
    id = api->ResumeScene(s1.c_str());
    frame(2);
    CHECK(outcome(id)["ok"].asBool() && count("scene.resumed") == 1 && !g_thread.isPaused());

    // --- observers ---
    W[4].heading = 1.5708f;  // looking towards -X, at the scene
    frame(12);
    JsonValue ob;
    std::string buf(4096, '\0');
    CHECK(parseJson(buf.substr(0, static_cast<size_t>(api->GetSceneObservers(s1.c_str(), buf.data(), 4096))), ob) && ob.size() == 2);
    for (const auto& o : ob.asArray()) {
        CHECK(o["entity"].asString() != H(6) && o["entity"].asString() != H(5));  // no children; nobody 80 m off
        CHECK(o["lineOfSight"].asBool());
        if (o["entity"].asString() == H(4)) CHECK(o["facing"].asBool());
        if (o["entity"].asString() == H(3)) CHECK(!o["facing"].asBool());
    }
    g_los = false;
    W[3].interior = 5;
    frame(12);
    for (const auto& o : (*find("scene.observers"))["observers"].asArray()) {
        CHECK(!o["lineOfSight"].asBool());
        if (o["entity"].asString() == H(3)) CHECK(!o["sameInterior"].asBool() && !o["sameRoom"].asBool());
    }
    W[3].interior = 0;

    // --- background scene without player refused when Block 5 is absent ---
    id = api->StartScene(req({3, 4}).c_str());
    frame();
    CHECK(!outcome(id)["ok"].asBool() && code(id) == "unsupported");
    CHECK(read(api->GetActiveScenes).size() == 1);

    // --- a stop overrides what's queued ---
    const uint64_t t1 = api->TransitionScene(s1.c_str(), "dance");
    const uint64_t t2 = api->StopScene(s1.c_str(), OSTIM_STOP_IMMEDIATE);
    frame();
    CHECK(code(t1) == "superseded" && outcome(t2)["ok"].asBool() && !g_thread.isActive());
    CHECK(count("scene.ended") == 1);
    CHECK((*find("scene.ended"))["sceneId"].asString() == s1 && (*find("scene.ended"))["reason"].asString() == "api_stop");
    id = api->StopScene(s1.c_str(), 0);
    frame();
    CHECK(code(id) == "scene_not_found");
    id = api->StopScene(nullptr, 0);
    frame();
    CHECK(code(id) == "scene_not_found");

    // --- what people go through ---
    CHECK((api->GetCapabilities() & OSTIM_CAP_ACTOR_STATES) != 0);
    CHECK(startSceneWithPeds({P(1), P(2)}, g_graph.findNode("sit"), true));
    frame();
    {
        const auto feel = [](size_t i) -> ThreadActorState& { return const_cast<ThreadActorState&>(g_thread.actors()[i]); };
        const int  before = count("actor.excitement_changed");
        feel(1).excitement = 24.0f;
        frame();
        CHECK(count("actor.excitement_changed") == before);
        feel(1).excitement = 60.0f;  // two stages at once: one event
        frame();
        CHECK(count("actor.excitement_changed") == before + 1);
        const JsonValue up = *find("actor.excitement_changed");
        CHECK(up["entity"].asString() == hexOfPed(feel(1).ped) && up["stage"].asString() == "building" && up["before"].asString() == "calm" && up["rising"].asBool());
        feel(1).excitement = 50.0f;  // a little below the line isn't a change
        frame(3);
        CHECK(count("actor.excitement_changed") == before + 1);
        feel(1).excitement = 30.0f;
        frame();
        CHECK((*find("actor.excitement_changed"))["stage"].asString() == "warming" && !(*find("actor.excitement_changed"))["rising"].asBool());
        feel(1).excitement = 90.0f;
        frame();
        CHECK((*find("actor.excitement_changed"))["stage"].asString() == "close");
        const int changed = count("actor.excitement_changed");
        g_thread.triggerClimax(1);
        frame(2);
        CHECK(count("actor.climax_started") == 1 && (*find("actor.climax_started"))["count"].asInt() == 1);
        CHECK((*find("actor.climax_started"))["entity"].asString() == hexOfPed(feel(1).ped));
        const JsonValue pp = read(api->GetActiveScenes)[size_t{0}]["participants"][size_t{1}];
        CHECK(pp["climaxing"].asBool() && pp["climaxCount"].asInt() == 1 && pp["stage"].asString() == "close" && !pp["afterglow"].asBool());
        CHECK(count("actor.excitement_changed") == changed && count("actor.climax_ended") == 0);
        for (int i = 0; i < 300 && g_thread.actors()[1].isClimaxing; ++i) frame();
        CHECK(count("actor.climax_ended") == 1 && count("actor.climax_started") == 1);
        CHECK(count("actor.afterglow_started") == 1 && count("actor.afterglow_ended") == 0);
        frame(90);
        CHECK(count("actor.afterglow_ended") == 1);
        feel(0).stamina = 0.2f;
        frame();
        CHECK(count("actor.tired") == 1 && (*find("actor.tired"))["entity"].asString() == hexOfPed(feel(0).ped));
        feel(0).stamina = 0.45f;
        frame();
        CHECK(count("actor.recovered") == 0);
        feel(0).stamina = 0.9f;
        frame();
        CHECK(count("actor.recovered") == 1);
        // stopped in the middle of it: it still ends
        g_thread.triggerClimax(0);
        frame();
        stopActiveScene(true);
        frame();
        CHECK(count("actor.climax_started") == 2 && count("actor.climax_ended") == 2);
    }
    // --- pace ---
    CHECK(startSceneWithPeds({P(1), P(2)}, g_graph.findNode("sit"), true));
    frame();
    CHECK(g_thread.speedCount() == 2);
    {
        const int n = count("scene.pace_changed");
        g_thread.setSpeed(g_thread.speedIndex() + 1);
        frame();
        CHECK(count("scene.pace_changed") == n + 1 && (*find("scene.pace_changed"))["faster"].asBool());
        g_thread.setSpeed(0);
        frame();
        CHECK(!(*find("scene.pace_changed"))["faster"].asBool());
    }
    stopActiveScene(true);
    frame();

    // --- started from the menu; aftercare unavailable without Block 5 ---
    CHECK(startSceneWithPeds({P(1), P(2)}, g_graph.findNode("sit"), true));
    frame();
    const std::string s3 = (*find("scene.started"))["sceneId"].asString();
    CHECK((*find("scene.started"))["scene"]["origin"].asString() == "ostimgta_menu" && s3 != s1);
    id = api->StopScene(s3.c_str(), OSTIM_STOP_AFTERCARE);
    frame();
    CHECK(!outcome(id)["ok"].asBool() && code(id) == "aftercare_unavailable" && g_thread.isActive());
    id = api->StopScene(s3.c_str(), OSTIM_STOP_IMMEDIATE);
    frame();
    CHECK(!g_thread.isActive() && !(*find("scene.ended"))["hadAftercare"].asBool());

    // --- replaced in one frame; someone disappears ---
    CHECK(startSceneWithPeds({P(1), P(2)}, g_graph.findNode("sit"), true));
    frame(5);
    const std::string s4 = (*find("scene.started"))["sceneId"].asString();
    CHECK(startSceneWithPeds({P(1), P(4)}, g_graph.findNode("sit"), true));
    frame();
    CHECK((*find("scene.ended"))["sceneId"].asString() == s4 && (*find("scene.ended"))["reason"].asString() == "replaced");
    CHECK((*find("scene.started"))["sceneId"].asString() != s4);
    W[4].exists = false;
    frame();
    CHECK(!g_thread.isActive() && (*find("scene.ended"))["reason"].asString() == "actor_unavailable");
    CHECK((*find("actor.unavailable"))["entity"].asString() == H(4));

    // --- OSTIM_CAP_SCENE_ANCHOR: furniture & positioning anchor overrides ---
    CHECK((api->GetCapabilities() & OSTIM_CAP_SCENE_ANCHOR) != 0);
    CHECK(read(api->GetFrameworkInfo)["plugin"].asString() == kOStimPluginVersion);
    // Validation errors
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":42}") == "bad_anchor");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"x\":1,\"y\":2}}") == "bad_anchor");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"entity\":\"not_hex\"}}") == "bad_anchor");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"entity\":\"" + H(999) + "\"}}") == "furniture_not_found");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"x\":50,\"y\":0,\"z\":0}}") == "anchor_too_far");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"surfaceHeight\":9.5}}") == "bad_anchor");
    CHECK(refused("{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"agreed\":true,\"anchor\":{\"overrideAutoDetect\":\"yes\"}}") == "bad_anchor");

    // Valid couch anchor with headingDeg + surfaceHeight + overrideAutoDetect, persisted across transitions
    W[10] = FakePed{{2.0f, 3.0f, 1.0f}, false, false, true, false, 555, 0, 0, 0.5f};  // fake furniture entity
    {
        const int furnEvBefore = count("environment.furniture_selected");
        const std::string aReq =
            "{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"animation\":\"HugIdle\",\"agreed\":true,\"origin\":\"visf_bridge\","
            "\"anchor\":{\"furniture\":\"couch\",\"x\":2.5,\"y\":3.25,\"z\":1.0,\"headingDeg\":90.0,\"surfaceHeight\":0.45,\"entity\":\"" + H(10) + "\",\"overrideAutoDetect\":true}}";
        id = api->StartScene(aReq.c_str());
        frame();
        CHECK(outcome(id)["ok"].asBool());
        const std::string sa = outcome(id)["sceneId"].asString();
        const JsonValue loc = read(api->GetActiveScenes)[size_t{0}]["location"];
        CHECK(std::fabs(loc["x"].asFloat() - 2.5f) < 0.01f);
        CHECK(std::fabs(loc["y"].asFloat() - 3.25f) < 0.01f);
        CHECK(std::fabs(loc["z"].asFloat() - 1.45f) < 0.01f);
        CHECK(std::fabs(loc["surfaceZ"].asFloat() - 1.45f) < 0.01f);
        CHECK(std::fabs(loc["heading"].asFloat() - 1.5708f) < 0.01f);
        CHECK(loc["furniture"].asString() == "couch");
        CHECK(loc["furnitureEntity"].asString() == H(10));
        CHECK(loc["externalAnchor"].asBool());
        CHECK(loc["overrideAutoDetect"].asBool());
        CHECK(!loc["vehicle"].asBool());
        CHECK(count("environment.furniture_selected") == furnEvBefore + 1);
        CHECK((*find("environment.furniture_selected"))["externalAnchor"].asBool());

        // Transition to Dance and confirm anchor remains locked without drifting
        id = api->TransitionScene(sa.c_str(), "dance");
        frame();
        CHECK(outcome(id)["ok"].asBool());
        const JsonValue locAfter = read(api->GetActiveScenes)[size_t{0}]["location"];
        CHECK(std::fabs(locAfter["x"].asFloat() - 2.5f) < 0.01f);
        CHECK(std::fabs(locAfter["y"].asFloat() - 3.25f) < 0.01f);
        CHECK(std::fabs(locAfter["z"].asFloat() - 1.45f) < 0.01f);
        CHECK(std::fabs(locAfter["heading"].asFloat() - 1.5708f) < 0.01f);
        CHECK(locAfter["furniture"].asString() == "couch");
        CHECK(locAfter["externalAnchor"].asBool());

        id = api->StopScene(sa.c_str(), OSTIM_STOP_IMMEDIATE);
        frame();
        CHECK(outcome(id)["ok"].asBool());
    }

    // Vehicle anchor without entity handle (e.g. car_hood world anchor + explicit surfaceZ)
    {
        const int vehEvBefore = count("environment.vehicle_selected");
        const std::string vReq =
            "{\"participants\":[\"" + H(1) + "\",\"" + H(2) + "\"],\"animation\":\"HugIdle\",\"agreed\":true,\"origin\":\"visf_bridge\","
            "\"anchor\":{\"furniture\":\"car_hood\",\"x\":1.5,\"y\":0.5,\"z\":0.2,\"heading\":0.75,\"surfaceZ\":1.15}}";
        id = api->StartScene(vReq.c_str());
        frame();
        CHECK(outcome(id)["ok"].asBool());
        const std::string sv = outcome(id)["sceneId"].asString();
        const JsonValue vloc = read(api->GetActiveScenes)[size_t{0}]["location"];
        CHECK(vloc["type"].asString() == "vehicle");
        CHECK(vloc["vehicle"].asBool());
        CHECK(vloc["furniture"].asString() == "car_hood");
        CHECK(vloc["externalAnchor"].asBool());
        CHECK(std::fabs(vloc["surfaceZ"].asFloat() - 1.15f) < 0.01f);
        CHECK(std::fabs(vloc["heading"].asFloat() - 0.75f) < 0.01f);
        CHECK(count("environment.vehicle_selected") == vehEvBefore + 1);
        id = api->StopScene(sv.c_str(), OSTIM_STOP_IMMEDIATE);
        frame();
        CHECK(outcome(id)["ok"].asBool());
    }

    // Furniture alias hierarchy checks (couch/sofa -> chair/bench, desk/counter -> table, vehicle -> car_*)
    CHECK(strutil::furnitureMatches("bench", "couch"));
    CHECK(strutil::furnitureMatches("chair", "sofa"));
    CHECK(strutil::furnitureMatches("table", "counter"));
    CHECK(strutil::furnitureMatches("car_hood", "vehicle"));
    CHECK(strutil::furnitureMatches("vehicle", "car_hood"));

    // --- any thread, then unload ---
    std::vector<std::thread> ts;
    for (int i = 0; i < 4; ++i) ts.emplace_back([&] { for (int k = 0; k < 2000; ++k) { char b[256]; api->GetActiveScenes(b, sizeof(b)); api->StopScene("x", 0); } });
    for (int i = 0; i < 200; ++i) frame();
    for (auto& t : ts) t.join();
    extapi::hub().shutdown();
    CHECK(find("framework.shutdown"));
    CHECK(count("framework.shutdown") == 1);
    extapi::hub().shutdown();  // idempotent
    CHECK(count("framework.shutdown") == 1);
    CHECK(api->StartScene(req({1, 2}).c_str()) == 0 && api->GetActiveScenes(nullptr, 0) == OSTIM_ERR_NOT_READY);
    CHECK(api->GetFrameworkInfo(nullptr, 0) == OSTIM_ERR_NOT_READY);
    CHECK(api->GetSceneCatalog(nullptr, 0) == OSTIM_ERR_NOT_READY);
    CHECK(api->GetCapabilities() == 0);
    CHECK(api->SubscribeSceneEvents(onEvent, nullptr) == 0);
    std::filesystem::remove_all(dir);
    std::printf("[PASS] External API: %d checks\n", passed);
    std::fflush(stdout);
    std::_Exit(0);  // the plugin's globals aren't meant to be torn down here
}
