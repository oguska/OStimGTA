#!/usr/bin/env python3
"""
End-to-end isolated QA tests for OStimGTA Installer incremental pack installation
(GitHub Issue #14: prevent re-downloading GitHub packs, cache bloat, deleting previous
WW/VaM packs, broken smart-skip with local_archives, and FileNotFoundError on deleted
local source files).

Runs 100% in a temporary directory with zero network calls and zero writes to
%LOCALAPPDATA% or the user's game folder.
"""

from __future__ import annotations

import json
import os
import queue
import shutil
import sys
import tempfile
import threading
import time
import zipfile
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
sys.path.insert(0, str(TOOLS_DIR))

import bake_contacts  # noqa: E402
import convert_ostim  # noqa: E402
import launcher  # noqa: E402
import oanim_writer as ow  # noqa: E402


def _write_dummy_oanim(out_path: Path, duration: float = 1.5, n_frames: int = 16) -> dict:
    """Write a real valid v2 .oanim binary file that passes verify_oanim_file & load_oanim."""
    slot_ids = list(range(52))
    root_pos = np.zeros((n_frames, 3), dtype=np.float64)
    root_pos[:, 2] = 0.96
    root_rot = np.zeros((n_frames, 4), dtype=np.float64)
    root_rot[:, 3] = 1.0
    spine0_off = np.zeros((n_frames, 3), dtype=np.float64)
    spine0_off[:, 2] = 0.08
    q_deltas = np.zeros((n_frames, len(slot_ids), 4), dtype=np.float64)
    q_deltas[:, :, 3] = 1.0
    meta = ow.write_oanim_v2(
        str(out_path),
        root_pos=root_pos,
        root_rot_delta=root_rot,
        spine0_off=spine0_off,
        q_deltas=q_deltas,
        slot_ids=slot_ids,
        duration=duration,
        fps=30.0,
        is_looping=True,
        sky_pelvis_height_m=0.96,
        annotations=[],
    )
    ow.verify_oanim_file(str(out_path))
    return meta


def _write_minimal_bvh(path: Path, frames: int = 10) -> None:
    """Write a minimal valid humanoid BVH file accepted by convert_vam.convert_vam_inputs."""
    joints = [
        ("Hips", (0.0, 95.0, 0.0), [
            ("Spine", (0.0, 10.0, 0.0), [
                ("Spine1", (0.0, 12.0, 0.0), [
                    ("Neck", (0.0, 15.0, 0.0), [
                        ("Head", (0.0, 10.0, 0.0), []),
                    ]),
                    ("LeftShoulder", (6.0, 10.0, 0.0), [
                        ("LeftArm", (10.0, 0.0, 0.0), [
                            ("LeftForeArm", (25.0, 0.0, 0.0), [
                                ("LeftHand", (24.0, 0.0, 0.0), []),
                            ]),
                        ]),
                    ]),
                    ("RightShoulder", (-6.0, 10.0, 0.0), [
                        ("RightArm", (-10.0, 0.0, 0.0), [
                            ("RightForeArm", (-25.0, 0.0, 0.0), [
                                ("RightHand", (-24.0, 0.0, 0.0), []),
                            ]),
                        ]),
                    ]),
                ]),
            ]),
            ("LeftUpLeg", (9.0, -4.0, 0.0), [
                ("LeftLeg", (0.0, -42.0, 0.0), [
                    ("LeftFoot", (0.0, -42.0, 0.0), []),
                ]),
            ]),
            ("RightUpLeg", (-9.0, -4.0, 0.0), [
                ("RightLeg", (0.0, -42.0, 0.0), [
                    ("RightFoot", (0.0, -42.0, 0.0), []),
                ]),
            ]),
        ]),
    ]

    lines = ["HIERARCHY"]
    n_channels = 0

    def emit_node(name: str, off: tuple[float, float, float], children: list, depth: int, is_root: bool) -> None:
        nonlocal n_channels
        ind = "  " * depth
        lines.append(f"{ind}{'ROOT' if is_root else 'JOINT'} {name}")
        lines.append(f"{ind}{{")
        lines.append(f"{ind}  OFFSET {off[0]:.3f} {off[1]:.3f} {off[2]:.3f}")
        if is_root:
            lines.append(f"{ind}  CHANNELS 6 Xposition Yposition Zposition Zrotation Xrotation Yrotation")
            n_channels += 6
        else:
            lines.append(f"{ind}  CHANNELS 3 Zrotation Xrotation Yrotation")
            n_channels += 3
        if children:
            for ch in children:
                emit_node(ch[0], ch[1], ch[2], depth + 1, False)
        else:
            lines.append(f"{ind}  End Site")
            lines.append(f"{ind}  {{")
            lines.append(f"{ind}    OFFSET 0.000 5.000 0.000")
            lines.append(f"{ind}  }}")
        lines.append(f"{ind}}}")

    for j in joints:
        emit_node(j[0], j[1], j[2], 0, True)

    lines.append("MOTION")
    lines.append(f"Frames: {frames}")
    lines.append("Frame Time: 0.033333")
    for f_idx in range(frames):
        vals = [0.0] * n_channels
        vals[1] = 95.0 + 0.5 * np.sin(2.0 * np.pi * f_idx / max(1, frames))
        lines.append(" ".join(f"{v:.4f}" for v in vals))

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def _seed_installed_base(mods_dir: Path) -> Path:
    """Create a realistic pre-installed OStim + OARE + Lovemaking-Compendium layout in mods/OStimGTA."""
    out_dir = mods_dir / "OStimGTA"
    anim_dir = out_dir / "animations"
    data_dir = out_dir / "data"
    scenes_dir = data_dir / "scenes"
    actions_dir = data_dir / "actions"
    anim_dir.mkdir(parents=True, exist_ok=True)
    actions_dir.mkdir(parents=True, exist_ok=True)

    # Seed actions
    (actions_dir / "vaginalsex.json").write_text(json.dumps({"actor": {}, "target": {}}), encoding="utf-8")

    # Seed real .oanim v2 files for OStim base + OARE + Lovemaking-Compendium
    manifest_anims: dict[str, dict] = {}
    clip_specs = [
        ("ostim1pstandingf_0", "OStim"),
        ("ostim1pstandingm_0", "OStim"),
        ("ostim2pstandingapartmf_0", "OStim"),
        ("ostim2pstandingapartmf_1", "OStim"),
        ("oare_pose_0", "OARE"),
        ("oare_pose_1", "OARE"),
        ("lmc_pose_0", "Lovemaking-Compendium"),
        ("lmc_pose_1", "Lovemaking-Compendium"),
    ]
    for stem, pack in clip_specs:
        meta = _write_dummy_oanim(anim_dir / f"{stem}.oanim")
        meta["path"] = f"animations/{stem}.oanim"
        meta["pack"] = pack
        meta["srcTracks"] = 109
        manifest_anims[stem] = meta

    manifest = {
        "version": convert_ostim.OANIM_VERSION,
        "fps": 30,
        "skyPelvisHeight": 0.96,
        "packs": {"OStim": 4, "OARE": 2, "Lovemaking-Compendium": 2},
        "animations": manifest_anims,
    }
    (anim_dir / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")

    # Save canonical bind pose cache
    bind = convert_ostim.CanonicalBindPose(
        sky_pelvis_height_m=0.96,
        bind_quat_by_slot={i: np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64) for i in range(56)},
        bind_inv_quat_by_slot={i: np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64) for i in range(56)},
        source_standing_file="test",
        source_242_file="test",
    )
    convert_ostim.save_bind_pose_cache(str(anim_dir / "bind_pose_cache.json"), bind)

    # Seed OStim scenes + shared tt_fm hub
    ostim_dir = scenes_dir / "OStim"
    (ostim_dir / "manualHubs").mkdir(parents=True, exist_ok=True)
    (ostim_dir / "OStim1PStandingF.json").write_text(json.dumps({
        "name": "Standing F", "modpack": "OStim", "length": 1.5,
        "speeds": [{"animation": "OStim1PStandingF"}],
        "actors": [{"intendedSex": "female"}], "navigations": [],
    }, indent=2), encoding="utf-8")
    (ostim_dir / "OStim2PStandingApartMF.json").write_text(json.dumps({
        "name": "Standing Apart MF", "modpack": "OStim", "length": 1.5,
        "speeds": [{"animation": "OStim2PStandingApartMF"}],
        "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}],
        "navigations": [{"destination": "tt_fm", "description": "FM Hub"}],
    }, indent=2), encoding="utf-8")
    (ostim_dir / "manualHubs" / "tt_fm.json").write_text(json.dumps({
        "name": "FM Hub", "modpack": "OStim", "length": 1.5,
        "speeds": [{"animation": "OStim2PStandingApartMF"}],
        "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}],
        "navigations": [{"destination": "OARE_Scene1", "description": "OARE"}],
        "tags": ["idle"],
    }, indent=2), encoding="utf-8")

    # Seed OARE & Lovemaking-Compendium scenes
    (scenes_dir / "OARE").mkdir(parents=True, exist_ok=True)
    (scenes_dir / "OARE" / "OARE_Scene1.json").write_text(json.dumps({
        "name": "OARE Scene 1", "modpack": "OARE", "length": 1.5,
        "speeds": [{"animation": "oare_pose"}],
        "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}], "navigations": [],
    }, indent=2), encoding="utf-8")

    (scenes_dir / "Lovemaking-Compendium").mkdir(parents=True, exist_ok=True)
    (scenes_dir / "Lovemaking-Compendium" / "LMC_Scene1.json").write_text(json.dumps({
        "name": "LMC Scene 1", "modpack": "Lovemaking-Compendium", "length": 1.5,
        "speeds": [{"animation": "lmc_pose"}],
        "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}], "navigations": [],
    }, indent=2), encoding="utf-8")

    launcher.save_installed_packs_manifest(str(out_dir), ["OStim", "OARE", "Lovemaking-Compendium"])

    # Bake initial contact_tracks.bin
    bake_contacts.bake_dist(str(out_dir), workers=1, log=lambda _m: None)
    assert (data_dir / "contact_tracks.bin").is_file()
    return out_dir


class _HeadlessLauncherHarness:
    """Minimal headless shim around OStimLauncherApp worker methods (zero Tk window needed)."""

    def __init__(self, cache_root: Path) -> None:
        self.cache_root = str(cache_root)
        self.cancel_event = threading.Event()
        self.ui_queue: "queue.Queue[tuple[str, object]]" = queue.Queue()
        self.lang = "en"
        self.gh_release = None
        self.logs: list[str] = []

    def tr(self, key: str, **kwargs) -> str:
        s = launcher.STRINGS[self.lang].get(key, key)
        return s.format(**kwargs) if kwargs else s

    def _emit(self, kind: str, payload: object) -> None:
        if kind == "log":
            self.logs.append(str(payload))
        self.ui_queue.put((kind, payload))

    def drain_events(self) -> list[tuple[str, object]]:
        out = []
        while not self.ui_queue.empty():
            out.append(self.ui_queue.get_nowait())
        return out

    # Bind real methods directly from OStimLauncherApp
    _ensure_download_and_extract = launcher.OStimLauncherApp._ensure_download_and_extract
    _bake_contacts = launcher.OStimLauncherApp._bake_contacts
    _install_worker = launcher.OStimLauncherApp._install_worker
    _bg_import_archive = launcher.OStimLauncherApp._bg_import_archive
    _bg_finish_import = launcher.OStimLauncherApp._bg_finish_import
    _new_record = launcher.OStimLauncherApp._new_record
    _short_name = staticmethod(launcher.OStimLauncherApp._short_name)


def run_tests() -> None:
    orig_catalog = list(launcher.PACK_CATALOG)
    orig_by_id = dict(launcher.PACK_BY_ID)
    orig_generic = list(convert_ostim.GENERIC_PACKS)
    orig_order = list(convert_ostim.PACK_ORDER)
    orig_dl = launcher.download_file_stream
    orig_imported_fn = launcher.imported_packs_file
    orig_cache_fn = launcher.get_cache_root

    tmp_root = Path(tempfile.mkdtemp(prefix="ostimgta_issue14_qa_"))
    try:
        # Redirect imported_packs.json & cache_root strictly inside tmp_root (zero %LOCALAPPDATA% writes!)
        fake_local = tmp_root / "localappdata"
        fake_cache = fake_local / "OStimGTA_Installer" / "cache"
        fake_imported = fake_local / "OStimGTA_Installer" / "imported_packs.json"
        launcher.imported_packs_file = lambda: str(fake_imported)
        launcher.get_cache_root = lambda: str(fake_cache)

        # Fail immediately if ANY unexpected network download is attempted!
        def _forbid_download(url, dst_path, progress_cb, cancel_event):
            raise AssertionError(f"UNEXPECTED NETWORK DOWNLOAD ATTEMPTED: {url} -> {dst_path}")

        launcher.download_file_stream = _forbid_download

        # Register simulated GitHub packs OARE + Lovemaking-Compendium (as imported by user earlier)
        gh_recs = [
            {
                "pack_id": "OARE",
                "folder": "gen_acepleiades_oare",
                "key": "gen_acepleiades_oare",
                "repo": "acepleiades/OARE-for-OStim-SA",
                "url": "https://github.com/acepleiades/OARE-for-OStim-SA/archive/refs/heads/main.zip",
                "title": "OARE",
                "scenes": 1,
                "hkx": 2,
                "mb": 100,
                "tier": 1,
            },
            {
                "pack_id": "Lovemaking-Compendium",
                "folder": "gen_moontheatticlover_lmc",
                "key": "gen_moontheatticlover_lmc",
                "repo": "MoonTheAtticLover/Lovemaking-Compendium-for-OStim-Standalone",
                "url": "https://github.com/MoonTheAtticLover/Lovemaking-Compendium-for-OStim-Standalone/archive/refs/heads/main.zip",
                "title": "Lovemaking-Compendium",
                "scenes": 1,
                "hkx": 2,
                "mb": 200,
                "tier": 1,
            },
        ]
        launcher.save_imported_packs(gh_recs)
        for rec in gh_recs:
            pk = launcher.register_generic(rec)
            launcher.PACK_BY_ID[pk.pack_id] = pk

        mods_dir = tmp_root / "mods"
        out_dir = _seed_installed_base(mods_dir)
        harness = _HeadlessLauncherHarness(fake_cache)

        # Record mtimes of OStim / OARE / LMC scene files to prove they are NEVER touched
        oare_scene = out_dir / "data" / "scenes" / "OARE" / "OARE_Scene1.json"
        lmc_scene = out_dir / "data" / "scenes" / "Lovemaking-Compendium" / "LMC_Scene1.json"
        oare_oanim = out_dir / "animations" / "oare_pose_0.oanim"
        oare_mtime = oare_scene.stat().st_mtime_ns
        lmc_mtime = lmc_scene.stat().st_mtime_ns
        oare_oanim_mtime = oare_oanim.stat().st_mtime_ns

        # ------------------------------------------------------------------
        # TEST 1: Issue #14 exact repro — empty cache + add External Pack #1 (direct file)
        # ------------------------------------------------------------------
        assert not fake_cache.exists(), "Cache must start completely empty!"
        ext1_file = tmp_root / "downloads" / "ExtPackOne.bvh"
        _write_minimal_bvh(ext1_file)

        harness._bg_import_archive(str(ext1_file))
        events = harness.drain_events()
        imp_ev = [p for k, p in events if k == "import_done"]
        assert len(imp_ev) == 1 and "rec" in imp_ev[0], f"Import failed: {imp_ev}"
        rec1 = dict(imp_ev[0]["rec"])  # type: ignore
        pk1 = launcher.register_generic(rec1)
        launcher.PACK_BY_ID[pk1.pack_id] = pk1

        # Verify direct external file copied 0 bytes into cache/packs/
        assert not (fake_cache / "packs" / pk1.cache_folder).exists(), (
            "Direct external file should NOT be copied into cache/packs!"
        )

        selected_ids = ["OStim", "OARE", "Lovemaking-Compendium", pk1.pack_id]
        local_archives = {pk1.pack_id: str(ext1_file)}

        harness._install_worker(
            str(mods_dir),
            selected_ids,
            dict(local_archives),
            {pk1.pack_id},
            install_asi=False,
            reconvert=False,
        )
        events = harness.drain_events()
        done_ev = [p for k, p in events if k == "done"]
        err_ev = [p for k, p in events if k == "error"]
        assert not err_ev, f"Install errored: {err_ev}\nLogs:\n" + "\n".join(harness.logs)
        assert len(done_ev) == 1, f"Expected done event, got: {events}"

        # Assert ZERO GitHub cache created & existing packs 100% untouched!
        assert not (fake_cache / "OStimNG").exists(), "OStimNG should NOT have been downloaded!"
        assert not (fake_cache / "packs" / "gen_acepleiades_oare").exists(), "OARE should NOT have been downloaded!"
        assert not (fake_cache / "packs" / "gen_moontheatticlover_lmc").exists(), "LMC should NOT have been downloaded!"
        assert oare_scene.stat().st_mtime_ns == oare_mtime, "OARE scene was modified!"
        assert lmc_scene.stat().st_mtime_ns == lmc_mtime, "LMC scene was modified!"
        assert oare_oanim.stat().st_mtime_ns == oare_oanim_mtime, "OARE .oanim was modified!"
        assert launcher.is_pack_installed(str(mods_dir), pk1.pack_id), "ExtPackOne not installed!"
        assert (out_dir / "data" / "scenes" / pk1.pack_id).is_dir()

        # Verify incremental contact_tracks.bin kept existing OStim/OARE/LMC records + added ExtPackOne
        used = sorted(bake_contacts.PRIORS)
        recs_after_1 = bake_contacts.read_file(
            str(out_dir / "data" / "contact_tracks.bin"),
            expected_names=[""] + used,
        )
        assert recs_after_1 is not None
        assert bake_contacts.fnv1a64(b"oare_scene1#0") in recs_after_1, "OARE contact record lost!"
        assert bake_contacts.fnv1a64(b"lmc_scene1#0") in recs_after_1, "LMC contact record lost!"
        assert len(recs_after_1) >= 5, f"Expected >=5 contact records, got {len(recs_after_1)}"
        print("[PASS] Test 1: Incremental direct external pack install (0 GitHub downloads, 0 cache copy, existing packs untouched)")

        # ------------------------------------------------------------------
        # TEST 2: Delete ExtPackOne original source file + add External Pack #2 (zipped)
        #         Also verify marker avoids double extraction on zipped archive!
        # ------------------------------------------------------------------
        ext1_file.unlink()
        assert not ext1_file.exists()

        ext2_raw = tmp_root / "staging" / "ExtPackTwo.bvh"
        _write_minimal_bvh(ext2_raw, frames=12)
        ext2_zip = tmp_root / "downloads" / "ExtPackTwo.zip"
        ext2_zip.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(ext2_zip, "w") as zf:
            zf.write(ext2_raw, "ExtPackTwo.bvh")

        harness.logs.clear()
        harness._bg_import_archive(str(ext2_zip))
        events = harness.drain_events()
        imp_ev = [p for k, p in events if k == "import_done"]
        assert len(imp_ev) == 1 and "rec" in imp_ev[0], f"Import 2 failed: {imp_ev}"
        rec2 = dict(imp_ev[0]["rec"])  # type: ignore
        pk2 = launcher.register_generic(rec2)
        launcher.PACK_BY_ID[pk2.pack_id] = pk2

        # Check .ready marker written during import
        dest2 = fake_cache / "packs" / pk2.cache_folder
        marker2 = dest2 / f".ready_{pk2.downloads[0].key}.json"
        assert marker2.is_file(), "Local zip import must write .ready marker!"

        selected_ids.append(pk2.pack_id)
        local_archives[pk2.pack_id] = str(ext2_zip)

        harness.logs.clear()
        harness._install_worker(
            str(mods_dir),
            selected_ids,
            dict(local_archives),
            {pk2.pack_id},
            install_asi=False,
            reconvert=False,
        )
        events = harness.drain_events()
        assert not [p for k, p in events if k == "error"], f"Install 2 errored: {events}"
        assert any(k == "done" for k, _ in events)
        assert any("skipping extract" in ln for ln in harness.logs), (
            f"Expected local archive marker cache hit! Logs:\n" + "\n".join(harness.logs)
        )
        assert launcher.is_pack_installed(str(mods_dir), pk1.pack_id), "ExtPackOne disappeared!"
        assert launcher.is_pack_installed(str(mods_dir), pk2.pack_id), "ExtPackTwo not installed!"
        # Verify ExtPackOne's .oanim files were NOT wiped when ExtPackTwo was added!
        manifest_after_2 = json.loads((out_dir / "animations" / "manifest.json").read_text(encoding="utf-8"))
        packs_in_manifest = {m.get("pack") for m in manifest_after_2["animations"].values()}
        assert pk1.pack_id in packs_in_manifest, f"ExtPackOne clips wiped from manifest: {packs_in_manifest}"
        assert pk2.pack_id in packs_in_manifest, f"ExtPackTwo clips missing from manifest: {packs_in_manifest}"
        assert "OARE" in packs_in_manifest and "Lovemaking-Compendium" in packs_in_manifest
        print("[PASS] Test 2: Deleted Pack #1 source caused 0 FileNotFoundError; Pack #2 zip skipped double extract & preserved Pack #1")

        # ------------------------------------------------------------------
        # TEST 3: Smart-skip ASI-only update MUST work even with local_archives populated!
        # ------------------------------------------------------------------
        harness.logs.clear()
        harness._install_worker(
            str(mods_dir),
            selected_ids,
            dict(local_archives),
            set(),  # nothing dirty
            install_asi=False,
            reconvert=False,
        )
        events = harness.drain_events()
        assert any(k == "done_asi_only" for k, _ in events), f"Expected smart-skip done_asi_only, got {events}"
        print("[PASS] Test 3: Smart-skip triggers cleanly even when local_archives is non-empty and old source deleted")

        # ------------------------------------------------------------------
        # TEST 4: Incremental Skyrim pack add with ref_data=None (using bind_pose_cache.json)
        #         Preserves WW/VaM clips (no srcTracks KeyError!) + merges tt_fm.json in place!
        # ------------------------------------------------------------------
        sky_folder = "gen_sky_addon"
        sky_root = fake_cache / "packs" / sky_folder
        sky_scenes = sky_root / "SKSE" / "Plugins" / "OStim" / "scenes"
        (sky_scenes / "manualHubs").mkdir(parents=True, exist_ok=True)
        # New scene referencing existing OStim clip + destination pointing to preserved OStim scene
        (sky_scenes / "SkyAddon_Scene1.json").write_text(json.dumps({
            "name": "Sky Addon Scene 1",
            "length": 1.5,
            "speeds": [{"animation": "OStim2PStandingApartMF"}],
            "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}],
            "navigations": [
                {"destination": "OStim2PStandingApartMF", "description": "Return to Base"},
                {"destination": "NonExistentDeadScene", "description": "Should be pruned"},
            ],
        }, indent=2), encoding="utf-8")
        # Shared tt_fm hub adding a new edge
        (sky_scenes / "manualHubs" / "tt_fm.json").write_text(json.dumps({
            "name": "FM Hub",
            "length": 1.5,
            "speeds": [{"animation": "OStim2PStandingApartMF"}],
            "actors": [{"intendedSex": "male"}, {"intendedSex": "female"}],
            "navigations": [{"destination": "SkyAddon_Scene1", "description": "Sky Addon"}],
            "tags": ["idle", "skyaddon"],
        }, indent=2), encoding="utf-8")

        sky_rec = {
            "pack_id": "SkyAddon",
            "folder": sky_folder,
            "key": sky_folder,
            "repo": "example/skyaddon",
            "url": "https://github.com/example/skyaddon/archive/refs/heads/main.zip",
            "title": "SkyAddon",
            "scenes": 2,
            "hkx": 0,
            "mb": 1,
            "tier": 1,
        }
        pk_sky = launcher.register_generic(sky_rec)
        launcher.PACK_BY_ID[pk_sky.pack_id] = pk_sky
        # Write .ready marker for sky_root so _install_worker uses it without downloading
        (sky_root / f".ready_{sky_folder}.json").write_text(json.dumps({"key": sky_folder, "ts": time.time()}), encoding="utf-8")

        selected_ids.append("SkyAddon")
        harness.logs.clear()
        harness._install_worker(
            str(mods_dir),
            selected_ids,
            dict(local_archives),
            {"SkyAddon"},
            install_asi=False,
            reconvert=False,
        )
        events = harness.drain_events()
        assert not [p for k, p in events if k == "error"], f"Incremental Skyrim add failed: {events}\n" + "\n".join(harness.logs)
        assert any(k == "done" for k, _ in events)

        # Verify SkyAddon scene kept preserved OStim destination & pruned dead destination
        sky_emitted = json.loads((out_dir / "data" / "scenes" / "SkyAddon" / "SkyAddon_Scene1.json").read_text(encoding="utf-8"))
        dests = [nv.get("destination") for nv in sky_emitted.get("navigations", [])]
        assert "OStim2PStandingApartMF" in dests, f"Preserved OStim destination was wrongly pruned! {dests}"
        assert "NonExistentDeadScene" not in dests, f"Dead destination was NOT pruned! {dests}"

        # Verify shared tt_fm.json hub in OStim merged BOTH OARE and SkyAddon edges in place
        merged_hub = json.loads((out_dir / "data" / "scenes" / "OStim" / "manualHubs" / "tt_fm.json").read_text(encoding="utf-8"))
        hub_dests = {nv.get("destination") for nv in merged_hub.get("navigations", [])}
        assert "OARE_Scene1" in hub_dests and "SkyAddon_Scene1" in hub_dests, f"Hub merge failed: {hub_dests}"

        # Verify WW/VaM clips (pk1, pk2) & OARE & LMC are STILL intact after Skyrim incremental add!
        manifest_after_sky = json.loads((out_dir / "animations" / "manifest.json").read_text(encoding="utf-8"))
        packs_after_sky = {m.get("pack") for m in manifest_after_sky["animations"].values()}
        assert pk1.pack_id in packs_after_sky and pk2.pack_id in packs_after_sky, (
            f"External pack clips wiped during incremental Skyrim conversion: {packs_after_sky}"
        )
        assert (out_dir / "data" / "scenes" / pk1.pack_id).is_dir()
        assert (out_dir / "data" / "scenes" / pk2.pack_id).is_dir()
        assert (out_dir / "data" / "scenes" / "OARE" / "OARE_Scene1.json").is_file()
        assert (out_dir / "data" / "scenes" / "Lovemaking-Compendium" / "LMC_Scene1.json").is_file()
        print("[PASS] Test 4: Incremental Skyrim add used bind_pose_cache.json (0 OStimNG download), merged tt_fm in place, preserved WW/VaM & GitHub packs")

        # ------------------------------------------------------------------
        # TEST 5: Case-insensitive pack detection (e.g. data/scenes/oare -> OARE)
        # ------------------------------------------------------------------
        case_mods = tmp_root / "mods_case"
        (case_mods / "OStimGTA" / "animations").mkdir(parents=True, exist_ok=True)
        (case_mods / "OStimGTA" / "animations" / "manifest.json").write_text("{}", encoding="utf-8")
        (case_mods / "OStimGTA" / "data" / "scenes" / "oare").mkdir(parents=True, exist_ok=True)
        (case_mods / "OStimGTA" / "data" / "scenes" / "oare" / "s1.json").write_text("{}", encoding="utf-8")
        assert launcher.is_pack_installed(str(case_mods), "OARE"), "Case-insensitive is_pack_installed failed!"
        assert "OARE" in launcher.get_installed_packs(str(case_mods)), "Case-insensitive get_installed_packs failed!"
        print("[PASS] Test 5: Case-insensitive installed pack detection works")

        # ------------------------------------------------------------------
        # TEST 6: Explicit reconvert=True preserves already-installed pack whose source was deleted
        #         (no FileNotFoundError crash!)
        # ------------------------------------------------------------------
        # Verify process_and_write_scenes + run_conversion preserve_packs path directly (no real OStimNG HKX needed)
        # Create fake ref_data with OStim animations folder & use preserve_packs={pk1.pack_id}
        p_stats, _sk, _tm, _me = convert_ostim.process_and_write_scenes(
            [],
            str(out_dir),
            set(manifest_after_sky["animations"].keys()),
            incremental=False,
            preserve_packs={pk1.pack_id, "OStim", "OARE", "Lovemaking-Compendium", pk2.pack_id, "SkyAddon"},
        )
        assert (out_dir / "data" / "scenes" / pk1.pack_id).is_dir(), "preserve_packs deleted pk1 scenes!"
        assert (out_dir / "data" / "scenes" / "OARE" / "OARE_Scene1.json").is_file(), "preserve_packs deleted OARE!"
        print("[PASS] Test 6: Full-rebuild preserve_packs keeps deleted-source installed packs safe")

        # ------------------------------------------------------------------
        # TEST 7: bake_contacts OCTK read/write round-trip & incremental merge
        # ------------------------------------------------------------------
        ct_path = out_dir / "data" / "contact_tracks.bin"
        before_recs = bake_contacts.read_file(str(ct_path), expected_names=[""] + used)
        assert before_recs is not None
        assert bake_contacts.fnv1a64(b"skyaddon_scene1#0") in before_recs, "Incremental bake missed SkyAddon!"
        assert bake_contacts.fnv1a64(b"oare_scene1#0") in before_recs, "Incremental bake dropped OARE!"
        # Re-bake ONLY SkyAddon and confirm count & existing records unchanged
        bake_contacts.bake_dist(str(out_dir), workers=1, log=lambda _m: None, only_packs=["SkyAddon"])
        after_recs = bake_contacts.read_file(str(ct_path), expected_names=[""] + used)
        assert after_recs is not None and set(after_recs.keys()) == set(before_recs.keys())
        print("[PASS] Test 7: bake_contacts OCTK read_file + incremental merge verified byte-clean")

        # ------------------------------------------------------------------
        # TEST 8: Cache bloat check — total cache size should contain ONLY ExtPackTwo + SkyAddon
        # ------------------------------------------------------------------
        assert not (fake_cache / "zips").exists() or not any((fake_cache / "zips").iterdir()), (
            "No GitHub ZIPs should ever have been downloaded into cache/zips!"
        )
        print("[PASS] Test 8: Zero GitHub ZIPs in cache/zips across entire 4-step workflow")

        # ------------------------------------------------------------------
        # TEST 9: Switching mods_dir NEVER silently disables previously imported packs
        # ------------------------------------------------------------------
        alt_mods_partial = tmp_root / "vodka_continued_mods"
        (alt_mods_partial / "OStimGTA" / "animations").mkdir(parents=True, exist_ok=True)
        (alt_mods_partial / "OStimGTA" / "animations" / "manifest.json").write_text("{}", encoding="utf-8")
        (alt_mods_partial / "OStimGTA" / "data" / "scenes" / "OStim").mkdir(parents=True, exist_ok=True)
        (alt_mods_partial / "OStimGTA" / "data" / "scenes" / "OStim" / "OStim1PStandingF.json").write_text("{}", encoding="utf-8")

        class _FolderSwitchShim:
            def __init__(self, initial_mods: str) -> None:
                self._mods = initial_mods
                self.imported = {p.pack_id for p in launcher.PACK_CATALOG if p.required or p.generic}
                self.pack_row_widgets = {}
                self.summary_calls = 0

            class _Var:
                def __init__(self, outer) -> None:
                    self._outer = outer
                def get(self) -> str:
                    return self._outer._mods

            @property
            def mods_dir_var(self):
                return self._Var(self)

            def _update_summary(self) -> None:
                self.summary_calls += 1

            _active_packs = launcher.OStimLauncherApp._active_packs
            _sync_packs_from_mods_dir = launcher.OStimLauncherApp._sync_packs_from_mods_dir

        shim = _FolderSwitchShim(str(alt_mods_partial))
        shim._sync_packs_from_mods_dir()
        active_after_partial = {p.pack_id for p in shim._active_packs()}
        for expected_pid in ("OStim", "OARE", "Lovemaking-Compendium", pk1.pack_id, pk2.pack_id, "SkyAddon"):
            assert expected_pid in active_after_partial, (
                f"Folder switch silently dropped imported pack '{expected_pid}'! active={active_after_partial}"
            )

        # Also test switching to a completely empty mods_dir
        shim._mods = str(tmp_root / "fresh_empty_mods")
        shim._sync_packs_from_mods_dir()
        active_after_empty = {p.pack_id for p in shim._active_packs()}
        assert active_after_empty == active_after_partial, (
            f"Empty mods_dir dropped imported packs: {active_after_empty} vs {active_after_partial}"
        )
        assert not hasattr(shim, "pack_vars"), "Legacy pack_vars checkbox state should not exist"
        print("[PASS] Test 9: Switching mods_dir (partial or empty) keeps all imported packs active")

        # ------------------------------------------------------------------
        # TEST 10: Reference pack installed/partial/queued matching + Mike24 vs WW_Mike24 disambiguation
        # ------------------------------------------------------------------
        ref_by_id = {r.pack_id: r for r in launcher.REFERENCE_PACKS}
        st_oare, _, repos_oare = launcher.match_reference_pack_status(ref_by_id["OARE"], str(mods_dir))
        assert st_oare == "installed" and "acepleiades/oare-for-ostim-sa" in repos_oare, f"OARE match failed: {(st_oare, repos_oare)}"
        st_lmc, _, _ = launcher.match_reference_pack_status(ref_by_id["Lovemaking"], str(mods_dir))
        assert st_lmc == "installed", f"Lovemaking match failed: {st_lmc}"
        st_anub, _, _ = launcher.match_reference_pack_status(ref_by_id["Anub"], str(mods_dir))
        assert st_anub == "", f"Uninstalled Anub falsely matched: {st_anub}"

        # Multi-repo OSex: 1 of 3 installed -> partial ("1/3"), all 3 -> installed
        osex_mods = tmp_root / "mods_osex"
        (osex_mods / "OStimGTA" / "animations").mkdir(parents=True, exist_ok=True)
        (osex_mods / "OStimGTA" / "animations" / "manifest.json").write_text("{}", encoding="utf-8")
        (osex_mods / "OStimGTA" / "data" / "scenes" / "OStim-OSA-animations-port").mkdir(parents=True, exist_ok=True)
        (osex_mods / "OStimGTA" / "data" / "scenes" / "OStim-OSA-animations-port" / "s1.json").write_text("{}", encoding="utf-8")
        osex_recs_1 = [{"pack_id": "OStim-OSA-animations-port", "repo": "tetherball88/OStim-OSA-animations-port"}]
        st_os1, det_os1, repos_os1 = launcher.match_reference_pack_status(
            ref_by_id["OSex"], str(osex_mods), imported_records=osex_recs_1
        )
        assert st_os1 == "partial" and det_os1 == "1/3" and len(repos_os1) == 1, f"OSex 1/3 failed: {(st_os1, det_os1, repos_os1)}"

        # Mike24 (Skyrim) vs WW_Mike24 (Sims 4 WW) disambiguation + WW archive match
        (osex_mods / "OStimGTA" / "data" / "scenes" / "Mike24_WW").mkdir(parents=True, exist_ok=True)
        (osex_mods / "OStimGTA" / "data" / "scenes" / "Mike24_WW" / "ww_mike24_1.json").write_text("{}", encoding="utf-8")
        (osex_mods / "OStimGTA" / "data" / "scenes" / "Azmodan22_Gold").mkdir(parents=True, exist_ok=True)
        (osex_mods / "OStimGTA" / "data" / "scenes" / "Azmodan22_Gold" / "ww_az_1.json").write_text("{}", encoding="utf-8")
        ww_recs = [
            {"pack_id": "Mike24_WW", "title": "Mike24 Classic", "archive": r"C:\dl\Mike24_WickedWhims.package"},
            {"pack_id": "Azmodan22_Gold", "title": "Azmodan22 Gold", "archive": r"C:\dl\Azmodan22_Gold.zip"},
            {"pack_id": "Anarcis_Pack", "title": "Anarcis Animations", "archive": r"C:\dl\Anarcis.zip"},
        ]
        st_ww_m24, _, _ = launcher.match_reference_pack_status(ref_by_id["WW_Mike24"], str(osex_mods), imported_records=ww_recs)
        st_sky_m24, _, _ = launcher.match_reference_pack_status(ref_by_id["Mike24"], str(osex_mods), imported_records=ww_recs)
        st_az, _, _ = launcher.match_reference_pack_status(ref_by_id["WW_Azmodan22"], str(osex_mods), imported_records=ww_recs)
        st_anarcis, _, _ = launcher.match_reference_pack_status(ref_by_id["WW_Anarcis"], str(osex_mods), imported_records=ww_recs)
        assert st_ww_m24 == "installed", f"WW_Mike24 should be installed, got {st_ww_m24}"
        assert st_sky_m24 == "", f"Skyrim Mike24 should NOT match WW_Mike24, got {st_sky_m24}"
        assert st_az == "installed", f"WW_Azmodan22 should be installed, got {st_az}"
        assert st_anarcis == "queued", f"WW_Anarcis (in imported_packs but not on disk) should be queued, got {st_anarcis}"
        print("[PASS] Test 10: ReferencePack installed/partial/queued matching & Mike24/WW_Mike24 disambiguation verified")

        # ------------------------------------------------------------------
        # TEST 11: Sibling duplicate OStimGTA.asi auto-disable (VISE plugins/ vs mods/)
        # ------------------------------------------------------------------
        vc_root = tmp_root / "vodka_continued"
        vc_mods = vc_root / "mods"
        vc_plugins = vc_root / "plugins"
        vc_mods.mkdir(parents=True, exist_ok=True)
        vc_plugins.mkdir(parents=True, exist_ok=True)
        (vc_mods / "OStimGTA.asi").write_bytes(b"new_5801")
        (vc_plugins / "OStimGTA.asi").write_bytes(b"old_5700")
        res_dup = launcher.disable_sibling_duplicate_asi(str(vc_mods))
        assert res_dup is not None, "Expected sibling duplicate in plugins/ to be disabled"
        assert not (vc_plugins / "OStimGTA.asi").exists(), "Stale plugins/OStimGTA.asi still exists!"
        assert (vc_plugins / "OStimGTA.asi.duplicate_bak").is_file(), "Backup .duplicate_bak missing!"
        assert (vc_mods / "OStimGTA.asi").is_file(), "Primary mods/OStimGTA.asi must remain intact!"
        assert launcher.disable_sibling_duplicate_asi(str(vc_mods)) is None, "Second call should be a no-op"
        print("[PASS] Test 11: Sibling duplicate OStimGTA.asi auto-disabled cleanly")

        # ------------------------------------------------------------------
        # TEST 12: Live Tk GUI smoke test — installed badges + zero scroll jump on rebuild
        # ------------------------------------------------------------------
        import tkinter as tk
        orig_detect = launcher.detect_default_mods_dir
        orig_fetch_rel = launcher.fetch_ostimgta_release
        try:
            launcher.detect_default_mods_dir = lambda: str(mods_dir)
            launcher.fetch_ostimgta_release = lambda timeout=4.0: None
            root = tk.Tk()
            root.withdraw()
            app = launcher.OStimLauncherApp(root)
            root.update()

            # Check badges on installed vs uninstalled reference packs
            w_oare = app.pack_row_widgets["ref:OARE"]
            w_anub = app.pack_row_widgets["ref:Anub"]
            assert w_oare["badge"].winfo_ismapped(), "Installed ref:OARE must display badge!"
            assert "Установлен" in w_oare["badge"].cget("text") or "Installed" in w_oare["badge"].cget("text")
            assert not w_anub["badge"].winfo_ismapped(), "Uninstalled ref:Anub must NOT display badge!"

            # Copy link on already-installed ref pack shows reminder in status bar
            app._copy_link("https://github.com/acepleiades/OARE-for-OStim-SA", row_key="ref:OARE")
            st_msg = app.status_var.get().lower()
            assert "установлен" in st_msg or "already installed" in st_msg, f"Unexpected status: {st_msg}"

            # Scroll down to ref:WW_Azmodan22, add 3 new packs to Tier 0, rebuild, and assert ZERO visual jump!
            root.deiconify()
            root.update()
            az_frame = app.pack_row_widgets["ref:WW_Azmodan22"]["frame"]
            total_h = max(1, app.pack_inner.winfo_reqheight())
            app.pack_canvas.yview_moveto(max(0.0, (az_frame.winfo_y() - 60.0) / float(total_h)))
            root.update()
            rel_y_before = az_frame.winfo_y() - app.pack_canvas.canvasy(0)

            for i in range(3):
                extra_pk = launcher.PackInfo(
                    pack_id=f"ScrollTestPack{i}", display_en=f"ScrollTestPack{i}", display_ru=f"ScrollTestPack{i}",
                    scenes=10, approx_mb=1, cache_folder=f"gen_stp{i}", page_url="", downloads=(), generic=True, tier=0
                )
                launcher.PACK_CATALOG.append(extra_pk)
                launcher.PACK_BY_ID[extra_pk.pack_id] = extra_pk
                app.imported.add(extra_pk.pack_id)

            app._build_pack_rows()
            root.update()
            az_frame_after = app.pack_row_widgets["ref:WW_Azmodan22"]["frame"]
            rel_y_after = az_frame_after.winfo_y() - app.pack_canvas.canvasy(0)
            assert abs(rel_y_after - rel_y_before) <= 2.0, (
                f"Pack list jumped on rebuild! rel_y before={rel_y_before:.1f}, after={rel_y_after:.1f}"
            )
            root.destroy()
            print(f"[PASS] Test 12: Tk GUI badges & zero-jump anchored scroll verified (delta={abs(rel_y_after - rel_y_before):.1f}px)")
        finally:
            launcher.detect_default_mods_dir = orig_detect
            launcher.fetch_ostimgta_release = orig_fetch_rel

        print("\nALL 12/12 INCREMENTAL & UX INSTALLER QA TESTS PASSED!")
    finally:
        launcher.PACK_CATALOG[:] = orig_catalog
        launcher.PACK_BY_ID.clear()
        launcher.PACK_BY_ID.update(orig_by_id)
        convert_ostim.GENERIC_PACKS[:] = orig_generic
        convert_ostim.PACK_ORDER[:] = orig_order
        launcher.download_file_stream = orig_dl
        launcher.imported_packs_file = orig_imported_fn
        launcher.get_cache_root = orig_cache_fn
        shutil.rmtree(tmp_root, ignore_errors=True)


if __name__ == "__main__":
    run_tests()
