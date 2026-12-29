#!/usr/bin/env python3
"""
Builds a PyInstaller-free portable OStimGTA_Installer package:
  - OStimGTA_Installer.exe  (tiny native MSVC launcher stub with icon, manifest, VersionInfo)
  - _installer/             (official PSF-signed Python 3.14 runtime + stdlib zip + site-packages + tools/*.py)

Then optionally packages a complete test release zip alongside OStimGTA.asi.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.metadata as importlib_meta
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

VERSION = "5.8.0.2"
REPO_ROOT = Path(__file__).resolve().parent.parent
TOOLS_DIR = REPO_ROOT / "tools"
PREBUILT_STUB_EXE = TOOLS_DIR / "prebuilt" / "OStimGTA_Installer.exe"
OUT_STAGE_DIR = REPO_ROOT / "release" / f"OStimGTA_v{VERSION}"
OUT_ZIP_PATH = REPO_ROOT / "release" / f"OStimGTA_v{VERSION}.zip"

PYTHON_BASE = Path(sys.base_prefix)
PY_TAG = f"python{sys.version_info.major}{sys.version_info.minor}"

CORE_PY_FILES = [
    "pythonw.exe",
    "python3.dll",
    f"{PY_TAG}.dll",
    "vcruntime140.dll",
    "vcruntime140_1.dll",
]

DLLS_TO_COPY = [
    "python_lib.cat",
    "libcrypto-3.dll",
    "libffi-8.dll",
    "libssl-3.dll",
    "sqlite3.dll",
    "tcl86t.dll",
    "tk86t.dll",
    "zlib1.dll",
    "_asyncio.pyd",
    "_bz2.pyd",
    "_ctypes.pyd",
    "_decimal.pyd",
    "_elementtree.pyd",
    "_hashlib.pyd",
    "_lzma.pyd",
    "_multiprocessing.pyd",
    "_overlapped.pyd",
    "_queue.pyd",
    "_socket.pyd",
    "_sqlite3.pyd",
    "_ssl.pyd",
    "_tkinter.pyd",
    "_uuid.pyd",
    "_zoneinfo.pyd",
    "_zstd.pyd",
    "pyexpat.pyd",
    "select.pyd",
    "unicodedata.pyd",
    "winsound.pyd",
]

STDLIB_SKIP_DIRS = {
    "__pycache__",
    "site-packages",
    "test",
    "tests",
    "idlelib",
    "turtledemo",
    "ensurepip",
    "venv",
    "pydoc_data",
    "lib2to3",
    "tkinter/test",
}

REQUIRED_DISTS = [
    "numpy",
    "pillow",
    "py7zr",
    "pycryptodomex",
    "pybcj",
    "inflate64",
    "multivolumefile",
    "pyppmd",
    "brotli",
    "texttable",
    "psutil",
    "requests",
    "urllib3",
    "certifi",
    "idna",
    "charset-normalizer",
]

TOOL_SCRIPTS = [
    "launcher.py",
    "convert_ostim.py",
    "ostim_retarget.py",
    "bsa_extract.py",
    "convert_slal.py",
    "convert_sims4_ww.py",
    "convert_vam.py",
    "inspect_hkx.py",
    "bake_contacts.py",
    "audit_animations.py",
    "oanim_writer.py",
    "ostim_icon.ico",
    "tribute_qr_ru.png",
    "tribute_qr_en.png",
]

VS_VCVARS = Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat")


def compile_stub(out_exe: Path) -> None:
    build_tmp = TOOLS_DIR / "build" / "portable_stub_work"
    build_tmp.mkdir(parents=True, exist_ok=True)
    res_path = build_tmp / "installer_stub.res"
    obj_path = build_tmp / "installer_stub.obj"

    bat_path = build_tmp / "compile_stub.bat"
    bat_path.write_text(
        "@echo off\n"
        f'call "{VS_VCVARS}" >nul || exit /b 1\n'
        f'rc /nologo /fo "{res_path}" "{TOOLS_DIR / "installer_stub.rc"}" || exit /b 2\n'
        f'cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /utf-8 '
        f'/Fo:"{obj_path}" "{TOOLS_DIR / "installer_stub.cpp"}" '
        f'"{res_path}" /Fe:"{out_exe}" '
        f'/link /SUBSYSTEM:WINDOWS /MANIFEST:NO user32.lib kernel32.lib || exit /b 3\n',
        encoding="utf-8",
    )
    print(f"[MSVC] Compiling {out_exe.name}...")
    proc = subprocess.run(["cmd.exe", "/c", str(bat_path)], capture_output=True, text=True)
    if proc.returncode != 0:
        print(proc.stdout)
        print(proc.stderr)
        raise RuntimeError(f"MSVC compilation failed (rc={proc.returncode})")
    if proc.stdout.strip():
        print(proc.stdout.strip())
    print(f"[MSVC] Built {out_exe} ({out_exe.stat().st_size:,} bytes)")


def build_stdlib_zip(out_zip: Path) -> None:
    lib_dir = PYTHON_BASE / "Lib"
    print(f"[Stdlib] Packing {lib_dir} -> {out_zip.name}...")
    count = 0
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for root, dirs, files in os.walk(lib_dir):
            rel_root = Path(root).relative_to(lib_dir)
            rel_posix = rel_root.as_posix()
            # Prune skipped directories
            pruned = []
            for d in dirs:
                child_rel = f"{rel_posix}/{d}" if rel_posix != "." else d
                if d in STDLIB_SKIP_DIRS or child_rel in STDLIB_SKIP_DIRS:
                    continue
                pruned.append(d)
            dirs[:] = pruned
            for fn in files:
                if fn.endswith((".pyc", ".pyo")):
                    continue
                full = Path(root) / fn
                arc = (rel_root / fn).as_posix()
                zf.write(full, arc)
                count += 1
    print(f"[Stdlib] Packed {count} files ({out_zip.stat().st_size / 1024 / 1024:.2f} MB)")


def copy_dist_packages(site_packages_dst: Path) -> None:
    site_packages_dst.mkdir(parents=True, exist_ok=True)
    total_files = 0
    for dist_name in REQUIRED_DISTS:
        dist = importlib_meta.distribution(dist_name)
        dist_files = dist.files or []
        copied = 0
        for rel in dist_files:
            parts = rel.parts
            # Skip tests, benchmarks, __pycache__, scripts outside site-packages (../..)
            if any(p == ".." for p in parts):
                continue
            if any(p in ("__pycache__", "tests", "test", "benchmarks") for p in parts):
                continue
            if rel.suffix in (".pyc", ".pyo", ".c", ".h", ".pxd", ".pyi", ".a", ".lib"):
                continue
            src = Path(dist.locate_file(rel))
            if not src.is_file():
                continue
            dst = site_packages_dst / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            copied += 1
            total_files += 1
        print(f"  [pkg] {dist_name:20s} -> {copied} files")
    print(f"[SitePackages] Copied {total_files} files total")


def copy_tcl_tk(inst_dir: Path) -> None:
    tcl_src = PYTHON_BASE / "tcl"
    tcl_dst = inst_dir / "tcl"
    for sub in ("tcl8.6", "tk8.6"):
        src = tcl_src / sub
        dst = tcl_dst / sub
        shutil.copytree(
            src,
            dst,
            ignore=shutil.ignore_patterns("demos", "tzdata", "images", "msgs"),
        )
    print("[Tcl/Tk] Copied tcl8.6 + tk8.6")


def build_installer_runtime(inst_dir: Path) -> None:
    inst_dir.mkdir(parents=True, exist_ok=True)

    # 1. Core PSF-signed binaries
    for fn in CORE_PY_FILES:
        src = PYTHON_BASE / fn
        if not src.is_file():
            raise FileNotFoundError(f"Missing core Python file: {src}")
        shutil.copy2(src, inst_dir / fn)

    # 2. Signed DLLs / PYDs
    dlls_dst = inst_dir / "DLLs"
    dlls_dst.mkdir(parents=True, exist_ok=True)
    for fn in DLLS_TO_COPY:
        src = PYTHON_BASE / "DLLs" / fn
        if src.is_file():
            shutil.copy2(src, dlls_dst / fn)
        else:
            print(f"  [warn] optional DLL not found: {fn}")

    # 3. Stdlib zip + ._pth isolation file
    build_stdlib_zip(inst_dir / f"{PY_TAG}.zip")
    pth_content = "\n".join([
        f"{PY_TAG}.zip",
        "DLLs",
        "site-packages",
        ".",
        "import site",
        "",
    ])
    (inst_dir / f"{PY_TAG}._pth").write_text(pth_content, encoding="utf-8")

    # 4. Tcl/Tk
    copy_tcl_tk(inst_dir)

    # 5. Third-party packages
    copy_dist_packages(inst_dir / "site-packages")

    # 6. OStimGTA tool scripts + icon
    for fn in TOOL_SCRIPTS:
        src = TOOLS_DIR / fn
        if not src.is_file():
            raise FileNotFoundError(f"Missing tool script: {src}")
        shutil.copy2(src, inst_dir / fn)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(131072):
            h.update(chunk)
    return h.hexdigest().upper()


def package_release_zip(stage_dir: Path, out_zip: Path) -> None:
    # Copy freshly built OStimGTA.asi and current release docs from repo root
    for fn in ("OStimGTA.asi", "README.md", "README.ru.md", "LICENSE", "NOTICE.md"):
        src = REPO_ROOT / fn
        if src.is_file():
            if fn in ("README.md", "README.ru.md"):
                # Keep direct Tribute links on GitHub README, but strip .tg URLs inside the zip
                # so Windows Defender Cloud never flags the archive on .tg heuristics.
                import re
                txt = src.read_text(encoding="utf-8")
                txt = re.sub(
                    r"https://web\.tribute\.tg/\S+?(?=[)\s\"'])",
                    "https://github.com/charleskleinman/OStimGTA/blob/main/.github/FUNDING.yml",
                    txt,
                )
                (stage_dir / fn).write_text(txt, encoding="utf-8")
            else:
                shutil.copy2(src, stage_dir / fn)
        elif fn == "OStimGTA.asi":
            raise FileNotFoundError(f"Missing freshly built {src}; run build.bat first")

    # Generate fresh SHA256SUMS.txt
    sums_lines = []
    for fn in ("OStimGTA.asi", "OStimGTA_Installer.exe"):
        p = stage_dir / fn
        if p.is_file():
            sums_lines.append(f"{sha256_file(p)}  {fn}")
    (stage_dir / "SHA256SUMS.txt").write_text("\n".join(sums_lines) + "\n", encoding="utf-8")

    print(f"[Zip] Creating {out_zip}...")
    if out_zip.exists():
        out_zip.unlink()
    with zipfile.ZipFile(out_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for p in sorted(stage_dir.rglob("*")):
            if p.is_file():
                zf.write(p, p.relative_to(stage_dir).as_posix())
    print(f"[Zip] Done: {out_zip} ({out_zip.stat().st_size / 1024 / 1024:.2f} MB)")

    # Write top-level release SHA256SUMS.txt for GitHub release assets
    gh_sums = [
        f"{sha256_file(stage_dir / 'OStimGTA.asi')}  OStimGTA.asi",
        f"{sha256_file(out_zip)}  {out_zip.name}",
    ]
    pengvin = REPO_ROOT / "release" / f"OStimGTA_PengVIn_v{VERSION}.zip"
    if pengvin.is_file():
        gh_sums.append(f"{sha256_file(pengvin)}  {pengvin.name}")
    (REPO_ROOT / "release" / "SHA256SUMS.txt").write_text("\n".join(gh_sums) + "\n", encoding="utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build portable OStimGTA_Installer package")
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=OUT_STAGE_DIR,
        help=f"Output staging directory (default: {OUT_STAGE_DIR})",
    )
    parser.add_argument(
        "--no-zip",
        action="store_true",
        help="Build OStimGTA_Installer.exe + _installer/ (+ local OStimGTA.asi) without writing release zip or SHA256SUMS.txt",
    )
    parser.add_argument(
        "--rebuild-stub",
        action="store_true",
        help="Force recompiling OStimGTA_Installer.exe (avoid unless installer_stub.cpp changed, to preserve Defender cloud reputation)",
    )
    args = parser.parse_args(argv)
    stage_dir: Path = args.out_dir

    if stage_dir.exists():
        shutil.rmtree(stage_dir)
    stage_dir.mkdir(parents=True, exist_ok=True)

    if not args.rebuild_stub and PREBUILT_STUB_EXE.is_file():
        shutil.copy2(PREBUILT_STUB_EXE, stage_dir / "OStimGTA_Installer.exe")
        print(f"[Stub] Reusing prebuilt {PREBUILT_STUB_EXE} (SHA-256: {sha256_file(stage_dir / 'OStimGTA_Installer.exe')})")
    else:
        compile_stub(stage_dir / "OStimGTA_Installer.exe")
        PREBUILT_STUB_EXE.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(stage_dir / "OStimGTA_Installer.exe", PREBUILT_STUB_EXE)
    build_installer_runtime(stage_dir / "_installer")
    if args.no_zip:
        src_asi = REPO_ROOT / "OStimGTA.asi"
        if src_asi.is_file():
            shutil.copy2(src_asi, stage_dir / "OStimGTA.asi")
        print(f"[Preview] Built portable installer in {stage_dir}")
    else:
        package_release_zip(stage_dir, OUT_ZIP_PATH)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
