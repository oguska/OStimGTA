#!/usr/bin/env python3
"""Sims 4 WickedWhims (.package) -> OStimGTA (.oanim v2 + OStim JSON) Converter.

Clean-room Python converter reading standard Sims 4 DBPF 2.0/2.1 packages:
  - Parses DBPF index tables (Uncompressed, ZLIB 0x5A42, RefPack 0xFFFF).
  - Decodes `ClipResource` (0x6B20C4F3) + `S3CLIP` (`_pilC3S_`) binary animation tracks
    across all S3CLIP channel formats (palette-indexed F1..F4, 8-bit normalized,
    10-bit HighPrecisionNormalized pos/quat, 12-bit SuperHighPrecision_Quaternion,
    and constant Zero/One/Identity channels).
  - Resolves all 56 canonical OStimGTA humanoid slots (body, fingers, breasts, butt)
    via FNV-1 32-bit bone hashes, evaluates full FK in Sims 4 space, transforms via
    pure SO(3) `C_s4_to_ostim`, and retargets directly onto OStimGTA's canonical
    Skyrim standing anatomical bind pose (`M_SKY_BIND`).
  - Uses the exact anatomical hip-joint midpoint `0.5 * (L_Thigh + R_Thigh)` as
    pelvis root position so feet align cleanly on Z = 0 with zero floating.
  - Parses WickedWhims XML tuning (`0x7DF2169C`) & STBL (`0x220557DA`) to generate
    full OStimGTA scene JSONs (multi-actor roles, actions, furniture mapping,
    playback speed variants, tags, and pack hub links).

Usage:
    python tools/convert_sims4_ww.py path/to/Pack.package --out-dir dist/OStimGTA
    python tools/convert_sims4_ww.py path/to/folder_of_packages --out-dir dist/OStimGTA --pack-name MyWWPack --bake-contacts
"""

from __future__ import annotations

import argparse
from bisect import bisect_right
from concurrent.futures import ProcessPoolExecutor, as_completed
import glob
import json
import math
import os
import re
import struct
import sys
import time as _time
import xml.etree.ElementTree as ET
import zlib
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple

import numpy as np

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import oanim_writer as ow  # noqa: E402
import ostim_retarget as rt  # noqa: E402

# ---------------------------------------------------------------------------
# Sims 4 Resource Type Constants & Coordinate Basis
# ---------------------------------------------------------------------------

TYPE_CLIP = 0x6B20C4F3
TYPE_CLIP_HEADER = 0xBC4A5044
TYPE_SNIPPET_XML = 0x7DF2169C
TYPE_STBL = 0x220557DA

# Pure SO(3) basis change: Sims 4 (+X Left, +Y Up, +Z Forward) -> OStimGTA (+X Right, +Y Forward, +Z Up)
C_S4_TO_OSTIM = np.array(
    [
        [-1.0, 0.0, 0.0],
        [ 0.0, 0.0, 1.0],
        [ 0.0, 1.0, 0.0],
    ],
    dtype=np.float64,
)
Q_S4_TO_OSTIM = rt.rotmats_to_quats(C_S4_TO_OSTIM)

# Sims 4 neutral standing rest orientations for torso/neck/clavicle differ significantly from
# Skyrim's OStim1PStandingM_0.hkx (`M_SKY_BIND`):
#   - Spine0/Spine1/Spine2: Sims 4 rest spine curves +18.4° / +16.8° / -6.6° vs Skyrim
#   - Neck:                 Sims 4 rest b__Neck__ pitches +35.6° forward vs Skyrim +14.6° (+21.0° diff)
#   - L/R Clavicle:         Sims 4 rest clavicles are horizontal (±1,0,0) vs Skyrim (-0.803,-0.540,-0.252) (36.6° diff)
# Using M_S4_REST_OVERRIDES for these 6 posture slots ensures neutral standing maps to qDelta=identity
# in GTA VI (no permanently hunched shoulders or +21° forward-collapsed neck), while limbs keep
# M_SKY_BIND so world-space limb directions and hand/foot contacts remain exact.
_FWD_O = np.array([0.0, 1.0, 0.0], dtype=np.float64)
_S4_BIND_OVERRIDES: Dict[int, np.ndarray] = {
    rt.SLOT_SPINE0:     rt.two_vec_frame(np.array([0.0, +0.105, +0.994]), _FWD_O).T,
    rt.SLOT_SPINE1:     rt.two_vec_frame(np.array([0.0, +0.206, +0.979]), _FWD_O).T,
    rt.SLOT_SPINE2:     rt.two_vec_frame(np.array([0.0, -0.018, +1.000]), _FWD_O).T,
    rt.SLOT_NECK:       rt.two_vec_frame(np.array([0.0, +0.582, +0.813]), _FWD_O).T,
    rt.SLOT_L_CLAVICLE: rt.two_vec_frame(np.array([-1.0, 0.0, 0.0]), _FWD_O).T,
    rt.SLOT_R_CLAVICLE: rt.two_vec_frame(np.array([+1.0, 0.0, 0.0]), _FWD_O).T,
}
Q_SKY_BIND_INV: Dict[int, np.ndarray] = {
    sid: rt.rotmats_to_quats(_S4_BIND_OVERRIDES.get(sid, mat_t))
    for sid, mat_t in rt.M_SKY_BIND_T.items()
}

# Sims 4 canonical standing hip-joint midpoint height (meters; matches Skyrim 0.982m closely)
SIMS4_STANDING_HIP_HEIGHT_M = 0.992


def fnv32(name: str) -> int:
    """Sims 4 FNV-1 32-bit hash (lowercase ASCII, multiply then XOR)."""
    h = 0x811C9DC5
    for b in name.lower().encode("ascii"):
        h = ((h * 0x01000193) ^ b) & 0xFFFFFFFF
    return h


# ---------------------------------------------------------------------------
# Sims 4 Adult Humanoid Skeleton Tree & Canonical 56-Slot Mapping
# ---------------------------------------------------------------------------

S4_BONE_PARENTS: Dict[str, Optional[str]] = {
    "b__ROOT__": None,
    "b__ROOT_bind__": "b__ROOT__",
    "b__Pelvis__": "b__ROOT_bind__",
    "b__Spine0__": "b__ROOT_bind__",
    "b__Spine1__": "b__Spine0__",
    "b__Spine2__": "b__Spine1__",
    "b__Neck__": "b__Spine2__",
    "b__Head__": "b__Neck__",
    "b__L_Clavicle__": "b__Spine2__",
    "b__L_UpperArm__": "b__L_Clavicle__",
    "b__L_Forearm__": "b__L_UpperArm__",
    "b__L_Hand__": "b__L_Forearm__",
    "b__R_Clavicle__": "b__Spine2__",
    "b__R_UpperArm__": "b__R_Clavicle__",
    "b__R_Forearm__": "b__R_UpperArm__",
    "b__R_Hand__": "b__R_Forearm__",
    "b__L_Thigh__": "b__Pelvis__",
    "b__L_Calf__": "b__L_Thigh__",
    "b__L_Foot__": "b__L_Calf__",
    "b__L_Toe__": "b__L_Foot__",
    "b__R_Thigh__": "b__Pelvis__",
    "b__R_Calf__": "b__R_Thigh__",
    "b__R_Foot__": "b__R_Calf__",
    "b__R_Toe__": "b__R_Foot__",
    # Breasts & Butt (slots 52..55)
    "b__CAS_L_Breast__": "b__Spine2__",
    "b__CAS_R_Breast__": "b__Spine2__",
    "b__L_Butt__": "b__Pelvis__",
    "b__R_Butt__": "b__Pelvis__",
}

for _side in ("L", "R"):
    for _fg in ("Thumb", "Index", "Mid", "Ring", "Pinky"):
        S4_BONE_PARENTS[f"b__{_side}_{_fg}0__"] = f"b__{_side}_Hand__"
        S4_BONE_PARENTS[f"b__{_side}_{_fg}1__"] = f"b__{_side}_{_fg}0__"
        S4_BONE_PARENTS[f"b__{_side}_{_fg}2__"] = f"b__{_side}_{_fg}1__"

# Canonical 56-slot mapping: (slot_id, s4_bone_name)
S4_SLOT_BONES: List[Tuple[int, str]] = [
    (0, "b__Pelvis__"),
    (1, "b__Spine0__"),
    (2, "b__Spine1__"),
    (3, "b__Spine2__"),
    (4, "b__Neck__"),
    (5, "b__Head__"),
    (6, "b__L_Clavicle__"),
    (7, "b__L_UpperArm__"),
    (8, "b__L_Forearm__"),
    (9, "b__L_Hand__"),
    (10, "b__R_Clavicle__"),
    (11, "b__R_UpperArm__"),
    (12, "b__R_Forearm__"),
    (13, "b__R_Hand__"),
    (14, "b__L_Thigh__"),
    (15, "b__L_Calf__"),
    (16, "b__L_Foot__"),
    (17, "b__L_Toe__"),
    (18, "b__R_Thigh__"),
    (19, "b__R_Calf__"),
    (20, "b__R_Foot__"),
    (21, "b__R_Toe__"),
]
# 22..36 Left fingers, 37..51 Right fingers
_slot_cursor = 22
for _side in ("L", "R"):
    for _fg in ("Thumb", "Index", "Mid", "Ring", "Pinky"):
        for _ji in range(3):
            S4_SLOT_BONES.append((_slot_cursor, f"b__{_side}_{_fg}{_ji}__"))
            _slot_cursor += 1
# 52..55 XPMSSE extras
S4_SLOT_BONES.extend([
    (52, "b__CAS_L_Breast__"),
    (53, "b__CAS_R_Breast__"),
    (54, "b__L_Butt__"),
    (55, "b__R_Butt__"),
])

S4_HASH_TO_BONE: Dict[int, str] = {fnv32(b): b for b in S4_BONE_PARENTS}


def _build_s4_topo_order() -> List[str]:
    order: List[str] = []
    visited: set[str] = set()

    def visit(b: str) -> None:
        if b in visited:
            return
        par = S4_BONE_PARENTS[b]
        if par is not None:
            visit(par)
        visited.add(b)
        order.append(b)

    for b in S4_BONE_PARENTS:
        visit(b)
    return order


S4_TOPO_ORDER: List[str] = _build_s4_topo_order()


def _unit_q(x: float, y: float, z: float, w: float) -> np.ndarray:
    q = np.array([x, y, z, w], dtype=np.float64)
    n = float(np.linalg.norm(q))
    return q / n if n > 1e-12 else np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)


_SQRT_HALF = math.sqrt(0.5)

# Canonical Sims 4 adult humanoid rig rest-pose local positions (meters, parent bone space)
# verified against real Sims 4 adult CLIPs across all 57 bones in S4_TOPO_ORDER.
S4_REST_LOCAL_POS: Dict[str, np.ndarray] = {
    "b__ROOT__":         np.array([0.0, 0.0, 0.0], dtype=np.float64),
    "b__ROOT_bind__":    np.array([0.0, 1.01220, 0.0], dtype=np.float64),
    "b__Pelvis__":       np.array([0.11118, 0.0, 0.0], dtype=np.float64),
    "b__Spine0__":       np.array([0.11720, 0.0, 0.0], dtype=np.float64),
    "b__Spine1__":       np.array([0.17925, 0.0, 0.0], dtype=np.float64),
    "b__Spine2__":       np.array([0.14032, 0.0, 0.0], dtype=np.float64),
    "b__Neck__":         np.array([0.16005, 0.0, 0.0], dtype=np.float64),
    "b__Head__":         np.array([0.07500, 0.0, 0.0], dtype=np.float64),
    "b__L_Clavicle__":   np.array([0.07502, -0.00371, +0.02003], dtype=np.float64),
    "b__L_UpperArm__":   np.array([0.14000, 0.0, 0.0], dtype=np.float64),
    "b__L_Forearm__":    np.array([0.32100, 0.0, 0.0], dtype=np.float64),
    "b__L_Hand__":       np.array([0.28715, 0.0, 0.0], dtype=np.float64),
    "b__R_Clavicle__":   np.array([0.07502, -0.00371, -0.02003], dtype=np.float64),
    "b__R_UpperArm__":   np.array([0.14000, 0.0, 0.0], dtype=np.float64),
    "b__R_Forearm__":    np.array([0.32100, 0.0, 0.0], dtype=np.float64),
    "b__R_Hand__":       np.array([0.28715, 0.0, 0.0], dtype=np.float64),
    "b__L_Thigh__":      np.array([0.11100, 0.0, -0.06600], dtype=np.float64),
    "b__L_Calf__":       np.array([0.48400, 0.0, 0.0], dtype=np.float64),
    "b__L_Foot__":       np.array([0.41900, 0.0, 0.0], dtype=np.float64),
    "b__L_Toe__":        np.array([0.15957, 0.0, 0.0], dtype=np.float64),
    "b__R_Thigh__":      np.array([0.11100, 0.0, +0.06600], dtype=np.float64),
    "b__R_Calf__":       np.array([0.48400, 0.0, 0.0], dtype=np.float64),
    "b__R_Foot__":       np.array([0.41900, 0.0, 0.0], dtype=np.float64),
    "b__R_Toe__":        np.array([0.15957, 0.0, 0.0], dtype=np.float64),
    "b__CAS_L_Breast__": np.array([0.12782, 0.09190, +0.07400], dtype=np.float64),
    "b__CAS_R_Breast__": np.array([0.12782, 0.09190, -0.07400], dtype=np.float64),
    "b__L_Butt__":       np.array([0.11100, -0.10000, -0.06600], dtype=np.float64),
    "b__R_Butt__":       np.array([0.11100, -0.10000, +0.06600], dtype=np.float64),
    # Left fingers
    "b__L_Thumb0__":     np.array([0.01938, +0.00594, -0.02837], dtype=np.float64),
    "b__L_Thumb1__":     np.array([0.03100, 0.0, 0.0], dtype=np.float64),
    "b__L_Thumb2__":     np.array([0.03900, 0.0, 0.0], dtype=np.float64),
    "b__L_Index0__":     np.array([0.07271, +0.00134, -0.03557], dtype=np.float64),
    "b__L_Index1__":     np.array([0.04400, 0.0, 0.0], dtype=np.float64),
    "b__L_Index2__":     np.array([0.02500, 0.0, 0.0], dtype=np.float64),
    "b__L_Mid0__":       np.array([0.07585, -0.00139, -0.01324], dtype=np.float64),
    "b__L_Mid1__":       np.array([0.04600, 0.0, 0.0], dtype=np.float64),
    "b__L_Mid2__":       np.array([0.02900, 0.0, 0.0], dtype=np.float64),
    "b__L_Ring0__":      np.array([0.07536, -0.00140, +0.00882], dtype=np.float64),
    "b__L_Ring1__":      np.array([0.04400, 0.0, 0.0], dtype=np.float64),
    "b__L_Ring2__":      np.array([0.02700, 0.0, 0.0], dtype=np.float64),
    "b__L_Pinky0__":     np.array([0.07040, +0.00048, +0.02765], dtype=np.float64),
    "b__L_Pinky1__":     np.array([0.04000, 0.0, 0.0], dtype=np.float64),
    "b__L_Pinky2__":     np.array([0.02200, 0.0, 0.0], dtype=np.float64),
    # Right fingers (mirrored Z)
    "b__R_Thumb0__":     np.array([0.01938, +0.00594, +0.02837], dtype=np.float64),
    "b__R_Thumb1__":     np.array([0.03100, 0.0, 0.0], dtype=np.float64),
    "b__R_Thumb2__":     np.array([0.03900, 0.0, 0.0], dtype=np.float64),
    "b__R_Index0__":     np.array([0.07271, +0.00134, +0.03557], dtype=np.float64),
    "b__R_Index1__":     np.array([0.04400, 0.0, 0.0], dtype=np.float64),
    "b__R_Index2__":     np.array([0.02500, 0.0, 0.0], dtype=np.float64),
    "b__R_Mid0__":       np.array([0.07585, -0.00139, +0.01324], dtype=np.float64),
    "b__R_Mid1__":       np.array([0.04600, 0.0, 0.0], dtype=np.float64),
    "b__R_Mid2__":       np.array([0.02900, 0.0, 0.0], dtype=np.float64),
    "b__R_Ring0__":      np.array([0.07536, -0.00140, -0.00882], dtype=np.float64),
    "b__R_Ring1__":      np.array([0.04400, 0.0, 0.0], dtype=np.float64),
    "b__R_Ring2__":      np.array([0.02700, 0.0, 0.0], dtype=np.float64),
    "b__R_Pinky0__":     np.array([0.07040, +0.00048, -0.02765], dtype=np.float64),
    "b__R_Pinky1__":     np.array([0.04000, 0.0, 0.0], dtype=np.float64),
    "b__R_Pinky2__":     np.array([0.02200, 0.0, 0.0], dtype=np.float64),
}

# Canonical Sims 4 adult humanoid rig rest-pose local rotations (xyzw unit quaternions)
# verified against real Sims 4 standing CLIPs. Critical non-identity bones:
#   b__ROOT_bind__  = (0.5, 0.5, 0.5, 0.5)   (maps local +X -> +Y Up, +Y -> +Z Fwd, +Z -> +X Left)
#   b__Pelvis__     = (0, 1, 0, 0)           (180° Y flip so pelvis +X points down toward legs)
#   b__L/R_Clavicle__ = (0, ∓√½, 0, √½)      (±90° Y so clavicles point outward along ±X Left/Right)
S4_REST_LOCAL_ROT: Dict[str, np.ndarray] = {
    "b__ROOT__":         _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__ROOT_bind__":    _unit_q(0.5, 0.5, 0.5, 0.5),
    "b__Pelvis__":       _unit_q(0.0, 1.0, 0.0, 0.0),
    "b__Spine0__":       _unit_q(0.0, 0.0, +0.05260, +0.99862),
    "b__Spine1__":       _unit_q(0.0, 0.0, +0.05105, +0.99870),
    "b__Spine2__":       _unit_q(0.0, 0.0, -0.11246, +0.99366),
    "b__Neck__":         _unit_q(0.0, 0.0, +0.31423, +0.94935),
    "b__Head__":         _unit_q(0.0, 0.0, -0.30568, +0.95214),
    "b__L_Clavicle__":   _unit_q(0.0, -_SQRT_HALF, 0.0, _SQRT_HALF),
    "b__L_UpperArm__":   _unit_q(0.0, -0.62648, 0.0, 0.77944),
    "b__L_Forearm__":    _unit_q(0.0, 0.0, +0.25882, +0.96593),
    "b__L_Hand__":       _unit_q(+_SQRT_HALF, 0.0, 0.0, _SQRT_HALF),
    "b__R_Clavicle__":   _unit_q(0.0, +_SQRT_HALF, 0.0, _SQRT_HALF),
    "b__R_UpperArm__":   _unit_q(0.0, +0.62648, 0.0, 0.77944),
    "b__R_Forearm__":    _unit_q(0.0, 0.0, +0.25882, +0.96593),
    "b__R_Hand__":       _unit_q(-_SQRT_HALF, 0.0, 0.0, _SQRT_HALF),
    "b__L_Thigh__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Calf__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Foot__":       _unit_q(0.0, 0.0, +0.42262, +0.90631),
    "b__L_Toe__":        _unit_q(0.0, 0.0, +0.38582, +0.92257),
    "b__R_Thigh__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Calf__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Foot__":       _unit_q(0.0, 0.0, +0.42262, +0.90631),
    "b__R_Toe__":        _unit_q(0.0, 0.0, +0.38582, +0.92257),
    "b__CAS_L_Breast__": _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__CAS_R_Breast__": _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Butt__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Butt__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    # Left fingers
    "b__L_Thumb0__":     _unit_q(+0.45261, +0.29452, +0.02063, +0.84141),
    "b__L_Thumb1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Thumb2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Index0__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Index1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Index2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Mid0__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Mid1__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Mid2__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Ring0__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Ring1__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Ring2__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Pinky0__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Pinky1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__L_Pinky2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    # Right fingers
    "b__R_Thumb0__":     _unit_q(-0.45261, -0.29452, +0.02063, +0.84141),
    "b__R_Thumb1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Thumb2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Index0__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Index1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Index2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Mid0__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Mid1__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Mid2__":       _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Ring0__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Ring1__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Ring2__":      _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Pinky0__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Pinky1__":     _unit_q(0.0, 0.0, 0.0, 1.0),
    "b__R_Pinky2__":     _unit_q(0.0, 0.0, 0.0, 1.0),
}


# ---------------------------------------------------------------------------
# DBPF 2.0 / 2.1 Package Reader (Uncompressed, ZLIB 0x5A42, RefPack 0xFFFF)
# ---------------------------------------------------------------------------

def decompress_refpack(data: bytes) -> bytes:
    """Decompress EA Maxis RefPack / QFS payload (0x10FB)."""
    if len(data) < 5:
        return data
    pos = 0
    b0, b1 = data[0], data[1]
    if (b1 != 0xFB) or ((b0 & 0x3E) != 0x10):
        # Some DBPF records prepend a 4-byte uncompressed size before 0x10FB
        if len(data) >= 9 and data[5] == 0xFB and (data[4] & 0x3E) == 0x10:
            pos = 4
            b0, b1 = data[4], data[5]
        else:
            return data
    pos += 2
    size_bytes = 4 if (b0 & 0x80) else 3
    if b0 & 0x01:
        pos += size_bytes  # skip optional compressed size field
    uncomp_size = int.from_bytes(data[pos:pos + size_bytes], "big")
    pos += size_bytes

    out = bytearray()
    n = len(data)
    while pos < n:
        ctrl = data[pos]
        pos += 1
        if ctrl < 0x80:
            if pos >= n:
                break
            b2 = data[pos]; pos += 1
            plain = ctrl & 0x03
            copy_len = ((ctrl & 0x1C) >> 2) + 3
            copy_off = ((ctrl & 0x60) << 3) + b2 + 1
        elif ctrl < 0xC0:
            if pos + 1 >= n:
                break
            b2, b3 = data[pos], data[pos + 1]; pos += 2
            plain = (b2 & 0xC0) >> 6
            copy_len = (ctrl & 0x3F) + 4
            copy_off = ((b2 & 0x3F) << 8) + b3 + 1
        elif ctrl < 0xE0:
            if pos + 2 >= n:
                break
            b2, b3, b4 = data[pos], data[pos + 1], data[pos + 2]; pos += 3
            plain = ctrl & 0x03
            copy_len = ((ctrl & 0x0C) << 6) + b4 + 5
            copy_off = ((ctrl & 0x10) << 12) + (b2 << 8) + b3 + 1
        elif ctrl < 0xFC:
            plain = ((ctrl & 0x1F) + 1) * 4
            copy_len = 0
            copy_off = 0
        else:
            plain = ctrl & 0x03
            if plain:
                out.extend(data[pos:pos + plain])
            break

        if plain:
            out.extend(data[pos:pos + plain])
            pos += plain
        if copy_len:
            start = len(out) - copy_off
            if start < 0:
                break
            for _ in range(copy_len):
                out.append(out[start])
                start += 1
    return bytes(out[:uncomp_size]) if uncomp_size else bytes(out)


@dataclass
class DBPFResource:
    res_type: int
    res_group: int
    instance: int
    comp_type: int
    data: bytes


def read_dbpf_package(path: str) -> List[DBPFResource]:
    """Read all resources from a Sims 4 DBPF 2.0/2.1 `.package` file."""
    with open(path, "rb") as f:
        buf = f.read()
    if len(buf) < 96 or buf[:4] != b"DBPF":
        raise ValueError(f"Not a valid DBPF package: {path}")

    idx_count = struct.unpack_from("<I", buf, 0x24)[0]
    idx_pos_32 = struct.unpack_from("<I", buf, 0x28)[0]
    idx_pos_64 = struct.unpack_from("<Q", buf, 0x40)[0]
    idx_pos = idx_pos_64 if idx_pos_64 else idx_pos_32
    if idx_pos <= 0 or idx_pos >= len(buf):
        raise ValueError(f"Invalid DBPF index position {idx_pos} in {path}")

    pos = idx_pos
    idx_flags = struct.unpack_from("<I", buf, pos)[0]; pos += 4
    const_type = struct.unpack_from("<I", buf, pos)[0] if (idx_flags & 1) else None
    if idx_flags & 1:
        pos += 4
    const_group = struct.unpack_from("<I", buf, pos)[0] if (idx_flags & 2) else None
    if idx_flags & 2:
        pos += 4
    const_inst_hi = struct.unpack_from("<I", buf, pos)[0] if (idx_flags & 4) else None
    if idx_flags & 4:
        pos += 4

    out: List[DBPFResource] = []
    for _ in range(idx_count):
        if const_type is None:
            rt = struct.unpack_from("<I", buf, pos)[0]; pos += 4
        else:
            rt = const_type
        if const_group is None:
            rg = struct.unpack_from("<I", buf, pos)[0]; pos += 4
        else:
            rg = const_group
        if const_inst_hi is None:
            ih = struct.unpack_from("<I", buf, pos)[0]; pos += 4
        else:
            ih = const_inst_hi
        il = struct.unpack_from("<I", buf, pos)[0]; pos += 4
        inst = (ih << 32) | il

        offset, msize, _usize = struct.unpack_from("<III", buf, pos); pos += 12
        extended = bool(msize & 0x80000000)
        csize = msize & 0x7FFFFFFF
        comp_type = 0
        if extended:
            comp_type, _unk = struct.unpack_from("<HH", buf, pos); pos += 4

        raw = buf[offset:offset + csize]
        if comp_type == 0x5A42:
            payload = zlib.decompress(raw)
        elif comp_type == 0xFFFF:
            payload = decompress_refpack(raw)
        else:
            payload = raw
        out.append(DBPFResource(rt, rg, inst, comp_type, payload))
    return out


def parse_stbl(data: bytes) -> Dict[int, str]:
    """Parse Sims 4 STBL (0x220557DA) string table into {fnv32_hash: string}."""
    if len(data) < 21 or data[:4] != b"STBL":
        return {}
    ver = struct.unpack_from("<H", data, 4)[0]
    if ver != 5:
        return {}
    entry_count = struct.unpack_from("<Q", data, 7)[0]
    pos = 21
    table: Dict[int, str] = {}
    for _ in range(entry_count):
        if pos + 7 > len(data):
            break
        key, _flags, slen = struct.unpack_from("<IBH", data, pos); pos += 7
        s = data[pos:pos + slen].decode("utf-8", "replace"); pos += slen
        table[key] = s
    return table


# ---------------------------------------------------------------------------
# Sims 4 ClipResource (0x6B20C4F3) + S3CLIP (`_pilC3S_`) Decoder
# ---------------------------------------------------------------------------

@dataclass
class S4Clip:
    instance: int
    clip_name: str
    source_asset: str
    duration: float
    tick_length: float
    num_ticks: int
    initial_offset_q: np.ndarray  # (4,) xyzw
    initial_offset_t: np.ndarray  # (3,)
    # bone_name -> (times (K,), values (K, 3) or (K, 4))
    pos_tracks: Dict[str, Tuple[np.ndarray, np.ndarray]] = field(default_factory=dict)
    rot_tracks: Dict[str, Tuple[np.ndarray, np.ndarray]] = field(default_factory=dict)


_DT_S3_10BIT = np.dtype([("t", "<u2"), ("f", "<u2"), ("p", "<u4")])
_DT_S3_12BIT = np.dtype([("t", "<u2"), ("f", "<u2"), ("u", "<u2", (4,))])
_DT_S3_PAL_CACHE: Dict[Tuple[int, int], np.dtype] = {}
_DT_S3_NORM8_CACHE: Dict[Tuple[int, int], np.dtype] = {}
_SIGN_BITS: Dict[int, np.ndarray] = {
    k: np.array([1 << i for i in range(k)], dtype=np.uint16)[None, :]
    for k in (1, 2, 3, 4)
}
_CONST_TIME_0 = np.array([0.0], dtype=np.float64)
_CONST_ZERO = {n: np.zeros((1, n), dtype=np.float64) for n in (1, 2, 3, 4)}
_CONST_ONE = {n: np.ones((1, n), dtype=np.float64) for n in (1, 2, 3, 4)}
_CONST_QID = np.array([[0.0, 0.0, 0.0, 1.0]], dtype=np.float64)
_CONST_CTYPES = frozenset(range(9, 18))
_MAX_CODEC_WARNINGS = 5
_GLOBAL_WARN_COUNTS: Dict[str, int] = {}


def _resolve_frame_stride(
    min_stride: int,
    num_frames: int,
    chan_span: Optional[int],
    avail_bytes: int,
) -> int:
    """Determine exact per-frame byte stride for S3CLIP ctype 1..8 (tightly-packed vs 4-byte-padded)."""
    padded_stride = (min_stride + 3) & ~3
    if chan_span is not None and chan_span > 0 and num_frames > 0:
        est = chan_span // num_frames
        if est >= padded_stride and num_frames * padded_stride <= avail_bytes:
            return padded_stride
        if est >= min_stride and num_frames * est <= avail_bytes:
            return est
    if num_frames * padded_stride <= avail_bytes:
        return padded_stride
    return min_stride


def _get_pal_dtype(cnt: int, stride: int) -> np.dtype:
    key = (cnt, stride)
    dt = _DT_S3_PAL_CACHE.get(key)
    if dt is None:
        dt = np.dtype({
            "names": ["t", "f", "idx"],
            "formats": ["<u2", "<u2", ("<u2", (cnt,))],
            "offsets": [0, 2, 4],
            "itemsize": stride,
        })
        _DT_S3_PAL_CACHE[key] = dt
    return dt


def _get_norm8_dtype(cnt: int, stride: int) -> np.dtype:
    key = (cnt, stride)
    dt = _DT_S3_NORM8_CACHE.get(key)
    if dt is None:
        dt = np.dtype({
            "names": ["t", "f", "b"],
            "formats": ["<u2", "<u2", ("u1", (cnt,))],
            "offsets": [0, 2, 4],
            "itemsize": stride,
        })
        _DT_S3_NORM8_CACHE[key] = dt
    return dt


def _emit_codec_warning(
    kind: str,
    msg: str,
    warn_cb: Optional[Callable[[str], None]] = None,
    warn_counts: Optional[Dict[str, int]] = None,
) -> None:
    counts = warn_counts if warn_counts is not None else _GLOBAL_WARN_COUNTS
    n = counts.get(kind, 0)
    if n >= _MAX_CODEC_WARNINGS:
        return
    counts[kind] = n + 1
    suffix = " (further warnings of this type suppressed)" if n + 1 == _MAX_CODEC_WARNINGS else ""
    full = f"[Sims4-WW] Warning: {msg}{suffix}"
    if warn_cb is not None:
        warn_cb(full)
    else:
        print(full, file=sys.stderr, flush=True)


def _decode_s3clip_channel(
    buf: bytes,
    s3_off: int,
    data_off: int,
    offset_v: float,
    scale_v: float,
    num_frames: int,
    ctype: int,
    palette: np.ndarray,
    tick_length: float,
    chan_span: Optional[int] = None,
    warn_cb: Optional[Callable[[str], None]] = None,
    warn_counts: Optional[Dict[str, int]] = None,
    clip_name: str = "",
) -> Optional[Tuple[np.ndarray, np.ndarray]]:
    """Decode one S3CLIP channel into (times_sec, values_array)."""
    # Constant channel types (width = 0)
    if ctype in (9, 10, 11, 12):  # F1..F4_Zero
        return _CONST_TIME_0, _CONST_ZERO[ctype - 8]
    if ctype in (13, 14, 15, 16):  # F1..F4_One
        return _CONST_TIME_0, _CONST_ONE[ctype - 12]
    if ctype == 17:  # F4_QuaternionIdentity
        return _CONST_TIME_0, _CONST_QID

    if num_frames <= 0:
        return None

    pos = s3_off + data_off
    avail = len(buf) - pos
    if pos < 0 or avail <= 0:
        return None

    # Palette-indexed F1..F4 (width=2) — vectorized, supports tightly-packed & 4-byte-padded frames
    if ctype in (1, 2, 3, 4):
        cnt = ctype
        stride = _resolve_frame_stride(4 + 2 * cnt, num_frames, chan_span, avail)
        if num_frames * stride > avail:
            return None
        raw_arr = np.frombuffer(buf, dtype=_get_pal_dtype(cnt, stride), count=num_frames, offset=pos)
        times = raw_arr["t"].astype(np.float64) * tick_length
        idx = raw_arr["idx"]
        plen = len(palette)
        if plen > 0:
            u = np.where(idx < plen, palette[np.minimum(idx, plen - 1)], 0.0).astype(np.float64)
        else:
            u = np.zeros((num_frames, cnt), dtype=np.float64)
        fl = raw_arr["f"][:, None]
        u = np.where((fl & _SIGN_BITS[cnt]) != 0, -u, u)
        if abs(scale_v) > 1e-6:
            u = u * scale_v + offset_v
        return times, u

    # 8-bit normalized F1..F4_Normalized (width=1) — vectorized, supports tightly-packed & 4-byte-padded frames
    if ctype in (5, 6, 7, 8):
        cnt = ctype - 4
        stride = _resolve_frame_stride(4 + cnt, num_frames, chan_span, avail)
        if num_frames * stride > avail:
            return None
        raw_arr = np.frombuffer(buf, dtype=_get_norm8_dtype(cnt, stride), count=num_frames, offset=pos)
        times = raw_arr["t"].astype(np.float64) * tick_length
        u = raw_arr["b"][:, :cnt].astype(np.float64) * (1.0 / 255.0)
        fl = raw_arr["f"][:, None]
        u = np.where((fl & _SIGN_BITS[cnt]) != 0, -u, u) * scale_v + offset_v
        return times, u

    # 10-bit packed F3_HighPrecisionNormalized (ctype=18)
    if ctype == 18:
        if num_frames * _DT_S3_10BIT.itemsize > avail:
            return None
        raw_arr = np.frombuffer(buf, dtype=_DT_S3_10BIT, count=num_frames, offset=pos)
        times = raw_arr["t"].astype(np.float64) * tick_length
        fl = raw_arr["f"]
        pk = raw_arr["p"]
        inv1023 = 1.0 / 1023.0
        u0 = (pk & 0x3FF).astype(np.float64) * inv1023
        u1 = ((pk >> 10) & 0x3FF).astype(np.float64) * inv1023
        u2 = ((pk >> 20) & 0x3FF).astype(np.float64) * inv1023
        u0 = np.where((fl & 1) != 0, -u0, u0) * scale_v + offset_v
        u1 = np.where((fl & 2) != 0, -u1, u1) * scale_v + offset_v
        u2 = np.where((fl & 4) != 0, -u2, u2) * scale_v + offset_v
        return times, np.stack([u0, u1, u2], axis=-1)

    # 10-bit packed quaternions: ctype=19 (F4_HighPrecisionNormalized_Quaternion) & ctype=21 (F3_HighPrecisionNormalized_Quaternion)
    if ctype in (19, 21):
        if num_frames * _DT_S3_10BIT.itemsize > avail:
            return None
        raw_arr = np.frombuffer(buf, dtype=_DT_S3_10BIT, count=num_frames, offset=pos)
        times = raw_arr["t"].astype(np.float64) * tick_length
        fl = raw_arr["f"]
        pk = raw_arr["p"]
        inv1023 = 1.0 / 1023.0
        u0 = (pk & 0x3FF).astype(np.float64) * inv1023
        u1 = ((pk >> 10) & 0x3FF).astype(np.float64) * inv1023
        u2 = ((pk >> 20) & 0x3FF).astype(np.float64) * inv1023
        u0 = np.where((fl & 1) != 0, -u0, u0)
        u1 = np.where((fl & 2) != 0, -u1, u1)
        u2 = np.where((fl & 4) != 0, -u2, u2)
        if ctype == 19 or (abs(scale_v) > 1e-6 and (abs(scale_v - 1.0) > 1e-6 or abs(offset_v) > 1e-6)):
            u0 = u0 * scale_v + offset_v
            u1 = u1 * scale_v + offset_v
            u2 = u2 * scale_v + offset_v
        w = np.sqrt(np.maximum(0.0, 1.0 - (u0 * u0 + u1 * u1 + u2 * u2)))
        w = np.where((fl & 8) != 0, -w, w)
        return times, ow.normalize_quats(np.stack([u0, u1, u2, w], axis=-1))

    # 12-bit stored in 4x u16: ctype=20 (F4_SuperHighPrecision_Quaternion)
    if ctype == 20:
        if num_frames * _DT_S3_12BIT.itemsize > avail:
            return None
        raw_arr = np.frombuffer(buf, dtype=_DT_S3_12BIT, count=num_frames, offset=pos)
        times = raw_arr["t"].astype(np.float64) * tick_length
        fl = raw_arr["f"][:, None]
        u = raw_arr["u"].astype(np.float64) * (1.0 / 4095.0)
        u = np.where((fl & _SIGN_BITS[4]) != 0, -u, u) * scale_v + offset_v
        return times, ow.normalize_quats(u)

    _emit_codec_warning(
        "ctype",
        f"unhandled S3CLIP channel ctype={ctype} in clip '{clip_name or '?'}'",
        warn_cb=warn_cb,
        warn_counts=warn_counts,
    )
    return None


def extract_s4_clip_name(payload: bytes) -> str:
    """Fast header-only extraction of S3CLIP clip_name without decoding any tracks."""
    if len(payload) < 48:
        return ""
    s3_off = payload.find(b"_pilC3S_")
    if s3_off < 0 or s3_off + 48 > len(payload):
        return ""
    nm_off = struct.unpack_from("<I", payload, s3_off + 40)[0]
    start = s3_off + nm_off
    if start < 0 or start >= len(payload):
        return ""
    nm_end = payload.find(b"\x00", start)
    if nm_end < 0:
        return ""
    return payload[start:nm_end].decode("utf-8", "replace")


def parse_s4_clip_resource(
    instance: int,
    payload: bytes,
    *,
    warn_cb: Optional[Callable[[str], None]] = None,
    warn_counts: Optional[Dict[str, int]] = None,
) -> Optional[S4Clip]:
    """Parse a Sims 4 ClipResource (0x6B20C4F3) payload."""
    if len(payload) < 48:
        return None
    s3_off = payload.find(b"_pilC3S_")
    if s3_off < 0:
        return None

    _ver, _flags, dur = struct.unpack_from("<IIf", payload, 0)
    iq = np.array(struct.unpack_from("<ffff", payload, 12), dtype=np.float64)
    it = np.array(struct.unpack_from("<fff", payload, 28), dtype=np.float64)
    if np.linalg.norm(iq) < 1e-6:
        iq = np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)
    else:
        iq /= np.linalg.norm(iq)

    (
        _tok, _s3ver, s3flg, tick_len, num_ticks, _pad,
        ch_count, pal_size, ch_off, pal_off, nm_off, src_off,
    ) = struct.unpack_from("<8sIIfHHIIIIII", payload, s3_off)

    if tick_len <= 0.0 or not math.isfinite(tick_len):
        tick_len = 1.0 / 30.0
    if dur <= 0.0 or not math.isfinite(dur):
        dur = max(0.0, (num_ticks - 1) * tick_len)

    nm_end = payload.find(b"\x00", s3_off + nm_off)
    src_end = payload.find(b"\x00", s3_off + src_off)
    clip_name = payload[s3_off + nm_off:nm_end].decode("utf-8", "replace") if nm_end >= 0 else ""
    src_asset = payload[s3_off + src_off:src_end].decode("utf-8", "replace") if src_end >= 0 else ""

    if s3flg != 0:
        _emit_codec_warning(
            "s3flg",
            f"non-zero S3CLIP flags=0x{s3flg:X} in clip '{clip_name or f'0x{instance:016X}'}'",
            warn_cb=warn_cb,
            warn_counts=warn_counts,
        )

    if pal_size > 0:
        palette = np.frombuffer(payload, dtype="<f4", count=pal_size, offset=s3_off + pal_off)
    else:
        palette = np.empty(0, dtype=np.float32)

    clip = S4Clip(
        instance=instance,
        clip_name=clip_name,
        source_asset=src_asset,
        duration=float(dur),
        tick_length=float(tick_len),
        num_ticks=int(num_ticks),
        initial_offset_q=iq,
        initial_offset_t=it,
    )

    chan_headers = [
        struct.unpack_from("<IIffHBB", payload, s3_off + ch_off + ci * 20)
        for ci in range(ch_count)
    ]
    # Sorted byte-offset boundaries to compute exact per-channel byte spans for ctype 1..8
    s3_len = len(payload) - s3_off
    boundary_set = {s3_len}
    for b_off in (pal_off, nm_off, src_off):
        if 0 < b_off < s3_len:
            boundary_set.add(b_off)
    for doff, _target, _off_v, _scl_v, nfr, ctype, _sub in chan_headers:
        if nfr > 0 and ctype not in _CONST_CTYPES and 0 < doff < s3_len:
            boundary_set.add(doff)
    boundaries = sorted(boundary_set)

    for doff, target, off_v, scl_v, nfr, ctype, sub in chan_headers:
        bname = S4_HASH_TO_BONE.get(target)
        if bname is None:
            continue
        if sub not in (1, 2):  # 1 = Translation, 2 = Orientation
            continue
        chan_span: Optional[int] = None
        if nfr > 0 and ctype in (1, 2, 3, 4, 5, 6, 7, 8):
            bi = bisect_right(boundaries, doff)
            if bi < len(boundaries):
                chan_span = boundaries[bi] - doff
        decoded = _decode_s3clip_channel(
            payload, s3_off, doff, off_v, scl_v, nfr, ctype, palette, tick_len,
            chan_span=chan_span,
            warn_cb=warn_cb,
            warn_counts=warn_counts,
            clip_name=clip_name,
        )
        if decoded is None:
            continue
        t_arr, v_arr = decoded
        if sub == 1 and v_arr.shape[-1] == 3:
            clip.pos_tracks[bname] = (t_arr, v_arr)
        elif sub == 2 and v_arr.shape[-1] == 4:
            clip.rot_tracks[bname] = (t_arr, v_arr)

    return clip


# ---------------------------------------------------------------------------
# Sims 4 FK -> OStimGTA 56-Slot Retargeting
# ---------------------------------------------------------------------------

def evaluate_s4_clip_to_ostim(
    clip: S4Clip,
    sample_times: np.ndarray,
    *,
    actor_offset_xyz: Tuple[float, float, float] = (0.0, 0.0, 0.0),
    actor_facing_deg: float = 0.0,
) -> Dict[str, Any]:
    """Evaluate a Sims 4 S4Clip at uniform `sample_times` into OStimGTA character space.

    Returns dict with:
      pelvis_pos:     (F, 3) anatomical hip midpoint in OStim meters (+X Right, +Y Fwd, +Z Up)
      support_pts:    (F, 6, 3) feet/toes/knees in OStim meters (for group floor alignment)
      q_deltas:       (F, num_bones, 4) canonical Skyrim bind-relative world deltas
      slot_ids:       List[int] (52 or 56 slots)
    """
    F = len(sample_times)

    # 1. Resample all available bone local tracks onto uniform sample_times, falling back
    #    to canonical Sims 4 adult rig rest-pose transforms for absent bones.
    lpos: Dict[str, np.ndarray] = {}
    lrot: Dict[str, np.ndarray] = {}
    for b in S4_TOPO_ORDER:
        if b in clip.pos_tracks:
            kt, kv = clip.pos_tracks[b]
            lpos[b] = rt.resample_vec3_track(kt, kv, sample_times)
        else:
            lpos[b] = np.broadcast_to(S4_REST_LOCAL_POS[b], (F, 3)).copy()
        if b in clip.rot_tracks:
            kt, kq = clip.rot_tracks[b]
            lrot[b] = rt.resample_quat_track(kt, kq, sample_times)
        else:
            lrot[b] = np.broadcast_to(S4_REST_LOCAL_ROT[b], (F, 4)).copy()

    # Apply ClipResource initial offset to b__ROOT__ if present
    if np.linalg.norm(clip.initial_offset_t) > 1e-6:
        lpos["b__ROOT__"] = lpos["b__ROOT__"] + clip.initial_offset_t[None, :]
    if abs(float(clip.initial_offset_q[3])) < 0.999999:
        lrot["b__ROOT__"] = rt.qmul(
            np.broadcast_to(clip.initial_offset_q, (F, 4)),
            lrot["b__ROOT__"],
        )

    # Apply per-actor WickedWhims facing rotation (yaw around Sims 4 +Y Up) and position offset
    if abs(actor_facing_deg) > 1e-6:
        half_rad = 0.5 * math.radians(actor_facing_deg)
        q_yaw = np.array([0.0, math.sin(half_rad), 0.0, math.cos(half_rad)], dtype=np.float64)
        q_yaw_b = np.broadcast_to(q_yaw, (F, 4))
        lrot["b__ROOT__"] = rt.qmul(q_yaw_b, lrot["b__ROOT__"])
        lpos["b__ROOT__"] = rt.qrot(q_yaw_b, lpos["b__ROOT__"])
    if any(abs(c) > 1e-6 for c in actor_offset_xyz):
        lpos["b__ROOT__"] = lpos["b__ROOT__"] + np.array(actor_offset_xyz, dtype=np.float64)[None, :]

    # 2. Vectorized FK in Sims 4 space (unit * unit stays unit; final q_d is normalized below)
    wpos_s4: Dict[str, np.ndarray] = {}
    wrot_s4: Dict[str, np.ndarray] = {}
    for b in S4_TOPO_ORDER:
        par = S4_BONE_PARENTS[b]
        if par is None:
            wpos_s4[b] = lpos[b]
            wrot_s4[b] = lrot[b]
        else:
            wpos_s4[b] = wpos_s4[par] + rt.qrot(wrot_s4[par], lpos[b])
            wrot_s4[b] = rt.qmul(wrot_s4[par], lrot[b])

    # 3. Convert positions & orientations to OStimGTA space (+X Right, +Y Forward, +Z Up)
    wpos_o = {b: p @ C_S4_TO_OSTIM.T for b, p in wpos_s4.items()}

    # Use anatomical hip-joint midpoint as pelvis rootPos (matches Skyrim PELVIS within ~1 cm!)
    if "b__L_Thigh__" in wpos_o and "b__R_Thigh__" in wpos_o:
        pelvis_pos = 0.5 * (wpos_o["b__L_Thigh__"] + wpos_o["b__R_Thigh__"])
    else:
        pelvis_pos = wpos_o["b__Pelvis__"].copy()

    # Lowest anatomical support points for floor alignment
    support_bones = [
        b for b in ("b__L_Toe__", "b__R_Toe__", "b__L_Foot__", "b__R_Foot__", "b__L_Calf__", "b__R_Calf__", "b__Pelvis__")
        if b in wpos_o
    ]
    support_pts = np.stack([wpos_o[b] for b in support_bones], axis=1)  # (F, K, 3)

    # Include slots 52..55 only when breast & butt bones are actually animated in the clip
    has_extras = all(
        b in clip.rot_tracks for b in ("b__CAS_L_Breast__", "b__CAS_R_Breast__", "b__L_Butt__", "b__R_Butt__")
    )
    active_slots = S4_SLOT_BONES if has_extras else S4_SLOT_BONES[:52]
    slot_ids = [sid for sid, _ in active_slots]

    # 4. Exact canonical Skyrim bind-pose delta per slot via pure SO(3) quaternion multiply:
    #    R_delta = C_S4_TO_OSTIM @ R_world_s4(t) @ M_SKY_BIND[slot]^T
    #    <=> q_delta = Q_S4_TO_OSTIM * wrot_s4 * Q_SKY_BIND_INV[slot]
    wrot_stack = np.stack([wrot_s4[bname] for _sid, bname in active_slots], axis=1)  # (F, B, 4)
    q_bind_inv_stack = np.stack([Q_SKY_BIND_INV[sid] for sid, _bname in active_slots], axis=0)  # (B, 4)
    q_o = rt.qmul(Q_S4_TO_OSTIM[None, None, :], wrot_stack)
    q_deltas = ow.enforce_hemisphere_continuity(
        ow.normalize_quats(rt.qmul(q_o, q_bind_inv_stack[None, :, :]))
    )

    return {
        "pelvis_pos": pelvis_pos,
        "support_pts": support_pts,
        "q_deltas": q_deltas,
        "slot_ids": slot_ids,
        "wpos_o": wpos_o,
    }


# ---------------------------------------------------------------------------
# WickedWhims XML Metadata Parser & OStim Scene Mapping
# ---------------------------------------------------------------------------

WW_FURNITURE_MAP: Dict[str, str] = {
    "NONE": "",
    "FLOOR": "",
    "BEACH_TOWEL": "",
    "RUG": "",
    "YOGA_MAT": "",
    "GROUND": "",
    "POOL": "",
    "DOUBLE_BED": "bed",
    "SINGLE_BED": "bed",
    "BED": "bed",
    "MATTRESS": "bed",
    "MASSAGE_TABLE": "bed",
    "SOFA": "bench",
    "LOVESEAT": "bench",
    "BENCH": "bench",
    "BENCH_OUTDOOR": "bench",
    "OTTOMAN": "bench",
    "SAUNA": "bench",
    "HOTTUB": "bench",
    "CHAIR_DINING": "chair",
    "CHAIR_LIVING": "chair",
    "CHAIR_LOUNGE": "chair",
    "CHAIR_DESK": "chair",
    "CHAIR_STOOL": "chair",
    "STOOL": "chair",
    "TOILET": "chair",
    "WORKOUT_MACHINE": "bench",
    "BATHTUB": "bed",
    "TABLE_DINING": "table",
    "TABLE_DINING_SHORT": "table",
    "TABLE_DINING_LONG": "table",
    "TABLE_DNING_LONG": "table",
    "TABLE_COFFEE": "table",
    "TABLE_ACCENT": "table",
    "TABLE_END": "table",
    "TABLE_PICNIC": "table",
    "TABLE_OUTDOOR": "table",
    "COUNTER": "table",
    "DESK": "table",
    "BAR": "table",
    "WALL": "wall",
    "SHOWER": "wall",
    "SHOWER_TUB": "wall",
    "MIRROR": "wall",
    "WINDOW": "wall",
}


@dataclass
class WWActorDef:
    actor_id: int
    clip_name: str
    anim_type: str
    genders: str
    naked_type: str
    interactions: List[Tuple[int, str, str, bool]]  # (target_id, category, cum_layers, cum_inside)
    pref_gender: str = ""
    offset_xyz: Tuple[float, float, float] = (0.0, 0.0, 0.0)
    facing_deg: float = 0.0


@dataclass
class WWAnimDef:
    display_name: str
    author: str
    category: str
    locations: List[str]
    tags: List[str]
    loops: int
    actors: List[WWActorDef]
    stage_name: str = ""
    next_stages: List[str] = field(default_factory=list)


def _xml_text(el: ET.Element, name: str) -> str:
    node = el.find(f"T[@n='{name}']")
    return node.text.strip() if (node is not None and node.text) else ""


def _xml_list_items(el: ET.Element, name: str) -> List[ET.Element]:
    """Return child items of a WW XML list whether encoded as <L n=...>/<T n=...> with <U> or <T> entries."""
    container = el.find(f"L[@n='{name}']")
    if container is None:
        container = el.find(f"T[@n='{name}']")
    if container is None:
        return []
    return [ch for ch in container if ch.tag in ("U", "T")]


def parse_ww_xml(xml_bytes: bytes, stbl: Dict[int, str]) -> List[WWAnimDef]:
    """Parse a WickedWhimsAnimationPackage XML snippet resource (0x7DF2169C).

    Supports both modern WW XML (<L>/<U>, animation_clip_name, animation_naked_type)
    and classic WW XML (<L>/<T>, <T n='animation_actors_list'>, animation_name,
    animation_naked_flags, animation_pref_gender, per-actor xyz/facing offsets).
    """
    try:
        root = ET.fromstring(xml_bytes.decode("utf-8", "replace"))
    except ET.ParseError:
        return []
    if root.attrib.get("c") not in ("WickedWhimsAnimationPackage", "WickedWoohooAnimationPackage"):
        return []

    out: List[WWAnimDef] = []
    anim_containers = root.findall(".//L[@n='animations_list']") + root.findall(".//T[@n='animations_list']")
    for al in anim_containers:
        for u in al:
            if u.tag not in ("U", "T"):
                continue
            raw_name = _xml_text(u, "animation_raw_display_name")
            if not raw_name:
                name_hash_str = _xml_text(u, "animation_display_name")
                if name_hash_str:
                    try:
                        raw_name = stbl.get(int(name_hash_str, 0), "")
                    except ValueError:
                        pass
            author = _xml_text(u, "animation_author")
            cat = _xml_text(u, "animation_category").upper()
            locs = [x.strip().upper() for x in _xml_text(u, "animation_locations").split(",") if x.strip()]
            tags = [x.strip().lower() for x in _xml_text(u, "animation_tags").split(",") if x.strip()]
            stage_name = _xml_text(u, "animation_stage_name")
            next_stages = [x.strip() for x in _xml_text(u, "animation_next_stages").split(",") if x.strip()]
            try:
                loops = int(_xml_text(u, "animation_loops") or "1")
            except ValueError:
                loops = 1

            actors: List[WWActorDef] = []
            for ac in _xml_list_items(u, "animation_actors_list"):
                try:
                    aid = int(_xml_text(ac, "actor_id") or str(len(actors)))
                except ValueError:
                    aid = len(actors)
                cname = _xml_text(ac, "animation_clip_name") or _xml_text(ac, "animation_name")
                atype = _xml_text(ac, "animation_type").upper()
                genders = _xml_text(ac, "animation_genders").upper()
                pref_gender = _xml_text(ac, "animation_pref_gender").upper()
                naked = (_xml_text(ac, "animation_naked_type") or _xml_text(ac, "animation_naked_flags")).upper()
                try:
                    ox = float(_xml_text(ac, "animation_x_offset") or "0")
                    oy = float(_xml_text(ac, "animation_y_offset") or "0")
                    oz = float(_xml_text(ac, "animation_z_offset") or "0")
                    ofacing = float(
                        _xml_text(ac, "animation_angle_offset")
                        or _xml_text(ac, "animation_facing_offset")
                        or "0"
                    )
                except ValueError:
                    ox, oy, oz, ofacing = 0.0, 0.0, 0.0, 0.0
                inter: List[Tuple[int, str, str, bool]] = []
                for iu in _xml_list_items(ac, "actor_interactions"):
                    try:
                        tid = int(_xml_text(iu, "receiving_actor_id") or "-1")
                    except ValueError:
                        tid = -1
                    icat = _xml_text(iu, "receiving_actor_category").upper()
                    clayers = _xml_text(iu, "receiving_actor_cum_layers").upper()
                    cinside = _xml_text(iu, "receiving_actor_cum_inside") == "1"
                    if tid >= 0:
                        inter.append((tid, icat, clayers, cinside))
                if cname:
                    actors.append(WWActorDef(aid, cname, atype, genders, naked, inter, pref_gender, (ox, oy, oz), ofacing))

            if actors:
                # Normalize actor slot order to OStimNG convention (male first, female second, unspecified last)
                # matching OStim2PStandingApartMF / OStim3PStandingMFF / OStim3PStandingMMF / OStim4PStandingMMMF.
                # `_ww_to_ostim_actions` remaps `actor_id` -> new slot index automatically.
                def _sex_sort_key(a: WWActorDef) -> Tuple[int, int]:
                    sx = _ww_gender_to_ostim(a.genders, a.pref_gender)
                    rank = 0 if sx == "male" else (1 if sx == "female" else 2)
                    return (rank, a.actor_id)
                actors.sort(key=_sex_sort_key)
                if not raw_name:
                    raw_name = actors[0].clip_name.split(":")[-1]
                out.append(WWAnimDef(raw_name, author, cat, locs, tags, loops, actors, stage_name, next_stages))
    return out


def _ww_gender_to_ostim(g: str, pref: str = "") -> Optional[str]:
    u = g.upper()
    if "BOTH" in u or not u:
        p = pref.upper()
        if "FEMALE" in p:
            return "female"
        if "MALE" in p:
            return "male"
        return None
    if "FEMALE" in u:
        return "female"
    if "MALE" in u:
        return "male"
    return None


def _ww_location_to_ostim_furniture(locs: Sequence[str]) -> str:
    if not locs:
        return ""
    # Prefer ground if FLOOR / BEACH_TOWEL / RUG is among allowed locations
    for loc in locs:
        if WW_FURNITURE_MAP.get(loc) == "":
            return ""
    for loc in locs:
        if loc in WW_FURNITURE_MAP:
            return WW_FURNITURE_MAP[loc]
    return ""


def _ww_to_ostim_actions(
    anim: WWAnimDef,
    actor_sexes: List[Optional[str]],
    valid_actions: set[str],
) -> Tuple[List[Dict[str, Any]], bool]:
    """Map WW animation_category + actor_interactions to valid OStimGTA action dicts.

    Returns (actions, is_external_climax).
    """
    actions: List[Dict[str, Any]] = []
    seen: set[Tuple[str, int, int]] = set()
    id_to_slot = {a.actor_id: idx for idx, a in enumerate(anim.actors)}
    n = len(anim.actors)
    is_external_climax = False

    def add_act(atype: str, a: int, t: int) -> None:
        if valid_actions and atype not in valid_actions:
            return
        if not (0 <= a < n and 0 <= t < n):
            return
        k = (atype, a, t)
        if k not in seen:
            seen.add(k)
            actions.append({"type": atype, "actor": a, "target": t})

    if n == 1:
        sex0 = actor_sexes[0]
        if anim.category in ("HANDJOB", "VAGINAL", "CLIMAX"):
            add_act("malemasturbation" if sex0 == "male" else "femalemasturbation", 0, 0)
        return actions, (anim.category == "CLIMAX" and sex0 == "male")

    # Determine dominant male/female indices for standard 2P+ action direction
    male_slots = [i for i, sx in enumerate(actor_sexes) if sx == "male"]
    fem_slots = [i for i, sx in enumerate(actor_sexes) if sx == "female"]
    p_a = male_slots[0] if male_slots else 0
    p_t = fem_slots[0] if fem_slots else (1 if p_a == 0 else 0)

    cat = anim.category
    if cat == "VAGINAL":
        add_act("vaginalsex", p_a, p_t)
    elif cat == "ANAL":
        add_act("analsex", p_a, p_t)
    elif cat == "ORALJOB":
        # In OStim, blowjob: actor=giver (female), target=receiver (male)
        if male_slots and fem_slots:
            add_act("blowjob", fem_slots[0], male_slots[0])
        elif len(fem_slots) == 2:
            add_act("vulvaleating", 0, 1)
        else:
            add_act("blowjob", p_t, p_a)
    elif cat == "HANDJOB":
        add_act("handjob", p_t, p_a)
    elif cat == "FOOTJOB":
        add_act("footjob", p_t, p_a)
    elif cat == "TEASING":
        add_act("cuddling", p_a, p_t)
    elif cat == "CLIMAX":
        nm_low = anim.display_name.lower()
        tag_str = " ".join(anim.tags).lower()
        meta_low = f"{nm_low} {tag_str}"
        actor_types = {ac.anim_type.upper() for ac in anim.actors if ac.anim_type}

        # Collect interaction hints across all actors while normalizing emitter=p_a (male) & receiver!=emitter
        has_inside_flag = False
        ext_layers: List[Tuple[int, str]] = []
        inter_cats: set[str] = set()
        for idx, ac in enumerate(anim.actors):
            for tid, icat, clayers, cinside in ac.interactions:
                if icat:
                    inter_cats.add(icat.upper())
                tslot = id_to_slot.get(tid, p_t)
                recv = tslot if tslot != p_a else (idx if idx != p_a else p_t)
                if cinside:
                    has_inside_flag = True
                if clayers and clayers not in ("NONE", "NOTHING"):
                    ext_layers.append((recv, clayers))

        ext_kw = any(k in meta_low for k in (
            "ejaculate on", "cum on", "cumon", "on her", "facial", "face full",
            "cumshot", "bukkake", "pullout", "pull out", "on chest", "on tits",
            "on breast", "cleavage", "on belly", "on stomach", "on butt", "on ass",
            "on back", "on face", "butt-load", "butt load", "droplets",
        ))
        int_kw = any(k in meta_low for k in (
            "creampie", "creamed", "inseminat", "breed", "bred", "inside",
            "internal", "impregnat", "filled", "full of",
        )) and not ext_kw
        is_anal = ("ANAL" in actor_types or "ANAL" in inter_cats or
                   any(k in nm_low for k in ("anal", "ass ", "butt ")))

        if (has_inside_flag or int_kw) and not ext_kw:
            # Genuine internal climax: pair penetration action + internalclimax so PPA tracks real depth
            add_act("analsex" if is_anal else "vaginalsex", p_a, p_t)
            add_act("internalclimax", p_a, p_t)
            is_external_climax = False
        else:
            # External ejaculation: map to specific OStim ejaculation_on_* action with emitter=male, target=partner
            is_external_climax = True
            cum_added = False
            for recv, clayers in ext_layers:
                if "FACE" in clayers or "MOUTH" in clayers:
                    add_act("ejaculation_on_face", p_a, recv); cum_added = True
                elif "CHEST" in clayers or "BREAST" in clayers:
                    add_act("ejaculation_on_chest", p_a, recv); cum_added = True
                elif "BUTT" in clayers or "BACK" in clayers:
                    add_act("ejaculation_on_butt", p_a, recv); cum_added = True
                elif "HAND" in clayers:
                    add_act("ejaculation_on_hands", p_a, recv); cum_added = True
                elif "VAGINA" in clayers or "VULVA" in clayers or "FEET" in clayers or "LEG" in clayers or "STOMACH" in clayers or "BELLY" in clayers:
                    add_act("ejaculation_on_vulva", p_a, recv); cum_added = True
            if not cum_added:
                if any(k in meta_low for k in ("face", "facial", "mouth", "throat", "oral")) or "ORALJOB" in actor_types:
                    add_act("ejaculation_on_face", p_a, p_t)
                elif any(k in meta_low for k in ("chest", "tits", "breast", "cleavage")):
                    add_act("ejaculation_on_chest", p_a, p_t)
                elif any(k in meta_low for k in ("butt", "ass", "back")):
                    add_act("ejaculation_on_butt", p_a, p_t)
                elif any(k in meta_low for k in ("hand", "jerk")):
                    add_act("ejaculation_on_hands", p_a, p_t)
                elif ("VAGINAL" in actor_types or "VAGINAL" in inter_cats) and not ext_kw:
                    add_act("vaginalsex", p_a, p_t)
                    add_act("internalclimax", p_a, p_t)
                    is_external_climax = False
                elif ("ANAL" in actor_types or "ANAL" in inter_cats) and not ext_kw:
                    add_act("analsex", p_a, p_t)
                    add_act("internalclimax", p_a, p_t)
                    is_external_climax = False
                else:
                    add_act("ejaculation_on_vulva", p_a, p_t)

    return actions, is_external_climax


# ---------------------------------------------------------------------------
# Package / Folder Conversion Entry Point
# ---------------------------------------------------------------------------

def _ww_convert_batch(
    batch_args: Tuple[
        List[Tuple[int, str, WWAnimDef, List[Tuple[int, bytes]]]],
        str,
        str,
        float,
        set[str],
    ],
) -> Tuple[List[Tuple[int, str, Dict[str, Any], Dict[str, Dict[str, Any]]]], int, List[str]]:
    """Top-level picklable worker: decodes raw S4 CLIPs, runs FK, and writes .oanim files for a batch."""
    items, anim_dir, pack_name, fps, valid_actions = batch_args
    clip_cache: Dict[int, Optional[S4Clip]] = {}
    out_results: List[Tuple[int, str, Dict[str, Any], Dict[str, Dict[str, Any]]]] = []
    skipped = 0
    batch_warnings: List[str] = []
    warn_counts: Dict[str, int] = {}

    for order_idx, scene_id, anim, raw_actor_clips in items:
        actor_clips: List[S4Clip] = []
        missing = False
        for inst, raw_bytes in raw_actor_clips:
            if inst not in clip_cache:
                clip_cache[inst] = parse_s4_clip_resource(
                    inst, raw_bytes, warn_cb=batch_warnings.append, warn_counts=warn_counts
                )
            c = clip_cache[inst]
            if c is None or not c.rot_tracks:
                missing = True
                break
            actor_clips.append(c)
        if missing:
            skipped += 1
            continue

        duration = max(
            0.033333,
            min(c.duration for c in actor_clips if c.duration > 0.0)
            if any(c.duration > 0.0 for c in actor_clips)
            else 1.0,
        )
        num_intervals = max(1, int(round(duration * fps)))
        num_frames = num_intervals + 1
        sample_times = np.linspace(0.0, duration, num_frames, dtype=np.float64)

        evals = [
            evaluate_s4_clip_to_ostim(
                c,
                sample_times,
                actor_offset_xyz=ac_def.offset_xyz,
                actor_facing_deg=ac_def.facing_deg,
            )
            for ac_def, c in zip(anim.actors, actor_clips)
        ]

        furn = _ww_location_to_ostim_furniture(anim.locations)
        pelvis_list = [ev["pelvis_pos"] for ev in evals]
        support_list = [ev["support_pts"] for ev in evals]
        aligned_pelvis, _shift = rt.align_group_stage(
            pelvis_list,
            support_list,
            preserve_near_zero_floor=(furn == ""),
            target_floor_z=0.0,
        )

        actor_entries: List[Dict[str, Any]] = []
        actor_sexes: List[Optional[str]] = [
            _ww_gender_to_ostim(ac_def.genders, ac_def.pref_gender)
            for ac_def in anim.actors
        ]
        male_slots = [i for i, sx in enumerate(actor_sexes) if sx == "male"]
        climax_emitter_slot = (male_slots[0] if male_slots else 0) if anim.category == "CLIMAX" else -1
        climax_ann_time = round(min(1.0, max(0.20, duration * 0.15)), 3)
        local_clips: Dict[str, Dict[str, Any]] = {}

        for slot_idx, (ac_def, ev, rp, sex) in enumerate(zip(anim.actors, evals, aligned_pelvis, actor_sexes)):
            stem = f"{scene_id}_{slot_idx}"
            out_oanim = os.path.join(anim_dir, f"{stem}.oanim")

            q_deltas = ev["q_deltas"]
            q_pelvis = q_deltas[:, 0, :]
            q_spine0 = q_deltas[:, 1, :]
            spine0_off = rt.compute_spine0_off(q_pelvis, q_spine0)
            clip_anns = [(climax_ann_time, "OStimClimax")] if slot_idx == climax_emitter_slot else ()

            meta = ow.write_oanim_v2(
                out_oanim,
                root_pos=rp,
                root_rot_delta=q_pelvis,
                spine0_off=spine0_off,
                q_deltas=q_deltas,
                slot_ids=ev["slot_ids"],
                duration=duration,
                fps=fps,
                is_looping=True,
                sky_pelvis_height_m=SIMS4_STANDING_HIP_HEIGHT_M,
                annotations=clip_anns,
            )
            if order_idx < 5:
                ow.verify_oanim_file(out_oanim)
            meta["path"] = f"animations/{stem}.oanim"
            meta["pack"] = pack_name
            meta["sourceFormat"] = "sims4_ww"
            local_clips[stem] = meta

            a_entry: Dict[str, Any] = {
                "animationIndex": slot_idx,
                "scale": 1.0,
            }
            if sex:
                a_entry["intendedSex"] = sex
            if sex == "male":
                a_entry["sosBend"] = 4
            min_z = float(np.percentile((ev["support_pts"][..., 2] + _shift[2]), 5.0))
            if min_z <= 0.12:
                a_entry["feetOnGround"] = True
            actor_entries.append(a_entry)

        actions, is_external_climax = _ww_to_ostim_actions(anim, actor_sexes, valid_actions)
        extra_tags = ["pullout"] if is_external_climax else []
        tags = sorted(set(
            ["sims4", "wickedwhims", f"{len(actor_entries)}p", anim.category.lower()]
            + extra_tags
            + [t for t in anim.tags if t]
        ))

        scene_obj: Dict[str, Any] = {
            "name": f"[WW] {anim.display_name}",
            "modpack": pack_name,
            "length": round(duration, 4),
            "defaultSpeed": 1,
            "tags": tags,
            "speeds": [
                {"animation": scene_id, "playbackSpeed": 0.75, "displaySpeed": 0.75},
                {"animation": scene_id, "playbackSpeed": 1.0, "displaySpeed": 1.0},
                {"animation": scene_id, "playbackSpeed": 1.35, "displaySpeed": 1.35},
            ],
            "actors": actor_entries,
            "actions": actions,
            "navigations": [],
        }
        if furn:
            scene_obj["furniture"] = furn

        out_results.append((order_idx, scene_id, scene_obj, local_clips))

    return out_results, skipped, batch_warnings


def convert_ww_packages(
    input_paths: Sequence[str],
    out_dir: str,
    *,
    pack_name: Optional[str] = None,
    fps: float = ow.OANIM_TARGET_FPS,
    max_scenes: Optional[int] = None,
    link_to_hubs: bool = True,
    bake_contacts_after: bool = False,
    log_cb: Optional[Callable[[str], None]] = None,
    progress_cb: Optional[Callable[[int, int, str], None]] = None,
    cancel_event: Any = None,
) -> Dict[str, Any]:
    """Convert one or more Sims 4 WickedWhims `.package` files into an OStimGTA dist directory."""
    def log(msg: str) -> None:
        if log_cb:
            log_cb(msg)
        else:
            print(msg, flush=True)

    pkg_files: List[str] = []
    for inp in input_paths:
        if os.path.isdir(inp):
            for pf in sorted(glob.glob(os.path.join(inp, "**", "*.package"), recursive=True)):
                if not os.path.basename(pf).startswith("._") and "__MACOSX" not in pf.split(os.sep):
                    pkg_files.append(pf)
        elif os.path.isfile(inp) and inp.lower().endswith(".package") and not os.path.basename(inp).startswith("._"):
            pkg_files.append(os.path.abspath(inp))

    if not pkg_files:
        raise FileNotFoundError(f"No Sims 4 .package files found in {input_paths}")

    if not pack_name:
        stem = os.path.splitext(os.path.basename(pkg_files[0]))[0]
        pack_name = "WW_" + rt.sanitize_id(re.sub(r"(?i)^ww[_-]*", "", stem), "Pack")

    out_dir_abs = os.path.abspath(out_dir)
    anim_dir = os.path.join(out_dir_abs, "animations")
    os.makedirs(anim_dir, exist_ok=True)
    valid_actions = rt.load_valid_ostim_actions(os.path.join(out_dir_abs, "data"))

    # 1. Index raw CLIP payloads (header-only name extraction — ~100x faster than upfront decode),
    #    XML definitions, and STBL strings across all input packages
    raw_clips_by_name: Dict[str, Tuple[int, bytes, str]] = {}
    raw_clips_by_short: Dict[str, Tuple[int, bytes, str]] = {}
    raw_clips_by_instance: Dict[int, Tuple[int, bytes, str]] = {}
    stbl_all: Dict[int, str] = {}
    raw_xmls: List[bytes] = []

    def _fnv1_64(s: str) -> int:
        h = 0xCBF29CE484222325
        for b in s.lower().encode("utf-8"):
            h = ((h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF) ^ b
        return h

    for pf in pkg_files:
        if cancel_event is not None and cancel_event.is_set():
            import convert_ostim as _co
            raise _co.ConversionCancelled("Conversion cancelled by user")
        try:
            resources = read_dbpf_package(pf)
        except Exception as exc:
            log(f"[Sims4-WW] Warning: skipping unreadable/non-DBPF package '{os.path.basename(pf)}': {exc}")
            continue
        for res in resources:
            if res.res_type == TYPE_STBL:
                stbl_all.update(parse_stbl(res.data))
            elif res.res_type == TYPE_SNIPPET_XML:
                raw_xmls.append(res.data)
            elif res.res_type == TYPE_CLIP:
                cname = extract_s4_clip_name(res.data) or f"clip_{res.instance:016x}"
                entry = (res.instance, res.data, cname)
                raw_clips_by_instance[res.instance] = entry
                if cname:
                    raw_clips_by_name[cname.lower()] = entry
                    raw_clips_by_short[cname.split(":")[-1].lower()] = entry

    ww_anims: List[WWAnimDef] = []
    for xb in raw_xmls:
        ww_anims.extend(parse_ww_xml(xb, stbl_all))

    # Fallback: clip-only `.package` without WW XML -> export each clip as 1P scene
    if not ww_anims and raw_clips_by_name:
        log(f"[Sims4-WW] No WW XML found; exporting {len(raw_clips_by_name)} standalone CLIPs as 1P scenes.")
        for _key, (_inst, _raw, orig_name) in sorted(raw_clips_by_name.items()):
            short = orig_name.split(":")[-1]
            ww_anims.append(
                WWAnimDef(
                    display_name=short,
                    author=pack_name,
                    category="TEASING",
                    locations=["FLOOR"],
                    tags=["sims4"],
                    loops=1,
                    actors=[WWActorDef(0, orig_name, "TEASING", "BOTH", "NONE", [])],
                )
            )

    if max_scenes is not None and max_scenes > 0:
        ww_anims = ww_anims[:max_scenes]

    log(f"[Sims4-WW] Pack '{pack_name}': {len(pkg_files)} .package(s), {len(raw_clips_by_name)} CLIPs, {len(ww_anims)} WW scenes.")

    # Pre-resolve actor raw CLIP bytes and assign deterministic unique scene IDs upfront
    pack_prefix = rt.sanitize_id(pack_name, "ww").lower()
    used_scene_ids: set[str] = set()
    work_items: List[Tuple[int, str, WWAnimDef, List[Tuple[int, bytes]]]] = []
    skipped = 0
    for anim_idx, anim in enumerate(ww_anims):
        raw_actor_clips: List[Tuple[int, bytes]] = []
        missing = False
        for ac in anim.actors:
            key = ac.clip_name.lower()
            short_key = key.split(":")[-1]
            entry = (
                raw_clips_by_name.get(key)
                or raw_clips_by_short.get(short_key)
                or raw_clips_by_instance.get(_fnv1_64(key))
                or raw_clips_by_instance.get(_fnv1_64(key) | (1 << 63))
                or raw_clips_by_instance.get(_fnv1_64(short_key))
                or raw_clips_by_instance.get(_fnv1_64(short_key) | (1 << 63))
            )
            if entry is None:
                missing = True
                break
            raw_actor_clips.append((entry[0], entry[1]))
        if missing:
            skipped += 1
            continue
        base_id = rt.sanitize_id(f"{pack_prefix}_{anim.display_name}", f"{pack_prefix}_{anim_idx}").lower()
        scene_id = base_id
        dup = 2
        while scene_id in used_scene_ids:
            scene_id = f"{base_id}_{dup}"
            dup += 1
        used_scene_ids.add(scene_id)
        work_items.append((len(work_items), scene_id, anim, raw_actor_clips))

    total_scenes = len(work_items)
    t_loop = _time.perf_counter()
    done_count = 0
    last_log_bucket = 0
    all_results: List[Tuple[int, str, Dict[str, Any], Dict[str, Dict[str, Any]]]] = []
    pkg_warnings_emitted = 0

    def _on_batch_done(
        batch_res: List[Tuple[int, str, Dict[str, Any], Dict[str, Dict[str, Any]]]],
        batch_skip: int,
        batch_n: int,
        batch_warns: Sequence[str] = (),
    ) -> None:
        nonlocal done_count, last_log_bucket, skipped, pkg_warnings_emitted
        for wm in batch_warns:
            if pkg_warnings_emitted < _MAX_CODEC_WARNINGS * 2:
                log(wm)
                pkg_warnings_emitted += 1
        all_results.extend(batch_res)
        skipped += batch_skip
        done_count += batch_n
        now_t = _time.perf_counter()
        if progress_cb is not None:
            progress_cb(done_count, max(1, total_scenes), f"[WW] {pack_name}: {done_count:,} / {total_scenes:,} scenes...")
        bucket = done_count // 250
        if bucket > last_log_bucket and done_count < total_scenes:
            last_log_bucket = bucket
            rate = done_count / max(now_t - t_loop, 0.01)
            log(f"[Sims4-WW]   Progress: {done_count:,}/{total_scenes:,} scenes ({rate:.1f} scenes/s)...")

    if progress_cb is not None and total_scenes > 0:
        progress_cb(0, total_scenes, f"[WW] {pack_name}: 0 / {total_scenes:,} scenes...")

    # Chunk into batches and run across all CPU cores (ProcessPoolExecutor, zero GIL)
    cpu_n = os.cpu_count() or 4
    max_workers = min(8, max(2, cpu_n))
    batch_size = max(8, min(32, (total_scenes + max_workers * 4 - 1) // (max_workers * 4))) if total_scenes > 0 else 1
    batches = [work_items[i:i + batch_size] for i in range(0, total_scenes, batch_size)]

    ran_parallel = False
    if total_scenes >= 24 and len(batches) >= 2:
        try:
            with ProcessPoolExecutor(max_workers=max_workers) as pool:
                fut_to_n = {
                    pool.submit(_ww_convert_batch, (b, anim_dir, pack_name, fps, valid_actions)): len(b)
                    for b in batches
                }
                for fut in as_completed(fut_to_n):
                    if cancel_event is not None and cancel_event.is_set():
                        for f_rem in fut_to_n:
                            f_rem.cancel()
                        import convert_ostim as _co
                        raise _co.ConversionCancelled("Conversion cancelled by user")
                    b_res, b_skip, b_warns = fut.result()
                    _on_batch_done(b_res, b_skip, fut_to_n[fut], b_warns)
            ran_parallel = True
        except (RuntimeError, OSError, BrokenPipeError) as exc:
            log(f"[Sims4-WW] Parallel worker fallback to single-process ({exc})")
            all_results.clear()
            done_count = 0
            last_log_bucket = 0

    if not ran_parallel:
        for b in batches:
            if cancel_event is not None and cancel_event.is_set():
                import convert_ostim as _co
                raise _co.ConversionCancelled("Conversion cancelled by user")
            b_res, b_skip, b_warns = _ww_convert_batch((b, anim_dir, pack_name, fps, valid_actions))
            _on_batch_done(b_res, b_skip, len(b), b_warns)

    all_results.sort(key=lambda x: x[0])
    new_manifest_clips: Dict[str, Dict[str, Any]] = {}
    generated_scenes: List[Tuple[str, Dict[str, Any]]] = []
    scene_anims: List[WWAnimDef] = []
    order_to_anim = {oit[0]: oit[2] for oit in work_items}
    for oidx, sid, sobj, lclips in all_results:
        generated_scenes.append((sid, sobj))
        scene_anims.append(order_to_anim[oidx])
        new_manifest_clips.update(lclips)

    # Role-aware stage mapping + Next/Prev linking:
    #   1. Strictly partition by (actor_count, furniture, role_bucket) so MF NEVER jumps to MM/FF.
    #   2. Map explicit WickedWhims `animation_stage_name` -> `animation_next_stages` graphs first
    #      (priority 1 forward / priority 3 back, plus `autoTransitions.climax` for CLIMAX targets).
    #   3. Auto-detect numbered series (e.g. "Nature Walk 1: ...", "Couch_Bangin_Stage_2_Doggy")
    #      and keep series/chains contiguous in ascending stage order.
    #   4. Fill fallback Next (priority 5) / Prev (priority 10) inside the same role & furniture group.
    def _role_bucket_sc(sobj: Dict[str, Any]) -> str:
        actors = sobj.get("actors") or []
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
            if n_m >= 2:
                return "mmf"
            return "mff"
        return f"{n_act}p"

    _SERIES_RE = re.compile(
        r"^(?P<base>.+?)[\s_-]+(?:(?:stage|part|pt\.?|phase|step|set|p)[\s_-]*)?(?P<num>\d{1,2})(?:\s*[:\-–_\(].*)?$",
        re.IGNORECASE,
    )
    _CAT_ORDER = {
        "TEASING": 0,
        "HANDJOB": 1,
        "FOOTJOB": 1,
        "ORALJOB": 2,
        "VAGINAL": 3,
        "ANAL": 3,
        "CLIMAX": 4,
    }

    def _parse_series(display_name: str) -> Optional[Tuple[str, int]]:
        m = _SERIES_RE.match(display_name.strip())
        if not m:
            return None
        base = re.sub(r"[\s_-]+", " ", m.group("base")).strip().lower()
        if len(base) < 3:
            return None
        return base, int(m.group("num"))

    def _add_nav_unique(sobj: Dict[str, Any], dst_sid: str, desc: str, prio: int) -> None:
        navs = sobj.setdefault("navigations", [])
        dst_low = dst_sid.lower()
        for nv in navs:
            if str(nv.get("destination", "")).lower() == dst_low:
                if prio < int(nv.get("priority", 0)):
                    nv["priority"] = prio
                    nv["description"] = desc
                return
        navs.append({"destination": dst_sid, "description": desc, "priority": prio})

    def _wire_climax_autotrans(src_obj: Dict[str, Any], climax_sid: str) -> None:
        actors = src_obj.get("actors") or []
        if not actors:
            return
        emitter = 0
        for ai, a in enumerate(actors):
            if str(a.get("intendedSex", "")).lower() == "male":
                emitter = ai
                break
        at = actors[emitter].setdefault("autoTransitions", {})
        if "climax" not in at:
            at["climax"] = climax_sid

    scene_group_key: List[Tuple[int, str, str]] = [
        (len(sobj["actors"]), str(sobj.get("furniture", "")).strip().lower(), _role_bucket_sc(sobj))
        for _sid, sobj in generated_scenes
    ]

    # Lookup by explicit WW stage_name and display_name for `animation_next_stages` resolution
    by_stage_key: Dict[str, List[int]] = {}
    for gi, an in enumerate(scene_anims):
        if an.stage_name:
            by_stage_key.setdefault(an.stage_name.strip().lower(), []).append(gi)
        if an.display_name:
            by_stage_key.setdefault(an.display_name.strip().lower(), []).append(gi)

    # 1. Explicit WW stage graph edges (`animation_next_stages`)
    explicit_next: Dict[int, List[int]] = {}
    for gi, an in enumerate(scene_anims):
        if not an.next_stages:
            continue
        g_key = scene_group_key[gi]
        for target_ref in an.next_stages:
            cands = by_stage_key.get(target_ref.strip().lower(), [])
            if not cands:
                continue
            # Prefer exact same (actor_count, furniture, role), else same (actor_count, role)
            same_full = [ci for ci in cands if ci != gi and scene_group_key[ci] == g_key]
            same_role = [ci for ci in cands if ci != gi and scene_group_key[ci][0] == g_key[0] and scene_group_key[ci][2] == g_key[2]]
            picked = same_full or same_role
            for ti in picked[:3]:
                explicit_next.setdefault(gi, []).append(ti)
                dst_sid, dst_obj = generated_scenes[ti]
                src_sid, src_obj = generated_scenes[gi]
                _add_nav_unique(src_obj, dst_sid, f"Stage -> {dst_obj['name']}", 1)
                _add_nav_unique(dst_obj, src_sid, f"Prev Stage: {src_obj['name']}", 3)
                if scene_anims[ti].category == "CLIMAX" and scene_anims[gi].category != "CLIMAX":
                    _wire_climax_autotrans(src_obj, dst_sid)

    # 2. Group strictly by (actor_count, furniture, role_bucket), order series/chains contiguously, and wire series + Next/Prev
    groups: Dict[Tuple[int, str, str], List[int]] = {}
    for idx, g_key in enumerate(scene_group_key):
        groups.setdefault(g_key, []).append(idx)

    reordered_indices: List[int] = []
    for g_key, idxs in groups.items():
        idx_set = set(idxs)
        # Build numbered series inside this group
        series_map: Dict[str, List[Tuple[int, int, int]]] = {}
        for gi in idxs:
            ser = _parse_series(scene_anims[gi].display_name)
            if ser is not None:
                sbase, snum = ser
                cat_rk = _CAT_ORDER.get(scene_anims[gi].category, 2)
                series_map.setdefault(sbase, []).append((snum, cat_rk, gi))

        # Keep only true multi-stage series (>=2 scenes or >=2 distinct stage numbers)
        in_series: Dict[int, str] = {}
        series_ordered: Dict[str, List[int]] = {}
        for sbase, items_s in series_map.items():
            if len(items_s) >= 2:
                items_s.sort(key=lambda t: (t[0], t[1], t[2]))
                ordered_g = [t[2] for t in items_s]
                series_ordered[sbase] = ordered_g
                for gi in ordered_g:
                    in_series[gi] = sbase
                # Wire stage transitions between consecutive distinct stage numbers when no explicit WW next_stages exists
                by_num: Dict[int, List[int]] = {}
                for snum, _cr, gi in items_s:
                    by_num.setdefault(snum, []).append(gi)
                nums_sorted = sorted(by_num.keys())
                for ni in range(len(nums_sorted) - 1):
                    cur_list = by_num[nums_sorted[ni]]
                    nxt_list = by_num[nums_sorted[ni + 1]]
                    for gi in cur_list:
                        if gi in explicit_next:
                            continue
                        for ti in nxt_list[:2]:
                            dst_sid, dst_obj = generated_scenes[ti]
                            src_sid, src_obj = generated_scenes[gi]
                            _add_nav_unique(src_obj, dst_sid, f"Stage -> {dst_obj['name']}", 1)
                            _add_nav_unique(dst_obj, src_sid, f"Prev Stage: {src_obj['name']}", 3)
                            if scene_anims[ti].category == "CLIMAX" and scene_anims[gi].category != "CLIMAX":
                                _wire_climax_autotrans(src_obj, dst_sid)

        # Build clean contiguous ordering for this group:
        #   follow explicit WW chains, then contiguous numbered series, preserving pack appearance order
        visited_g: set[int] = set()
        ordered_group: List[int] = []
        for gi in idxs:
            if gi in visited_g:
                continue
            if gi in in_series:
                for sg in series_ordered[in_series[gi]]:
                    if sg not in visited_g:
                        visited_g.add(sg)
                        ordered_group.append(sg)
            else:
                # Follow explicit chain forward from gi if any
                cur = gi
                while cur is not None and cur in idx_set and cur not in visited_g:
                    visited_g.add(cur)
                    ordered_group.append(cur)
                    nxts = [t for t in explicit_next.get(cur, []) if t in idx_set and t not in visited_g]
                    cur = nxts[0] if nxts else None

        reordered_indices.extend(ordered_group)
        if len(ordered_group) >= 2:
            for pos_i, gi in enumerate(ordered_group):
                nxt = generated_scenes[ordered_group[(pos_i + 1) % len(ordered_group)]]
                prv = generated_scenes[ordered_group[(pos_i - 1) % len(ordered_group)]]
                _add_nav_unique(generated_scenes[gi][1], nxt[0], f"Next: {nxt[1]['name']}", 5)
                if len(ordered_group) > 2:
                    _add_nav_unique(generated_scenes[gi][1], prv[0], f"Prev: {prv[1]['name']}", 10)

    if len(reordered_indices) == len(generated_scenes):
        generated_scenes = [generated_scenes[i] for i in reordered_indices]

    manifest_path = rt.merge_manifest_animations(out_dir_abs, new_manifest_clips)
    hub_info = rt.write_pack_scenes_and_hubs(
        out_dir_abs,
        pack_name,
        generated_scenes,
        link_to_ostim_hubs=link_to_hubs,
    )

    if bake_contacts_after:
        import bake_contacts as bc
        log("[Sims4-WW] Re-baking data/contact_tracks.bin...")
        bc.bake_dist(out_dir_abs, log=log)

    summary = {
        "pack_name": pack_name,
        "packages": len(pkg_files),
        "clips_written": len(new_manifest_clips),
        "scenes_written": len(generated_scenes),
        "scenes_skipped": skipped,
        "hubs_written": hub_info["hubs_written"],
        "manifest_path": manifest_path,
    }
    log(
        f"[Sims4-WW] Done: {summary['scenes_written']} scenes, {summary['clips_written']} .oanim clips "
        f"(skipped={skipped}), hubs={summary['hubs_written']}"
    )
    return summary


def main() -> None:
    ap = argparse.ArgumentParser(description="Convert Sims 4 WickedWhims .package files to OStimGTA.")
    ap.add_argument("inputs", nargs="+", help="One or more .package files or folders containing .package files")
    ap.add_argument("--out-dir", default=r"z:\PycharmProjects\GTA-mods\mod_OStim_GTA\dist\OStimGTA", help="OStimGTA output directory")
    ap.add_argument("--pack-name", default=None, help="OStim modpack name (default: derived from package filename)")
    ap.add_argument("--fps", type=float, default=ow.OANIM_TARGET_FPS, help="Target bake FPS (default: 30)")
    ap.add_argument("--max-scenes", type=int, default=None, help="Optional cap on scenes converted (for quick testing)")
    ap.add_argument("--no-hubs", action="store_true", help="Do not create or link hub JSONs")
    ap.add_argument("--bake-contacts", action="store_true", help="Re-bake data/contact_tracks.bin after conversion")
    args = ap.parse_args()

    convert_ww_packages(
        args.inputs,
        args.out_dir,
        pack_name=args.pack_name,
        fps=args.fps,
        max_scenes=args.max_scenes,
        link_to_hubs=not args.no_hubs,
        bake_contacts_after=args.bake_contacts,
    )


if __name__ == "__main__":
    main()
