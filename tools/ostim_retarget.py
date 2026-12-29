#!/usr/bin/env python3
"""Shared anatomical retargeting & OStimGTA pack assembly utilities.

Used by external animation format converters (`tools/convert_sims4_ww.py` and
`tools/convert_vam.py`) to convert arbitrary humanoid skeletons (Sims 4, VaM
Timeline / DAZ Genesis 2, BVH) into canonical OStimGTA `.oanim` v2 clips and
scene JSONs with zero rest-pose discrepancy against `src/skeleton_engine.h`.

Coordinate convention (OStimGTA character space):
  - Right-handed meters: +X = Right, +Y = Forward, +Z = Up, ground at Z = 0.
  - `qDelta[slot]` maps canonical Skyrim standing bind orientation (OStim1PStandingM_0.hkx,
    L/R symmetrized, which `src/skeleton_engine.h` aligns GTA VI's `e.qBindObj` to) into
    the animated pose orientation:
        R_delta = M_pose_ostim @ M_sky_bind^T
"""

from __future__ import annotations

import json
import os
import re
import sys
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

import numpy as np

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import oanim_writer as ow  # noqa: E402

# ---------------------------------------------------------------------------
# Canonical 56-slot bone IDs (must match `src/oanim.h` & `tools/convert_ostim.py`)
# ---------------------------------------------------------------------------

SLOT_PELVIS = 0
SLOT_SPINE0 = 1
SLOT_SPINE1 = 2
SLOT_SPINE2 = 3
SLOT_NECK = 4
SLOT_HEAD = 5
SLOT_L_CLAVICLE = 6
SLOT_L_UPPERARM = 7
SLOT_L_FOREARM = 8
SLOT_L_HAND = 9
SLOT_R_CLAVICLE = 10
SLOT_R_UPPERARM = 11
SLOT_R_FOREARM = 12
SLOT_R_HAND = 13
SLOT_L_THIGH = 14
SLOT_L_CALF = 15
SLOT_L_FOOT = 16
SLOT_L_TOE0 = 17
SLOT_R_THIGH = 18
SLOT_R_CALF = 19
SLOT_R_FOOT = 20
SLOT_R_TOE0 = 21
# 22..36: Left fingers (Thumb 0..2, Index 0..2, Mid 0..2, Ring 0..2, Pinky 0..2)
# 37..51: Right fingers
SLOT_L_BREAST = 52
SLOT_R_BREAST = 53
SLOT_L_BUTT = 54
SLOT_R_BUTT = 55

# Exact Skyrim rest offsets (meters, +X Right, +Y Forward, +Z Up) from `audit_animations.py` / `skeleton_engine.h`
K_SKY_REST_SPINE0_OFF = np.array([-0.000045, -0.074837, +0.054192], dtype=np.float64)


# ---------------------------------------------------------------------------
# Vector & Quaternion Math (all quaternions in xyzw convention)
# ---------------------------------------------------------------------------

def unit_vec(v: np.ndarray, fallback: Sequence[float] = (0.0, 0.0, 1.0)) -> np.ndarray:
    arr = np.asarray(v, dtype=np.float64)
    n = np.linalg.norm(arr, axis=-1, keepdims=True)
    fb = np.broadcast_to(np.asarray(fallback, dtype=np.float64), arr.shape)
    safe = np.where(n > 1e-8, n, 1.0)
    return np.where(n > 1e-8, arr / safe, fb)


def qmul(q1: np.ndarray, q2: np.ndarray) -> np.ndarray:
    """Hamilton product for xyzw quaternions, supports broadcasting."""
    x1, y1, z1, w1 = q1[..., 0], q1[..., 1], q1[..., 2], q1[..., 3]
    x2, y2, z2, w2 = q2[..., 0], q2[..., 1], q2[..., 2], q2[..., 3]
    return np.stack(
        [
            w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2,
            w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
            w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2,
            w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2,
        ],
        axis=-1,
    )


def qconj(q: np.ndarray) -> np.ndarray:
    out = np.array(q, dtype=np.float64, copy=True)
    out[..., :3] *= -1.0
    return out


def qrot(q: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Rotate 3D vector(s) v by unit xyzw quaternion(s) q (inline cross, avoids np.cross overhead)."""
    qx, qy, qz, qw = q[..., 0], q[..., 1], q[..., 2], q[..., 3]
    vx, vy, vz = v[..., 0], v[..., 1], v[..., 2]
    tx = 2.0 * (qy * vz - qz * vy)
    ty = 2.0 * (qz * vx - qx * vz)
    tz = 2.0 * (qx * vy - qy * vx)
    out = np.empty_like(v, dtype=np.float64)
    out[..., 0] = vx + qw * tx + (qy * tz - qz * ty)
    out[..., 1] = vy + qw * ty + (qz * tx - qx * tz)
    out[..., 2] = vz + qw * tz + (qx * ty - qy * tx)
    return out


def quats_to_rotmats(q_xyzw: np.ndarray) -> np.ndarray:
    """Convert xyzw unit quaternions (..., 4) to (..., 3, 3) rotation matrices."""
    q = ow.normalize_quats(np.asarray(q_xyzw, dtype=np.float64))
    x = q[..., 0]
    y = q[..., 1]
    z = q[..., 2]
    w = q[..., 3]
    xx, yy, zz = x * x, y * y, z * z
    xy, xz, yz = x * y, x * z, y * z
    wx, wy, wz = w * x, w * y, w * z

    R = np.empty(q.shape[:-1] + (3, 3), dtype=np.float64)
    R[..., 0, 0] = 1.0 - 2.0 * (yy + zz)
    R[..., 0, 1] = 2.0 * (xy - wz)
    R[..., 0, 2] = 2.0 * (xz + wy)
    R[..., 1, 0] = 2.0 * (xy + wz)
    R[..., 1, 1] = 1.0 - 2.0 * (xx + zz)
    R[..., 1, 2] = 2.0 * (yz - wx)
    R[..., 2, 0] = 2.0 * (xz - wy)
    R[..., 2, 1] = 2.0 * (yz + wx)
    R[..., 2, 2] = 1.0 - 2.0 * (xx + yy)
    return R


def rotmats_to_quats(mats: np.ndarray) -> np.ndarray:
    """Convert (..., 3, 3) SO(3) rotation matrices to xyzw unit quaternions (..., 4).

    Uses vectorized Shepperd's 4-branch method (numerically stable everywhere,
    including near 180-degree rotations, with zero SciPy dependency).
    """
    arr = np.asarray(mats, dtype=np.float64)
    orig = arr.shape[:-2]
    m = arr.reshape(-1, 3, 3)
    m00, m01, m02 = m[:, 0, 0], m[:, 0, 1], m[:, 0, 2]
    m10, m11, m12 = m[:, 1, 0], m[:, 1, 1], m[:, 1, 2]
    m20, m21, m22 = m[:, 2, 0], m[:, 2, 1], m[:, 2, 2]

    # Four Shepperd discriminants: their sum is 0, so max >= 0 and 1 + max >= 1.0
    d0 = m00 + m11 + m22
    d1 = m00 - m11 - m22
    d2 = m11 - m00 - m22
    d3 = m22 - m00 - m11

    s0 = 2.0 * np.sqrt(np.maximum(1.0 + d0, 1e-12))
    q0 = np.stack([(m21 - m12) / s0, (m02 - m20) / s0, (m10 - m01) / s0, 0.25 * s0], axis=-1)

    s1 = 2.0 * np.sqrt(np.maximum(1.0 + d1, 1e-12))
    q1 = np.stack([0.25 * s1, (m01 + m10) / s1, (m02 + m20) / s1, (m21 - m12) / s1], axis=-1)

    s2 = 2.0 * np.sqrt(np.maximum(1.0 + d2, 1e-12))
    q2 = np.stack([(m01 + m10) / s2, 0.25 * s2, (m12 + m21) / s2, (m02 - m20) / s2], axis=-1)

    s3 = 2.0 * np.sqrt(np.maximum(1.0 + d3, 1e-12))
    q3 = np.stack([(m02 + m20) / s3, (m12 + m21) / s3, 0.25 * s3, (m10 - m01) / s3], axis=-1)

    branch = np.argmax(np.stack([d0, d1, d2, d3], axis=-1), axis=-1)
    q_all = np.stack([q0, q1, q2, q3], axis=1)  # (N, 4, 4)
    q = q_all[np.arange(m.shape[0]), branch]
    return ow.normalize_quats(q.reshape(*orig, 4))


def euler_to_rotmats(order: str, angles: np.ndarray, degrees: bool = True) -> np.ndarray:
    """Convert Euler / Tait-Bryan angles to (..., 3, 3) rotation matrices.

    Matches ``scipy.spatial.transform.Rotation.from_euler(order, angles, degrees).as_matrix()``:
      - Uppercase sequence (e.g. ``'ZXY'``, ``'ZYX'``): intrinsic rotations
        ``R(axis_0, a_0) @ R(axis_1, a_1) @ ...``
      - Lowercase sequence (e.g. ``'zxy'``): extrinsic rotations
        ``... @ R(axis_1, a_1) @ R(axis_0, a_0)``
    """
    if not order:
        raise ValueError("Euler order must be non-empty")
    intrinsic = order[0].isupper()
    if intrinsic and not all(c.isupper() for c in order):
        raise ValueError(f"Mixed intrinsic/extrinsic Euler order: {order!r}")
    if (not intrinsic) and not all(c.islower() for c in order):
        raise ValueError(f"Mixed intrinsic/extrinsic Euler order: {order!r}")

    ang = np.asarray(angles, dtype=np.float64)
    if len(order) == 1 and (ang.ndim == 0 or ang.shape[-1] != 1):
        ang = ang[..., None]
    if ang.shape[-1] != len(order):
        raise ValueError(f"Expected last axis {len(order)} for order {order!r}, got shape {ang.shape}")
    if degrees:
        ang = np.deg2rad(ang)

    batch_shape = ang.shape[:-1]
    res: Optional[np.ndarray] = None
    for idx, ch in enumerate(order):
        ax = ch.upper()
        c = np.cos(ang[..., idx])
        s = np.sin(ang[..., idx])
        R = np.zeros(batch_shape + (3, 3), dtype=np.float64)
        if ax == "X":
            R[..., 0, 0] = 1.0
            R[..., 1, 1] = c
            R[..., 1, 2] = -s
            R[..., 2, 1] = s
            R[..., 2, 2] = c
        elif ax == "Y":
            R[..., 0, 0] = c
            R[..., 0, 2] = s
            R[..., 1, 1] = 1.0
            R[..., 2, 0] = -s
            R[..., 2, 2] = c
        elif ax == "Z":
            R[..., 0, 0] = c
            R[..., 0, 1] = -s
            R[..., 1, 0] = s
            R[..., 1, 1] = c
            R[..., 2, 2] = 1.0
        else:
            raise ValueError(f"Invalid Euler axis {ch!r} in {order!r}")

        if res is None:
            res = R
        elif intrinsic:
            res = res @ R
        else:
            res = R @ res
    assert res is not None
    return res


def two_vec_frame(primary: np.ndarray, secondary: np.ndarray) -> np.ndarray:
    """Build right-handed orthonormal 3x3 basis [e1, e2, e3] from primary & secondary vectors.

    Columns:
      e1 = normalize(primary)
      e2 = normalize(secondary - dot(secondary, e1) * e1)
      e3 = e1 x e2
    Supports both single vectors (3,) and batches (..., 3).
    """
    e1 = unit_vec(primary, (0.0, 0.0, 1.0))
    sec = np.asarray(secondary, dtype=np.float64)
    if sec.ndim < e1.ndim:
        sec = np.broadcast_to(sec, e1.shape)
    proj = sec - np.sum(sec * e1, axis=-1, keepdims=True) * e1
    proj_n = np.linalg.norm(proj, axis=-1, keepdims=True)

    # Degenerate fallback orthogonal to e1
    alt_x = np.zeros_like(e1)
    alt_x[..., 0] = 1.0
    alt_y = np.zeros_like(e1)
    alt_y[..., 1] = 1.0
    alt = np.where(np.abs(e1[..., 0:1]) > 0.9, alt_y, alt_x)
    alt_proj = alt - np.sum(alt * e1, axis=-1, keepdims=True) * e1

    e2_raw = np.where(proj_n > 1e-6, proj, alt_proj)
    e2 = unit_vec(e2_raw, (0.0, 1.0, 0.0))
    e3 = np.cross(e1, e2)
    return np.stack([e1, e2, e3], axis=-1)


def minimal_swing_rotmat(v_from: np.ndarray, v_to: np.ndarray) -> np.ndarray:
    """Minimal-angle SO(3) rotation matrix mapping unit vector v_from -> v_to (batch-safe)."""
    a = unit_vec(v_from, (0.0, 0.0, 1.0))
    b = unit_vec(v_to, (0.0, 0.0, 1.0))
    c = np.clip(np.sum(a * b, axis=-1), -1.0, 1.0)
    v = np.cross(a, b)
    s2 = np.sum(v * v, axis=-1)

    orig = a.shape[:-1]
    a_f = a.reshape(-1, 3)
    v_f = v.reshape(-1, 3)
    c_f = c.reshape(-1)
    s2_f = s2.reshape(-1)
    out = np.broadcast_to(np.eye(3, dtype=np.float64), (a_f.shape[0], 3, 3)).copy()

    for i in range(a_f.shape[0]):
        ci = float(c_f[i])
        if ci > 0.999999:
            continue
        if ci < -0.999999:
            ortho = np.array([1.0, 0.0, 0.0]) if abs(a_f[i, 0]) <= 0.9 else np.array([0.0, 1.0, 0.0])
            axis = np.cross(a_f[i], ortho)
            axis /= max(float(np.linalg.norm(axis)), 1e-9)
            out[i] = 2.0 * np.outer(axis, axis) - np.eye(3, dtype=np.float64)
        else:
            vx, vy, vz = v_f[i]
            K = np.array([[0.0, -vz, vy], [vz, 0.0, -vx], [-vy, vx, 0.0]], dtype=np.float64)
            out[i] = np.eye(3, dtype=np.float64) + K + (K @ K) * ((1.0 - ci) / max(float(s2_f[i]), 1e-12))
    return out.reshape(*orig, 3, 3)


def slerp_quat_pair(q1: np.ndarray, q2: np.ndarray, t: Any) -> np.ndarray:
    """Fast vectorized SLERP between two xyzw quaternion arrays (..., 4) at weight t (scalar or array)."""
    q1 = ow.normalize_quats(q1)
    q2 = ow.normalize_quats(q2)
    t_arr = np.asarray(t, dtype=np.float64)
    if t_arr.ndim > 0 and t_arr.shape == q1.shape[:-1]:
        t_arr = t_arr[..., None]
    dot = np.sum(q1 * q2, axis=-1, keepdims=True)
    q2 = np.where(dot < 0.0, -q2, q2)
    dot = np.clip(np.abs(dot), 0.0, 1.0)
    theta = np.arccos(dot)
    sin_t = np.sin(theta)
    near = sin_t < 1e-5
    w1 = np.where(near, 1.0 - t_arr, np.sin((1.0 - t_arr) * theta) / np.where(near, 1.0, sin_t))
    w2 = np.where(near, t_arr, np.sin(t_arr * theta) / np.where(near, 1.0, sin_t))
    return ow.normalize_quats(w1 * q1 + w2 * q2)


def resample_vec3_track(key_times: np.ndarray, key_vals: np.ndarray, sample_times: np.ndarray) -> np.ndarray:
    """Piecewise-linear resample of (K, 3) track onto (F,) sample_times."""
    k_len = len(key_times)
    if k_len == 0:
        return np.zeros((len(sample_times), 3), dtype=np.float64)
    if k_len == 1:
        return np.broadcast_to(key_vals[0], (len(sample_times), 3)).copy()
    if (np.diff(key_times) > 1e-7).all():
        kt, kv = key_times, key_vals
    else:
        order = np.argsort(key_times, kind="stable")
        kt = key_times[order]
        kv = key_vals[order]
        keep = np.concatenate([[True], np.diff(kt) > 1e-7])
        kt = kt[keep]
        kv = kv[keep]
        if len(kt) == 1:
            return np.broadcast_to(kv[0], (len(sample_times), 3)).copy()
    out = np.empty((len(sample_times), 3), dtype=np.float64)
    for c in range(3):
        out[:, c] = np.interp(sample_times, kt, kv[:, c])
    return out


def resample_quat_track(key_times: np.ndarray, key_quats: np.ndarray, sample_times: np.ndarray) -> np.ndarray:
    """Piecewise-SLERP resample of (K, 4) xyzw quaternion track onto (F,) sample_times."""
    k_len = len(key_times)
    if k_len == 0:
        out = np.zeros((len(sample_times), 4), dtype=np.float64)
        out[:, 3] = 1.0
        return out
    q_norm = ow.normalize_quats(key_quats)
    if k_len == 1:
        return np.broadcast_to(q_norm[0], (len(sample_times), 4)).copy()
    if (np.diff(key_times) > 1e-7).all():
        kt = key_times
        kq = ow.enforce_hemisphere_continuity(q_norm)
    else:
        order = np.argsort(key_times, kind="stable")
        kt = key_times[order]
        kq = q_norm[order]
        keep = np.concatenate([[True], np.diff(kt) > 1e-7])
        kt = kt[keep]
        kq = ow.enforce_hemisphere_continuity(kq[keep])
        if len(kt) == 1:
            return np.broadcast_to(kq[0], (len(sample_times), 4)).copy()
    clamped = np.clip(sample_times, float(kt[0]), float(kt[-1]))
    idx_hi = np.clip(np.searchsorted(kt, clamped, side="right"), 1, len(kt) - 1)
    idx_lo = idx_hi - 1
    dt = kt[idx_hi] - kt[idx_lo]
    alpha = np.where(dt > 1e-12, (clamped - kt[idx_lo]) / np.where(dt > 1e-12, dt, 1.0), 0.0)
    alpha = np.clip(alpha, 0.0, 1.0)
    out = slerp_quat_pair(kq[idx_lo], kq[idx_hi], alpha)
    return ow.enforce_hemisphere_continuity(out)


def compute_spine0_off(q_pelvis: np.ndarray, q_spine0: np.ndarray) -> np.ndarray:
    """Compute exact rotation-only spine0Off matching `skeleton_engine.h::guessSpine0Off`."""
    q_com = slerp_quat_pair(q_pelvis, q_spine0, 0.5)
    rest = np.broadcast_to(K_SKY_REST_SPINE0_OFF, q_pelvis.shape[:-1] + (3,))
    return qrot(q_com, rest)


def analytical_two_bone_ik(
    p_root: np.ndarray,
    p_target: np.ndarray,
    len_upper: float,
    len_lower: float,
    pole_hint: np.ndarray,
) -> np.ndarray:
    """Exact analytical 2-bone IK returning the mid-joint (knee/elbow) world position.

    `pole_hint` is a world-space direction vector (NOT point) pointing toward the desired
    bend direction (e.g., forward for knees, backward/outward for elbows).
    Supports single (3,) or batched (F, 3) inputs.
    """
    pr = np.asarray(p_root, dtype=np.float64)
    pt = np.asarray(p_target, dtype=np.float64)
    ph = np.asarray(pole_hint, dtype=np.float64)

    d_vec = pt - pr
    dist = np.linalg.norm(d_vec, axis=-1, keepdims=True)
    max_reach = (len_upper + len_lower) * 0.999
    min_reach = abs(len_upper - len_lower) + 0.01
    clamped = np.clip(dist, min_reach, max_reach)

    d_hat = unit_vec(d_vec, (0.0, 0.0, -1.0))
    # Law of cosines: distance along d_hat from root to projection of mid-joint
    cos_a = np.clip(
        (len_upper * len_upper + clamped * clamped - len_lower * len_lower) / (2.0 * len_upper * clamped),
        -1.0,
        1.0,
    )
    along = len_upper * cos_a
    perp_mag = len_upper * np.sqrt(np.maximum(0.0, 1.0 - cos_a * cos_a))

    # Project pole_hint orthogonal to d_hat
    pole_perp = ph - np.sum(ph * d_hat, axis=-1, keepdims=True) * d_hat
    pole_hat = unit_vec(pole_perp, (0.0, 1.0, 0.0))

    return pr + d_hat * along + pole_hat * perp_mag


# ---------------------------------------------------------------------------
# Canonical Skyrim Standing Anatomical Rest Bases (56 slots)
# ---------------------------------------------------------------------------
# Each entry M_SKY_BIND[slot] is a 3x3 SO(3) matrix [e1, e2, e3] in OStimGTA
# character space (+X Right, +Y Forward, +Z Up) representing the bone's anatomical
# axes in OStim1PStandingM_0.hkx frame 0 (L/R symmetrized, matching skeleton_engine.h):
#   - Spine/Neck/Head: e1 = along bone (UP), e2 = FORWARD
#   - Pelvis:          e1 = DOWN (0,0,-1),   e2 = FORWARD (0,1,0)
#   - Clavicle:        e1 = along clavicle (outward), e2 = FORWARD
#   - UpperArm:        e1 = along upperarm,  e2 = elbow bend plane (forearm dir)
#   - Forearm:         e1 = along forearm,   e2 = palm spread (Pinky -> Index)
#   - Hand:            e1 = along hand (wrist->mid), e2 = palm inward normal (+X on L, -X on R)
#   - Fingers:         e1 = along phalanx,   e2 = palm inward/curl normal
#   - Thigh/Calf:      e1 = along leg (DOWN), e2 = FORWARD (knee front)
#   - Foot:            e1 = ankle -> toe,    e2 = UP (dorsum normal)
#   - Toe:             e1 = FORWARD,         e2 = UP
#   - Breasts/Butt:    e1 = UP / DOWN,       e2 = FORWARD

def _mirror_x(v: Sequence[float]) -> np.ndarray:
    return np.array([-float(v[0]), float(v[1]), float(v[2])], dtype=np.float64)


def _build_canonical_sky_bind_frames() -> Dict[int, np.ndarray]:
    m: Dict[int, np.ndarray] = {}

    fwd = np.array([0.0, 1.0, 0.0], dtype=np.float64)
    up = np.array([0.0, 0.0, 1.0], dtype=np.float64)
    down = np.array([0.0, 0.0, -1.0], dtype=np.float64)

    # Torso & Head (exact directions from OStim1PStandingM_0.hkx & skeleton_engine.h)
    m[SLOT_PELVIS] = two_vec_frame(down, fwd)
    m[SLOT_SPINE0] = two_vec_frame(np.array([0.0, -0.214246, +0.976779]), fwd)
    m[SLOT_SPINE1] = two_vec_frame(np.array([0.0, -0.086562, +0.996246]), fwd)
    m[SLOT_SPINE2] = two_vec_frame(np.array([0.0, +0.096998, +0.995284]), fwd)
    m[SLOT_NECK] = two_vec_frame(np.array([0.0, +0.252540, +0.967585]), fwd)
    m[SLOT_HEAD] = two_vec_frame(up, fwd)

    # Left & Right Arms (exact constants from `src/skeleton_engine.h` lines 2248-2256 & 2359)
    l_clav = np.array([-0.803036, -0.539857, -0.252362])
    l_uarm = np.array([-0.205190, -0.117731, -0.971615])
    l_farm = np.array([-0.226125, +0.455965, -0.860792])
    l_hand = np.array([-0.131281, +0.258857, -0.956953])
    l_palms = np.array([+0.233422, +0.972265, +0.014668])  # Pinky -> Index (forward)
    l_palm_in = unit_vec(np.cross(l_hand, l_palms))         # inward toward body (+X)

    r_clav = _mirror_x(l_clav)
    r_uarm = _mirror_x(l_uarm)
    r_farm = _mirror_x(l_farm)
    r_hand = _mirror_x(l_hand)
    r_palms = _mirror_x(l_palms)
    r_palm_in = _mirror_x(l_palm_in)                        # inward toward body (-X)

    m[SLOT_L_CLAVICLE] = two_vec_frame(l_clav, fwd)
    m[SLOT_R_CLAVICLE] = two_vec_frame(r_clav, fwd)
    m[SLOT_L_UPPERARM] = two_vec_frame(l_uarm, l_farm)
    m[SLOT_R_UPPERARM] = two_vec_frame(r_uarm, r_farm)
    m[SLOT_L_FOREARM] = two_vec_frame(l_farm, l_palms)
    m[SLOT_R_FOREARM] = two_vec_frame(r_farm, r_palms)
    m[SLOT_L_HAND] = two_vec_frame(l_hand, l_palm_in)
    m[SLOT_R_HAND] = two_vec_frame(r_hand, r_palm_in)

    # Left & Right Legs (exact L/R-symmetrized directions from K_SKY_REST_OFF)
    l_thigh = unit_vec(np.array([-0.048625, +0.088956, -0.994848]))
    l_calf = unit_vec(np.array([-0.099211, -0.192228, -0.976322]))
    l_foot = unit_vec(np.array([-0.063749, +0.821697, -0.566348]))
    l_toe = fwd

    m[SLOT_L_THIGH] = two_vec_frame(l_thigh, fwd)
    m[SLOT_L_CALF] = two_vec_frame(l_calf, fwd)
    m[SLOT_L_FOOT] = two_vec_frame(l_foot, up)
    m[SLOT_L_TOE0] = two_vec_frame(l_toe, up)

    m[SLOT_R_THIGH] = two_vec_frame(_mirror_x(l_thigh), fwd)
    m[SLOT_R_CALF] = two_vec_frame(_mirror_x(l_calf), fwd)
    m[SLOT_R_FOOT] = two_vec_frame(_mirror_x(l_foot), up)
    m[SLOT_R_TOE0] = two_vec_frame(_mirror_x(l_toe), up)

    # Left & Right Fingers (exact OStim1PStandingM_0.hkx directions, symmetrized L -> R)
    l_finger_dirs = [
        # Thumb 0..2
        (np.array([+0.34268, +0.41379, -0.84342]), np.array([+0.13507, -0.00944, -0.99079]), np.array([+0.09393, +0.03484, -0.99497])),
        # Index 0..2
        (np.array([-0.19026, +0.02403, -0.98144]), np.array([+0.21534, -0.17329, -0.96104]), np.array([+0.21640, -0.17341, -0.96078])),
        # Mid 0..2
        (np.array([+0.05391, -0.04433, -0.99756]), np.array([+0.46197, -0.20900, -0.86192]), np.array([+0.55878, -0.24670, -0.79177])),
        # Ring 0..2
        (np.array([+0.15738, -0.02846, -0.98713]), np.array([+0.55581, -0.10558, -0.82458]), np.array([+0.66651, -0.12604, -0.73476])),
        # Pinky 0..2
        (np.array([+0.06575, +0.04459, -0.99684]), np.array([+0.61472, -0.00206, -0.78874]), np.array([+0.72979, -0.01477, -0.68351])),
    ]
    for fi, triple in enumerate(l_finger_dirs):
        for ji, d_l in enumerate(triple):
            sid_l = 22 + fi * 3 + ji
            sid_r = 37 + fi * 3 + ji
            if fi == 0:
                # Thumb bends backward/inward relative to palm spread
                m[sid_l] = two_vec_frame(d_l, -l_palms)
                m[sid_r] = two_vec_frame(_mirror_x(d_l), -r_palms)
            else:
                m[sid_l] = two_vec_frame(d_l, l_palm_in)
                m[sid_r] = two_vec_frame(_mirror_x(d_l), r_palm_in)

    # XPMSSE Breasts & Butt
    m[SLOT_L_BREAST] = two_vec_frame(np.array([0.0, +0.096998, +0.995284]), fwd)
    m[SLOT_R_BREAST] = two_vec_frame(np.array([0.0, +0.096998, +0.995284]), fwd)
    m[SLOT_L_BUTT] = two_vec_frame(down, fwd)
    m[SLOT_R_BUTT] = two_vec_frame(down, fwd)
    return m


M_SKY_BIND: Dict[int, np.ndarray] = _build_canonical_sky_bind_frames()
M_SKY_BIND_T: Dict[int, np.ndarray] = {k: v.T.copy() for k, v in M_SKY_BIND.items()}


# ---------------------------------------------------------------------------
# Group Stage Alignment & OStimGTA Distribution Helpers
# ---------------------------------------------------------------------------

def sanitize_id(text: str, fallback: str = "scene") -> str:
    s = re.sub(r"[^a-zA-Z0-9_]+", "_", text.strip()).strip("_")
    return s or fallback


def align_group_stage(
    pelvis_pos_by_actor: List[np.ndarray],
    support_points_by_actor: Optional[List[np.ndarray]] = None,
    *,
    preserve_near_zero_floor: bool = True,
    target_floor_z: float = 0.0,
) -> Tuple[List[np.ndarray], np.ndarray]:
    """Apply ONE shared XY/Z translation across all actors in a scene.

    Preserves exact inter-actor offsets and heights!
    - Centers median XY across all actors & frames at (0, 0).
    - Shifts Z so the lowest support point rests cleanly at `target_floor_z`
      (or keeps native Z=0 if already within [-0.08m, +0.12m] when `preserve_near_zero_floor=True`).
    """
    if not pelvis_pos_by_actor:
        return [], np.zeros(3, dtype=np.float64)

    all_xy = np.concatenate([p[:, :2] for p in pelvis_pos_by_actor], axis=0)
    xy_med = np.nanmedian(all_xy, axis=0)

    if support_points_by_actor:
        z_samples = np.concatenate([pts[..., 2].reshape(-1) for pts in support_points_by_actor if pts.size > 0])
        z_samples = z_samples[np.isfinite(z_samples)]
        z_min = float(np.percentile(z_samples, 1.0)) if z_samples.size > 0 else 0.0
    else:
        z_min = 0.0

    if preserve_near_zero_floor and -0.08 <= z_min <= 0.12:
        dz = 0.0
    else:
        dz = float(target_floor_z) - z_min

    shift = np.array([-float(xy_med[0]), -float(xy_med[1]), dz], dtype=np.float64)
    shifted = [p + shift[None, :] for p in pelvis_pos_by_actor]
    return shifted, shift


def load_valid_ostim_actions(data_dir: str) -> set[str]:
    actions_dir = os.path.join(data_dir, "actions")
    if not os.path.isdir(actions_dir):
        return set()
    return {
        os.path.splitext(fn)[0].lower()
        for fn in os.listdir(actions_dir)
        if fn.lower().endswith(".json")
    }


def merge_manifest_animations(out_dir: str, new_clips: Dict[str, Dict[str, Any]]) -> str:
    """Merge newly converted `.oanim` entries into `<out_dir>/animations/manifest.json`."""
    anim_dir = os.path.join(out_dir, "animations")
    os.makedirs(anim_dir, exist_ok=True)
    manifest_path = os.path.join(anim_dir, "manifest.json")

    if os.path.isfile(manifest_path):
        with open(manifest_path, "r", encoding="utf-8") as f:
            manifest = json.load(f)
    else:
        manifest = {
            "version": ow.OANIM_VERSION,
            "targetFps": ow.OANIM_TARGET_FPS,
            "skyPelvisHeight": ow.DEFAULT_SKY_PELVIS_HEIGHT_M,
            "animations": {},
        }

    anims = manifest.setdefault("animations", {})
    for stem, meta in new_clips.items():
        anims[stem.lower()] = meta

    manifest["clipCount"] = len(anims)
    with open(manifest_path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
    return manifest_path


def write_pack_scenes_and_hubs(
    out_dir: str,
    pack_name: str,
    scenes: List[Tuple[str, Dict[str, Any]]],
    *,
    link_to_ostim_hubs: bool = True,
) -> Dict[str, Any]:
    """Write scene JSONs to `<out_dir>/data/scenes/<pack_name>/` and create navigation hubs.

    Groups scenes by (actor_count, furniture) so they are immediately reachable both via
    OStim's Search/Pack menu AND via normal hub navigation (`OStim2PStandingApartMF` / `OStim1PStandingF`).
    """
    scenes_root = os.path.join(out_dir, "data", "scenes")
    pack_dir = os.path.join(scenes_root, pack_name)
    os.makedirs(pack_dir, exist_ok=True)

    written = 0
    by_cast_furn_role: Dict[Tuple[int, str, str], List[Tuple[str, Dict[str, Any]]]] = {}

    def _role_bucket(n_act: int, actors: List[Dict[str, Any]]) -> str:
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
        if n_act == 4:
            return "4p"
        return f"{n_act}p"

    for scene_id, scene_obj in scenes:
        scene_obj["modpack"] = pack_name
        actors = scene_obj.get("actors") or []
        n_act = len(actors)
        furn = str(scene_obj.get("furniture") or "").strip().lower()
        if furn in ("none", "ground"):
            furn = ""
        role = _role_bucket(n_act, actors)
        by_cast_furn_role.setdefault((n_act, furn, role), []).append((scene_id, scene_obj))

    # Load available animation stems from manifest so hubs only reference verified idle clips
    manifest_anims: set[str] = set()
    manifest_path = os.path.join(out_dir, "animations", "manifest.json")
    if os.path.isfile(manifest_path):
        try:
            with open(manifest_path, "r", encoding="utf-8") as mf:
                manifest_anims = set(json.load(mf).get("animations", {}).keys())
        except Exception:
            manifest_anims = set()

    hubs_written: List[str] = []
    if link_to_ostim_hubs:
        pack_slug = sanitize_id(pack_name, "pack").lower()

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

        for (n_act, furn, role), group in sorted(by_cast_furn_role.items()):
            root_spec = _ROLE_ROOTS.get(role)
            if not root_spec or not group:
                continue
            parent_scene_id, idle_anim, need_actors = root_spec
            if manifest_anims:
                idle_low = idle_anim.lower()
                if not all(f"{idle_low}_{i}" in manifest_anims for i in range(need_actors)):
                    continue
            furn_suffix = f"_{sanitize_id(furn, 'furn').lower()}" if furn else ""
            role_tag = "fm" if role == "mf" else role
            hub_id = f"tt_{role_tag}_{pack_slug}{furn_suffix}"
            role_label = "" if role in ("mf", "solo_f") else f" {role.upper()}"
            hub_title = f"{pack_name}{role_label} ({furn})" if furn else f"{pack_name}{role_label}"

            # Paginate if a pack has > 24 scenes so the in-game nav menu stays crisp
            page_size = 24
            pages = [group[i:i + page_size] for i in range(0, len(group), page_size)]
            for page_idx, page_items in enumerate(pages):
                this_hub_id = hub_id if page_idx == 0 else f"{hub_id}_p{page_idx + 1}"
                prev_id = parent_scene_id if page_idx == 0 else (hub_id if page_idx == 1 else f"{hub_id}_p{page_idx}")
                navs: List[Dict[str, Any]] = [
                    {
                        "destination": prev_id,
                        "description": "Return",
                        "icon": "OStim/symbols/return",
                        "priority": -1000,
                    }
                ]
                # Use OStim's native inbound "origin" link on page 0 so base OStim files are never mutated!
                if page_idx == 0 and not furn:
                    navs.append({
                        "origin": parent_scene_id,
                        "description": hub_title,
                        "priority": -500,
                    })
                if page_idx + 1 < len(pages):
                    navs.append({
                        "destination": f"{hub_id}_p{page_idx + 2}",
                        "description": f"Page {page_idx + 2} / {len(pages)}",
                        "priority": -900,
                    })

                for sid, sobj in page_items:
                    navs.append({
                        "destination": sid,
                        "description": str(sobj.get("name") or sid),
                        "priority": 0,
                    })
                    # Add a Return link at the end of every scene's navigations (after Next / Prev)
                    snavs = sobj.setdefault("navigations", [])
                    if not any(str(nv.get("destination", "")).lower() == this_hub_id.lower() for nv in snavs):
                        snavs.append({
                            "destination": this_hub_id,
                            "description": f"Return to {hub_title}",
                            "icon": "OStim/symbols/return",
                            "priority": 1000,
                        })

                sample_actors = [
                    {"intendedSex": a.get("intendedSex", "female" if i == 1 else "male"), "feetOnGround": True}
                    for i, a in enumerate(group[0][1].get("actors") or [])
                ]
                hub_obj: Dict[str, Any] = {
                    "name": f"{hub_title} Hub" + (f" ({page_idx + 1}/{len(pages)})" if len(pages) > 1 else ""),
                    "modpack": pack_name,
                    "length": 2.0,
                    "speeds": [{"animation": idle_anim}],
                    "navigations": navs,
                    "tags": ["idle"],
                    "actors": sample_actors,
                    "noRandomSelection": True,
                }
                if furn:
                    hub_obj["furniture"] = furn
                hub_path = os.path.join(pack_dir, f"{this_hub_id}.json")
                with open(hub_path, "w", encoding="utf-8", newline="\n") as f:
                    json.dump(hub_obj, f, ensure_ascii=False, indent=2)
                hubs_written.append(this_hub_id)

    for scene_id, scene_obj in scenes:
        out_path = os.path.join(pack_dir, f"{scene_id}.json")
        with open(out_path, "w", encoding="utf-8", newline="\n") as f:
            json.dump(scene_obj, f, ensure_ascii=False, indent=2)
        written += 1

    return {
        "pack_name": pack_name,
        "scenes_written": written,
        "hubs_written": hubs_written,
    }
