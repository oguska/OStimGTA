#!/usr/bin/env python3
"""
SLAL (SexLab Animation Loader) JSON -> OStimGTA Scene Synthesizer.

Allows standard Skyrim SLAL animation packs (containing `SLAnims/json/*.json`
and `meshes/actors/character/animations/<Pack>/*.hkx`) to be imported directly
into OStimGTA alongside native OStim Standalone packs.

- Reuses `convert_ostim.py`'s native Havok `.hkx` -> `.oanim` v2 pipeline and
  canonical Skyrim bind pose FK retargeting.
- Synthesizes OStim scene JSONs (one scene per stage, chained via navigations)
  and paginated pack hub scenes linked to OStim's root hubs via `origin`.
- Strictly filters out non-human / creature / animal animations silently.
"""

from __future__ import annotations

import json
import os
import re
from typing import Callable, Dict, List, Optional, Set, Tuple


_BLOCKED_CREATURE_TAGS: Set[str] = {
    "creature", "creatures", "bestiality", "beast", "animal", "animals",
    "canine", "dog", "dogs", "wolf", "wolves", "horse", "horses", "equine",
    "bear", "bears", "troll", "trolls", "draugr", "spider", "spiders",
    "chaurus", "falmer", "giant", "giants", "werewolf", "werewolves",
    "dragon", "dragons", "sabrecat", "skeever", "mammoth", "horker",
    "spriggan", "gargoyle", "lurker", "seeker", "atronach", "netch",
    "riekling", "boar", "deer", "elk", "fox", "goat", "cow", "chicken",
    "rabbit", "mudcrab", "slaughterfish", "ashhopper", "bristleback",
    "vampirelord", "dwarven", "centurion", "sphere",
}

_HUMAN_ACTOR_TYPES: Set[str] = {"", "human", "female", "male", "f", "m"}

_ROLE_ROOTS: Dict[str, Tuple[str, str, int]] = {
    "solo_f": ("OStim1PStandingF", "OStim1PStandingF", 1),
    "solo_m": ("OStim1PStandingM", "OStim1PStandingM", 1),
    "mf":     ("OStim2PStandingApartMF", "OStim2PStandingApartMF", 2),
    "ff":     ("OStim2PStandingCloseFF", "OStim2PStandingCloseFF", 2),
    "mm":     ("OStim2PStandingApartMM", "OStim2PStandingApartMM", 2),
    "mff":    ("OStim3PStandingMFF", "OStim3PStandingMFF", 3),
    "mmf":    ("OStim3PStandingMMF", "OStim3PStandingMMF", 3),
    "fff":    ("OStim3PStandingFFF", "OStim3PStandingFFF", 3),
    "mmm":    ("OStim3PStandingMMM", "OStim3PStandingMMM", 3),
    "4p":     ("OStim4PStandingMMMF", "OStim4PStandingMMMF", 4),
}


def _slug(s: str, default: str = "item") -> str:
    out = re.sub(r"[^A-Za-z0-9_]+", "_", str(s or "").strip()).strip("_")
    return out[:64] if out else default


def _parse_tags(raw_tags) -> List[str]:
    if isinstance(raw_tags, list):
        return [str(t).strip().lower() for t in raw_tags if str(t).strip()]
    if isinstance(raw_tags, str):
        return [t.strip().lower() for t in re.split(r"[,;\s]+", raw_tags) if t.strip()]
    return []


def _is_human_animation(anim: Dict) -> bool:
    if anim.get("creature_race") or anim.get("creatures") or anim.get("creature"):
        return False
    tags = _parse_tags(anim.get("tags", ""))
    if any(t in _BLOCKED_CREATURE_TAGS for t in tags):
        return False
    actors = anim.get("actors")
    if not isinstance(actors, list) or not (1 <= len(actors) <= 5):
        return False
    for a in actors:
        if not isinstance(a, dict):
            return False
        atype = str(a.get("type", "")).strip().lower()
        if atype not in _HUMAN_ACTOR_TYPES:
            return False
        if a.get("creature_race") or a.get("race"):
            race = str(a.get("creature_race") or a.get("race") or "").strip().lower()
            if race and race not in ("human", "nord", "imperial", "breton", "redguard", ""):
                return False
    return True


def _infer_furniture(tags: List[str]) -> str:
    tag_set = set(tags)
    if tag_set & {"bed", "doublebed", "bedroll"}:
        return "bed"
    if tag_set & {"chair", "throne", "bench", "stool"}:
        return "chair"
    if tag_set & {"table", "desk", "counter"}:
        return "table"
    if tag_set & {"wall", "standingwall"}:
        return "wall"
    return ""


def _role_bucket(actors: List[Dict]) -> str:
    n_act = len(actors)
    sexes = [str(a.get("intendedSex") or "").lower() for a in actors]
    n_m = sum(1 for s in sexes if s == "male")
    n_f = sum(1 for s in sexes if s == "female")
    if n_act == 1:
        return "solo_m" if n_m == 1 else "solo_f"
    if n_act == 2:
        if n_f == 2:
            return "ff"
        if n_m == 2:
            return "mm"
        return "mf"
    if n_act == 3:
        if n_f == 3:
            return "fff"
        if n_m == 3:
            return "mmm"
        if n_m == 2:
            return "mmf"
        return "mff"
    if n_act == 4:
        return "4p"
    return f"{n_act}p"


def find_slal_jsons(root: str, excl: Optional[Callable[[str], bool]] = None) -> List[str]:
    """Find SLAL animation definition JSONs under `SLAnims/` inside `root`."""
    out: List[str] = []
    if not os.path.isdir(root):
        return out
    for dp, dn, fn in os.walk(root):
        dn[:] = [
            d for d in sorted(dn)
            if d not in ("__MACOSX", ".git") and (excl is None or not excl(os.path.join(dp, d)))
        ]
        parts_low = [p.lower() for p in re.split(r"[\\/]+", os.path.relpath(dp, root)) if p and p != "."]
        if "slanims" not in parts_low:
            continue
        for f in sorted(fn):
            if f.lower().endswith(".json") and not f.startswith("._"):
                out.append(os.path.join(dp, f))
    return out


def count_slal_pack(root: str, excl: Optional[Callable[[str], bool]] = None) -> int:
    """Count total human SLAL animation stages in `root`."""
    total = 0
    for jf in find_slal_jsons(root, excl=excl):
        try:
            with open(jf, "r", encoding="utf-8-sig", errors="replace") as fh:
                doc = json.load(fh)
        except Exception:
            continue
        if not isinstance(doc, dict):
            continue
        anims = doc.get("animations")
        if not isinstance(anims, list):
            continue
        for anim in anims:
            if not isinstance(anim, dict) or not _is_human_animation(anim):
                continue
            actors = anim.get("actors", [])
            n_stages = min((len(a.get("stages") or []) for a in actors), default=0)
            total += n_stages
    return total


def _resolve_slal_clip(
    stage_id: str,
    anim_id: str,
    actor_1based: int,
    stage_1based: int,
    available_stems: Set[str],
    by_suffix: Dict[str, str],
    alias_map: Optional[Dict[str, str]] = None,
) -> Optional[str]:
    candidates: List[str] = []
    if stage_id:
        candidates.append(stage_id.lower())
    if anim_id:
        candidates.extend([
            f"{anim_id}_a{actor_1based}_s{stage_1based}".lower(),
            f"{anim_id}_s{stage_1based}_a{actor_1based}".lower(),
        ])
    for c in candidates:
        if c in available_stems:
            return c
        if alias_map:
            mapped = alias_map.get(c)
            if mapped and mapped in available_stems:
                return mapped
        if c in by_suffix:
            return by_suffix[c]
    return None


def build_slal_scenes(
    pack_label: str,
    pack_root: str,
    available_stems: Set[str],
    *,
    alias_map: Optional[Dict[str, str]] = None,
    excl: Optional[Callable[[str], bool]] = None,
) -> Tuple[List[Tuple[str, str, str, Dict]], List[Tuple[str, str, str, bool]]]:
    """Synthesize OStim scene payloads and clip aliases from SLAL JSONs.

    Returns:
        (scenes, aliases)
        - scenes: list of (scene_id_lower, src_json_path, rel_subpath, scene_dict)
        - aliases: list of (alias_stem, target_hkx_stem, pack_label, is_looping)
    """
    slal_jsons = find_slal_jsons(pack_root, excl=excl)
    if not slal_jsons:
        return [], []

    # Build a suffix index for HKX stems that carry a pack prefix (e.g. "pack-anim_a1_s1")
    by_suffix: Dict[str, str] = {}
    for st in sorted(available_stems):
        if "-" in st:
            by_suffix.setdefault(st.split("-", 1)[1], st)

    pack_slug = _slug(pack_label, "slal").lower()
    scenes_out: List[Tuple[str, str, str, Dict]] = []
    aliases_out: List[Tuple[str, str, str, bool]] = []
    seen_sids: Set[str] = set()
    by_cast_furn_role: Dict[Tuple[int, str, str], List[Tuple[str, str]]] = {}

    for jf in slal_jsons:
        try:
            with open(jf, "r", encoding="utf-8-sig", errors="replace") as fh:
                doc = json.load(fh)
        except Exception:
            continue
        if not isinstance(doc, dict):
            continue
        anims = doc.get("animations")
        if not isinstance(anims, list):
            continue

        for anim in anims:
            if not isinstance(anim, dict) or not _is_human_animation(anim):
                continue
            anim_id = str(anim.get("id") or anim.get("name") or "").strip()
            if not anim_id:
                continue
            anim_name = str(anim.get("name") or anim_id).strip()
            tags = _parse_tags(anim.get("tags", ""))
            furn = _infer_furniture(tags)
            actors_raw = anim["actors"]
            n_stages = min((len(a.get("stages") or []) for a in actors_raw), default=0)
            if n_stages <= 0:
                continue

            # Resolve all stages that have complete actor HKX coverage
            valid_stages: List[Tuple[int, List[str]]] = []
            for s_idx in range(n_stages):
                resolved_clips: List[str] = []
                ok = True
                for a_idx, a_obj in enumerate(actors_raw):
                    st_list = a_obj.get("stages") or []
                    st_obj = st_list[s_idx] if s_idx < len(st_list) and isinstance(st_list[s_idx], dict) else {}
                    stage_id = str(st_obj.get("id") or "").strip()
                    clip = _resolve_slal_clip(
                        stage_id, anim_id, a_idx + 1, s_idx + 1, available_stems, by_suffix, alias_map=alias_map
                    )
                    if clip is None:
                        ok = False
                        break
                    resolved_clips.append(clip)
                if ok:
                    valid_stages.append((s_idx + 1, resolved_clips))

            if not valid_stages:
                continue

            actors_ostim: List[Dict] = []
            for a_idx, a_obj in enumerate(actors_raw):
                atype = str(a_obj.get("type", "")).strip().lower()
                sex = "female" if atype in ("female", "f") else "male"
                actors_ostim.append({
                    "type": "human",
                    "intendedSex": sex,
                    "animationIndex": a_idx,
                })

            anim_slug = _slug(anim_id, "anim").lower()
            stage_sids: List[str] = []
            for stage_num, _clips in valid_stages:
                base_sid = f"slal_{pack_slug}_{anim_slug}_s{stage_num}"
                sid = base_sid
                dup_i = 2
                while sid in seen_sids:
                    sid = f"{base_sid}_{dup_i}"
                    dup_i += 1
                seen_sids.add(sid)
                stage_sids.append(sid)

            role = _role_bucket(actors_ostim)
            for idx, (stage_num, resolved_clips) in enumerate(valid_stages):
                sid = stage_sids[idx]
                for a_idx, target_stem in enumerate(resolved_clips):
                    aliases_out.append((f"{sid}_{a_idx}", target_stem, pack_label, True))

                navs: List[Dict] = []
                if idx + 1 < len(stage_sids):
                    navs.append({
                        "destination": stage_sids[idx + 1],
                        "description": f"{anim_name} (Stage {valid_stages[idx + 1][0]})",
                        "priority": 20,
                    })
                if idx > 0:
                    navs.append({
                        "destination": stage_sids[idx - 1],
                        "description": f"Back (Stage {valid_stages[idx - 1][0]})",
                        "priority": 10,
                    })

                scene_dict: Dict = {
                    "name": f"{anim_name} (S{stage_num})" if len(valid_stages) > 1 else anim_name,
                    "modpack": pack_label,
                    "length": 2.0,
                    "speeds": [{"animation": sid, "displaySpeed": 1.0}],
                    "actors": actors_ostim,
                    "navigations": navs,
                    "tags": [t for t in tags if t],
                }
                if furn:
                    scene_dict["furniture"] = furn

                rel_sub = f"SLAL/{sid}.json"
                scenes_out.append((sid, jf, rel_sub, scene_dict))

            # Register stage 1 under the pack's hub bucket
            by_cast_furn_role.setdefault((len(actors_ostim), furn, role), []).append(
                (stage_sids[0], anim_name)
            )

    # Synthesize paginated hub scenes linked to OStim root hubs via `origin`
    for (n_act, furn, role), group in sorted(by_cast_furn_role.items()):
        root_spec = _ROLE_ROOTS.get(role)
        if not root_spec or not group:
            continue
        parent_scene_id, idle_anim, need_actors = root_spec
        furn_suffix = f"_{_slug(furn, 'furn').lower()}" if furn else ""
        role_tag = "fm" if role == "mf" else role
        hub_base = f"tt_{role_tag}_{pack_slug}{furn_suffix}"
        role_label = "" if role in ("mf", "solo_f") else f" {role.upper()}"
        hub_title = f"{pack_label}{role_label} ({furn})" if furn else f"{pack_label}{role_label}"

        hub_actors = [
            {
                "type": "human",
                "intendedSex": "female" if (role in ("solo_f", "ff", "fff") or (role == "mf" and i == 1)) else "male",
                "animationIndex": i,
            }
            for i in range(need_actors)
        ]

        page_size = 24
        pages = [group[i : i + page_size] for i in range(0, len(group), page_size)]
        for page_idx, page_items in enumerate(pages):
            this_hub = hub_base if page_idx == 0 else f"{hub_base}_p{page_idx + 1}"
            prev_hub = parent_scene_id if page_idx == 0 else (hub_base if page_idx == 1 else f"{hub_base}_p{page_idx}")
            navs: List[Dict] = [
                {
                    "destination": prev_hub,
                    "description": "Return",
                    "icon": "OStim/symbols/return",
                    "priority": -1000,
                }
            ]
            if page_idx == 0 and not furn:
                navs.append({
                    "origin": parent_scene_id,
                    "description": hub_title,
                    "priority": -500,
                })
            if page_idx + 1 < len(pages):
                navs.append({
                    "destination": f"{hub_base}_p{page_idx + 2}",
                    "description": f"Next Page ({page_idx + 2}/{len(pages)})",
                    "priority": -900,
                })
            for item_sid, item_name in page_items:
                navs.append({
                    "destination": item_sid,
                    "description": item_name,
                    "priority": 0,
                })
            hub_dict: Dict = {
                "name": hub_title if page_idx == 0 else f"{hub_title} ({page_idx + 1}/{len(pages)})",
                "modpack": pack_label,
                "length": 2.0,
                "noRandomSelection": True,
                "speeds": [{"animation": idle_anim, "displaySpeed": 1.0}],
                "actors": hub_actors,
                "navigations": navs,
            }
            if furn:
                hub_dict["furniture"] = furn
            scenes_out.append((this_hub.lower(), pack_root, f"SLAL/{this_hub}.json", hub_dict))

    return scenes_out, aliases_out
