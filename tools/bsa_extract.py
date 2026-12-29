#!/usr/bin/env python3
"""
Pure-Python Skyrim BSA (v104 LE / v105 SE/AE) pack asset extractor.

Extracts only OStim / SLAL animation-pack relevant files (.hkx, SKSE/Plugins/OStim,
SLAnims, Interface/OStim, Interface/translations, Sound/fx/OStim, FNIS animlists,
timed annotations) so large Skyrim mod BSAs unpack quickly without dumping unrelated
world textures or meshes.

Zero external dependencies:
  - v104 (Skyrim LE): stdlib zlib
  - v105 (Skyrim SE/AE): uses `lz4.frame` if installed, otherwise pure-Python LZ4
    frame + block decoder.
"""

from __future__ import annotations

import os
import struct
import zlib
from typing import Callable, List, Optional, Tuple


BSA_MAGIC = b"BSA\x00"
BSA_VER_SKYRIM_LE = 104
BSA_VER_SKYRIM_SE = 105

FLAG_INCLUDE_DIR_NAMES = 0x0001
FLAG_INCLUDE_FILE_NAMES = 0x0002
FLAG_COMPRESSED_BY_DEFAULT = 0x0004
FLAG_EMBED_FILE_NAMES = 0x0100

LZ4_FRAME_MAGIC = 0x184D2204


def _lz4_decompress_block(src: bytes, pos: int, end: int, out: bytearray) -> None:
    """Decode a single raw LZ4 block into `out`."""
    while pos < end:
        token = src[pos]
        pos += 1

        lit_len = token >> 4
        if lit_len == 15:
            while pos < end:
                extra = src[pos]
                pos += 1
                lit_len += extra
                if extra != 255:
                    break

        if lit_len:
            out.extend(src[pos : pos + lit_len])
            pos += lit_len

        if pos >= end:
            break

        if pos + 2 > end:
            raise ValueError("Truncated LZ4 match offset")
        offset = src[pos] | (src[pos + 1] << 8)
        pos += 2
        if offset == 0 or offset > len(out):
            raise ValueError(f"Invalid LZ4 match offset: {offset} (out={len(out)})")

        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while pos < end:
                extra = src[pos]
                pos += 1
                match_len += extra
                if extra != 255:
                    break

        # Handle overlapping copy (offset < match_len) safely
        start = len(out) - offset
        if offset >= match_len:
            out.extend(out[start : start + match_len])
        else:
            for _ in range(match_len):
                out.append(out[start])
                start += 1


def decompress_lz4_frame(data: bytes) -> bytes:
    """Decompress an LZ4 Frame (Skyrim SE/AE BSA v105)."""
    try:
        import lz4.frame  # type: ignore

        return lz4.frame.decompress(data)
    except ImportError:
        pass

    n = len(data)
    if n < 7:
        raise ValueError("LZ4 frame too short")
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic != LZ4_FRAME_MAGIC:
        raise ValueError(f"Bad LZ4 frame magic: 0x{magic:08x}")

    flg = data[4]
    # bd = data[5]
    pos = 6
    has_block_checksum = bool(flg & 0x10)
    has_content_size = bool(flg & 0x08)
    has_dict_id = bool(flg & 0x01)

    if has_content_size:
        pos += 8
    if has_dict_id:
        pos += 4
    pos += 1  # header checksum byte

    out = bytearray()
    while pos + 4 <= n:
        block_size = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        if block_size == 0:
            break
        is_uncompressed = bool(block_size & 0x80000000)
        size = block_size & 0x7FFFFFFF
        if pos + size > n:
            raise ValueError("Truncated LZ4 block")
        if is_uncompressed:
            out.extend(data[pos : pos + size])
        else:
            _lz4_decompress_block(data, pos, pos + size, out)
        pos += size
        if has_block_checksum:
            pos += 4
    return bytes(out)


def is_relevant_bsa_entry(rel_path: str) -> bool:
    """Return True if a BSA virtual path is relevant to OStim/SLAL animation packs."""
    norm = rel_path.replace("\\", "/").lstrip("/").lower()
    if not norm:
        return False
    if norm.startswith((
        "skse/plugins/ostim/",
        "slanims/",
        "interface/ostim/",
        "interface/translations/",
        "sound/fx/ostim/",
    )):
        return True
    if norm.startswith("meshes/actors/character/animations/"):
        if norm.endswith((".hkx", ".txt", ".json")):
            return True
    if norm.endswith(".hkx"):
        # Skip non-animation Havok files (behaviors, skeletons, ragdolls)
        if any(tok in norm for tok in ("/behaviors/", "/character assets/", "skeleton", "ragdoll")):
            return False
        return True
    base = os.path.basename(norm)
    if base.startswith("annotations") and base.endswith(".json"):
        return True
    return False


def _read_bstring(buf: bytes, pos: int) -> Tuple[str, int]:
    """Read length-prefixed (uint8) string from BSA (may include trailing NUL)."""
    ln = buf[pos]
    pos += 1
    raw = buf[pos : pos + ln]
    pos += ln
    if raw.endswith(b"\x00"):
        raw = raw[:-1]
    return raw.decode("utf-8", errors="replace"), pos


def extract_bsa_pack_assets(
    bsa_path: str,
    dest_dir: str,
    *,
    filter_fn: Callable[[str], bool] = is_relevant_bsa_entry,
    log_cb: Optional[Callable[[str], None]] = None,
) -> int:
    """Extract relevant pack files from a Skyrim LE/SE BSA into `dest_dir`."""
    if not os.path.isfile(bsa_path):
        return 0

    with open(bsa_path, "rb") as fh:
        header = fh.read(36)
        if len(header) < 36 or header[:4] != BSA_MAGIC:
            return 0
        (
            version,
            offset,
            archive_flags,
            folder_count,
            file_count,
            _total_folder_name_len,
            total_file_name_len,
            _file_flags,
        ) = struct.unpack("<8I", header[4:36])

        if version not in (BSA_VER_SKYRIM_LE, BSA_VER_SKYRIM_SE):
            if log_cb:
                log_cb(f"[BSA] Unsupported BSA version {version} in {os.path.basename(bsa_path)}")
            return 0

        has_dir_names = bool(archive_flags & FLAG_INCLUDE_DIR_NAMES)
        has_file_names = bool(archive_flags & FLAG_INCLUDE_FILE_NAMES)
        default_compressed = bool(archive_flags & FLAG_COMPRESSED_BY_DEFAULT)
        embed_file_names = bool(archive_flags & FLAG_EMBED_FILE_NAMES)

        if not has_file_names:
            return 0

        # Folder records
        fh.seek(offset)
        folder_counts: List[int] = []
        if version == BSA_VER_SKYRIM_SE:
            rec_bytes = fh.read(folder_count * 24)
            for i in range(folder_count):
                _h, cnt, _pad, _off = struct.unpack_from("<QIIQ", rec_bytes, i * 24)
                folder_counts.append(cnt)
        else:
            rec_bytes = fh.read(folder_count * 16)
            for i in range(folder_count):
                _h, cnt, _off = struct.unpack_from("<QII", rec_bytes, i * 16)
                folder_counts.append(cnt)

        # File record blocks (folder name + file records)
        # Layout immediately follows folder records sequentially.
        entries: List[Tuple[str, int, int]] = []  # (dir_name, raw_size_field, data_offset)
        for cnt in folder_counts:
            if has_dir_names:
                name_len_b = fh.read(1)
                if not name_len_b:
                    break
                name_len = name_len_b[0]
                dir_raw = fh.read(name_len)
                if dir_raw.endswith(b"\x00"):
                    dir_raw = dir_raw[:-1]
                dir_name = dir_raw.decode("utf-8", errors="replace")
            else:
                dir_name = ""
            frec_raw = fh.read(cnt * 16)
            for j in range(cnt):
                _fh, fsize, foff = struct.unpack_from("<QII", frec_raw, j * 16)
                entries.append((dir_name, fsize, foff))

        # File name block (NUL-terminated strings)
        names_raw = fh.read(total_file_name_len)
        file_names = [
            b.decode("utf-8", errors="replace")
            for b in names_raw.split(b"\x00")[: len(entries)]
        ]

        dest_abs = os.path.abspath(dest_dir)
        os.makedirs(dest_abs, exist_ok=True)
        extracted = 0

        for idx, (dir_name, raw_size, foff) in enumerate(entries):
            if idx >= len(file_names):
                break
            fname = file_names[idx]
            rel_path = f"{dir_name}/{fname}" if dir_name else fname
            rel_path = rel_path.replace("\\", "/").lstrip("/")
            if not filter_fn(rel_path):
                continue

            is_compressed = default_compressed ^ bool(raw_size & 0x40000000)
            data_size = raw_size & 0x3FFFFFFF
            if data_size == 0:
                continue

            fh.seek(foff)
            blob = fh.read(data_size)
            pos = 0
            if embed_file_names and blob:
                ln = blob[0]
                pos = 1 + ln
                if pos > len(blob):
                    continue

            payload = blob[pos:]
            if is_compressed:
                if len(payload) < 4:
                    continue
                # First 4 bytes = uncompressed size
                comp_body = payload[4:]
                try:
                    if version == BSA_VER_SKYRIM_SE:
                        payload = decompress_lz4_frame(comp_body)
                    else:
                        payload = zlib.decompress(comp_body)
                except Exception:
                    continue

            # Zip-slip protection
            target_path = os.path.abspath(os.path.join(dest_abs, *rel_path.split("/")))
            if not target_path.startswith(dest_abs + os.sep):
                continue
            os.makedirs(os.path.dirname(target_path), exist_ok=True)
            with open(target_path, "wb") as out_f:
                out_f.write(payload)
            extracted += 1

    if log_cb and extracted > 0:
        log_cb(f"[BSA] Extracted {extracted} pack asset(s) from {os.path.basename(bsa_path)}")
    return extracted


def ensure_bsas_extracted(
    root: str,
    *,
    log_cb: Optional[Callable[[str], None]] = None,
) -> int:
    """Scan `root` for .bsa files and extract relevant pack assets once per BSA."""
    if not os.path.isdir(root):
        return 0
    total_extracted = 0
    for dp, dn, fn in os.walk(root):
        dn[:] = [d for d in sorted(dn) if d not in ("__MACOSX", ".git")]
        for f in sorted(fn):
            if not f.lower().endswith(".bsa"):
                continue
            bsa_path = os.path.join(dp, f)
            try:
                st = os.stat(bsa_path)
            except OSError:
                continue
            stamp_sig = f"{st.st_size}:{int(st.st_mtime)}"
            stamp_path = os.path.join(dp, f".bsa_extracted_{f}.stamp")
            if os.path.isfile(stamp_path):
                try:
                    with open(stamp_path, "r", encoding="utf-8") as sf:
                        if sf.read().strip() == stamp_sig:
                            continue
                except OSError:
                    pass
            n = extract_bsa_pack_assets(bsa_path, dp, log_cb=log_cb)
            total_extracted += n
            try:
                with open(stamp_path, "w", encoding="utf-8") as sf:
                    sf.write(stamp_sig)
            except OSError:
                pass
    return total_extracted
