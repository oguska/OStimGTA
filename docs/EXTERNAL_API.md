# OStimGTA External Integration API — Standard Specification (C ABI v1)

`OStimGTA` exports a stable, versioned, header-only **C ABI** (`sdk/ostim_external_api.h`) so any third-party GTA VI plugin — gameplay frameworks, furniture/interaction systems (**VISF**, **Intimacy**, **Adult Enterprise**), romance/economy/crime mods, or telemetry bridges — can discover, drive, and observe OStimGTA scenes **without key simulation, log parsing, memory offsets, or linking against `OStimGTA.asi`**.

---

## 1. Discovery & Lifecycle

Copy [`sdk/ostim_external_api.h`](../sdk/ostim_external_api.h) into your plugin (zero external dependencies). Resolve the function table dynamically at runtime so your mod still loads cleanly when OStimGTA is not installed:

```cpp
#include "ostim_external_api.h"

// Windows (ViceHook / VISE):
HMODULE mod = GetModuleHandleW(L"OStimGTA.asi");
auto getApi = mod ? reinterpret_cast<OStimGetExternalApiFn>(
                        GetProcAddress(mod, OSTIM_EXTERNAL_API_EXPORT))
                  : nullptr;
const OStimExternalApi* api = getApi ? getApi(OSTIM_EXTERNAL_API_VERSION) : nullptr;
```

- **Linux (PengVIn):** resolve `OSTIM_EXTERNAL_API_EXPORT` (`"OStimGTA_GetExternalApi"`) via `dlsym` on `libostimgta.so`.
- **Thread safety:** Every function in `OStimExternalApi` may be called from **any thread** and never blocks on the game thread.
  - Read functions (`GetFrameworkInfo`, `GetSceneCatalog`, `GetActiveScenes`, `GetSceneState`, `GetSceneParticipants`, `GetAvailableTransitions`, `GetSceneObservers`) copy UTF-8 JSON into `buf` (NUL-terminated) and return the required length (excluding NUL). Pass `(nullptr, 0)` first to query required buffer size.
  - Mutations (`ValidateSceneRequest`, `StartScene`, `StopScene`, `TransitionScene`, `PauseScene`, `ResumeScene`) return a non-zero `commandId` (or `0` if not ready / queue full). The actual result arrives asynchronously via the `"command.completed"` event with the same `commandId`.
- **Unload safety:** Subscribe via `SubscribeSceneEvents` and drop your `api` pointer immediately inside `"framework.shutdown"`. Never subscribe/unsubscribe from inside the event callback itself.

---

## 2. Capability Negotiation (`GetCapabilities()`)

Always feature-detect capabilities via `api->GetCapabilities()` rather than parsing version strings:

| Bit | Constant | Meaning |
|---:|---|---|
| `0` | `OSTIM_CAP_READ_SCENES` | `GetActiveScenes`, `GetSceneState`, `GetSceneParticipants`, `GetAvailableTransitions` |
| `1` | `OSTIM_CAP_CATALOG` | `GetSceneCatalog` |
| `2` | `OSTIM_CAP_EVENTS` | `SubscribeSceneEvents` / `UnsubscribeSceneEvents` |
| `3` | `OSTIM_CAP_START` | `ValidateSceneRequest` / `StartScene` |
| `4` | `OSTIM_CAP_STOP` | `StopScene` |
| `5` | `OSTIM_CAP_TRANSITION` | `TransitionScene` |
| `6` | `OSTIM_CAP_PAUSE` | `PauseScene` / `ResumeScene` |
| `7` | `OSTIM_CAP_START_BACKGROUND` | NPC-only scenes without the player |
| `8` | `OSTIM_CAP_OBSERVERS` | `GetSceneObservers` with line-of-sight |
| `9` | `OSTIM_CAP_ROOMS` | `sameRoom` interior/room-key checks on observers |
| `10` | `OSTIM_CAP_AFTERCARE` | `OSTIM_STOP_AFTERCARE` flag on `StopScene` |
| `11` | `OSTIM_CAP_ACTOR_STATES` | Excitement stages, climax, afterglow, stamina & pace events |
| `12` | `OSTIM_CAP_SCENE_ANCHOR` | Optional `"anchor"` furniture/position override in `StartScene` & `ValidateSceneRequest` |

---

## 3. Starting Scenes & External Furniture / Positioning Anchors (`OSTIM_CAP_SCENE_ANCHOR`)

### Request JSON (`StartScene` / `ValidateSceneRequest`)

```json
{
  "participants": ["player", "00000000000000020000000000001002"],
  "animation": "",
  "agreed": true,
  "origin": "visf_bridge",
  "anchor": {
    "furniture": "couch",
    "x": 124.50,
    "y": -310.25,
    "z": 21.10,
    "heading": 1.5708,
    "surfaceHeight": 0.45,
    "entity": "000000000000000a000000000000100a",
    "overrideAutoDetect": true
  }
}
```

#### Top-level fields
- `participants` *(required, 2–8 items)*: `"player"` or 32-char lowercase hex script entity handle (`cell0` + `cell1`). All participants must be living adult humans (OStimGTA's safety rules are always enforced) and within `GetFrameworkInfo().maxStartDistance` (`15.0 m`).
- `animation` *(optional string)*: explicit scene ID from `GetSceneCatalog()`, or `""` to let OStimGTA pick the best matching start scene for the participant count, sexes, and `anchor.furniture`.
- `agreed` *(required `true`)*: caller's assertion that all participants consented.
- `origin` *(optional string, ≤48 chars)*: identifier for your mod (echoed in `scene.started`, `scene.ended`, and `GetSceneState`).

#### Optional `anchor` object (`OSTIM_CAP_SCENE_ANCHOR`)
Every field inside `"anchor"` is optional; omitting `"anchor"` completely preserves legacy auto-detection behavior.

| Field | Type | Default | Description |
|---|---|---|---|
| `furniture` | string | `""` (`"none"`) | Canonical furniture/vehicle type (see §4). Used for start-scene matching (when `animation` is empty), hair/floor calibration, transition filtering, and `location.furniture`. |
| `x`, `y`, `z` | float | entity coords or lead ground | World anchor position in meters. If any of `x`/`y`/`z` is provided, all three must be finite numbers within `maxStartDistance` (`15.0 m`) of `participants[0]`. |
| `heading` | float | entity or lead heading | Anchor heading in **radians** (`0 = +Y`, counter-clockwise — matches GTA VI `GET_ENTITY_HEADING` and `location.heading`). |
| `headingDeg` | float | *(unused if `heading` set)* | Convenience heading in **degrees** (`heading = headingDeg * pi / 180`). Ignored if `heading` is provided. |
| `surfaceHeight` | float | `0.0` | Vertical contact-surface offset in meters added to `z` (`[-5.0, +5.0]`, e.g. `0.45` for a chair/couch seat or `0.85` for a car hood). Disables OStim's auto-floor-lift so the exact surface height is preserved. |
| `surfaceZ` | float | `z + surfaceHeight` | Explicit absolute world contact-surface Z in meters (takes precedence over `z + surfaceHeight`). Disables auto-floor-lift. |
| `entity` | 32-hex string | `""` | Optional furniture/vehicle entity handle. If non-empty, must exist (`DOES_ENTITY_EXIST`), otherwise fails with `furniture_not_found`. Omit for world geometry such as walls. |
| `overrideAutoDetect` | bool | `true` *(when `anchor` present)* | When `true`, bypasses OStimGTA's automatic `FurnitureScanner` and any manually pre-selected furniture spot. Passing `{"overrideAutoDetect": true}` alone cleanly disables auto-furniture detection while starting at the participants' ground coordinates. |

**Persistence across transitions:** An external anchor stays locked (`anchorPos`, `anchorHeading`, `surfaceZ`, `furniture`, `entity`) across all `TransitionScene()` calls and in-menu transitions for the lifetime of the scene.

---

## 4. Canonical Furniture & Vehicle Type Registry

External bridges should use these canonical lowercase names (OStimGTA automatically maps aliases to matching OStim/Sims4/SLAL animation furniture tags):

- **Ground:** `""` / `"none"` / `"ground"` / `"floor"`
- **Walls:** `"wall"`
- **Beds:** `"bed"`, `"doublebed"`, `"singlebed"`, `"bedroll"`
- **Seating:** `"chair"`, `"bench"`, `"couch"`, `"sofa"` *(all four cross-match cleanly)*
- **Tables / Surfaces:** `"table"`, `"desk"`, `"counter"`, `"bar"` *(all cross-match cleanly)*
- **Vehicles:** `"vehicle"`, `"car"`, `"car_front"`, `"car_back"`, `"car_hood"` *(sets `location.vehicle = true` and emits `environment.vehicle_selected`)*

---

## 5. Scene Location JSON & Events

### `location` object (in `GetSceneState`, `GetActiveScenes`, `scene.started`)
```json
{
  "type": "exterior",
  "interior": 0,
  "room": 0,
  "x": 124.500,
  "y": -310.250,
  "z": 21.550,
  "heading": 1.571,
  "surfaceZ": 21.550,
  "furniture": "couch",
  "vehicle": false,
  "furnitureEntity": "000000000000000a000000000000100a",
  "externalAnchor": true,
  "overrideAutoDetect": true
}
```

### Event Reference (`SubscribeSceneEvents`)
- **Framework:** `framework.ready`, `framework.capabilities_changed`, `framework.shutdown`
- **Commands:** `command.completed` `{commandId, op, ok, sceneId, error:{code, message}}`
- **Scene lifecycle:** `scene.started`, `scene.ended`, `scene.animation_changed`, `scene.transition_started`, `scene.transition_completed`, `scene.sequence_completed`, `scene.pace_changed`, `scene.paused`, `scene.resumed`, `scene.automatic_mode_changed`, `scene.observers`
- **Actors & appearance:** `actor.joined`, `actor.left`, `actor.unavailable`, `actor.excitement_changed`, `actor.climax_started`, `actor.climax_ended`, `actor.afterglow_started`, `actor.afterglow_ended`, `actor.tired`, `actor.recovered`, `appearance.changed`, `outfit.restore_started`
- **Environment:** `environment.furniture_selected`, `environment.vehicle_selected` (both include `sceneId`, `furniture`, `entity`, `externalAnchor`, `x`, `y`, `z`, `heading`, `surfaceZ`), `environment.furniture_unavailable`, `environment.vehicle_moved`

### Error Codes (`command.completed.error.code`)
`bad_request`, `agreement_required`, `engine_unavailable`, `no_scenes`, `bad_participants`, `actor_not_found`, `actor_not_eligible`, `actor_in_scene`, `too_far_apart`, `unsupported`, `scene_active`, `scene_limit`, `animation_not_found`, `incompatible_animation`, `bad_anchor`, `anchor_too_far`, `furniture_not_found`, `start_failed`, `scene_not_found`, `scene_paused`, `incompatible_transition`, `photomode_active`, `aftercare_unavailable`, `superseded`.

---

## 6. Minimal C++ Bridge Example (VISF / Intimacy / Adult Enterprise)

```cpp
if (api && (api->GetCapabilities() & OSTIM_CAP_SCENE_ANCHOR)) {
    char req[512];
    std::snprintf(req, sizeof(req),
        R"({"participants":["player","%016llx%016llx"],"agreed":true,"origin":"visf_bridge",)"
        R"("anchor":{"furniture":"wall","x":%.3f,"y":%.3f,"z":%.3f,"heading":%.4f,"overrideAutoDetect":true}})",
        (unsigned long long)partner.a, (unsigned long long)partner.b,
        wallPos.x, wallPos.y, wallPos.z, wallHeadingRad);
    uint64_t cmdId = api->StartScene(req);
    // Watch for {"event":"command.completed","commandId":cmdId,"ok":true,"sceneId":"..."}
}
```
