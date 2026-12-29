#!/usr/bin/env python3
"""
OStimGTA Standalone GUI Installer & Pack Manager (tkinter, dark OStim theme).

Features:
  - Bilingual RU / EN UI (auto-detected from Windows locale + instant toggle).
  - Auto-detects VODKA / Larp / VIctory mods folder, ViceHook.dll, and OStimGTA.asi.
  - Built-in OStimNG base (GPL-3.0) + universal importer for any GitHub repo or local .zip/.7z OStim pack.
  - Preserves existing installed packs on OStimGTA.asi updates and auto-bakes contact_tracks.bin.
  - Persistent download & extract cache in %LOCALAPPDATA%\\OStimGTA_Installer\\cache\\
    plus incremental .oanim manifest cache reuse in convert_ostim.py.
  - Thread-safe live progress bar (MB/s download speed, extraction, clip conversion),
    safe cancellation, and collapsible log panel.
  - Strict one-button Install / Update: OStimNG base + all imported packs stay active
    (no per-pack checkboxes; remove via ✕), OStimGTA.asi is auto-updated from GitHub
    Releases (SHA-256 verified), and pack download/conversion is skipped when unchanged.
  - PyInstaller --onefile ready (multiprocessing.freeze_support()).
"""

from __future__ import annotations

import ctypes
import glob
import hashlib
import json
import locale
import math
import multiprocessing
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import webbrowser
import zipfile
import re
from dataclasses import dataclass, field, replace
from typing import Callable, Dict, List, Optional, Set, Tuple

import tkinter as tk
from tkinter import filedialog, font as tkfont, messagebox, ttk

try:
    import numpy as _np  # type: ignore
    from PIL import Image as _PilImage, ImageDraw as _PilImageDraw, ImageTk as _PilImageTk  # type: ignore
    _HAS_ANIM_PIL = True
except Exception:
    _np = None  # type: ignore
    _PilImage = None  # type: ignore
    _PilImageDraw = None  # type: ignore
    _PilImageTk = None  # type: ignore
    _HAS_ANIM_PIL = False

try:
    import requests  # type: ignore
except ImportError:
    requests = None

# Ensure sibling tools/ modules can be imported in both dev and frozen modes
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

try:
    import convert_ostim  # noqa: E402
except ImportError:
    from tools import convert_ostim  # type: ignore  # noqa: E402
try:
    import bake_contacts  # noqa: E402
except ImportError:
    from tools import bake_contacts  # type: ignore  # noqa: E402
try:
    import convert_sims4_ww  # noqa: E402, F401
    import convert_vam  # noqa: E402, F401
except ImportError:
    try:
        from tools import convert_sims4_ww, convert_vam  # type: ignore  # noqa: E402, F401
    except ImportError:
        pass

# ---------------------------------------------------------------------------
# Constants, Palette & Base Pack Catalog
# ---------------------------------------------------------------------------

APP_TITLE = "OStimGTA Installer"
APP_VERSION = "5.8.0.2"
VICEHOOK_RELEASES_URL = "https://github.com/0x000NULL/vicehook/releases"
OSTIMGTA_RELEASES_API = "https://api.github.com/repos/charleskleinman/OStimGTA/releases/latest"
SUPPORT_FUNDING_YML_URL = "https://raw.githubusercontent.com/charleskleinman/OStimGTA/main/.github/FUNDING.yml"
SUPPORT_FALLBACK_URL = "https://github.com/charleskleinman/OStimGTA"
_SUPPORT_URLS_CACHE: Dict[str, str] = {}
ASI_NAME = "OStimGTA.asi"
USER_AGENT = f"OStimGTA-Installer/{APP_VERSION}"

# OStim Dark Palette
BG_MAIN = "#13151C"
BG_CARD = "#1C1F2B"
BG_CARD_ALT = "#232738"
BG_INPUT = "#0E1016"
BORDER = "#2C3144"
ACCENT = "#E93F8F"
ACCENT_HOVER = "#FF58A6"
ACCENT_DISABLED = "#582841"
TEXT_PRIMARY = "#E6E8F0"
TEXT_SECONDARY = "#949BA8"
COLOR_GREEN = "#3AD186"
COLOR_AMBER = "#F5B749"
COLOR_RED = "#F05D6C"
COLOR_CYAN = "#4FC3F7"
COLOR_PURPLE = "#B58BFF"


@dataclass(frozen=True)
class DownloadItem:
    key: str                               # unique cache filename stem
    url: str                               # verified direct HTTP 200 URL (pinned fallback)
    github_release_repo: Optional[str] = None
    asset_substring: Optional[str] = None  # match release asset filename (case-insensitive)
    extract_subdir: str = ""               # relative subdir under pack_dir (empty = pack_dir root)


@dataclass(frozen=True)
class PackInfo:
    pack_id: str                           # canonical convert_ostim pack name
    display_en: str
    display_ru: str
    scenes: int
    approx_mb: int
    cache_folder: str                      # folder name under cache/packs/ (or special "__base__")
    page_url: str
    downloads: Tuple[DownloadItem, ...]
    required: bool = False
    needs_assorted_patches: bool = False
    manual_only: bool = False
    tier: int = 2                          # licence tier: 1 open, 2 no licence, 3 Skyrim-only, 4 porting forbidden
    repo: str = ""                         # owner/name on GitHub: copied by the row button, matched by the importer
    generic: bool = False                  # added through the universal importer (layout auto-detected)
    note: str = ""                         # imported packs: the repository description from GitHub
    anims: int = 0                         # animation clips (.hkx) the pack brings
    dep_group: str = ""                    # optional group id keeping dependent packs together when sorting


PACK_CATALOG: List[PackInfo] = [
    PackInfo(
        pack_id="OStim",
        display_en="OStimNG Base (Required)",
        display_ru="OStimNG База (обязательно)",
        scenes=374,
        approx_mb=85,
        cache_folder="__base__",
        page_url="https://github.com/VersuchDrei/OStimNG",
        downloads=(
            DownloadItem(
                key="ostimng_main",
                url="https://github.com/VersuchDrei/OStimNG/archive/refs/heads/main.zip",
            ),
        ),
        required=True,
        tier=1,
        repo="VersuchDrei/OStimNG",
        anims=972,
    ),
]


@dataclass(frozen=True)
class ReferencePack:
    """Read-only directory entry shown for user reference (copy link only, never auto-downloaded)."""
    pack_id: str
    display_en: str
    display_ru: str
    scenes: int
    anims: int
    tier: int                              # 1 open licence, 2 no licence, 3 Skyrim-only, 4 porting forbidden
    repos: Tuple[str, ...] = ()            # GitHub owner/name links copied by the row button
    page_url: str = ""                     # External mod page URL (e.g. Nexus Mods) when not on GitHub
    note_ru: str = ""
    note_en: str = ""
    dep_group: str = ""                    # optional group id keeping dependent packs together when sorting

    @property
    def repo(self) -> str:
        return self.repos[0] if self.repos else ""


@dataclass(frozen=True)
class AudioReferencePack:
    """Read-only directory entry for popular OStim / PPA voice & sound packs."""
    pack_id: str
    display_en: str
    display_ru: str
    tier: int                              # 1 open-source GitHub, 2 popular Nexus/LL community pack
    repo: str = ""                         # GitHub owner/name (if hosted on GitHub)
    page_url: str = ""                     # Nexus Mods / LoversLab URL
    note_ru: str = ""
    note_en: str = ""
    tag_ru: str = ""
    tag_en: str = ""


AUDIO_REFERENCE_PACKS: List[AudioReferencePack] = [
    AudioReferencePack(
        pack_id="OSound",
        display_en="OSound (Sairion350)",
        display_ru="OSound (Sairion350)",
        tier=1,
        repo="Sairion350/OSound",
        note_ru="Открытый звуковой модуль OStim (GPL-3.0) — поцелуи (kiss) и базовые звуковые эффекты",
        note_en="Open-source OStim sound module (GPL-3.0) — kiss vocal clips & foley SFX",
        tag_ru="GitHub · GPL-3.0",
        tag_en="GitHub · GPL-3.0",
    ),
    AudioReferencePack(
        pack_id="OSSO",
        display_en="OStim Standalone Sound Overhaul (OSSO)",
        display_ru="OStim Standalone Sound Overhaul (OSSO)",
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/120663",
        note_ru="Топ-1 звуковой оверхол для OStim SA — стоны, оргазмы, дыхание и фоли-эффекты",
        note_en="#1 OStim SA sound overhaul — realistic moans, climaxes, breathing & foley",
        tag_ru="Nexus Mods · Хит",
        tag_en="Nexus Mods · Top",
    ),
    AudioReferencePack(
        pack_id="PPA_Voice_Packs",
        display_en="PPA Voice Packs (Kelly / Vaelira / Elowen — Nexus Search)",
        display_ru="Голосовые паки PPA (Kelly / Vaelira / Elowen — поиск Nexus)",
        tier=2,
        page_url="https://www.nexusmods.com/games/skyrimspecialedition/mods?keyword=PPA+voice",
        note_ru="Популярные PPA-озвучки для OStim/SexLab — скачайте архив и импортируйте кнопкой «Из архива…»",
        note_en="Popular PPA voice addons for OStim/SexLab — download archive & import via «From archive…»",
        tag_ru="Nexus · PPA",
        tag_en="Nexus · PPA",
    ),
    AudioReferencePack(
        pack_id="SOSVoicePack",
        display_en="Simply Open Source Voice Pack (SOSVoicePack)",
        display_ru="Simply Open Source Voice Pack (SOSVoicePack)",
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/92904",
        note_ru="Открытый набор голосовых ассетов для Skyrim (свободное использование)",
        note_en="Open-source voice resource pack for Skyrim (free to use & repurpose)",
        tag_ru="Nexus · Open",
        tag_en="Nexus · Open",
    ),
    AudioReferencePack(
        pack_id="DBVO_Studio",
        display_en="DBVO Studio (OStim / PPA Voice Pack Builder)",
        display_ru="DBVO Studio (конструктор голосовых паков OStim / PPA)",
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/196485",
        note_ru="Генерация кастомных ИИ-голосов и голосовых паков для OStim / PPA (.wav)",
        note_en="Generate custom AI voice packs for OStim & PPA workflows (.wav)",
        tag_ru="Nexus · Инструмент",
        tag_en="Nexus · Tool",
    ),
    AudioReferencePack(
        pack_id="Nexus_OStim_Audio_Search",
        display_en="Browse More OStim Voice & Sound Packs (Nexus Mods)",
        display_ru="Ещё голосовые и звуковые паки OStim (поиск Nexus Mods)",
        tier=2,
        page_url="https://www.nexusmods.com/games/skyrimspecialedition/mods?keyword=ostim+voice",
        note_ru="Скачайте любой архив (.zip / .7z / .bsa) и импортируйте кнопкой «Из архива…» выше",
        note_en="Download any archive (.zip / .7z / .bsa) and import it with «From archive…» above",
        tag_ru="Каталог Nexus",
        tag_en="Nexus Catalog",
    ),
    AudioReferencePack(
        pack_id="LL_Audio_Catalog",
        display_en="Browse Community Voice Packs (LoversLab Audio)",
        display_ru="Голосовые паки сообщества (раздел Audio на LoversLab)",
        tier=2,
        page_url="https://www.loverslab.com/files/category/166-audio/",
        note_ru="Популярные паки стонов и озвучки (Skyrim / OStim / SexLab) — импорт через «Из архива…»",
        note_en="Popular moan & voice packs (Skyrim / OStim / SexLab) — import via «From archive…»",
        tag_ru="Каталог LL",
        tag_en="LL Catalog",
    ),
]


# Short per-pack note for PACK_CATALOG entries (OStim base).
PACK_NOTES: Dict[str, Tuple[str, str]] = {
    "OStim": ("GPL-3.0", "GPL-3.0"),
}

# Informational reference directory grouped by licence tier (copy-link only).
REFERENCE_PACKS: List[ReferencePack] = [
    ReferencePack(
        pack_id="OARE",
        display_en="OARE (Open Animations Romance & Erotica)",
        display_ru="OARE (Романтика и эротика)",
        scenes=289,
        anims=1672,
        tier=1,
        repos=("acepleiades/OARE-for-OStim-SA",),
        note_ru="Своя лицензия: перенос в другие игры прямо разрешён",
        note_en="Own licence: retargeting to other games explicitly allowed",
    ),
    ReferencePack(
        pack_id="SolePurpose",
        display_en="Sole Purpose for OStim Standalone",
        display_ru="Sole Purpose for OStim Standalone",
        scenes=36,
        anims=72,
        tier=1,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/109637",
        note_ru="CallMeMoon: перенос в другие игры разрешён с указанием автора",
        note_en="CallMeMoon: porting to other games allowed with author credit",
    ),
    ReferencePack(
        pack_id="Lovemaking",
        display_en="Lovemaking Compendium",
        display_ru="Lovemaking Compendium",
        scenes=353,
        anims=714,
        tier=2,
        repos=("MoonTheAtticLover/Lovemaking-Compendium-for-OStim-Standalone",),
    ),
    ReferencePack(
        pack_id="NCK30",
        display_en="NCK30's Animations (Adapted)",
        display_ru="NCK30's Animations (Adapted)",
        scenes=172,
        anims=322,
        tier=2,
        repos=("tetherball88/NCK30-s-Animations-for-Ostim-Standalone",),
    ),
    ReferencePack(
        pack_id="OSex",
        display_en="OSex Port (Vanilla + Attire + DualWield)",
        display_ru="OSex Port (Vanilla + Attire + DualWield)",
        scenes=382,
        anims=1230,
        tier=2,
        repos=(
            "tetherball88/OStim-OSA-animations-port",
            "legendofceo/skyrim_osex_se",
            "legendofceo/skyrim_osex_se_plugin_dualwield",
        ),
        note_ru="Анимации CEO, порт tetherball88",
        note_en="CEO's animations, tetherball88 port",
    ),
    ReferencePack(
        pack_id="Community",
        display_en="OStim Community Resource",
        display_ru="OStim Community Resource",
        scenes=40,
        anims=91,
        tier=2,
        repos=("acepleiades/OStim-Community-Resource",),
        note_ru="Автор за открытую лицензию, но меши/текстуры чужие",
        note_en="Author wants it open, but meshes/textures belong to others",
    ),
    ReferencePack(
        pack_id="FlufyFox",
        display_en="FlufyFox Animations for OStim Standalone",
        display_ru="FlufyFox Animations for OStim Standalone",
        scenes=183,
        anims=360,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/163176",
        note_ru="Анимации FlufyFox, порт Foamimi",
        note_en="FlufyFox's animations, Foamimi port",
    ),
    ReferencePack(
        pack_id="Mitos",
        display_en="Mitos Animations for OStim Standalone",
        display_ru="Mitos Animations for OStim Standalone",
        scenes=57,
        anims=108,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/193385",
        note_ru="Анимации Mitos, порт Foamimi",
        note_en="Mitos's animations, Foamimi port",
    ),
    ReferencePack(
        pack_id="Mike24",
        display_en="Mike24 Animations for OStim Standalone",
        display_ru="Mike24 Animations for OStim Standalone",
        scenes=16,
        anims=30,
        tier=2,
        page_url="https://www.nexusmods.com/skyrimspecialedition/mods/161612",
        note_ru="Анимации Mike24, порт Foamimi",
        note_en="Mike24's animations, Foamimi port",
    ),
    # --- Sims 4 WickedWhims (largest & most popular packs on WickedCC) ---
    ReferencePack(
        pack_id="WW_Anarcis",
        display_en="Anarcis' Animations [Sims 4 WW]",
        display_ru="Anarcis' Animations [Sims 4 WW]",
        scenes=2271,
        anims=5796,
        tier=2,
        page_url="https://wicked.cc/animations/anarcis/anarcis-animations-for-wickedwhims",
        note_ru="Sims 4 WickedWhims · 295 МБ · сюжетные и групповые",
        note_en="Sims 4 WickedWhims · 295 MB · story-driven & group",
    ),
    ReferencePack(
        pack_id="WW_Lupobianco",
        display_en="Lupobianco Animations [Sims 4 WW]",
        display_ru="Lupobianco Animations [Sims 4 WW]",
        scenes=634,
        anims=2892,
        tier=2,
        page_url="https://wicked.cc/animations/lupobianco/lupobianco-animations",
        note_ru="Sims 4 WickedWhims · 154 МБ (v2.6.4 + OLD) · стадийные серии, все категории",
        note_en="Sims 4 WickedWhims · 154 MB (v2.6.4 + OLD) · staged series, all categories",
    ),
    ReferencePack(
        pack_id="WW_Mike24",
        display_en="Mike24 Animations [Sims 4 WW]",
        display_ru="Mike24 Animations [Sims 4 WW]",
        scenes=882,
        anims=2286,
        tier=2,
        page_url="https://wicked.cc/animations/mike24/mike24-animations-for-wicked-whims",
        note_ru="Sims 4 WickedWhims · 117 МБ · Classic + DF (почётный аниматор WW)",
        note_en="Sims 4 WickedWhims · 117 MB · Classic + DF (Honorary WW animator)",
    ),
    ReferencePack(
        pack_id="WW_ooOLaLaWorld",
        display_en="ooOLaLa World's Animations [Sims 4 WW]",
        display_ru="ooOLaLa World's Animations [Sims 4 WW]",
        scenes=867,
        anims=1952,
        tier=2,
        page_url="https://wicked.cc/animations/ooolalaworld/450-anims-ooolala-worlds-sex-animations-for-wickedwhims-ts4",
        note_ru="Sims 4 WickedWhims · 105 МБ · крупный бесплатный пак",
        note_en="Sims 4 WickedWhims · 105 MB · large free pack",
    ),
    ReferencePack(
        pack_id="WW_Azmodan22",
        display_en="Azmodan22 Animations [Sims 4 WW]",
        display_ru="Azmodan22 Animations [Sims 4 WW]",
        scenes=784,
        anims=1674,
        tier=2,
        page_url="https://wicked.cc/animations/azmodan22/azmodan22-wickedwhims-sex-animations",
        note_ru="Sims 4 WickedWhims · 91 МБ · Gold + Platinum (топ-1 WickedCC)",
        note_en="Sims 4 WickedWhims · 91 MB · Gold + Platinum (#1 on WickedCC)",
    ),
    ReferencePack(
        pack_id="WW_GreyNaya",
        display_en="GreyNaya Animations [Sims 4 WW]",
        display_ru="GreyNaya Animations [Sims 4 WW]",
        scenes=449,
        anims=1506,
        tier=2,
        page_url="https://wicked.cc/animations/greynaya/greynaya-animations",
        note_ru="Sims 4 WickedWhims · 265 МБ · один из самых популярных паков (топ-2 WickedCC)",
        note_en="Sims 4 WickedWhims · 265 MB · one of the most popular packs (#2 on WickedCC)",
    ),
    ReferencePack(
        pack_id="WW_SexyLunella",
        display_en="SexyLunella Animations [Sims 4 WW]",
        display_ru="SexyLunella Animations [Sims 4 WW]",
        scenes=558,
        anims=1303,
        tier=2,
        page_url="https://wicked.cc/animations/sexylunella/may-update-sexylunella-animations-for-wickedwhims-350-anims",
        note_ru="Sims 4 WickedWhims · 101 МБ · финальный пак",
        note_en="Sims 4 WickedWhims · 101 MB · final pack",
    ),
    ReferencePack(
        pack_id="WW_Nevely42",
        display_en="Nevely42's Animations [Sims 4 WW]",
        display_ru="Nevely42's Animations [Sims 4 WW]",
        scenes=555,
        anims=1275,
        tier=2,
        page_url="https://wicked.cc/animations/nevely42/nevely42s-animations",
        note_ru="Sims 4 WickedWhims · 195 МБ · романтика, сюжетные и жёсткие сцены",
        note_en="Sims 4 WickedWhims · 195 MB · romantic, story & rough scenes",
    ),
    ReferencePack(
        pack_id="WW_E404P",
        display_en="E404P Animations [Sims 4 WW]",
        display_ru="E404P Animations [Sims 4 WW]",
        scenes=370,
        anims=1259,
        tier=2,
        page_url="https://wicked.cc/animations/e404p",
        note_ru="Sims 4 WickedWhims · 216 МБ",
        note_en="Sims 4 WickedWhims · 216 MB",
    ),
    ReferencePack(
        pack_id="WW_QuinSims",
        display_en="QuinSims Animations [Sims 4 WW]",
        display_ru="QuinSims Animations [Sims 4 WW]",
        scenes=215,
        anims=726,
        tier=2,
        page_url="https://wicked.cc/animations/quinsims/quinsims-fetish-animations",
        note_ru="Sims 4 WickedWhims · 37 МБ · BDSM / фетиш",
        note_en="Sims 4 WickedWhims · 37 MB · BDSM / fetish",
    ),
    ReferencePack(
        pack_id="WW_Creamydelicious",
        display_en="Creamydelicious Animations [Sims 4 WW]",
        display_ru="Creamydelicious Animations [Sims 4 WW]",
        scenes=229,
        anims=556,
        tier=2,
        page_url="https://wicked.cc/animations/creamydelicious/creamydelicious-animations",
        note_ru="Sims 4 WickedWhims · 389 МБ",
        note_en="Sims 4 WickedWhims · 389 MB",
    ),
    ReferencePack(
        pack_id="WW_0nizu",
        display_en="0nizu Animations [Sims 4 WW]",
        display_ru="0nizu Animations [Sims 4 WW]",
        scenes=139,
        anims=355,
        tier=2,
        page_url="https://wicked.cc/animations/0nizu/0nizu-animations-for-wickedwhims",
        note_ru="Sims 4 WickedWhims · 51 МБ · Regular + Group (топ-3 WickedCC)",
        note_en="Sims 4 WickedWhims · 51 MB · Regular + Group (#3 on WickedCC)",
    ),
    ReferencePack(
        pack_id="WW_wild_guy",
        display_en="wild_guy's Animations [Sims 4 WW]",
        display_ru="wild_guy's Animations [Sims 4 WW]",
        scenes=148,
        anims=347,
        tier=2,
        page_url="https://wicked.cc/animations/wild_guy/wild_guys-animations-for-wickedwhims",
        note_ru="Sims 4 WickedWhims · 16 МБ · MF, FF и соло (почётный аниматор WW)",
        note_en="Sims 4 WickedWhims · 16 MB · MF, FF & solo (Honorary WW animator)",
    ),
    ReferencePack(
        pack_id="Billyy",
        display_en="Billyy's Animations (Adapted)",
        display_ru="Billyy's Animations (Adapted)",
        scenes=2027,
        anims=4261,
        tier=3,
        repos=("tetherball88/billyys-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Leito",
        display_en="Leito's Animations (Adapted)",
        display_ru="Leito's Animations (Adapted)",
        scenes=405,
        anims=563,
        tier=3,
        repos=("tetherball88/leitos-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Nibbles",
        display_en="Nibbles' Animations (Adapted)",
        display_ru="Nibbles' Animations (Adapted)",
        scenes=348,
        anims=604,
        tier=3,
        repos=("tetherball88/nibbles-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="Anub",
        display_en="Anub's Animations",
        display_ru="Anub's Animations",
        scenes=1114,
        anims=1970,
        tier=4,
        repos=("tetherball88/anubs-port-to-ostim-sa",),
    ),
    ReferencePack(
        pack_id="WW_Fruitydelicious",
        display_en="Fruitydelicious Animations [Sims 4 WW]",
        display_ru="Fruitydelicious Animations [Sims 4 WW]",
        scenes=411,
        anims=924,
        tier=4,
        page_url="https://wicked.cc/animations/fruitydelicious",
        note_ru="Sims 4 WW · 387 МБ · в правилах автора: «Conversions to any other game or platform are not allowed»",
        note_en="Sims 4 WW · 387 MB · author's TOU: \"Conversions to any other game or platform are not allowed\"",
    ),
    ReferencePack(
        pack_id="WW_Khlas",
        display_en="Khlas Sex Animations [Sims 4 WW]",
        display_ru="Khlas Sex Animations [Sims 4 WW]",
        scenes=187,
        anims=444,
        tier=4,
        page_url="https://wicked.cc/animations/khlas/khlas-sex-animations",
        note_ru="Sims 4 WW · 250 МБ · в правилах автора: «Do not convert it»",
        note_en="Sims 4 WW · 250 MB · author's TOU: \"Do not convert it\"",
    ),
]


def parse_github_repo(text: str) -> Optional[str]:
    """'https://github.com/o/r/...', 'github.com/o/r.git' or 'o/r' -> 'o/r'."""
    t = text.strip().strip("<>\"' ")
    m = re.match(r"^(?:https?://)?(?:www\.)?github\.com/([\w.-]+)/([\w.-]+)", t, re.I)
    if not m:
        m = re.match(r"^([\w.-]+)/([\w.-]+)$", t)
    if not m:
        return None
    owner, name = m.group(1), m.group(2)
    if name.lower().endswith(".git"):
        name = name[:-4]
    return f"{owner}/{name}" if owner and name else None


def imported_packs_file() -> str:
    local_app = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(local_app, "OStimGTA_Installer", "imported_packs.json")


def generic_pack_info(rec: Dict[str, object]) -> PackInfo:
    repo = str(rec.get("repo") or "")
    title = str(rec.get("title") or (repo.split("/")[-1] if repo else rec["pack_id"]))
    return PackInfo(
        pack_id=str(rec["pack_id"]),
        display_en=title,
        display_ru=title,
        scenes=int(rec.get("scenes", 0)),
        approx_mb=int(rec.get("mb", 0)),
        cache_folder=str(rec["folder"]),
        page_url=f"https://github.com/{repo}" if repo else "",
        downloads=(DownloadItem(key=str(rec["key"]), url=str(rec.get("url") or "")),),
        tier=int(rec.get("tier", 0)),
        repo=repo,
        generic=True,
        note=str(rec.get("description") or ""),
        anims=int(rec.get("hkx", 0) or 0),
    )


def load_imported_packs() -> List[Dict[str, object]]:
    try:
        with open(imported_packs_file(), encoding="utf-8") as f:
            data = json.load(f)
        return [r for r in data if isinstance(r, dict) and r.get("pack_id") and (r.get("repo") or r.get("archive"))]
    except (OSError, ValueError):
        return []


def save_imported_packs(records: List[Dict[str, object]]) -> None:
    path = imported_packs_file()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(records, f, ensure_ascii=False, indent=1)


def register_generic(rec: Dict[str, object]) -> PackInfo:
    pk = generic_pack_info(rec)
    if pk.pack_id not in {p.pack_id for p in PACK_CATALOG}:
        PACK_CATALOG.append(pk)
    convert_ostim.register_generic_pack(pk.pack_id, pk.cache_folder)
    return pk

PACK_BY_ID: Dict[str, PackInfo] = {p.pack_id: p for p in PACK_CATALOG}
for _rec in load_imported_packs():
    try:
        _pk = register_generic(_rec)
        PACK_BY_ID[_pk.pack_id] = _pk
    except (KeyError, ValueError, TypeError):
        pass


def stale_packs_present(mods_dir: str) -> Set[str]:
    """Pack folders in <mods>/OStimGTA/data/scenes/ that this installer build does not know (older install)."""
    if not mods_dir:
        return set()
    scenes_root = os.path.join(mods_dir, "OStimGTA", "data", "scenes")
    try:
        return {e for e in os.listdir(scenes_root)
                if os.path.isdir(os.path.join(scenes_root, e)) and e not in PACK_BY_ID}
    except OSError:
        return set()


# Normalized alias tokens for matching REFERENCE_PACKS against installed scene folders & imported packs
REFERENCE_PACK_ALIASES: Dict[str, Tuple[str, ...]] = {
    "OARE": ("oare", "oare_for_ostim_sa"),
    "SolePurpose": ("solepurpose", "sole_purpose", "sole-purpose"),
    "Lovemaking": ("lovemaking", "lovemaking_compendium", "lovemaking-compendium"),
    "NCK30": ("nck30",),
    "OSex": ("osex", "ostim_osa", "ostim-osa", "skyrim_osex"),
    "Community": ("community", "ostim_community_resource", "ostim-community-resource"),
    "FlufyFox": ("flufyfox",),
    "Mitos": ("mitos",),
    "Mike24": ("mike24",),
    "WW_Anarcis": ("anarcis",),
    "WW_Lupobianco": ("lupobianco",),
    "WW_Mike24": ("mike24",),
    "WW_ooOLaLaWorld": ("ooolalaworld", "ooolala"),
    "WW_Azmodan22": ("azmodan22", "azmodan"),
    "WW_GreyNaya": ("greynaya",),
    "WW_SexyLunella": ("sexylunella",),
    "WW_Nevely42": ("nevely42", "nevely"),
    "WW_E404P": ("e404p",),
    "WW_QuinSims": ("quinsims",),
    "WW_Creamydelicious": ("creamydelicious",),
    "WW_0nizu": ("0nizu",),
    "WW_wild_guy": ("wild_guy", "wildguy"),
    "WW_Fruitydelicious": ("fruitydelicious",),
    "WW_Khlas": ("khlas",),
    "Billyy": ("billyy", "billyys"),
    "Leito": ("leito", "leitos"),
    "Nibbles": ("nibbles", "nibble"),
    "Anub": ("anub", "anubs"),
}

_WW_INDICATOR_TOKENS = {"ww", "wicked", "wickedwhims", "sims4", "ts4"}


def _norm_pack_tokens(text: str) -> Set[str]:
    low = (text or "").lower()
    toks = {t for t in re.split(r"[^a-z0-9]+", low) if t}
    compact = re.sub(r"[^a-z0-9]+", "", low)
    if compact:
        toks.add(compact)
    return toks


def _text_matches_alias(text: str, alias: str) -> bool:
    if not text or not alias:
        return False
    low = text.lower()
    al = alias.lower()
    al_compact = re.sub(r"[^a-z0-9]+", "", al)
    toks = _norm_pack_tokens(low)
    if al in toks or (al_compact and al_compact in toks):
        return True
    # Boundary-aware substring match for compound names like "Anarcis_Animations_v2" or "Azmodan22-Gold"
    al_re = re.escape(al).replace(r"\_", r"[\s_-]*").replace(r"\-", r"[\s_-]*")
    if re.search(rf"(?:^|[^a-z0-9]){al_re}(?:s)?(?:$|[^a-z0-9])", low):
        return True
    if al_compact and len(al_compact) >= 5:
        compact_text = re.sub(r"[^a-z0-9]+", "", low)
        if al_compact in compact_text:
            return True
    return False


def _folder_has_ww_scenes(mods_dir: str, folder_name: str) -> bool:
    if not mods_dir or not folder_name:
        return False
    scene_dir = os.path.join(mods_dir, "OStimGTA", "data", "scenes", folder_name)
    if not os.path.isdir(scene_dir):
        return False
    try:
        for _, _, files in os.walk(scene_dir):
            for fn in files:
                fl = fn.lower()
                if fl.endswith(".json"):
                    return fl.startswith("ww_")
    except OSError:
        pass
    return False


def _candidate_is_ww(pack_id: str, title: str, archive: str, repo: str, mods_dir: str) -> bool:
    if repo:
        return False
    if archive and os.path.splitext(archive)[1].lower() == ".package":
        return True
    if pack_id.lower().startswith("ww_"):
        return True
    toks = _norm_pack_tokens(" ".join([pack_id, title, os.path.basename(archive) if archive else ""]))
    if toks & _WW_INDICATOR_TOKENS:
        return True
    return _folder_has_ww_scenes(mods_dir, pack_id)


def get_all_installed_scene_folders(mods_dir: str) -> Set[str]:
    """Return every pack folder under <mods>/OStimGTA/data/scenes/ that contains at least one .json file."""
    if not mods_dir:
        return set()
    out_dir = os.path.join(mods_dir, "OStimGTA")
    if not os.path.isfile(os.path.join(out_dir, "animations", "manifest.json")):
        return set()
    scenes_root = os.path.join(out_dir, "data", "scenes")
    found: Set[str] = set()
    if not os.path.isdir(scenes_root):
        return found
    try:
        for entry in os.listdir(scenes_root):
            sub = os.path.join(scenes_root, entry)
            if not os.path.isdir(sub):
                continue
            has_json = False
            for _, _, files in os.walk(sub):
                if any(fn.lower().endswith(".json") for fn in files):
                    has_json = True
                    break
            if has_json:
                found.add(entry)
    except OSError:
        pass
    return found


def match_reference_pack_status(
    ref: ReferencePack,
    mods_dir: str,
    imported_records: Optional[List[Dict[str, object]]] = None,
    installed_ids: Optional[Set[str]] = None,
    scene_folders: Optional[Set[str]] = None,
) -> Tuple[str, str, Set[str]]:
    """Match a read-only ReferencePack against currently installed & imported packs.

    Returns (state, detail, matched_repos_lower) where state is:
      - 'installed' : installed on disk in <mods>/OStimGTA/data/scenes/
      - 'partial'   : multi-repo pack with 1..N-1 sub-repos installed (detail='k/N')
      - 'queued'    : imported into launcher list but not yet installed in current mods_dir
      - ''          : not installed / not imported
    """
    recs = load_imported_packs() if imported_records is None else imported_records
    inst_known = get_installed_packs(mods_dir) if installed_ids is None else installed_ids
    folders = get_all_installed_scene_folders(mods_dir) if scene_folders is None else scene_folders
    inst_low = {p.lower() for p in inst_known} | {f.lower() for f in folders}

    ref_is_ww = ref.pack_id.startswith("WW_") or ("wicked.cc" in (ref.page_url or "").lower())
    aliases = REFERENCE_PACK_ALIASES.get(ref.pack_id, (ref.pack_id.lower(),))
    needs_ww_disambig = ref.pack_id in ("Mike24", "WW_Mike24")

    # 1. Exact GitHub repository matching (handles single- and multi-repo reference entries)
    if ref.repos:
        ref_repos_low = [r.lower() for r in ref.repos]
        inst_repos: Set[str] = set()
        queued_repos: Set[str] = set()
        for r_orig, r_low in zip(ref.repos, ref_repos_low):
            repo_short = r_orig.split("/")[-1].lower()
            for rec in recs:
                rec_repo = str(rec.get("repo") or "").strip().lower()
                rec_pid = str(rec.get("pack_id") or "")
                if rec_repo == r_low:
                    if rec_pid.lower() in inst_low:
                        inst_repos.add(r_low)
                    else:
                        queued_repos.add(r_low)
            if r_low not in inst_repos:
                # Also check direct folder match for the repo stem (legacy installs without imported_packs.json)
                stem_short = re.sub(r"(?i)[-_]*(port[-_]*to|for)[-_]*ostim([-_]*(sa|se|standalone|ng))?$", "", repo_short)
                stem_short = re.sub(r"[^a-z0-9_-]+", "_", stem_short).strip("_-")
                for fl in inst_low:
                    if fl == repo_short or (stem_short and fl == stem_short):
                        inst_repos.add(r_low)
                        break

        if len(ref.repos) > 1:
            if len(inst_repos) >= len(ref.repos):
                return ("installed", "", inst_repos)
            if len(inst_repos) > 0:
                return ("partial", f"{len(inst_repos)}/{len(ref.repos)}", inst_repos)
            if len(queued_repos) > 0:
                det = f"{len(queued_repos)}/{len(ref.repos)}" if len(queued_repos) < len(ref.repos) else ""
                return ("queued", det, queued_repos)
        else:
            if inst_repos:
                return ("installed", "", inst_repos)
            if queued_repos:
                return ("queued", "", queued_repos)

    # 2. Alias matching against imported records (GitHub or local archive)
    matched_inst = False
    matched_queued = False
    for rec in recs:
        rec_pid = str(rec.get("pack_id") or "")
        rec_title = str(rec.get("title") or "")
        rec_arc = str(rec.get("archive") or "")
        rec_repo = str(rec.get("repo") or "")
        if needs_ww_disambig:
            cand_ww = _candidate_is_ww(rec_pid, rec_title, rec_arc, rec_repo, mods_dir)
            if cand_ww != ref_is_ww:
                continue
        elif ref_is_ww and rec_repo:
            # Sims 4 WW reference packs are local archives, not Skyrim GitHub repos
            continue
        blob = " ".join([rec_pid, rec_title, os.path.splitext(os.path.basename(rec_arc))[0] if rec_arc else "", rec_repo])
        if any(_text_matches_alias(blob, al) for al in aliases):
            if rec_pid.lower() in inst_low:
                matched_inst = True
                break
            matched_queued = True

    if matched_inst:
        return ("installed", "", set())

    # 3. Alias matching against actual installed scene folders on disk (catches legacy/manual installs)
    for fld in folders:
        if needs_ww_disambig:
            if _folder_has_ww_scenes(mods_dir, fld) != ref_is_ww:
                continue
        if any(_text_matches_alias(fld, al) for al in aliases):
            return ("installed", "", set())

    if matched_queued:
        return ("queued", "", set())
    return ("", "", set())


def disable_sibling_duplicate_asi(mods_dir: str) -> Optional[Tuple[str, str]]:
    """If installing into <runner>\\mods\\ (or plugins\\) and a stale OStimGTA.asi also exists
    in the sibling plugins\\ (or mods\\) folder, rename the sibling copy to .duplicate_bak
    so VISE + ViceHook never load two OStimGTA.asi instances into the same game process."""
    if not mods_dir:
        return None
    norm = os.path.normpath(mods_dir)
    base_low = os.path.basename(norm).lower()
    parent = os.path.dirname(norm)
    if not parent or base_low not in ("mods", "plugins"):
        return None
    sibling_dir = os.path.join(parent, "plugins" if base_low == "mods" else "mods")
    sib_asi = os.path.join(sibling_dir, ASI_NAME)
    target_asi = os.path.join(norm, ASI_NAME)
    if not os.path.isfile(sib_asi):
        return None
    try:
        if os.path.abspath(sib_asi).lower() == os.path.abspath(target_asi).lower():
            return None
        bak_path = sib_asi + ".duplicate_bak"
        os.replace(sib_asi, bak_path)
        return (sib_asi, bak_path)
    except OSError:
        return None


# ---------------------------------------------------------------------------
# Custom Voice Pack Discovery, Classification & Importer
# ---------------------------------------------------------------------------

VOICE_AUDIO_EXTS = {".wav", ".mp3", ".ogg", ".flac", ".xwm", ".fuz"}


def _count_wavs_in_tree(root_dir: str) -> Tuple[int, int, int]:
    """Returns (female_wavs, male_wavs, total_wavs) under a voicepack or sounds/actor folder."""
    fem = male = tot = 0
    if not root_dir or not os.path.isdir(root_dir):
        return (0, 0, 0)
    for cur, _dirs, files in os.walk(root_dir):
        rel_low = os.path.relpath(cur, root_dir).replace("\\", "/").lower()
        parts = [p for p in rel_low.split("/") if p and p != "."]
        for fn in files:
            if not fn.lower().endswith(".wav"):
                continue
            tot += 1
            fn_low = fn.lower()
            is_m = ("male" in parts and "female" not in parts) or (
                "female" not in parts and (re.search(r"(^|[_\-\s])(male|man|boy)([_\-\s\.]|$)", fn_low) is not None)
            )
            if is_m:
                male += 1
            else:
                fem += 1
    return (fem, male, tot)


def list_installed_voice_packs(mods_dir: str) -> List[Dict[str, object]]:
    """Lists custom voice packs installed under `<mods>/OStimGTA/sounds/voices/<PackName>`."""
    out: List[Dict[str, object]] = []
    if not mods_dir:
        return out
    voices_root = os.path.join(mods_dir, "OStimGTA", "sounds", "voices")
    if not os.path.isdir(voices_root):
        return out
    try:
        entries = sorted(os.listdir(voices_root), key=lambda s: s.lower())
    except OSError:
        return out
    for name in entries:
        full = os.path.join(voices_root, name)
        if not os.path.isdir(full):
            continue
        if name.lower() in ("default", "random"):
            continue
        fem, male, tot = _count_wavs_in_tree(full)
        out.append({"name": name, "path": full, "female": fem, "male": male, "total": tot})
    return out


_VOICE_SFX_SKIP_TOKENS = {
    "fap", "hj", "handjob", "rub", "sheet", "sheets", "slap", "spank",
    "thrust", "thrustmassive", "thrustwide", "pen", "touch", "wet", "slosh",
    "sexslosh", "moist", "suck_wet", "bjexit", "pullout", "cumshot", "squirt",
    "heartbeat", "bed", "creak", "cloth", "music", "bgm", "track", "soundtrack",
    "ost", "debug", "ambience", "ambient", "foley", "effects", "sfx", "fxsex",
    "fxoral", "suck", "sucking", "slurp", "gulp", "spit",
}
_VOICE_VOCAL_TOKENS = {
    "moan", "moans", "moaning", "groan", "groans", "sigh", "pant", "gasp",
    "whimper", "breath", "breathe", "breathing", "climax", "orgasm", "orgasms",
    "muffled", "muffle", "gagged", "gag", "kiss", "kissing", "smooch",
    "laugh", "giggle", "chuckle", "voice", "voices", "vocal", "vocals",
    "mild", "hot", "intense", "soft", "loud", "pleasure",
}


def classify_voice_audio_relpath(rel_path: str) -> Optional[Tuple[str, str]]:
    """Maps an audio file's relative path inside an archive to (category, gender_subdir),
    or None if the file is clearly non-vocal foley / SFX / BGM.

    Returns e.g. ('moan', 'female'), ('climax', 'male'), ('moan_muffled', 'female'),
    ('moan_intense', 'female'), ('kiss', ''), ('laugh', ''), or None.
    """
    norm = rel_path.replace("\\", "/").lower()
    # Split camelCase / digits glued to words (e.g. 'moanfemale_0', 'SexSlosh14')
    tokens = [t for t in re.split(r"[/_\-\s\.()\[\]]+", norm) if t]
    # Also expand common glued prefixes/suffixes like moanfemale, climaxmale, sexslosh14
    expanded: List[str] = []
    for t in tokens:
        expanded.append(t)
        t_alpha = re.sub(r"\d+$", "", t)
        if t_alpha and t_alpha != t:
            expanded.append(t_alpha)
        for sub in ("female", "male", "moan", "climax", "orgasm", "muffled", "intense", "kiss", "laugh"):
            if t_alpha.startswith(sub) and len(t_alpha) > len(sub):
                expanded.append(sub)
                expanded.append(t_alpha[len(sub):])
            elif t_alpha.endswith(sub) and len(t_alpha) > len(sub):
                expanded.append(t_alpha[:-len(sub)])
                expanded.append(sub)
            elif sub in ("female", "male", "moan") and sub in t_alpha and len(t_alpha) > len(sub):
                expanded.append(sub)
    tok_set = set(expanded)

    # Standalone non-gendered vocal events
    if tok_set & {"kiss", "smooch", "kissing"}:
        return ("kiss", "")
    if tok_set & {"laugh", "giggle", "chuckle"}:
        return ("laugh", "")

    # Skip non-vocal foley / SFX / BGM unless an explicit vocal cue is also present
    if (tok_set & _VOICE_SFX_SKIP_TOKENS) and not (tok_set & _VOICE_VOCAL_TOKENS):
        return None

    # Gender detection (default female unless explicitly male)
    has_female = bool(tok_set & {"female", "fem", "woman", "girl", "f", "f1", "f2", "f3", "lucia"})
    has_male = bool(tok_set & {"male", "man", "guy", "boy", "m", "m1", "m2", "m3", "jason"})
    gender = "male" if (has_male and not has_female) else "female"

    # Category detection
    if tok_set & {"climax", "orgasm", "orgasms", "cum", "cumming", "finish", "peak"}:
        return ("climax", gender)
    if tok_set & {"muffled", "muffle", "gagged", "gag", "oral", "bj", "blowjob", "deepthroat", "dt"}:
        return ("moan_muffled", gender)
    if tok_set & {"intense", "fast", "hard", "high", "loud", "heavy", "rough", "strong", "hot", "wild", "speed3", "speed4"}:
        return ("moan_intense", gender)
    return ("moan", gender)


def extract_xwm_from_fuz(fuz_bytes: bytes) -> Optional[bytes]:
    """Extracts the embedded XWM audio stream from a Skyrim .fuz container (FUZE magic)."""
    if len(fuz_bytes) < 12 or fuz_bytes[:4] != b"FUZE":
        return None
    lip_size = int.from_bytes(fuz_bytes[8:12], "little")
    xwm_off = 12 + lip_size
    if xwm_off >= len(fuz_bytes):
        return None
    return fuz_bytes[xwm_off:]


def extract_audio_from_bsa(
    bsa_path: str,
    out_dir: str,
    log_cb: Optional[Callable[[str], None]] = None,
) -> int:
    """Pure-Python extractor for audio files inside Skyrim LE (v104) / SE (v105) .bsa archives.

    Extracts only files with extensions in VOICE_AUDIO_EXTS. Supports uncompressed and
    zlib-compressed records (plus LZ4 when optional `lz4.block` is available).
    """
    import struct
    import zlib

    extracted = 0
    try:
        with open(bsa_path, "rb") as f:
            hdr = f.read(36)
            if len(hdr) < 36 or hdr[:4] != b"BSA\x00":
                return 0
            version, offset, archive_flags, folder_count, file_count, _tfl, _tfn, _fflags = struct.unpack(
                "<8I", hdr[4:36]
            )
            if version not in (103, 104, 105) or offset < 36:
                return 0

            default_compressed = bool(archive_flags & 0x4)
            embed_names = bool(archive_flags & 0x100)
            f.seek(offset)

            # Folder records: v104 = 16 bytes (hash:8, count:4, offset:4), v105 = 24 bytes (hash:8, count:4, pad:4, offset:8)
            folders: List[Tuple[int, int]] = []
            for _ in range(folder_count):
                if version == 105:
                    _h, cnt, _pad, _foff = struct.unpack("<QIIQ", f.read(24))
                else:
                    _h, cnt, _foff = struct.unpack("<QII", f.read(16))
                folders.append((cnt, _foff))

            # File record blocks (folder name bzstring + cnt * 16-byte file records)
            entries: List[Tuple[str, int, int]] = []  # (folder_name, raw_size_field, data_offset)
            for cnt, _foff in folders:
                name_len_b = f.read(1)
                if not name_len_b:
                    break
                name_len = name_len_b[0]
                folder_name = f.read(name_len).rstrip(b"\x00").decode("utf-8", "replace")
                for _ in range(cnt):
                    _fh, fsize, fdata_off = struct.unpack("<QII", f.read(16))
                    entries.append((folder_name, fsize, fdata_off))

            # File name block: null-terminated strings matching entries order
            file_names: List[str] = []
            buf = b""
            while len(file_names) < len(entries):
                chunk = f.read(65536)
                if not chunk:
                    break
                buf += chunk
                while b"\x00" in buf and len(file_names) < len(entries):
                    nm, buf = buf.split(b"\x00", 1)
                    file_names.append(nm.decode("utf-8", "replace"))

            lz4_mod = None
            if version == 105:
                try:
                    import lz4.block as _lz4  # type: ignore
                    lz4_mod = _lz4
                except Exception:
                    lz4_mod = None

            for idx, (folder_name, raw_size, data_off) in enumerate(entries):
                if idx >= len(file_names):
                    break
                fname = file_names[idx]
                ext = os.path.splitext(fname)[1].lower()
                if ext not in VOICE_AUDIO_EXTS:
                    continue
                is_comp = default_compressed ^ bool(raw_size & 0x40000000)
                rec_size = raw_size & 0x3FFFFFFF
                if rec_size == 0:
                    continue
                f.seek(data_off)
                if embed_names:
                    nl_b = f.read(1)
                    if not nl_b:
                        continue
                    nl = nl_b[0]
                    f.seek(nl, os.SEEK_CUR)
                    rec_size = max(0, rec_size - (1 + nl))
                if is_comp:
                    orig_size_b = f.read(4)
                    if len(orig_size_b) < 4:
                        continue
                    orig_size = struct.unpack("<I", orig_size_b)[0]
                    comp_data = f.read(max(0, rec_size - 4))
                    try:
                        if version == 105:
                            if lz4_mod is not None:
                                raw_data = lz4_mod.decompress(comp_data, uncompressed_size=orig_size)
                            else:
                                raw_data = zlib.decompress(comp_data)
                        else:
                            raw_data = zlib.decompress(comp_data)
                    except Exception:
                        continue
                else:
                    raw_data = f.read(rec_size)

                rel_out = os.path.join(folder_name.replace("\\", os.sep).lstrip(os.sep), fname)
                abs_out = os.path.join(out_dir, rel_out)
                os.makedirs(os.path.dirname(abs_out), exist_ok=True)
                with open(abs_out, "wb") as outf:
                    outf.write(raw_data)
                extracted += 1
    except Exception as exc:
        if log_cb:
            log_cb(f"[Voice] BSA extract failed for {os.path.basename(bsa_path)}: {exc}")
    return extracted


def _is_standard_pcm16_wav(wav_path: str) -> bool:
    """Returns True if `wav_path` is a standard RIFF PCM 16-bit WAV directly readable by OStimGTA."""
    try:
        with open(wav_path, "rb") as f:
            hdr = f.read(44)
        if len(hdr) < 44 or hdr[:4] != b"RIFF" or hdr[8:12] != b"WAVE":
            return False
        # Quick scan for 'fmt ' chunk
        with open(wav_path, "rb") as f:
            data = f.read(512)
        pos = 12
        while pos + 8 <= len(data):
            cid = data[pos:pos + 4]
            csz = int.from_bytes(data[pos + 4:pos + 8], "little")
            if cid == b"fmt " and pos + 24 <= len(data):
                fmt_tag = int.from_bytes(data[pos + 8:pos + 10], "little")
                bits = int.from_bytes(data[pos + 22:pos + 24], "little")
                return fmt_tag == 1 and bits == 16
            pos += 8 + csz + (csz & 1)
    except OSError:
        return False
    return False


def install_voice_pack_from_dir(
    src_dir: str,
    mods_dir: str,
    pack_name: str,
    log_cb: Optional[Callable[[str], None]] = None,
) -> Tuple[int, int, str]:
    """Copies/converts audio files from `src_dir` into `<mods>/OStimGTA/sounds/voices/<pack_name>`.

    Supports loose .wav/.mp3/.ogg/.flac/.xwm/.fuz files as well as Skyrim .bsa archives.
    Skips non-vocal foley/SFX/BGM files so they do not pollute voice packs.
    Returns (installed_wav_count, skipped_non_wav_count, dest_pack_dir).
    """
    safe_name = re.sub(r"[^A-Za-z0-9 _-]+", "_", pack_name).strip(" _-") or "CustomVoice"
    dest_root = os.path.join(mods_dir, "OStimGTA", "sounds", "voices", safe_name)
    os.makedirs(dest_root, exist_ok=True)

    # Unpack any Skyrim .bsa archives found in src_dir into a sibling temp folder
    bsa_tmp_dir: Optional[str] = None
    scan_roots = [src_dir]
    for cur, _dirs, files in os.walk(src_dir):
        for fn in sorted(files):
            if fn.lower().endswith(".bsa"):
                if bsa_tmp_dir is None:
                    bsa_tmp_dir = tempfile.mkdtemp(prefix="ostimgta_bsa_")
                    scan_roots.append(bsa_tmp_dir)
                n_bsa = extract_audio_from_bsa(os.path.join(cur, fn), bsa_tmp_dir, log_cb=log_cb)
                if log_cb and n_bsa > 0:
                    log_cb(f"[Voice] Extracted {n_bsa} audio file(s) from {fn}")

    ffmpeg_exe = shutil.which("ffmpeg")
    installed = 0
    skipped = 0
    seen_names: Dict[str, int] = {}

    try:
        for scan_root in scan_roots:
            for cur, _dirs, files in os.walk(scan_root):
                for fn in sorted(files):
                    ext = os.path.splitext(fn)[1].lower()
                    if ext not in VOICE_AUDIO_EXTS:
                        continue
                    src_path = os.path.join(cur, fn)
                    rel_path = os.path.relpath(src_path, scan_root)
                    classified = classify_voice_audio_relpath(rel_path)
                    if classified is None:
                        continue  # Non-vocal foley / SFX / BGM
                    cat, gender = classified
                    sub_dir = os.path.join(dest_root, cat, gender) if gender else os.path.join(dest_root, cat)
                    os.makedirs(sub_dir, exist_ok=True)

                    stem = re.sub(r"[^A-Za-z0-9_-]+", "_", os.path.splitext(fn)[0]).strip("_-") or "clip"
                    key = f"{sub_dir.lower()}|{stem.lower()}"
                    idx = seen_names.get(key, 0)
                    seen_names[key] = idx + 1
                    out_fn = f"{stem}.wav" if idx == 0 else f"{stem}_{idx}.wav"
                    out_path = os.path.join(sub_dir, out_fn)

                    if ext == ".wav" and (_is_standard_pcm16_wav(src_path) or not ffmpeg_exe):
                        try:
                            shutil.copy2(src_path, out_path)
                            installed += 1
                        except OSError as exc:
                            if log_cb:
                                log_cb(f"[Voice] Copy failed for {fn}: {exc}")
                        continue

                    if not ffmpeg_exe:
                        skipped += 1
                        continue

                    tmp_in = src_path
                    cleanup_tmp: Optional[str] = None
                    try:
                        if ext == ".fuz":
                            with open(src_path, "rb") as ff:
                                xwm = extract_xwm_from_fuz(ff.read())
                            if not xwm:
                                skipped += 1
                                continue
                            cleanup_tmp = out_path + ".tmp.xwm"
                            with open(cleanup_tmp, "wb") as tf:
                                tf.write(xwm)
                            tmp_in = cleanup_tmp

                        proc = subprocess.run(
                            [ffmpeg_exe, "-y", "-hide_banner", "-loglevel", "error",
                             "-i", tmp_in, "-acodec", "pcm_s16le", "-ar", "44100", out_path],
                            capture_output=True,
                            timeout=30,
                            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
                        )
                        if proc.returncode == 0 and os.path.isfile(out_path) and os.path.getsize(out_path) >= 44:
                            installed += 1
                        else:
                            skipped += 1
                    except Exception:
                        skipped += 1
                    finally:
                        if cleanup_tmp and os.path.isfile(cleanup_tmp):
                            try:
                                os.remove(cleanup_tmp)
                            except OSError:
                                pass
    finally:
        if bsa_tmp_dir and os.path.isdir(bsa_tmp_dir):
            shutil.rmtree(bsa_tmp_dir, ignore_errors=True)

    if installed == 0 and os.path.isdir(dest_root):
        try:
            shutil.rmtree(dest_root, ignore_errors=True)
        except OSError:
            pass
    return (installed, skipped, dest_root)


# ---------------------------------------------------------------------------
# Bilingual Strings (RU / EN)
# ---------------------------------------------------------------------------

STRINGS: Dict[str, Dict[str, str]] = {
    "ru": {
        "subtitle": "Установщик и менеджер паков анимаций для GTA (VODKA / Larp / VIctory)",
        "lang_btn": "EN",
        "sec_mods": "1. Папка модов (ViceHook mods\\ или VISE plugins\\)",
        "browse": "Обзор…",
        "open_folder": "Открыть папку",
        "vh_found": "ViceHook.dll найден",
        "vise_found": "VISE + ViceHook.dll найден",
        "vise_root_warn": "Указана корневая папка VISE — нужна подпапка plugins\\",
        "mods_root_warn": "Указана корневая папка — нужна подпапка mods\\",
        "vh_missing": "ViceHook.dll / VISE не найден",
        "vh_download": "Скачать ViceHook ↗",
        "asi_install_cb": "Установить / обновить OStimGTA.asi",
        "asi_checking": "Проверка обновлений OStimGTA.asi…",
        "asi_gh_available": "Доступен v{ver} (GitHub)",
        "asi_gh_current": "Актуален v{ver} (GitHub)",
        "asi_local_only": "GitHub недоступен — будет использован OStimGTA.asi рядом с установщиком",
        "asi_unavailable": "GitHub недоступен, OStimGTA.asi рядом с установщиком нет",
        "asi_found_in_mods": "OStimGTA.asi уже в папке модов",
        "reconvert_cb": "Переконвертировать заново",
        "sec_packs": "2. Паки анимаций",
        "preset_base": "База (1 клик, ~10 сек)",
        "preset_rec": "Рекомендуемый",
        "preset_all": "Выбрать все GitHub-паки",
        "col_pack": "Пак",
        "col_scenes": "Сцены",
        "col_anims": "Анимации",
        "col_size": "Размер",
        "col_source": "Источник",
        "col_status": "Статус",
        "badge_gh": "GitHub 1-Click",
        "badge_local": "Локальный ZIP",
        "badge_manual": "Nexus / ZIP",
        "status_installed": "Установлен",
        "status_not_installed": "Не установлен",
        "badge_installed": "✓ Установлен",
        "badge_queued": "• Ожидает установки",
        "badge_partial": "◐ Установлено {detail}",
        "link_copied_installed": "Ссылка скопирована (пак уже установлен): {url}",
        "tip_already_installed": "Пак уже установлен. Нажмите, чтобы скопировать ссылку (например, для проверки обновлений).",
        "btn_pick_zip": ".zip/.7z",
        "btn_page": "↗",
        "tip_pick_zip": "Указать локальный архив или пак (.zip / .7z / .package / .var / .bvh)",
        "tip_page": "Открыть страницу мода",
        "tier1": "Открытые лицензии — спасибо авторам за открытость! ♥",
        "tier1_sub": "Авторы разрешили свободно переносить свою работу. Кнопка git копирует ссылку для установки.",
        "tier2": "Без лицензии — все права у авторов",
        "tier2_sub": "Разрешения на перенос нет, но и прямого запрета нет.",
        "tier3": "Авторы против использования вне Skyrim",
        "tier3_sub": "Лицензия добавлена 5 декабря 2026 года: авторы разрешают только Skyrim.",
        "tier4": "Авторы явно запретили портирование",
        "tier4_sub": "Авторы попросили не переносить свои анимации в другие игры.",
        "tier_imported": "Добавлены вами по ссылке",
        "tier_imported_sub": "Импортированы универсальным импортёром.",
        "btn_git_install": "⎇ git · для установки",
        "btn_git_read": "⎇ git · для ознакомления",
        "btn_nexus_install": "↗ Nexus · для установки",
        "btn_nexus_read": "↗ Nexus · для ознакомления",
        "btn_wicked_install": "↗ WickedCC · для установки",
        "btn_wicked_read": "↗ WickedCC · для ознакомления",
        "tip_git_read": "Скопировать ссылку на GitHub",
        "tip_nexus_read": "Скопировать ссылку на Nexus Mods",
        "tip_wicked_read": "Скопировать ссылку на WickedCC (Sims 4 WW)",
        "tip_move_up": "Выше: при совпадении сцен или анимаций приоритет у пака выше",
        "tip_move_down": "Ниже",
        "tip_remove_pack": "Удалить пак из списка и из папки игры",
        "confirm_remove_title": "Удалить пак?",
        "confirm_remove_body": "Удалить пак «{name}» из списка импортированных, удалить его сцены из папки игры (mods\\OStimGTA\\data\\scenes\\{pid}) и очистить его кэш?",
        "pack_removed": "Пак «{name}» удалён.",
        "link_copied": "Ссылка скопирована: {url}",
        "imp_label": "Импорт по ссылке на GitHub:",
        "imp_do": "Импортировать",
        "imp_archive": "Из файла (.zip/.7z/.package/.var/.bvh)…",
        "imp_bad_url": "Это не похоже на ссылку на репозиторий GitHub.",
        "imp_not_found": "Репозиторий {repo} не найден или GitHub недоступен.",
        "imp_not_ostim": "{repo}: не найдено анимаций (OStim .hkx, Sims 4 WW .package или VaM .var/.bvh).",
        "imp_base_already": "OStimNG База уже встроена и устанавливается автоматически.",
        "confirm_legacy_title": "Обнаружены паки от прошлой версии",
        "confirm_legacy_body": "В папке OStimGTA найдены уже установленные паки от прошлой версии:\n{packs}\n\nПолная конвертация пересоберёт папку только из базы OStimNG и паков из раздела «Добавлены вами» (старые паки будут заменены — их можно заново импортировать по ссылке или из архива).\n\nЕсли вы хотите просто обновить OStimGTA.asi и сохранить старые паки — нажмите «Нет» и снимите галочку «Переконвертировать с нуля».\n\nПродолжить пересборку?",
        "status_queued": "К установке",
        "status_not_imported": "Не импортирован",
        "summary_fmt": "Паков в установке: {n}  •  ~{scenes:,} сцен",
        "sec_install": "3. Установка и прогресс",
        "btn_install": "Установить / Обновить",
        "btn_cancel": "Отмена",
        "btn_clear_cache": "Очистить кэш ({size})",
        "asi_hash_mismatch": "Ошибка проверки SHA-256 OStimGTA.asi!",
        "status_asi_only_done": "Готово! OStimGTA.asi обновлён (паки уже установлены)",
        "status_asi_only_current": "Готово! OStimGTA.asi уже актуален (паки уже установлены)",
        "status_ready": "Готово. Нажмите «Установить / Обновить».",
        "status_cancelling": "Отмена операции…",
        "status_cancelled": "Установка отменена.",
        "status_done": "Готово! Установлено сцен: {scenes:,} за {sec:.1f} сек.",
        "status_error": "Ошибка: {err}",
        "log_show": "Показать лог ▾",
        "log_hide": "Скрыть лог ▴",
        "confirm_clear_title": "Очистить кэш?",
        "confirm_clear_body": "Удалить все скачанные и распакованные исходники паков из:\n{path}\n\nУже установленные моды в папке mods\\ затронуты не будут.",
        "cache_cleared": "Кэш скачиваний очищен.",
        "err_no_mods_dir": "Укажите корректную папку модов.",
        "dl_status": "Скачивание {name}: {done:.1f} / {tot} ({speed:.1f} МБ/с)",
        "dl_status_unk": "Скачивание {name}: {done:.1f} МБ ({speed:.1f} МБ/с)",
        "extract_status": "Распаковка {name}: {cur} / {tot}",
        "convert_status": "Конвертация: {msg}",
        "select_archive_title": "Выберите архив .zip или .7z для пака {pack}",
        "select_mods_title": "Выберите папку mods (VODKA / Larp / VIctory)",
        "done_dialog_title": "Установка завершена",
        "done_dialog_body": "OStimGTA успешно установлен!\n\nПапка: {out}\nСцен: {scenes:,}\nВремя: {sec:.1f} сек.",
        "btn_support": "♥ Поблагодарить",
        "tip_support": "Поддержать разработку OStimGTA (Tribute)",
        "support_title": "Поблагодарить автора ♥",
        "support_desc": "Если вам нравится OStimGTA, вы можете поддержать разработку через Tribute:",
        "support_open": "Открыть Tribute ↗",
        "support_copy": "Копировать",
        "support_copied": "Скопировано ✓",
        "support_close": "Закрыть",
        "support_switch_to_en": "Зарубежная карта? Переключить на EN-ссылку",
        "support_switch_to_ru": "Карта РФ (₽)? Переключить на RU-ссылку",
        "tab_anims": "Анимации",
        "tab_audio": "Аудио и голоса",
        "audio_imp_label": "Импорт голосового пака (GitHub):",
        "audio_imp_archive": "Из архива (.zip/.7z/.bsa/.wav)…",
        "audio_open_voices": "Папка voices ↗",
        "audio_tier_installed": "Установленные голосовые паки (sounds\\voices\\)",
        "audio_tier_installed_sub": "Выбираются в игре: Настройки → Аудио и мимика → Голосовой пак (жен./муж.). Аудио-липсинк работает автоматически.",
        "audio_tier_gh": "Открытые аудио-репозитории (GitHub · 1 клик)",
        "audio_tier_gh_sub": "Нажмите «Установить» — установщик сам скачает и сконвертирует пак в sounds\\voices\\.",
        "audio_tier_pop": "Популярные голосовые и звуковые паки (Nexus Mods / LoversLab)",
        "audio_tier_pop_sub": "Скачайте архив со страницы мода и нажмите «Из архива…» — установщик сам разложит WAV (и распакует BSA / конвертирует MP3, OGG, XWM, FUZ при наличии ffmpeg).",
        "audio_default_name": "OStimNG Базовая озвучка (по умолчанию)",
        "audio_default_note": "Встроенные стоны, оргазмы и фоли-эффекты OStimGTA",
        "audio_clips_fmt": "Ж: {f}  •  М: {m}  •  Всего: {tot} WAV",
        "audio_btn_install": "⬇ Установить",
        "audio_btn_open": "↗ Открыть страницу",
        "audio_tip_open": "Открыть страницу пака в браузере",
        "audio_tip_remove": "Удалить голосовой пак из sounds\\voices\\",
        "audio_confirm_remove_title": "Удалить голосовой пак?",
        "audio_confirm_remove_body": "Удалить голосовой пак «{name}» из папки игры (mods\\OStimGTA\\sounds\\voices\\{name})?",
        "audio_removed": "Голосовой пак «{name}» удалён.",
        "audio_import_ok": "Голосовой пак «{name}» установлен ({count} WAV).",
        "audio_import_ok_skip": "Голосовой пак «{name}» установлен ({count} WAV, пропущено {skipped} без ffmpeg).",
        "audio_import_empty": "{name}: не найдено подходящих аудиофайлов (.wav/.mp3/.ogg/.xwm/.fuz).",
        "audio_import_need_ffmpeg": "{name}: найдены только не-WAV файлы ({skipped} шт.), а ffmpeg не установлен. Установите ffmpeg в PATH или используйте .wav.",
    },
    "en": {
        "subtitle": "Animation Pack Installer & Manager for GTA (VODKA / Larp / VIctory)",
        "lang_btn": "RU",
        "sec_mods": "1. Mods Folder (ViceHook mods\\ or VISE plugins\\)",
        "browse": "Browse…",
        "open_folder": "Open Folder",
        "vh_found": "ViceHook.dll found",
        "vise_found": "VISE + ViceHook.dll found",
        "vise_root_warn": "VISE root folder selected — use plugins\\ subfolder",
        "mods_root_warn": "Root folder selected — use mods\\ subfolder",
        "vh_missing": "ViceHook.dll / VISE not found",
        "vh_download": "Download ViceHook ↗",
        "asi_install_cb": "Install / update OStimGTA.asi",
        "asi_checking": "Checking for OStimGTA.asi updates…",
        "asi_gh_available": "Available v{ver} (GitHub)",
        "asi_gh_current": "Up to date v{ver} (GitHub)",
        "asi_local_only": "GitHub unreachable — bundled OStimGTA.asi will be used",
        "asi_unavailable": "GitHub unreachable and no bundled OStimGTA.asi",
        "asi_found_in_mods": "OStimGTA.asi is already in mods folder",
        "reconvert_cb": "Re-convert from scratch",
        "sec_packs": "2. Animation Packs",
        "preset_base": "Base (1-Click, ~10s)",
        "preset_rec": "Recommended",
        "preset_all": "Select All GitHub Packs",
        "col_pack": "Pack",
        "col_scenes": "Scenes",
        "col_anims": "Animations",
        "col_size": "Size",
        "col_source": "Source",
        "col_status": "Status",
        "badge_gh": "GitHub 1-Click",
        "badge_local": "Local ZIP",
        "badge_manual": "Nexus / ZIP",
        "status_installed": "Installed",
        "status_not_installed": "Not installed",
        "badge_installed": "✓ Installed",
        "badge_queued": "• Pending install",
        "badge_partial": "◐ {detail} installed",
        "link_copied_installed": "Link copied (pack already installed): {url}",
        "tip_already_installed": "This pack is already installed. Click to copy the link (e.g. to check for updates).",
        "btn_pick_zip": ".zip/.7z",
        "btn_page": "↗",
        "tip_pick_zip": "Pick a local pack (.zip / .7z / .package / .var / .bvh)",
        "tip_page": "Open mod page in browser",
        "tier1": "Open licences — thank you to the authors for being open! ♥",
        "tier1_sub": "The authors allow their work to be ported freely. The git button copies the link for installing.",
        "tier2": "No licence — all rights stay with the authors",
        "tier2_sub": "No permission to port, but no explicit ban either.",
        "tier3": "Authors object to use outside Skyrim",
        "tier3_sub": "Licence added on 5 December 2026: the authors allow Skyrim only.",
        "tier4": "Authors explicitly forbid porting",
        "tier4_sub": "The authors asked not to port their animations to other games.",
        "tier_imported": "Added by you via link",
        "tier_imported_sub": "Imported with the universal importer.",
        "btn_git_install": "⎇ git · to install",
        "btn_git_read": "⎇ git · to read",
        "btn_nexus_install": "↗ Nexus · to install",
        "btn_nexus_read": "↗ Nexus · to read",
        "btn_wicked_install": "↗ WickedCC · to install",
        "btn_wicked_read": "↗ WickedCC · to read",
        "tip_git_read": "Copy the GitHub link",
        "tip_nexus_read": "Copy the Nexus Mods link",
        "tip_wicked_read": "Copy the WickedCC link (Sims 4 WW)",
        "tip_move_up": "Up: when scenes or animations overlap, the pack higher in the list wins",
        "tip_move_down": "Down",
        "tip_remove_pack": "Remove pack from list and game folder",
        "confirm_remove_title": "Remove pack?",
        "confirm_remove_body": "Remove \"{name}\" from your imported list, delete its scenes from the game folder (mods\\OStimGTA\\data\\scenes\\{pid}), and clear its download cache?",
        "pack_removed": "Pack \"{name}\" removed.",
        "link_copied": "Link copied: {url}",
        "imp_label": "Import from a GitHub link:",
        "imp_do": "Import",
        "imp_archive": "From file (.zip/.7z/.package/.var/.bvh)…",
        "imp_bad_url": "That does not look like a GitHub repository link.",
        "imp_not_found": "Repository {repo} not found, or GitHub is unreachable.",
        "imp_not_ostim": "{repo}: no supported animations found (OStim .hkx, Sims 4 WW .package, or VaM .var/.bvh).",
        "imp_base_already": "OStimNG Base is already built in and installed automatically.",
        "confirm_legacy_title": "Existing packs from previous version",
        "confirm_legacy_body": "Packs from a previous installation were found in OStimGTA:\n{packs}\n\nA full conversion rebuilds the folder using only OStimNG Base and packs listed under \"Added by you\" (older packs will be replaced — you can re-import them via link or archive).\n\nTo just update OStimGTA.asi and keep your existing packs, click No and uncheck \"Re-convert from scratch\".\n\nContinue rebuilding?",
        "status_queued": "Queued",
        "status_not_imported": "Not imported",
        "summary_fmt": "Packs in the install: {n}  •  ~{scenes:,} scenes",
        "sec_install": "3. Install & Progress",
        "btn_install": "Install / Update",
        "btn_cancel": "Cancel",
        "btn_clear_cache": "Clear Cache ({size})",
        "asi_hash_mismatch": "OStimGTA.asi SHA-256 verification failed!",
        "status_asi_only_done": "Done! OStimGTA.asi updated (packs already installed)",
        "status_asi_only_current": "Done! OStimGTA.asi is already up to date (packs already installed)",
        "status_ready": "Ready. Click Install / Update.",
        "status_cancelling": "Cancelling…",
        "status_cancelled": "Installation cancelled.",
        "status_done": "Done! Installed {scenes:,} scenes in {sec:.1f}s.",
        "status_error": "Error: {err}",
        "log_show": "Show Log ▾",
        "log_hide": "Hide Log ▴",
        "confirm_clear_title": "Clear Download Cache?",
        "confirm_clear_body": "Delete all cached downloads and extracted source archives from:\n{path}\n\nInstalled files in your mods\\ folder will NOT be touched.",
        "cache_cleared": "Download cache cleared.",
        "err_no_mods_dir": "Please specify a valid mods folder.",
        "dl_status": "Downloading {name}: {done:.1f} / {tot} ({speed:.1f} MB/s)",
        "dl_status_unk": "Downloading {name}: {done:.1f} MB ({speed:.1f} MB/s)",
        "extract_status": "Extracting {name}: {cur} / {tot}",
        "convert_status": "Converting: {msg}",
        "select_archive_title": "Select .zip or .7z archive for {pack}",
        "select_mods_title": "Select mods folder (VODKA / Larp / VIctory)",
        "done_dialog_title": "Installation Complete",
        "done_dialog_body": "OStimGTA installed successfully!\n\nFolder: {out}\nScenes: {scenes:,}\nTime: {sec:.1f}s",
        "btn_support": "♥ Support",
        "tip_support": "Support OStimGTA development (Tribute)",
        "support_title": "Support the Author ♥",
        "support_desc": "If you enjoy OStimGTA, you can support development via Tribute:",
        "support_open": "Open Tribute ↗",
        "support_copy": "Copy Link",
        "support_copied": "Copied ✓",
        "support_close": "Close",
        "support_switch_to_en": "International card? Switch to EN link",
        "support_switch_to_ru": "Russian card (₽)? Switch to RU link",
        "tab_anims": "Animations",
        "tab_audio": "Audio & Voices",
        "audio_imp_label": "Import voice pack (GitHub):",
        "audio_imp_archive": "From archive (.zip/.7z/.bsa/.wav)…",
        "audio_open_voices": "Voices folder ↗",
        "audio_tier_installed": "Installed Voice Packs (sounds\\voices\\)",
        "audio_tier_installed_sub": "Select in-game: Settings → Audio & Facial → Female/Male Voice Pack. Real-time Audio Lip-Sync works automatically.",
        "audio_tier_gh": "Open-Source Audio Repositories (GitHub · 1-Click)",
        "audio_tier_gh_sub": "Click Install to automatically download and convert the pack into sounds\\voices\\.",
        "audio_tier_pop": "Popular Voice & Sound Packs (Nexus Mods / LoversLab)",
        "audio_tier_pop_sub": "Download the archive from the mod page and click «From archive…» — the installer auto-sorts WAVs (and unpacks BSA / converts MP3, OGG, XWM, FUZ if ffmpeg is installed).",
        "audio_default_name": "OStimNG Base Audio (Default)",
        "audio_default_note": "Built-in OStimGTA moans, climaxes & stroke foley",
        "audio_clips_fmt": "F: {f}  •  M: {m}  •  Total: {tot} WAV",
        "audio_btn_install": "⬇ Install",
        "audio_btn_open": "↗ Open page",
        "audio_tip_open": "Open pack page in browser",
        "audio_tip_remove": "Delete voice pack from sounds\\voices\\",
        "audio_confirm_remove_title": "Remove voice pack?",
        "audio_confirm_remove_body": "Delete voice pack \"{name}\" from the game folder (mods\\OStimGTA\\sounds\\voices\\{name})?",
        "audio_removed": "Voice pack \"{name}\" removed.",
        "audio_import_ok": "Voice pack \"{name}\" installed ({count} WAV).",
        "audio_import_ok_skip": "Voice pack \"{name}\" installed ({count} WAV, skipped {skipped} without ffmpeg).",
        "audio_import_empty": "{name}: no supported audio files found (.wav/.mp3/.ogg/.xwm/.fuz).",
        "audio_import_need_ffmpeg": "{name}: only non-WAV files found ({skipped}), and ffmpeg is not installed. Add ffmpeg to PATH or use .wav files.",
    },
}


# ---------------------------------------------------------------------------
# System / Path / Cache / Archive Utilities
# ---------------------------------------------------------------------------

def detect_default_language() -> str:
    """Auto-detect Russian vs English from Windows UI language / Python locale."""
    if sys.platform == "win32":
        try:
            lang_id = ctypes.windll.kernel32.GetUserDefaultUILanguage()
            # Primary language ID 0x19 = LANG_RUSSIAN
            if (lang_id & 0x3FF) == 0x19:
                return "ru"
        except Exception:
            pass
    try:
        loc = (locale.getlocale()[0] or "").lower()
        if loc.startswith("ru"):
            return "ru"
    except Exception:
        pass
    return "en"


def enable_windows_dpi_awareness() -> None:
    if sys.platform != "win32":
        return
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)  # PROCESS_SYSTEM_DPI_AWARE
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass


def apply_dark_titlebar(root: tk.Tk) -> None:
    """Enable Windows 10/11 dark window titlebar (best-effort)."""
    if sys.platform != "win32":
        return
    try:
        root.update_idletasks()
        hwnd = ctypes.windll.user32.GetParent(root.winfo_id())
        val = ctypes.c_int(1)
        # DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win11 / Win10 20H1+)
        ctypes.windll.dwmapi.DwmSetWindowAttribute(hwnd, 20, ctypes.byref(val), ctypes.sizeof(val))
    except Exception:
        pass


class DarkDialogs:
    """Message boxes drawn in the installer's own style (replaces the native Windows ones)."""

    @staticmethod
    def _show(title: str, message: str, kind: str, buttons: Tuple[Tuple[str, object], ...]) -> object:
        root = tk._default_root  # type: ignore[attr-defined]
        win = tk.Toplevel(root, bg=BG_CARD)
        win.withdraw()
        win.title(title)
        win.resizable(False, False)
        win.transient(root)
        win.configure(highlightbackground=BORDER, highlightthickness=1)
        color = {"info": COLOR_GREEN, "error": COLOR_RED, "warning": ACCENT, "question": ACCENT}[kind]
        tk.Frame(win, bg=color, height=3).pack(fill="x")
        body = tk.Frame(win, bg=BG_CARD, padx=22, pady=18)
        body.pack(fill="both", expand=True)
        tk.Label(body, text=title, bg=BG_CARD, fg=color, font=("Segoe UI", 11, "bold"), anchor="w").pack(fill="x")
        tk.Label(body, text=message, bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI", 9), anchor="w",
                 justify="left", wraplength=460).pack(fill="x", pady=(8, 16))
        row = tk.Frame(body, bg=BG_CARD)
        row.pack(fill="x")
        result: List[object] = [buttons[-1][1]]

        def close(val: object) -> None:
            result[0] = val
            win.destroy()

        for i, (label, val) in enumerate(reversed(buttons)):
            primary = i == 0
            b = tk.Button(row, text=label, command=lambda v=val: close(v), relief="flat", bd=0, cursor="hand2",
                          bg=ACCENT if primary else BG_CARD_ALT, fg="#FFFFFF" if primary else TEXT_PRIMARY,
                          activebackground=ACCENT_HOVER if primary else "#30364D", activeforeground="#FFFFFF",
                          font=("Segoe UI", 9, "bold" if primary else "normal"), padx=18, pady=5)
            b.pack(side="right", padx=(8, 0))
            if primary:
                b.focus_set()
        win.bind("<Return>", lambda _e: close(buttons[-1][1]))  # Enter = the highlighted (safe) button
        win.bind("<Escape>", lambda _e: close(buttons[-1][1]))
        win.protocol("WM_DELETE_WINDOW", lambda: close(buttons[-1][1]))
        win.update_idletasks()
        try:
            x = root.winfo_rootx() + (root.winfo_width() - win.winfo_reqwidth()) // 2
            y = root.winfo_rooty() + (root.winfo_height() - win.winfo_reqheight()) // 3
            win.geometry(f"+{max(0, x)}+{max(0, y)}")
        except Exception:
            pass
        win.deiconify()
        apply_dark_titlebar(win)  # type: ignore[arg-type]
        win.grab_set()
        win.wait_window()
        return result[0]

    @classmethod
    def showinfo(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "info", (("OK", "ok"),))
        return "ok"

    @classmethod
    def showerror(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "error", (("OK", "ok"),))
        return "ok"

    @classmethod
    def showwarning(cls, title: str, message: str, **_k) -> str:
        cls._show(title, message, "warning", (("OK", "ok"),))
        return "ok"

    @classmethod
    def askyesno(cls, title: str, message: str, **_k) -> bool:
        ru = any("\u0400" <= ch <= "\u04FF" for ch in message + title)
        return bool(cls._show(title, message, "question",
                              (("Да" if ru else "Yes", True), ("Нет" if ru else "No", False))))


messagebox = DarkDialogs  # every dialog in the installer uses the app's style


def get_app_dir() -> str:
    """Directory containing the running .exe (frozen) or project root (dev)."""
    if getattr(sys, "frozen", False):
        return os.path.dirname(os.path.abspath(sys.executable))
    return os.path.dirname(os.path.abspath(__file__))


def to_long_path(path: str) -> str:
    """Add the \\\\?\\ prefix so Windows accepts paths over 259 characters even when the
    LongPathsEnabled registry setting is off (its default). No-op on other systems."""
    if os.name != "nt":
        return path
    path = os.path.abspath(path)
    if path.startswith("\\\\?\\"):
        return path
    if path.startswith("\\\\"):
        return "\\\\?\\UNC\\" + path[2:]
    return "\\\\?\\" + path


def display_path(path: str) -> str:
    """Undo to_long_path() for text shown to the user."""
    if path.startswith("\\\\?\\UNC\\"):
        return "\\\\" + path[8:]
    return path[4:] if path.startswith("\\\\?\\") else path


def get_cache_root() -> str:
    # Packs nest deeply (some unpack to 270+ characters), so everything under the cache uses long paths.
    local_app = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return to_long_path(os.path.join(local_app, "OStimGTA_Installer", "cache"))


def resolve_loader_subdir(path: str) -> Tuple[str, Optional[str]]:
    """If the user selected a VISE or VODKA root folder instead of plugins\\ / mods\\,
    return (resolved_subfolder, kind) where kind is 'vise_plugins' or 'vodka_mods'.
    Otherwise return (normpath, None).
    """
    if not path:
        return path, None
    norm = os.path.normpath(path)
    if not os.path.isdir(norm):
        return norm, None
    base_low = os.path.basename(norm).lower()
    if base_low in ("plugins", "mods"):
        return norm, None

    # Case A: VISE root folder (contains vise_core.dll or vise.ini) -> always uses plugins\
    has_vise_marker = (
        os.path.isfile(os.path.join(norm, "vise_core.dll"))
        or os.path.isfile(os.path.join(norm, "vise.ini"))
    )
    if has_vise_marker:
        return os.path.join(norm, "plugins"), "vise_plugins"

    # Case B: VODKA / runner root folder containing a mods\ subfolder
    sub_mods = os.path.join(norm, "mods")
    if os.path.isdir(sub_mods) and (
        os.path.isfile(os.path.join(sub_mods, "ViceHook.dll"))
        or os.path.isfile(os.path.join(sub_mods, ASI_NAME))
        or os.path.isdir(os.path.join(sub_mods, "OStimGTA"))
        or os.path.isfile(os.path.join(norm, "ViceHook.dll"))
        or os.path.isfile(os.path.join(norm, "VODKA.exe"))
    ):
        return sub_mods, "vodka_mods"

    return norm, None


def get_settings_path() -> str:
    local_app = os.environ.get("LOCALAPPDATA") or os.path.expanduser("~")
    return os.path.join(local_app, "OStimGTA_Installer", "settings.json")


def load_last_mods_dir() -> str:
    try:
        with open(get_settings_path(), "r", encoding="utf-8") as f:
            data = json.load(f)
        if isinstance(data, dict):
            saved = str(data.get("last_mods_dir") or "").strip()
            if saved and os.path.isdir(saved):
                return os.path.abspath(saved)
    except Exception:
        pass
    return ""


def save_last_mods_dir(mods_dir: str) -> None:
    norm = os.path.abspath(mods_dir.strip()) if mods_dir and mods_dir.strip() else ""
    if not norm or not os.path.isdir(norm):
        return
    path = get_settings_path()
    try:
        data: Dict[str, object] = {}
        if os.path.isfile(path):
            with open(path, "r", encoding="utf-8") as f:
                loaded = json.load(f)
            if isinstance(loaded, dict):
                data = loaded
        if data.get("last_mods_dir") == norm:
            return
        data["last_mods_dir"] = norm
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            json.dump(data, f, ensure_ascii=False, indent=2)
    except Exception:
        pass


def _is_active_loader_dir(path: str) -> bool:
    """Return True if *path* is an actual ViceHook mods\\ or VISE plugins\\ directory."""
    if not path or not os.path.isdir(path):
        return False
    if os.path.isfile(os.path.join(path, "ViceHook.dll")):
        return True
    parent = os.path.dirname(path)
    if os.path.basename(path).lower() == "plugins" and parent and (
        os.path.isfile(os.path.join(parent, "vise_core.dll"))
        or os.path.isfile(os.path.join(parent, "vise.ini"))
    ):
        return True
    return False


def detect_default_mods_dir() -> str:
    """Auto-detect VODKA / Larp / VIctory / VISE mods folder.

    Priority:
      1. LARP_MODS_DIR environment variable (if set and exists)
      2. Active ViceHook/VISE loader folder where the installer itself was placed
      3. Last mods folder explicitly selected or installed to (settings.json)
      4. Default %LOCALAPPDATA%\\VODKA\\mods
      5. Nearby mods\\ folder next to the installer
    """
    larp_env = os.environ.get("LARP_MODS_DIR", "").strip()
    if larp_env and os.path.isdir(larp_env):
        return os.path.abspath(larp_env)

    app_dir = get_app_dir()
    for base in (app_dir, os.path.dirname(app_dir)):
        if _is_active_loader_dir(base):
            return os.path.abspath(base)
        resolved, kind = resolve_loader_subdir(base)
        if kind is not None and os.path.isdir(resolved):
            return os.path.abspath(resolved)

    saved = load_last_mods_dir()
    if saved:
        return saved

    local_app = os.environ.get("LOCALAPPDATA", "")
    vodka_mods = os.path.join(local_app, "VODKA", "mods") if local_app else ""
    if vodka_mods and os.path.isdir(vodka_mods):
        return os.path.abspath(vodka_mods)

    for base in (app_dir, os.path.dirname(app_dir)):
        cand = os.path.join(base, "mods")
        if os.path.isdir(cand):
            return os.path.abspath(cand)

    return os.path.abspath(vodka_mods) if vodka_mods else os.path.join(app_dir, "mods")


def find_app_icon() -> Optional[str]:
    """Locate ostim_icon.ico in PyInstaller _MEIPASS bundle or next to launcher."""
    candidates: List[str] = []
    meipass = getattr(sys, "_MEIPASS", None)
    if meipass:
        candidates.append(os.path.join(meipass, "ostim_icon.ico"))
    candidates.append(os.path.join(get_app_dir(), "ostim_icon.ico"))
    candidates.append(os.path.join(SCRIPT_DIR, "ostim_icon.ico"))
    for c in candidates:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


def find_bundled_asi() -> Optional[str]:
    """Locate OStimGTA.asi next to the launcher .exe (or in repo dist/build)."""
    app_dir = get_app_dir()
    candidates = [
        os.path.join(app_dir, "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "dist", "OStimGTA.asi"),
        os.path.join(os.path.dirname(app_dir), "build", "Release", "OStimGTA.asi"),
    ]
    for c in candidates:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


def compute_file_sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(131072)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


def compute_dir_size(path: str) -> int:
    total = 0
    if not os.path.isdir(path):
        return 0
    for root_d, _, files in os.walk(path):
        for fn in files:
            try:
                total += os.path.getsize(os.path.join(root_d, fn))
            except OSError:
                pass
    return total


def format_size(num_bytes: int) -> str:
    if num_bytes < 1024 * 1024:
        return f"{num_bytes / 1024:.0f} KB"
    if num_bytes < 1024 * 1024 * 1024:
        return f"{num_bytes / (1024 * 1024):.0f} MB"
    return f"{num_bytes / (1024 * 1024 * 1024):.2f} GB"


def installed_packs_manifest_file(mods_dir: str) -> str:
    return os.path.join(mods_dir, "OStimGTA", "data", "installed_packs.json")


def load_installed_packs_manifest(mods_dir: str) -> Set[str]:
    if not mods_dir:
        return set()
    out_dir = os.path.join(mods_dir, "OStimGTA")
    if not os.path.isfile(os.path.join(out_dir, "animations", "manifest.json")):
        return set()
    path = installed_packs_manifest_file(mods_dir)
    if not os.path.isfile(path):
        return set()
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
        packs = data.get("packs", []) if isinstance(data, dict) else (data if isinstance(data, list) else [])
        return {str(p) for p in packs if str(p) in PACK_BY_ID}
    except Exception:
        return set()


def save_installed_packs_manifest(out_dir: str, pack_ids: List[str]) -> None:
    try:
        data_dir = os.path.join(out_dir, "data")
        os.makedirs(data_dir, exist_ok=True)
        path = os.path.join(data_dir, "installed_packs.json")
        with open(path, "w", encoding="utf-8") as f:
            json.dump({"packs": sorted(set(pack_ids))}, f, ensure_ascii=False, indent=2)
    except OSError:
        pass


_DIRECT_EXTERNAL_EXTS = (".package", ".var", ".bvh", ".vap", ".json")


def _is_direct_external_file(path: str) -> bool:
    """Return True if *path* is a direct single-file external pack (.package/.var/.bvh/.vap/.json)
    that can be read straight from disk without copying into the download cache."""
    return bool(path) and os.path.splitext(path)[1].lower() in _DIRECT_EXTERNAL_EXTS


def is_pack_installed(mods_dir: str, pack_id: str) -> bool:
    scenes_root = os.path.join(mods_dir, "OStimGTA", "data", "scenes")
    scene_dir = os.path.join(scenes_root, pack_id)
    if not os.path.isdir(scene_dir) and os.path.isdir(scenes_root):
        pid_low = pack_id.lower()
        try:
            for entry in os.listdir(scenes_root):
                if entry.lower() == pid_low and os.path.isdir(os.path.join(scenes_root, entry)):
                    scene_dir = os.path.join(scenes_root, entry)
                    break
        except OSError:
            pass
    if os.path.isdir(scene_dir):
        for _, _, files in os.walk(scene_dir):
            for fn in files:
                if fn.lower().endswith(".json"):
                    return True
    return pack_id in load_installed_packs_manifest(mods_dir)


def get_installed_packs(mods_dir: str) -> Set[str]:
    """Packs present in <mods>/OStimGTA/data/scenes/ or data/installed_packs.json (only if animations/manifest.json exists)."""
    if not mods_dir:
        return set()
    out_dir = os.path.join(mods_dir, "OStimGTA")
    if not os.path.isfile(os.path.join(out_dir, "animations", "manifest.json")):
        return set()
    found: Set[str] = load_installed_packs_manifest(mods_dir)
    pack_by_low = {k.lower(): k for k in PACK_BY_ID}
    scenes_root = os.path.join(out_dir, "data", "scenes")
    if os.path.isdir(scenes_root):
        try:
            for entry in os.listdir(scenes_root):
                canonical = pack_by_low.get(entry.lower())
                if canonical and canonical not in found and is_pack_installed(mods_dir, canonical):
                    found.add(canonical)
        except OSError:
            pass
    return found


def has_base_ostim_installed(mods_dir: str) -> bool:
    """Return True if base OStimNG is already installed in <mods>/OStimGTA/."""
    if not mods_dir:
        return False
    out_dir = os.path.join(mods_dir, "OStimGTA")
    return (
        "OStim" in get_installed_packs(mods_dir)
        and os.path.isfile(os.path.join(out_dir, "animations", "manifest.json"))
        and os.path.isdir(os.path.join(out_dir, "data", "actions"))
    )


def _http_get_bytes(url: str, timeout: float) -> bytes:
    headers = {"User-Agent": USER_AGENT, "Accept": "application/vnd.github+json"}
    if requests is not None:
        r = requests.get(url, headers=headers, timeout=timeout, allow_redirects=True)
        r.raise_for_status()
        return r.content
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read()


def fetch_ostimgta_release(timeout: float = 4.0) -> Optional[Dict[str, object]]:
    """Query GitHub latest OStimGTA release: tag, OStimGTA.asi URL and expected SHA-256.

    Returns None if GitHub is unreachable; dict with asi_url=None if no .asi asset.
    """
    try:
        data = json.loads(_http_get_bytes(OSTIMGTA_RELEASES_API, timeout).decode("utf-8", errors="replace"))
    except Exception:
        return None
    tag = str(data.get("tag_name") or "")
    info: Dict[str, object] = {
        "tag": tag,
        "version": tag.lstrip("vV"),
        "asi_url": None,
        "asi_size": None,
        "asi_sha256": None,
    }
    sums_url: Optional[str] = None
    for asset in data.get("assets", []) or []:
        name = str(asset.get("name", ""))
        if name.lower() == ASI_NAME.lower():
            info["asi_url"] = asset.get("browser_download_url")
            info["asi_size"] = asset.get("size")
            digest = str(asset.get("digest") or "")
            if digest.lower().startswith("sha256:"):
                info["asi_sha256"] = digest.split(":", 1)[1].strip().lower()
        elif name.lower() == "sha256sums.txt":
            sums_url = asset.get("browser_download_url")
    if sums_url and info["asi_url"]:
        try:
            txt = _http_get_bytes(str(sums_url), timeout).decode("utf-8", errors="replace")
            for line in txt.splitlines():
                parts = line.strip().split()
                if len(parts) >= 2 and parts[-1].lstrip("*").lower() == ASI_NAME.lower():
                    h = parts[0].lower()
                    if len(h) == 64:
                        info["asi_sha256"] = h
                    break
        except Exception:
            pass
    return info


def resolve_github_release_url(item: DownloadItem, log_cb: Callable[[str], None]) -> str:
    """Query GitHub latest release API for the newest asset URL; fallback to verified pinned URL."""
    if not item.github_release_repo:
        return item.url
    api_url = f"https://api.github.com/repos/{item.github_release_repo}/releases/latest"
    try:
        if requests is not None:
            r = requests.get(api_url, headers={"User-Agent": USER_AGENT}, timeout=8)
            if r.status_code == 200:
                data = r.json()
                for asset in data.get("assets", []):
                    name = str(asset.get("name", ""))
                    if not name.lower().endswith(".zip"):
                        continue
                    if item.asset_substring and item.asset_substring.lower() not in name.lower():
                        continue
                    dl_url = asset.get("browser_download_url")
                    if dl_url:
                        return str(dl_url)
        else:
            req = urllib.request.Request(api_url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=8) as resp:
                if resp.status == 200:
                    data = json.loads(resp.read().decode("utf-8", errors="replace"))
                    for asset in data.get("assets", []):
                        name = str(asset.get("name", ""))
                        if not name.lower().endswith(".zip"):
                            continue
                        if item.asset_substring and item.asset_substring.lower() not in name.lower():
                            continue
                        dl_url = asset.get("browser_download_url")
                        if dl_url:
                            return str(dl_url)
    except Exception as exc:
        log_cb(f"  [Info] GitHub API lookup skipped ({exc}); using verified release URL.")
    return item.url


def download_file_stream(
    url: str,
    dst_path: str,
    progress_cb: Callable[[int, Optional[int], float], None],
    cancel_event: threading.Event,
) -> None:
    """Download URL to dst_path atomically via .part file with live speed & cancel support."""
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    part_path = dst_path + ".part"
    if os.path.exists(part_path):
        try:
            os.remove(part_path)
        except OSError:
            pass

    t0 = time.perf_counter()
    downloaded = 0
    total_size: Optional[int] = None
    last_cb = 0.0

    try:
        if requests is not None:
            with requests.get(
                url,
                headers={"User-Agent": USER_AGENT},
                stream=True,
                allow_redirects=True,
                timeout=(15, 60),
            ) as resp:
                resp.raise_for_status()
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit():
                    total_size = int(cl)
                with open(part_path, "wb") as f:
                    for chunk in resp.iter_content(chunk_size=131072):
                        if cancel_event.is_set():
                            raise convert_ostim.ConversionCancelled("Download cancelled")
                        if not chunk:
                            continue
                        f.write(chunk)
                        downloaded += len(chunk)
                        now = time.perf_counter()
                        if now - last_cb >= 0.12:
                            last_cb = now
                            speed_mbs = (downloaded / (1024 * 1024)) / max(now - t0, 0.01)
                            progress_cb(downloaded, total_size, speed_mbs)
        else:
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            with urllib.request.urlopen(req, timeout=60) as resp:
                cl = resp.headers.get("Content-Length")
                if cl and cl.isdigit():
                    total_size = int(cl)
                with open(part_path, "wb") as f:
                    while True:
                        if cancel_event.is_set():
                            raise convert_ostim.ConversionCancelled("Download cancelled")
                        chunk = resp.read(131072)
                        if not chunk:
                            break
                        f.write(chunk)
                        downloaded += len(chunk)
                        now = time.perf_counter()
                        if now - last_cb >= 0.12:
                            last_cb = now
                            speed_mbs = (downloaded / (1024 * 1024)) / max(now - t0, 0.01)
                            progress_cb(downloaded, total_size, speed_mbs)

        speed_mbs = (downloaded / (1024 * 1024)) / max(time.perf_counter() - t0, 0.01)
        progress_cb(downloaded, total_size, speed_mbs)
        os.replace(part_path, dst_path)
    except Exception:
        if os.path.exists(part_path):
            try:
                os.remove(part_path)
            except OSError:
                pass
        raise


def find_7z_executable() -> Optional[str]:
    found = shutil.which("7z") or shutil.which("7za")
    if found:
        return found
    for cand in (
        r"C:\Program Files\7-Zip\7z.exe",
        r"C:\Program Files (x86)\7-Zip\7z.exe",
    ):
        if os.path.isfile(cand):
            return cand
    return None


def _extract_single_archive(
    archive_path: str,
    dest_dir: str,
    progress_cb: Callable[[int, int], None],
    cancel_event: threading.Event,
) -> None:
    """Extract one .zip, .7z, .rar (via 7z.exe), .bsa, or direct pack file safely."""
    os.makedirs(dest_dir, exist_ok=True)
    ext = os.path.splitext(archive_path)[1].lower()

    if ext == ".zip":
        dest_abs = os.path.abspath(dest_dir)
        with zipfile.ZipFile(archive_path, "r") as zf:
            infos = zf.infolist()
            total = max(1, len(infos))
            last_cb = 0.0
            for idx, info in enumerate(infos, 1):
                if cancel_event.is_set():
                    raise convert_ostim.ConversionCancelled("Extraction cancelled")
                # Zip-slip protection
                target_path = os.path.abspath(os.path.join(dest_abs, info.filename))
                if not target_path.startswith(dest_abs + os.sep) and target_path != dest_abs:
                    continue
                zf.extract(info, dest_abs)
                now = time.perf_counter()
                if now - last_cb >= 0.12 or idx == total:
                    last_cb = now
                    progress_cb(idx, total)
        return

    if ext == ".7z":
        try:
            import py7zr  # type: ignore

            progress_cb(0, 1)
            with py7zr.SevenZipFile(archive_path, mode="r") as z7:
                z7.extractall(path=dest_dir)
            progress_cb(1, 1)
            return
        except ImportError:
            pass

        seven_z = find_7z_executable()
        if seven_z:
            progress_cb(0, 1)
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            res = subprocess.run(
                [seven_z, "x", "-y", f"-o{dest_dir}", archive_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                creationflags=creationflags,
            )
            if res.returncode != 0:
                raise RuntimeError(f"7z.exe failed (code {res.returncode}): {res.stdout[-400:]}")
            progress_cb(1, 1)
            return

        raise RuntimeError(
            "Cannot extract .7z archive: install 7-Zip (7z.exe) or py7zr, or re-pack as .zip."
        )

    if ext == ".rar":
        seven_z = find_7z_executable()
        if seven_z:
            progress_cb(0, 1)
            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            res = subprocess.run(
                [seven_z, "x", "-y", f"-o{dest_dir}", archive_path],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                creationflags=creationflags,
            )
            if res.returncode != 0:
                raise RuntimeError(f"7z.exe failed on .rar (code {res.returncode}): {res.stdout[-400:]}")
            progress_cb(1, 1)
            return
        raise RuntimeError(
            "Cannot extract .rar archive: install 7-Zip (7z.exe) or re-pack as .zip."
        )

    if ext == ".bsa":
        try:
            import bsa_extract  # type: ignore
        except ImportError:
            from tools import bsa_extract  # type: ignore
        progress_cb(0, 1)
        bsa_extract.extract_bsa_pack_assets(archive_path, dest_dir)
        progress_cb(1, 1)
        return

    if ext in (".package", ".var", ".bvh", ".vap", ".json"):
        progress_cb(0, 1)
        shutil.copy2(archive_path, os.path.join(dest_dir, os.path.basename(archive_path)))
        progress_cb(1, 1)
        return

    raise RuntimeError(
        f"Unsupported archive format: {ext} "
        "(expected .zip, .7z, .rar, .bsa, .package, .var, .bvh, .json, or .vap)"
    )


def _extract_nested_and_bsa(
    root_dir: str,
    cancel_event: threading.Event,
    *,
    max_depth: int = 2,
) -> None:
    """Auto-extract nested .zip/.7z/.rar archives (up to max_depth) and Skyrim .bsa files."""
    nested_exts = (".zip", ".7z", ".rar")
    seen: set[str] = set()
    for _depth in range(max_depth):
        found_nested: List[str] = []
        for dp, dn, fn in os.walk(root_dir):
            dn[:] = [d for d in sorted(dn) if d not in ("__MACOSX", ".git") and d.lower() != "fomod"]
            for f in sorted(fn):
                fl = f.lower()
                if fl.endswith(nested_exts):
                    full = os.path.abspath(os.path.join(dp, f))
                    if full not in seen:
                        found_nested.append(full)
        if not found_nested:
            break
        for full in found_nested:
            if cancel_event.is_set():
                raise convert_ostim.ConversionCancelled("Extraction cancelled")
            seen.add(full)
            stem = os.path.splitext(os.path.basename(full))[0]
            sub_dest = os.path.join(os.path.dirname(full), f"_nested_{stem}")
            try:
                _extract_single_archive(full, sub_dest, lambda _c, _t: None, cancel_event)
            except convert_ostim.ConversionCancelled:
                raise
            except Exception:
                # Non-fatal: e.g. corrupt/password-protected/unsupported nested archive
                continue

    try:
        try:
            import bsa_extract  # type: ignore
        except ImportError:
            from tools import bsa_extract  # type: ignore
        bsa_extract.ensure_bsas_extracted(root_dir)
    except Exception:
        pass


def extract_archive(
    archive_path: str,
    dest_dir: str,
    progress_cb: Callable[[int, int], None],
    cancel_event: threading.Event,
) -> None:
    """Extract .zip/.7z/.rar/.bsa (and any nested archives or BSAs inside) safely."""
    _extract_single_archive(archive_path, dest_dir, progress_cb, cancel_event)
    ext = os.path.splitext(archive_path)[1].lower()
    if ext in (".zip", ".7z", ".rar"):
        _extract_nested_and_bsa(dest_dir, cancel_event, max_depth=2)


def find_ostimng_data_dir(base_cache_dir: str) -> Optional[str]:
    """Locate OStimNG/data containing meshes/actors/character/animations/OStim."""
    marker = os.path.join("meshes", "actors", "character", "animations", "OStim")
    candidates = [
        os.path.join(base_cache_dir, "OStimNG-main", "data"),
        os.path.join(base_cache_dir, "data"),
        base_cache_dir,
    ]
    if os.path.isdir(base_cache_dir):
        for entry in sorted(os.listdir(base_cache_dir)):
            sub = os.path.join(base_cache_dir, entry)
            if os.path.isdir(sub):
                candidates.append(os.path.join(sub, "data"))
                candidates.append(sub)
    for c in candidates:
        if os.path.isdir(os.path.join(c, marker)):
            return c
    return None


# ---------------------------------------------------------------------------
# Tkinter Tooltip Helper
# ---------------------------------------------------------------------------

class ToolTip:
    _active: Optional["ToolTip"] = None

    def __init__(self, widget: tk.Widget, text_fn: Callable[[], str]) -> None:
        self.widget = widget
        self.text_fn = text_fn
        self.tip_win: Optional[tk.Toplevel] = None
        widget.bind("<Enter>", self._show, add="+")
        widget.bind("<Leave>", self._hide, add="+")
        widget.bind("<ButtonPress>", self._hide, add="+")
        widget.bind("<Destroy>", self._hide, add="+")

    @classmethod
    def hide_active(cls) -> None:
        if cls._active is not None:
            cls._active._hide()

    def _show(self, _event=None) -> None:
        txt = self.text_fn()
        if not txt or self.tip_win is not None:
            return
        if ToolTip._active is not None and ToolTip._active is not self:
            ToolTip._active._hide()
        try:
            x = self.widget.winfo_rootx() + 14
            y = self.widget.winfo_rooty() + self.widget.winfo_height() + 8
            tw = tk.Toplevel(self.widget)
            tw.wm_overrideredirect(True)
            tw.wm_geometry(f"+{x}+{y}")
            lbl = tk.Label(
                tw,
                text=txt,
                background=BG_CARD_ALT,
                foreground=TEXT_PRIMARY,
                relief="solid",
                borderwidth=1,
                padx=8,
                pady=4,
                font=("Segoe UI", 9),
            )
            lbl.pack()
            self.tip_win = tw
            ToolTip._active = self
        except Exception:
            self.tip_win = None

    def _hide(self, _event=None) -> None:
        if self.tip_win is not None:
            try:
                self.tip_win.destroy()
            except Exception:
                pass
            self.tip_win = None
        if ToolTip._active is self:
            ToolTip._active = None


# ---------------------------------------------------------------------------
# Animated Support Button (Iridescent Shimmer + Lub-Dub Beating Heart)
# ---------------------------------------------------------------------------

def _hex_to_rgb(hex_color: str) -> Tuple[int, int, int]:
    s = hex_color.lstrip("#")
    return (int(s[0:2], 16), int(s[2:4], 16), int(s[4:6], 16))


def _rgb_to_hex(r: float, g: float, b: float) -> str:
    ri = max(0, min(255, int(round(r))))
    gi = max(0, min(255, int(round(g))))
    bi = max(0, min(255, int(round(b))))
    return f"#{ri:02X}{gi:02X}{bi:02X}"


class AnimatedSupportButton(tk.Canvas):
    """Custom tkinter button with an iridescent shimmering gradient/border
    and an independently beating (lub-dub) antialiased heart icon."""

    _HEART_SRC_SIZE = 96
    _HEART_RGBA_CACHE: Optional[object] = None
    _HEART_ARR_CACHE: Optional[object] = None

    def __init__(
        self,
        parent: tk.Widget,
        text: str = "",
        command: Optional[Callable[[], None]] = None,
        bg_outer: str = BG_MAIN,
        height: int = 30,
    ) -> None:
        self._bg_outer = bg_outer
        self._bg_outer_rgb = _hex_to_rgb(bg_outer)
        self._command = command
        self._label_text = self._strip_heart(text)
        self._font = tkfont.Font(family="Segoe UI", size=9, weight="bold")
        self._btn_h = max(28, height)
        self._btn_w = self._calc_width(self._label_text)

        super().__init__(
            parent,
            width=self._btn_w,
            height=self._btn_h,
            bg=bg_outer,
            highlightthickness=0,
            bd=0,
            cursor="hand2",
        )

        self._hovered = False
        self._pressed = False
        self._hover_f = 0.0
        self._alive = True
        self._after_id: Optional[str] = None
        self._t0 = time.perf_counter()
        self._heart_phase = 0.0
        self._last_tick = self._t0

        self._photo: Optional[object] = None
        self._img_item: Optional[int] = None
        self._text_item: Optional[int] = None
        self._fallback_rect: Optional[int] = None
        self._fallback_heart: Optional[int] = None
        self._geo_cache: Optional[Dict[str, object]] = None

        self._init_canvas_items()

        self.bind("<Enter>", self._on_enter, add="+")
        self.bind("<Leave>", self._on_leave, add="+")
        self.bind("<ButtonPress-1>", self._on_press, add="+")
        self.bind("<ButtonRelease-1>", self._on_release, add="+")
        self.bind("<Destroy>", self._on_destroy, add="+")

        self._schedule_tick(16)

    @staticmethod
    def _strip_heart(text: str) -> str:
        s = (text or "").strip()
        while s and s[0] in ("♥", "❤", "♡", "💕", "💖"):
            s = s[1:].lstrip()
        return s

    def _calc_width(self, label: str) -> int:
        tw = self._font.measure(label) if label else 60
        # Left pad (10) + heart slot (18) + gap (6) + text + right pad (14)
        return max(96, 10 + 18 + 6 + tw + 14)

    @classmethod
    def _get_heart_rgba(cls):
        if cls._HEART_RGBA_CACHE is not None:
            return cls._HEART_RGBA_CACHE
        sz = cls._HEART_SRC_SIZE
        # Render supersampled parametric heart mask
        img = _PilImage.new("L", (sz, sz), 0)
        draw = _PilImageDraw.Draw(img)
        pts = []
        n = 96
        for i in range(n):
            u = (2.0 * math.pi * i) / n
            hx = 16.0 * (math.sin(u) ** 3)
            hy = -(
                13.0 * math.cos(u)
                - 5.0 * math.cos(2.0 * u)
                - 2.0 * math.cos(3.0 * u)
                - math.cos(4.0 * u)
            )
            # Map parametric range (~[-16..16], [-17..13]) cleanly into [6..sz-6]
            px = sz * 0.5 + hx * (sz * 0.0265)
            py = sz * 0.48 + hy * (sz * 0.0265)
            pts.append((px, py))
        draw.polygon(pts, fill=255)

        alpha = _np.asarray(img, dtype=_np.float32) / 255.0
        yy, xx = _np.mgrid[0:sz, 0:sz].astype(_np.float32)
        nx = (xx / sz) * 2.0 - 1.0
        ny = (yy / sz) * 2.0 - 1.0

        # Smooth glossy rose-crimson vertical/diagonal gradient on heart
        grad = _np.clip(0.5 + 0.35 * ny + 0.25 * nx, 0.0, 1.0)
        r = 255.0 * (1.0 - grad) + 225.0 * grad
        g = 112.0 * (1.0 - grad) + 34.0 * grad
        b = 182.0 * (1.0 - grad) + 112.0 * grad

        # Soft specular glint on upper-left lobe
        glint = _np.exp(-(((nx + 0.34) / 0.28) ** 2 + ((ny + 0.28) / 0.22) ** 2))
        r = _np.clip(r + 85.0 * glint, 0.0, 255.0)
        g = _np.clip(g + 125.0 * glint, 0.0, 255.0)
        b = _np.clip(b + 100.0 * glint, 0.0, 255.0)

        rgba = _np.zeros((sz, sz, 4), dtype=_np.uint8)
        rgba[..., 0] = r.astype(_np.uint8)
        rgba[..., 1] = g.astype(_np.uint8)
        rgba[..., 2] = b.astype(_np.uint8)
        rgba[..., 3] = (alpha * 255.0).astype(_np.uint8)
        pil_img = _PilImage.fromarray(rgba, mode="RGBA")
        # Gentle mip-level pre-filter so bilinear minification to ~14-18px is silky-smooth
        try:
            from PIL import ImageFilter as _PilImageFilter  # type: ignore
            pil_img = pil_img.filter(_PilImageFilter.GaussianBlur(radius=1.6))
        except Exception:
            pass
        cls._HEART_RGBA_CACHE = pil_img
        arr = _np.asarray(pil_img, dtype=_np.float32)
        arr[..., 3] /= 255.0
        cls._HEART_ARR_CACHE = arr
        return cls._HEART_RGBA_CACHE

    @classmethod
    def _get_heart_arr(cls):
        if cls._HEART_ARR_CACHE is None:
            cls._get_heart_rgba()
        return cls._HEART_ARR_CACHE

    def _build_geometry_cache(self) -> Dict[str, object]:
        w, h = self._btn_w, self._btn_h
        yy, xx = _np.mgrid[0:h, 0:w].astype(_np.float32)
        cx_btn = (w - 1) * 0.5
        cy_btn = (h - 1) * 0.5
        radius = min(8.5, h * 0.32)
        half_w = cx_btn - 0.75 - radius
        half_h = cy_btn - 0.75 - radius

        qx = _np.abs(xx - cx_btn) - half_w
        qy = _np.abs(yy - cy_btn) - half_h
        outside = _np.sqrt(_np.maximum(qx, 0.0) ** 2 + _np.maximum(qy, 0.0) ** 2)
        inside = _np.minimum(_np.maximum(qx, qy), 0.0)
        sdf = outside + inside - radius  # < 0 inside, 0 on edge, > 0 outside

        # Smooth antialiased masks
        outer_alpha = _np.clip(0.5 - sdf, 0.0, 1.0)
        border_w = 1.35
        inner_alpha = _np.clip(0.5 - (sdf + border_w), 0.0, 1.0)
        border_alpha = _np.clip(outer_alpha - inner_alpha, 0.0, 1.0)

        xn = xx / max(1.0, float(w - 1))
        yn = yy / max(1.0, float(h - 1))

        # Diagonal shimmer coordinate & top-glass sheen
        diag = xn - 0.36 * yn
        wave_coord = xn * 1.15 + yn * 0.45
        top_sheen = _np.clip(1.0 - yn * 2.1, 0.0, 1.0) ** 2

        # Perimeter angle for border iridescence
        perim_phase = (xn * 0.85 + yn * 0.55)

        # Heart center & wide, soft radial glow field + fixed sub-pixel patch grid
        hx = 18.0
        hy = h * 0.5 + 0.5
        h_dist2 = ((xx - hx) / 18.5) ** 2 + ((yy - hy) / 14.5) ** 2
        heart_glow_base = _np.exp(-h_dist2)

        patch_r = 13
        dx0 = max(0, int(math.floor(hx)) - patch_r)
        dy0 = max(0, int(math.floor(hy)) - patch_r)
        dx1 = min(w, int(math.ceil(hx)) + patch_r + 1)
        dy1 = min(h, int(math.ceil(hy)) + patch_r + 1)
        patch_dx = xx[dy0:dy1, dx0:dx1] - hx
        patch_dy = yy[dy0:dy1, dx0:dx1] - hy

        bg_rgb = _np.array(self._bg_outer_rgb, dtype=_np.float32).reshape(1, 1, 3)

        return {
            "w": w,
            "h": h,
            "outer_alpha": outer_alpha[..., None],
            "inner_alpha": inner_alpha[..., None],
            "border_alpha": border_alpha[..., None],
            "diag": diag,
            "wave_coord": wave_coord,
            "top_sheen": top_sheen[..., None],
            "perim_phase": perim_phase,
            "heart_glow_base": heart_glow_base[..., None],
            "hx": hx,
            "hy": hy,
            "patch_box": (dx0, dy0, dx1, dy1),
            "patch_dx": patch_dx,
            "patch_dy": patch_dy,
            "bg_rgb": bg_rgb,
        }

    def _init_canvas_items(self) -> None:
        self.delete("all")
        w, h = self._btn_w, self._btn_h
        if _HAS_ANIM_PIL:
            self._geo_cache = self._build_geometry_cache()
            blank = _PilImage.new("RGB", (w, h), self._bg_outer_rgb)
            self._photo = _PilImageTk.PhotoImage(blank)
            self._img_item = self.create_image(0, 0, anchor="nw", image=self._photo)
            self._text_item = self.create_text(
                33,
                h // 2,
                text=self._label_text,
                anchor="w",
                fill="#FFD6EC",
                font=self._font,
            )
        else:
            self._fallback_rect = self.create_rectangle(
                1, 1, w - 1, h - 1, fill="#2A1826", outline="#B03B75", width=1
            )
            self._fallback_heart = self.create_text(
                16, h // 2, text="♥", anchor="center", fill="#FF5CA8", font=("Segoe UI", 10, "bold")
            )
            self._text_item = self.create_text(
                31, h // 2, text=self._label_text, anchor="w", fill="#FFD6EC", font=self._font
            )

    def set_text(self, text: str) -> None:
        clean = self._strip_heart(text)
        if clean == self._label_text and self._text_item is not None:
            return
        self._label_text = clean
        new_w = self._calc_width(clean)
        if new_w != self._btn_w:
            self._btn_w = new_w
            super().configure(width=self._btn_w, height=self._btn_h)
            self._init_canvas_items()
        elif self._text_item is not None:
            self.itemconfigure(self._text_item, text=self._label_text)

    def configure(self, cnf=None, **kw):  # type: ignore[override]
        if "text" in kw:
            txt = kw.pop("text")
            self.set_text(str(txt))
        if kw or cnf is not None:
            return super().configure(cnf, **kw)
        return None

    config = configure

    def _on_enter(self, _event=None) -> None:
        self._hovered = True

    def _on_leave(self, _event=None) -> None:
        self._hovered = False
        self._pressed = False

    def _on_press(self, _event=None) -> None:
        self._pressed = True

    def _on_release(self, event=None) -> None:
        was_pressed = self._pressed
        self._pressed = False
        if not was_pressed or self._command is None:
            return
        if event is not None:
            if not (0 <= event.x <= self._btn_w and 0 <= event.y <= self._btn_h):
                return
        self._command()

    def _on_destroy(self, _event=None) -> None:
        self._alive = False
        if self._after_id is not None:
            try:
                self.after_cancel(self._after_id)
            except Exception:
                pass
            self._after_id = None

    def _schedule_tick(self, delay_ms: int = 33) -> None:
        if not self._alive:
            return
        self._after_id = self.after(delay_ms, self._tick)

    @staticmethod
    def _heartbeat_curve(phase: float) -> float:
        """Slow, soft, distinct double-beat (lub-dub) curve in [0, 1] -> [0, 1]."""
        p1 = math.exp(-((phase - 0.14) / 0.056) ** 2)
        p2 = 0.64 * math.exp(-((phase - 0.34) / 0.068) ** 2)
        return min(1.0, p1 + p2)

    def _tick(self) -> None:
        self._after_id = None
        if not self._alive:
            return
        try:
            if not self.winfo_exists():
                self._alive = False
                return
            if not self.winfo_viewable():
                self._schedule_tick(150)
                return
        except Exception:
            self._alive = False
            return

        now = time.perf_counter()
        dt = min(0.1, max(0.001, now - self._last_tick))
        self._last_tick = now
        elapsed = now - self._t0

        # Smooth hover easing
        target_hover = 1.0 if self._hovered else 0.0
        self._hover_f += (target_hover - self._hover_f) * min(1.0, dt * 11.0)

        # Heartbeat phase advances slowly and smoothly (gently livelier on hover)
        hb_rate = (1.0 / 2.25) + 0.14 * self._hover_f
        self._heart_phase = (self._heart_phase + dt * hb_rate) % 1.0
        beat = self._heartbeat_curve(self._heart_phase)

        if _HAS_ANIM_PIL and self._geo_cache is not None and self._photo is not None:
            self._render_pil_frame(elapsed, beat)
        else:
            self._render_fallback_frame(elapsed, beat)

        self._schedule_tick(16)

    def _render_pil_frame(self, elapsed: float, beat: float) -> None:
        g = self._geo_cache
        assert g is not None
        w: int = g["w"]  # type: ignore[assignment]
        h: int = g["h"]  # type: ignore[assignment]
        outer_alpha = g["outer_alpha"]
        inner_alpha = g["inner_alpha"]
        border_alpha = g["border_alpha"]
        diag = g["diag"]
        wave_coord = g["wave_coord"]
        top_sheen = g["top_sheen"]
        perim_phase = g["perim_phase"]
        heart_glow_base = g["heart_glow_base"]
        bg_rgb = g["bg_rgb"]

        hf = self._hover_f
        press_dim = 0.86 if self._pressed else 1.0

        # 1. Slow, continuous viscous iridescent velvet-magenta background gradient
        ang = wave_coord * 1.45 - elapsed * 0.34
        w1 = 0.5 + 0.5 * _np.sin(ang)
        w2 = 0.5 + 0.5 * _np.sin(ang * 0.65 + 1.9)

        # Base dark berry-rose <-> rich magenta <-> royal orchid-violet
        base_r = 46.0 + 38.0 * w1 + 14.0 * w2 + 32.0 * hf
        base_g = 17.0 + 11.0 * w1 + 9.0 * w2 + 15.0 * hf
        base_b = 44.0 + 22.0 * w1 + 32.0 * w2 + 26.0 * hf
        fill_rgb = _np.stack([base_r, base_g, base_b], axis=-1)

        # Subtle glossy top highlight
        fill_rgb = fill_rgb + top_sheen * (14.0 + 10.0 * hf)

        # 2. Steady, wide, diffused liquid shimmer wave (constant velocity, never stalls)
        sweep_period = 7.2
        u = (elapsed % sweep_period) / sweep_period
        pos = -0.95 + u * 2.90  # travels smoothly from well off-left to well off-right
        dist = diag - pos
        broad = _np.exp(-((dist / 0.38) ** 2))
        soft_core = _np.exp(-((dist / 0.22) ** 2))
        shimmer_strength = 0.58 + 0.24 * hf
        fill_rgb[..., 0] += (broad * 52.0 + soft_core * 46.0) * shimmer_strength
        fill_rgb[..., 1] += (broad * 24.0 + soft_core * 34.0) * shimmer_strength
        fill_rgb[..., 2] += (broad * 54.0 + soft_core * 52.0) * shimmer_strength

        # 3. Warm pulsing radial glow behind the beating heart
        glow_amp = 0.28 + 0.62 * beat + 0.18 * hf
        fill_rgb[..., 0] += heart_glow_base[..., 0] * (88.0 * glow_amp)
        fill_rgb[..., 1] += heart_glow_base[..., 0] * (20.0 * glow_amp)
        fill_rgb[..., 2] += heart_glow_base[..., 0] * (56.0 * glow_amp)

        fill_rgb = _np.clip(fill_rgb * press_dim, 0.0, 255.0)

        # 4. Slow, continuous broad iridescent animated border
        b_ang = perim_phase * 2.3 - elapsed * 0.52
        b_w1 = 0.5 + 0.5 * _np.sin(b_ang)
        b_w2 = 0.5 + 0.5 * _np.cos(b_ang * 0.7 + 1.1)
        br = 192.0 + 58.0 * b_w1 + 25.0 * hf + 26.0 * beat
        bg_c = 52.0 + 74.0 * b_w2 + 28.0 * hf + 16.0 * beat
        bb = 132.0 + 92.0 * (1.0 - b_w1 * 0.5) + 25.0 * hf
        border_rgb = _np.stack([br, bg_c, bb], axis=-1) + soft_core[..., None] * 48.0
        border_rgb = _np.clip(border_rgb * press_dim, 0.0, 255.0)

        # Composite interior + border onto outer window background
        comp = bg_rgb * (1.0 - outer_alpha) + fill_rgb * inner_alpha + border_rgb * border_alpha
        comp = _np.clip(comp, 0.0, 255.0)

        # 5. Composite sub-pixel continuously-scaled beating heart (no integer size stepping)
        heart_arr = self._get_heart_arr()
        src_sz = self._HEART_SRC_SIZE
        scale = 1.0 + 0.28 * beat + 0.06 * hf - (0.05 if self._pressed else 0.0)
        base_size = 13.8
        inv_sz = (src_sz - 1) / (base_size * scale)
        half_src = (src_sz - 1) * 0.5

        dx0, dy0, dx1, dy1 = g["patch_box"]  # type: ignore[misc]
        u = g["patch_dx"] * inv_sz + half_src
        v = g["patch_dy"] * inv_sz + half_src

        valid = (u >= 0.0) & (u <= src_sz - 1.001) & (v >= 0.0) & (v <= src_sz - 1.001)
        uc = _np.clip(u, 0.0, src_sz - 1.001)
        vc = _np.clip(v, 0.0, src_sz - 1.001)
        x0i = uc.astype(_np.int32)
        y0i = vc.astype(_np.int32)
        fx = (uc - x0i)[..., None]
        fy = (vc - y0i)[..., None]

        c00 = heart_arr[y0i, x0i]
        c10 = heart_arr[y0i, x0i + 1]
        c01 = heart_arr[y0i + 1, x0i]
        c11 = heart_arr[y0i + 1, x0i + 1]
        sampled = (
            c00 * ((1.0 - fx) * (1.0 - fy))
            + c10 * (fx * (1.0 - fy))
            + c01 * ((1.0 - fx) * fy)
            + c11 * (fx * fy)
        )

        # Brighten heart smoothly on beat & hover
        boost = 1.0 + 0.16 * beat + 0.10 * hf
        h_rgb = _np.clip(sampled[..., :3] * boost + (18.0 * beat), 0.0, 255.0)
        h_a = sampled[..., 3:4] * valid[..., None]

        comp[dy0:dy1, dx0:dx1] = (
            comp[dy0:dy1, dx0:dx1] * (1.0 - h_a)
            + h_rgb * h_a
        )

        frame_img = _PilImage.fromarray(comp.astype(_np.uint8), mode="RGB")
        self._photo.paste(frame_img)

        # Subtle text brightness sync with hover & beat
        if self._text_item is not None:
            tr = 255.0
            tg = 212.0 + 43.0 * hf + 14.0 * beat
            tb = 236.0 + 19.0 * hf + 10.0 * beat
            self.itemconfigure(self._text_item, fill=_rgb_to_hex(tr, tg, tb))

    def _render_fallback_frame(self, elapsed: float, beat: float) -> None:
        w = 0.5 + 0.5 * math.sin(elapsed * 2.2)
        hf = self._hover_f
        bg = _rgb_to_hex(44 + 28 * w + 30 * hf, 20 + 10 * w + 14 * hf, 42 + 24 * (1 - w) + 22 * hf)
        bd = _rgb_to_hex(175 + 75 * w, 55 + 65 * (1 - w), 130 + 75 * w)
        if self._fallback_rect is not None:
            self.itemconfigure(self._fallback_rect, fill=bg, outline=bd)
        if self._fallback_heart is not None:
            fsize = 10 + int(round(3.0 * beat))
            hcol = _rgb_to_hex(255, 85 + 75 * beat, 165 + 50 * beat)
            self.itemconfigure(self._fallback_heart, font=("Segoe UI", fsize, "bold"), fill=hcol)
        if self._text_item is not None:
            self.itemconfigure(self._text_item, fill="#FFFFFF" if self._hovered else "#FFD6EC")


# ---------------------------------------------------------------------------
# Main GUI Application
# ---------------------------------------------------------------------------

class OStimLauncherApp:
    def __init__(self, root: tk.Tk) -> None:
        self.root = root
        self.lang = detect_default_language()
        self.cache_root = get_cache_root()
        self.bundled_asi = find_bundled_asi()
        self.gh_release: Optional[Dict[str, object]] = None
        self.gh_check_done = False

        self.is_running = False
        self.cancel_event = threading.Event()
        self.ui_queue: "queue.Queue[Tuple[str, object]]" = queue.Queue()
        self.log_visible = False

        # Pack state (no per-pack checkboxes: OStimNG base + every pack in self.imported are active)
        self.local_archives: Dict[str, str] = {}   # pack_id -> custom .zip/.7z/.package path
        self._dirty_packs: Set[str] = set()        # pack_ids explicitly imported/re-picked this session
        self.pack_row_widgets: Dict[str, Dict[str, object]] = {}
        self._row_frames_order: List[Tuple[str, tk.Widget]] = []
        self._ref_states: Dict[str, Tuple[str, str, Set[str]]] = {}
        self._rebuilding_packs = False
        self._rebuilding_audio = False
        self._last_pack_sr: Optional[Tuple[int, int]] = None
        self._last_audio_sr: Optional[Tuple[int, int]] = None
        self._wheel_accum = 0.0
        self.imported: Set[str] = {p.pack_id for p in PACK_CATALOG if p.required or p.generic}
        self.import_var = tk.StringVar(value="")
        self.import_busy = False
        self.active_tab = "animations"
        self.audio_import_var = tk.StringVar(value="")
        for _r in load_imported_packs():
            if _r.get("archive"):
                self.local_archives[str(_r["pack_id"])] = str(_r["archive"])

        self.mods_dir_var = tk.StringVar(value=detect_default_mods_dir())
        self.install_asi_var = tk.BooleanVar(value=True)
        self.reconvert_var = tk.BooleanVar(value=False)
        self.status_var = tk.StringVar(value="")
        self.progress_var = tk.DoubleVar(value=0.0)

        self._setup_window()
        self._setup_styles()
        self._build_ui()
        self._install_edit_shortcuts()
        self._sync_packs_from_mods_dir()
        self._refresh_texts()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()
        self._refresh_cache_button()

        self.mods_dir_var.trace_add("write", lambda *_: self._on_mods_dir_changed())
        self.root.after(80, self._poll_ui_queue)
        self.root.protocol("WM_DELETE_WINDOW", self._on_close)

        # Background GitHub release check (4s timeout)
        threading.Thread(target=self._bg_check_github_release, daemon=True).start()

    def tr(self, key: str, **kwargs) -> str:
        s = STRINGS[self.lang].get(key, key)
        return s.format(**kwargs) if kwargs else s

    def _setup_window(self) -> None:
        self.root.title(f"{APP_TITLE} v{APP_VERSION}")
        self.root.configure(bg=BG_MAIN)
        self.root.geometry("980x820")
        self.root.minsize(840, 620)
        icon_path = find_app_icon()
        if icon_path:
            try:
                self.root.iconbitmap(default=icon_path)
            except Exception:
                pass
        apply_dark_titlebar(self.root)

    def _setup_styles(self) -> None:
        style = ttk.Style(self.root)
        try:
            style.theme_use("clam")
        except Exception:
            pass

        style.configure("Dark.TFrame", background=BG_MAIN)
        style.configure("Card.TFrame", background=BG_CARD)
        style.configure(
            "OStim.Horizontal.TProgressbar",
            troughcolor=BG_INPUT,
            background=ACCENT,
            bordercolor=BORDER,
            lightcolor=ACCENT,
            darkcolor=ACCENT,
            thickness=12,
        )
        style.configure(
            "Dark.Vertical.TScrollbar",
            background="#30364D",
            troughcolor=BG_INPUT,
            bordercolor=BG_INPUT,
            lightcolor="#30364D",
            darkcolor="#30364D",
            arrowcolor=TEXT_SECONDARY,
            gripcount=0,
            relief="flat",
            arrowsize=12,
        )
        style.map(
            "Dark.Vertical.TScrollbar",
            background=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            lightcolor=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            darkcolor=[("pressed", "#4A5170"), ("active", "#3B4260"), ("disabled", BG_INPUT)],
            arrowcolor=[("disabled", BG_INPUT)],
        )

    def _make_btn(
        self,
        parent: tk.Widget,
        text: str,
        command: Callable[[], None],
        accent: bool = False,
        small: bool = False,
        fg: Optional[str] = None,
    ) -> tk.Button:
        bg = ACCENT if accent else BG_CARD_ALT
        bg_hover = ACCENT_HOVER if accent else "#30364D"
        fg_col = "#FFFFFF" if accent else (fg or TEXT_PRIMARY)
        pad_x = 16 if accent else (8 if small else 12)
        pad_y = 9 if accent else (3 if small else 5)
        font = ("Segoe UI Semibold", 10) if accent else ("Segoe UI", 9 if small else 9)

        btn = tk.Button(
            parent,
            text=text,
            command=command,
            bg=bg,
            fg=fg_col,
            activebackground=bg_hover,
            activeforeground="#FFFFFF",
            disabledforeground=TEXT_SECONDARY,
            relief="flat",
            bd=0,
            padx=pad_x,
            pady=pad_y,
            cursor="hand2",
            font=font,
        )

        def on_enter(_e):
            if btn["state"] != "disabled":
                btn.configure(bg=bg_hover)

        def on_leave(_e):
            if btn["state"] != "disabled":
                btn.configure(bg=bg)

        btn.bind("<Enter>", on_enter, add="+")
        btn.bind("<Leave>", on_leave, add="+")
        return btn

    def _build_ui(self) -> None:
        outer = tk.Frame(self.root, bg=BG_MAIN, padx=18, pady=14)
        outer.pack(fill="both", expand=True)

        # ---- Header ----
        hdr = tk.Frame(outer, bg=BG_MAIN)
        hdr.pack(fill="x", pady=(0, 12))

        title_box = tk.Frame(hdr, bg=BG_MAIN)
        title_box.pack(side="left", fill="x", expand=True)

        title_row = tk.Frame(title_box, bg=BG_MAIN)
        title_row.pack(anchor="w")
        tk.Label(
            title_row,
            text="OStim",
            bg=BG_MAIN,
            fg=ACCENT,
            font=("Segoe UI", 18, "bold"),
        ).pack(side="left")
        tk.Label(
            title_row,
            text="GTA",
            bg=BG_MAIN,
            fg=TEXT_PRIMARY,
            font=("Segoe UI", 18, "bold"),
        ).pack(side="left")
        tk.Label(
            title_row,
            text=f"  v{APP_VERSION}",
            bg=BG_MAIN,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 10),
        ).pack(side="left", pady=(6, 0))

        self.lbl_subtitle = tk.Label(
            title_box,
            text="",
            bg=BG_MAIN,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 9),
        )
        self.lbl_subtitle.pack(anchor="w")

        hdr_right = tk.Frame(hdr, bg=BG_MAIN)
        hdr_right.pack(side="right", anchor="n", pady=4)

        self.btn_support = AnimatedSupportButton(
            hdr_right,
            text="",
            command=self._open_support_dialog,
            bg_outer=BG_MAIN,
            height=30,
        )
        ToolTip(self.btn_support, lambda: self.tr("tip_support"))
        self.btn_support.pack(side="left", padx=(0, 8))

        self.btn_lang = self._make_btn(hdr_right, "EN", self._toggle_lang, small=True)
        self.btn_lang.pack(side="left")

        # ---- Section 1: Mods Folder ----
        card1 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card1.pack(fill="x", pady=(0, 10))

        self.lbl_sec1 = tk.Label(card1, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI Semibold", 10))
        self.lbl_sec1.pack(anchor="w", pady=(0, 6))

        path_row = tk.Frame(card1, bg=BG_CARD)
        path_row.pack(fill="x")

        self.ent_mods = tk.Entry(
            path_row,
            textvariable=self.mods_dir_var,
            bg=BG_INPUT,
            fg=TEXT_PRIMARY,
            insertbackground=TEXT_PRIMARY,
            relief="flat",
            highlightbackground=BORDER,
            highlightcolor=ACCENT,
            highlightthickness=1,
            font=("Segoe UI", 10),
            disabledbackground=BG_INPUT, disabledforeground=TEXT_SECONDARY, readonlybackground=BG_INPUT
        )
        self.ent_mods.pack(side="left", fill="x", expand=True, ipady=5, padx=(0, 8))

        self.btn_browse = self._make_btn(path_row, "", self._browse_mods_dir)
        self.btn_browse.pack(side="left", padx=(0, 6))

        self.btn_open_mods = self._make_btn(path_row, "", self._open_mods_dir)
        self.btn_open_mods.pack(side="left")

        # Indicators row (ViceHook + OStimGTA.asi)
        ind_row = tk.Frame(card1, bg=BG_CARD)
        ind_row.pack(fill="x", pady=(8, 0))

        self.lbl_vh_dot = tk.Label(ind_row, text="●", bg=BG_CARD, fg=COLOR_AMBER, font=("Segoe UI", 10))
        self.lbl_vh_dot.pack(side="left")
        self.lbl_vh_text = tk.Label(ind_row, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9))
        self.lbl_vh_text.pack(side="left", padx=(4, 8))

        self.lbl_vh_link = tk.Label(
            ind_row,
            text="",
            bg=BG_CARD,
            fg=COLOR_CYAN,
            cursor="hand2",
            font=("Segoe UI", 9, "underline"),
        )
        self.lbl_vh_link.bind("<Button-1>", lambda _e: webbrowser.open(VICEHOOK_RELEASES_URL))
        self.lbl_vh_link.pack(side="left", padx=(0, 18))

        # ASI checkbox + live GitHub/local status
        asi_box = tk.Frame(ind_row, bg=BG_CARD)
        asi_box.pack(side="right")

        self.chk_asi = tk.Checkbutton(
            asi_box,
            text="",
            variable=self.install_asi_var,
            bg=BG_CARD,
            fg=TEXT_PRIMARY,
            selectcolor=BG_INPUT,
            activebackground=BG_CARD,
            activeforeground=TEXT_PRIMARY,
            font=("Segoe UI", 9),
        )
        self.chk_asi.pack(side="left", padx=(0, 8))

        self.lbl_asi_status = tk.Label(asi_box, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9))
        self.lbl_asi_status.pack(side="left")

        # ---- Section 2: Tabbed Pack Manager (Animations | Audio & Voices) ----
        card2 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card2.pack(fill="both", expand=True, pady=(0, 10))

        sec2_top = tk.Frame(card2, bg=BG_CARD)
        sec2_top.pack(fill="x", pady=(0, 8))

        self.lbl_sec2 = tk.Label(sec2_top, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI Semibold", 10))
        self.lbl_sec2.pack(side="left", padx=(0, 14))

        tab_bar = tk.Frame(sec2_top, bg=BG_CARD)
        tab_bar.pack(side="left")

        self.btn_tab_anims = tk.Button(
            tab_bar, text="", command=lambda: self._switch_tab("animations"),
            bg=ACCENT, fg="#FFFFFF", activebackground=ACCENT_HOVER, activeforeground="#FFFFFF",
            relief="flat", bd=0, padx=12, pady=3, cursor="hand2", font=("Segoe UI Semibold", 9),
        )
        self.btn_tab_anims.pack(side="left", padx=(0, 6))

        self.btn_tab_audio = tk.Button(
            tab_bar, text="", command=lambda: self._switch_tab("audio"),
            bg=BG_CARD_ALT, fg=TEXT_PRIMARY, activebackground="#30364D", activeforeground="#FFFFFF",
            relief="flat", bd=0, padx=12, pady=3, cursor="hand2", font=("Segoe UI Semibold", 9),
        )
        self.btn_tab_audio.pack(side="left")

        # --- Tab 1: Animations ---
        self.anim_tab_frame = tk.Frame(card2, bg=BG_CARD)
        self.anim_tab_frame.pack(fill="both", expand=True)

        # Universal importer: GitHub link -> check -> import
        imp_row = tk.Frame(self.anim_tab_frame, bg=BG_CARD)
        imp_row.pack(fill="x", pady=(0, 4))
        self.lbl_imp = tk.Label(imp_row, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI", 9))
        self.lbl_imp.pack(side="left", padx=(0, 8))
        self.ent_import = tk.Entry(
            imp_row, textvariable=self.import_var, bg=BG_INPUT, fg=TEXT_PRIMARY, insertbackground=TEXT_PRIMARY,
            relief="flat", font=("Segoe UI", 9), highlightbackground=BORDER, highlightthickness=1,
            disabledbackground=BG_INPUT, disabledforeground=TEXT_SECONDARY, readonlybackground=BG_INPUT
        )
        self.ent_import.pack(side="left", fill="x", expand=True, ipady=3)
        self.ent_import.bind("<Return>", lambda _e: self._importer_link())
        self.btn_imp_do = self._make_btn(imp_row, "", self._importer_link, small=True, fg=COLOR_GREEN)
        self.btn_imp_do.pack(side="left", padx=(8, 4))
        self.btn_imp_arch = self._make_btn(imp_row, "", self._importer_archive, small=True)
        self.btn_imp_arch.pack(side="left")
        tk.Frame(self.anim_tab_frame, bg=BG_CARD, height=6).pack(fill="x")

        # Column captions (fixed, aligned with the row columns)
        hdr = tk.Frame(self.anim_tab_frame, bg=BG_CARD, padx=9)
        hdr.pack(fill="x", pady=(0, 2))
        tk.Label(hdr, text="", bg=BG_CARD, width=2).pack(side="left")
        self.lbl_col_pack = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                     anchor="w")
        self.lbl_col_pack.pack(side="left", fill="x", expand=True)
        tk.Frame(hdr, bg=BG_CARD, width=13).pack(side="right")  # scrollbar
        hdr_git = self._make_btn(hdr, "", lambda: None, small=True)
        hdr_git.configure(width=24, state="disabled", bg=BG_CARD, relief="flat", cursor="arrow")
        hdr_git.pack(side="right")
        self.lbl_col_scenes = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                       width=8, anchor="e")
        self.lbl_col_scenes.pack(side="right", padx=(4, 8))
        self.lbl_col_anims = tk.Label(hdr, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                                      width=9, anchor="e")
        self.lbl_col_anims.pack(side="right", padx=(4, 0))

        # Scrollable list container
        list_wrap = tk.Frame(self.anim_tab_frame, bg=BG_INPUT, highlightbackground=BORDER, highlightthickness=1)
        list_wrap.pack(fill="both", expand=True)

        self.pack_canvas = tk.Canvas(list_wrap, bg=BG_INPUT, highlightthickness=0, bd=0, yscrollincrement=1)
        self.pack_scroll = ttk.Scrollbar(
            list_wrap, orient="vertical", command=self.pack_canvas.yview, style="Dark.Vertical.TScrollbar"
        )
        self.pack_inner = tk.Frame(self.pack_canvas, bg=BG_INPUT)

        self.pack_inner.bind("<Configure>", lambda _e: self._fit_pack_scroll())
        self.pack_canvas_win = self.pack_canvas.create_window((0, 0), window=self.pack_inner, anchor="nw")
        self.pack_canvas.configure(yscrollcommand=self.pack_scroll.set)
        def _on_canvas_cfg(e):
            self.pack_canvas.itemconfigure(self.pack_canvas_win, width=e.width)
            self._fit_pack_scroll()

        self.pack_canvas.bind("<Configure>", _on_canvas_cfg)
        self.pack_canvas.pack(side="left", fill="both", expand=True)
        self.pack_scroll.pack(side="right", fill="y")

        # --- Tab 2: Audio & Voices ---
        self.audio_tab_frame = tk.Frame(card2, bg=BG_CARD)

        aimp_row = tk.Frame(self.audio_tab_frame, bg=BG_CARD)
        aimp_row.pack(fill="x", pady=(0, 8))
        self.lbl_audio_imp = tk.Label(aimp_row, text="", bg=BG_CARD, fg=TEXT_PRIMARY, font=("Segoe UI", 9))
        self.lbl_audio_imp.pack(side="left", padx=(0, 8))
        self.ent_audio_import = tk.Entry(
            aimp_row, textvariable=self.audio_import_var, bg=BG_INPUT, fg=TEXT_PRIMARY, insertbackground=TEXT_PRIMARY,
            relief="flat", font=("Segoe UI", 9), highlightbackground=BORDER, highlightthickness=1,
            disabledbackground=BG_INPUT, disabledforeground=TEXT_SECONDARY, readonlybackground=BG_INPUT,
        )
        self.ent_audio_import.pack(side="left", fill="x", expand=True, ipady=3)
        self.ent_audio_import.bind("<Return>", lambda _e: self._audio_importer_link())
        self.btn_audio_imp_do = self._make_btn(aimp_row, "", self._audio_importer_link, small=True, fg=COLOR_GREEN)
        self.btn_audio_imp_do.pack(side="left", padx=(8, 4))
        self.btn_audio_imp_arch = self._make_btn(aimp_row, "", self._audio_importer_archive, small=True)
        self.btn_audio_imp_arch.pack(side="left", padx=(0, 4))
        self.btn_audio_open_dir = self._make_btn(aimp_row, "", self._open_voices_dir, small=True, fg=COLOR_CYAN)
        self.btn_audio_open_dir.pack(side="left")

        alist_wrap = tk.Frame(self.audio_tab_frame, bg=BG_INPUT, highlightbackground=BORDER, highlightthickness=1)
        alist_wrap.pack(fill="both", expand=True)

        self.audio_canvas = tk.Canvas(alist_wrap, bg=BG_INPUT, highlightthickness=0, bd=0, yscrollincrement=1)
        self.audio_scroll = ttk.Scrollbar(
            alist_wrap, orient="vertical", command=self.audio_canvas.yview, style="Dark.Vertical.TScrollbar"
        )
        self.audio_inner = tk.Frame(self.audio_canvas, bg=BG_INPUT)

        self.audio_inner.bind("<Configure>", lambda _e: self._fit_audio_scroll())
        self.audio_canvas_win = self.audio_canvas.create_window((0, 0), window=self.audio_inner, anchor="nw")
        self.audio_canvas.configure(yscrollcommand=self.audio_scroll.set)
        def _on_audio_canvas_cfg(e):
            self.audio_canvas.itemconfigure(self.audio_canvas_win, width=e.width)
            self._fit_audio_scroll()

        self.audio_canvas.bind("<Configure>", _on_audio_canvas_cfg)
        self.audio_canvas.pack(side="left", fill="both", expand=True)
        self.audio_scroll.pack(side="right", fill="y")

        self.root.bind_all("<MouseWheel>", self._on_global_mousewheel, add="+")

        self._build_pack_rows()
        self._build_audio_rows()

        self.lbl_summary = tk.Label(
            card2, text="", bg=BG_CARD, fg=TEXT_SECONDARY, font=("Segoe UI", 9), anchor="w"
        )
        # summary line hidden: the list itself is the information

        # ---- Section 3: Install, Progress & Collapsible Log ----
        card3 = tk.Frame(outer, bg=BG_CARD, highlightbackground=BORDER, highlightthickness=1, padx=14, pady=10)
        card3.pack(fill="x")

        act_row = tk.Frame(card3, bg=BG_CARD)
        act_row.pack(fill="x")

        self.btn_install = self._make_btn(act_row, "", self._start_install, accent=True)
        self.btn_install.pack(side="left", padx=(0, 8))

        self.btn_cancel = self._make_btn(act_row, "", self._cancel_install, fg=COLOR_RED)
        self.btn_cancel.configure(state="disabled")
        self.btn_cancel.pack(side="left", padx=(0, 10))

        self.chk_reconvert = tk.Checkbutton(
            act_row,
            text="",
            variable=self.reconvert_var,
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            selectcolor=BG_INPUT,
            activebackground=BG_CARD,
            activeforeground=TEXT_PRIMARY,
            font=("Segoe UI", 9),
            cursor="hand2",
        )
        self.chk_reconvert.pack(side="left", padx=(0, 8))

        self.btn_toggle_log = self._make_btn(act_row, "", self._toggle_log, small=True)
        self.btn_toggle_log.pack(side="right")

        self.btn_clear_cache = self._make_btn(act_row, "", self._clear_cache, small=True)
        self.btn_clear_cache.pack(side="right", padx=(0, 8))

        self.pbar = ttk.Progressbar(
            card3,
            variable=self.progress_var,
            maximum=100.0,
            mode="determinate",
            style="OStim.Horizontal.TProgressbar",
        )
        self.pbar.pack(fill="x", pady=(10, 4))

        self.lbl_status = tk.Label(
            card3,
            textvariable=self.status_var,
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 9),
            anchor="w",
            width=1,
        )
        self.lbl_status.pack(fill="x")

        # Collapsible log frame
        self.log_frame = tk.Frame(card3, bg=BG_INPUT, highlightbackground=BORDER, highlightthickness=1)
        self.txt_log = tk.Text(
            self.log_frame,
            height=9,
            bg=BG_INPUT,
            fg="#C9D1D9",
            insertbackground=TEXT_PRIMARY,
            relief="flat",
            font=("Consolas", 8),
            wrap="word",
            state="disabled",
        )
        log_sb = ttk.Scrollbar(
            self.log_frame, orient="vertical", command=self.txt_log.yview, style="Dark.Vertical.TScrollbar"
        )
        self.txt_log.configure(yscrollcommand=log_sb.set)
        self.txt_log.pack(side="left", fill="both", expand=True, padx=4, pady=4)
        log_sb.pack(side="right", fill="y")


    # -----------------------------------------------------------------------
    # Pack list (grouped by licence tier)
    # -----------------------------------------------------------------------

    TIER_COLORS = {1: COLOR_GREEN, 2: COLOR_AMBER, 3: "#F08A4B", 4: COLOR_RED, 0: COLOR_PURPLE}

    def _widget_is_descendant(self, widget: Optional[tk.Widget], ancestor: tk.Widget) -> bool:
        cur = widget
        while cur is not None:
            if cur == ancestor:
                return True
            cur = getattr(cur, "master", None)
        return False

    def _on_global_mousewheel(self, event) -> Optional[str]:
        ToolTip.hide_active()
        try:
            hovered = self.root.winfo_containing(event.x_root, event.y_root)
        except Exception:
            hovered = getattr(event, "widget", None)
        if hovered is None:
            return None
        if self._widget_is_descendant(hovered, self.txt_log):
            return None
        target_canvas: Optional[tk.Canvas] = None
        target_inner: Optional[tk.Frame] = None
        if self.active_tab == "animations" and self._widget_is_descendant(hovered, self.pack_canvas):
            target_canvas, target_inner = self.pack_canvas, self.pack_inner
        elif self.active_tab == "audio" and self._widget_is_descendant(hovered, self.audio_canvas):
            target_canvas, target_inner = self.audio_canvas, self.audio_inner
        if target_canvas is None or target_inner is None:
            return None
        ch = target_canvas.winfo_height()
        ih = target_inner.winfo_reqheight()
        if ih <= ch or ch <= 1:
            return "break"
        delta = getattr(event, "delta", 0)
        if not delta:
            return "break"
        # Accumulate fractional high-resolution touchpad deltas; 1 standard wheel notch (120) = 3 * 16px = 48px
        self._wheel_accum += (-float(delta) / 120.0) * 3.0
        steps = int(self._wheel_accum)
        if steps == 0:
            return "break"
        self._wheel_accum -= steps
        # Clamp strictly within [0, max_top] so canvas never overshoots or snaps back
        cur_top = target_canvas.canvasy(0)
        max_top = max(0.0, float(ih - ch))
        new_top = max(0.0, min(max_top, cur_top + steps * 16.0))
        target_canvas.yview_moveto(new_top / float(ih))
        return "break"

    def _fit_pack_scroll(self, force: bool = False) -> None:
        """Scroll region = exactly the list (never smaller than the view, never jumps during rebuild)."""
        if self._rebuilding_packs and not force:
            return
        w = max(1, self.pack_canvas.winfo_width())
        h = max(self.pack_inner.winfo_reqheight(), self.pack_canvas.winfo_height(), 1)
        if not force and self._last_pack_sr == (w, h):
            return
        self._last_pack_sr = (w, h)
        self.pack_canvas.configure(scrollregion=(0, 0, w, h))
        y0, y1 = self.pack_canvas.yview()
        if y0 < 0.0:
            self.pack_canvas.yview_moveto(0.0)
        elif y1 > 1.0 and y0 > 0.0:
            ch = self.pack_canvas.winfo_height()
            max_top = max(0.0, float(h - ch))
            self.pack_canvas.yview_moveto(max_top / float(h))

    def _fit_audio_scroll(self, force: bool = False) -> None:
        if self._rebuilding_audio and not force:
            return
        w = max(1, self.audio_canvas.winfo_width())
        h = max(self.audio_inner.winfo_reqheight(), self.audio_canvas.winfo_height(), 1)
        if not force and self._last_audio_sr == (w, h):
            return
        self._last_audio_sr = (w, h)
        self.audio_canvas.configure(scrollregion=(0, 0, w, h))
        y0, y1 = self.audio_canvas.yview()
        if y0 < 0.0:
            self.audio_canvas.yview_moveto(0.0)
        elif y1 > 1.0 and y0 > 0.0:
            ch = self.audio_canvas.winfo_height()
            max_top = max(0.0, float(h - ch))
            self.audio_canvas.yview_moveto(max_top / float(h))

    def _switch_tab(self, tab: str) -> None:
        self.active_tab = tab
        if tab == "audio":
            self.anim_tab_frame.pack_forget()
            self.audio_tab_frame.pack(fill="both", expand=True)
            self.btn_tab_anims.configure(bg=BG_CARD_ALT, fg=TEXT_PRIMARY)
            self.btn_tab_audio.configure(bg=ACCENT, fg="#FFFFFF")
            self._build_audio_rows()
        else:
            self.audio_tab_frame.pack_forget()
            self.anim_tab_frame.pack(fill="both", expand=True)
            self.btn_tab_anims.configure(bg=ACCENT, fg="#FFFFFF")
            self.btn_tab_audio.configure(bg=BG_CARD_ALT, fg=TEXT_PRIMARY)

    def _update_tab_labels(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        n_voices = len(list_installed_voice_packs(mods_dir))
        audio_lbl = f"{self.tr('tab_audio')} ({n_voices})" if n_voices > 0 else self.tr("tab_audio")
        self.btn_tab_anims.configure(text=self.tr("tab_anims"))
        self.btn_tab_audio.configure(text=audio_lbl)

    def _build_audio_rows(self) -> None:
        ToolTip.hide_active()
        saved_top = 0.0
        try:
            saved_top = max(0.0, float(self.audio_canvas.canvasy(0)))
        except Exception:
            saved_top = 0.0
        self._rebuilding_audio = True
        try:
            for child in list(self.audio_inner.winfo_children()):
                child.destroy()

            mods_dir = self.mods_dir_var.get().strip()
            installed = list_installed_voice_packs(mods_dir)
            installed_voice_names = {str(vp["name"]).lower() for vp in installed}
            base_actor_dir = os.path.join(mods_dir, "OStimGTA", "sounds", "actor") if mods_dir else ""
            base_f, base_m, base_tot = _count_wavs_in_tree(base_actor_dir)

            def add_header(col: str, title_key: str, first: bool = False) -> None:
                head = tk.Frame(self.audio_inner, bg=BG_CARD_ALT, padx=8, pady=5)
                head.pack(fill="x", pady=(0 if first else 6, 0))
                tk.Frame(head, bg=col, width=4).pack(side="left", fill="y", padx=(0, 8))
                htxt = tk.Frame(head, bg=BG_CARD_ALT)
                htxt.pack(side="left", fill="x", expand=True)
                tk.Label(htxt, text=self.tr(title_key), bg=BG_CARD_ALT, fg=col, font=("Segoe UI Semibold", 9),
                         anchor="w").pack(fill="x")
                tk.Label(htxt, text=self.tr(title_key + "_sub"), bg=BG_CARD_ALT, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                         anchor="w", justify="left", wraplength=780).pack(fill="x")

            idx = 0

            # 1) Installed voice packs (built-in Default + custom folders in sounds\voices\)
            add_header(COLOR_PURPLE, "audio_tier_installed", first=True)
            row_bg = BG_INPUT
            row = tk.Frame(self.audio_inner, bg=row_bg, padx=8, pady=5)
            row.pack(fill="x")
            tk.Label(row, text="●", bg=row_bg, fg=COLOR_GREEN, font=("Segoe UI", 8), width=2).pack(side="left")
            nb = tk.Frame(row, bg=row_bg)
            nb.pack(side="left", fill="x", expand=True)
            tk.Label(nb, text=self.tr("audio_default_name"), bg=row_bg, fg=TEXT_PRIMARY,
                     font=("Segoe UI Semibold", 9), anchor="w").pack(fill="x")
            tk.Label(nb, text=self.tr("audio_default_note"), bg=row_bg, fg=TEXT_SECONDARY,
                     font=("Segoe UI", 8), anchor="w").pack(fill="x")
            if base_tot > 0:
                tk.Label(row, text=self.tr("audio_clips_fmt", f=base_f, m=base_m, tot=base_tot),
                         bg=row_bg, fg=COLOR_GREEN, font=("Segoe UI", 8), anchor="e").pack(side="right", padx=(8, 4))
            idx += 1

            for vp in installed:
                row_bg = BG_INPUT if idx % 2 == 0 else "#151822"
                row = tk.Frame(self.audio_inner, bg=row_bg, padx=8, pady=5)
                row.pack(fill="x")
                vp_name = str(vp["name"])
                tk.Label(row, text="●", bg=row_bg, fg=COLOR_PURPLE, font=("Segoe UI", 8), width=2).pack(side="left")
                rb = tk.Button(
                    row, text="✕", command=lambda n=vp_name: self._remove_voice_pack(n),
                    relief="flat", bd=0, bg=row_bg, fg=COLOR_RED, activebackground="#4A1D24",
                    activeforeground=COLOR_RED, font=("Segoe UI", 8, "bold"), width=2, cursor="hand2",
                )
                rb.pack(side="left", padx=(0, 6))
                ToolTip(rb, lambda: self.tr("audio_tip_remove"))
                tk.Label(row, text=vp_name, bg=row_bg, fg=TEXT_PRIMARY,
                         font=("Segoe UI Semibold", 9), anchor="w").pack(side="left", fill="x", expand=True)
                tk.Label(
                    row,
                    text=self.tr("audio_clips_fmt", f=vp["female"], m=vp["male"], tot=vp["total"]),
                    bg=row_bg, fg=COLOR_CYAN, font=("Segoe UI", 8), anchor="e",
                ).pack(side="right", padx=(8, 4))
                idx += 1

            # 2) Open-source GitHub audio repos
            gh_packs = [p for p in AUDIO_REFERENCE_PACKS if p.tier == 1]
            if gh_packs:
                add_header(COLOR_GREEN, "audio_tier_gh")
                for ap in gh_packs:
                    row_bg = BG_INPUT if idx % 2 == 0 else "#151822"
                    row = tk.Frame(self.audio_inner, bg=row_bg, padx=8, pady=5)
                    row.pack(fill="x")
                    ap_installed = (
                        ap.pack_id.lower() in installed_voice_names
                        or (ap.repo and ap.repo.split("/")[-1].lower() in installed_voice_names)
                    )
                    tk.Label(row, text="✓" if ap_installed else "●", bg=row_bg, fg=COLOR_GREEN,
                             font=("Segoe UI", 8, "bold" if ap_installed else "normal"), width=2).pack(side="left")
                    nb = tk.Frame(row, bg=row_bg)
                    nb.pack(side="left", fill="x", expand=True)
                    title = ap.display_ru if self.lang == "ru" else ap.display_en
                    note = ap.note_ru if self.lang == "ru" else ap.note_en
                    trow = tk.Frame(nb, bg=row_bg)
                    trow.pack(fill="x")
                    tk.Label(trow, text=title, bg=row_bg, fg=TEXT_PRIMARY, font=("Segoe UI", 9), anchor="w").pack(side="left")
                    if ap_installed:
                        tk.Label(trow, text=self.tr("badge_installed"), bg="#143326", fg=COLOR_GREEN,
                                 font=("Segoe UI", 8, "bold"), padx=6, pady=0).pack(side="left", padx=(8, 0))
                    if note:
                        tk.Label(nb, text=note, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                                 anchor="w", justify="left", wraplength=540).pack(fill="x")
                    btn = self._make_btn(
                        row, self.tr("audio_btn_install"), lambda r=ap.repo: self._audio_install_github_repo(r),
                        small=True, fg=COLOR_GREEN,
                    )
                    btn.configure(width=20)
                    btn.pack(side="right", padx=(8, 0))
                    ToolTip(btn, lambda u=f"https://github.com/{ap.repo}": u)
                    idx += 1

            # 3) Popular Nexus Mods / LoversLab voice & sound packs
            pop_packs = [p for p in AUDIO_REFERENCE_PACKS if p.tier == 2]
            if pop_packs:
                add_header(COLOR_AMBER, "audio_tier_pop")
                for ap in pop_packs:
                    row_bg = BG_INPUT if idx % 2 == 0 else "#151822"
                    row = tk.Frame(self.audio_inner, bg=row_bg, padx=8, pady=5)
                    row.pack(fill="x")
                    ap_installed = any(ap.pack_id.lower() in vn for vn in installed_voice_names)
                    tk.Label(row, text="✓" if ap_installed else "●", bg=row_bg,
                             fg=COLOR_GREEN if ap_installed else COLOR_AMBER,
                             font=("Segoe UI", 8, "bold" if ap_installed else "normal"), width=2).pack(side="left")
                    nb = tk.Frame(row, bg=row_bg)
                    nb.pack(side="left", fill="x", expand=True)
                    title = ap.display_ru if self.lang == "ru" else ap.display_en
                    note = ap.note_ru if self.lang == "ru" else ap.note_en
                    tag = ap.tag_ru if self.lang == "ru" else ap.tag_en
                    trow = tk.Frame(nb, bg=row_bg)
                    trow.pack(fill="x")
                    tk.Label(trow, text=title, bg=row_bg, fg=TEXT_PRIMARY, font=("Segoe UI", 9), anchor="w").pack(side="left")
                    if ap_installed:
                        tk.Label(trow, text=self.tr("badge_installed"), bg="#143326", fg=COLOR_GREEN,
                                 font=("Segoe UI", 8, "bold"), padx=6, pady=0).pack(side="left", padx=(8, 0))
                    if note:
                        tk.Label(nb, text=note, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                                 anchor="w", justify="left", wraplength=520).pack(fill="x")
                    if tag:
                        tk.Label(row, text=tag, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                                 width=16, anchor="e").pack(side="left", padx=(4, 8))
                    btn = self._make_btn(
                        row, self.tr("audio_btn_open"), lambda u=ap.page_url: webbrowser.open(u),
                        small=True, fg=COLOR_CYAN,
                    )
                    btn.configure(width=20)
                    btn.pack(side="right")
                    ToolTip(btn, lambda: self.tr("audio_tip_open"))
                    idx += 1

            self._update_tab_labels()
        finally:
            self._rebuilding_audio = False
        self.audio_inner.update_idletasks()
        self._fit_audio_scroll(force=True)
        if saved_top > 0.0:
            total_h = max(1, self.audio_inner.winfo_reqheight())
            ch = self.audio_canvas.winfo_height()
            clamped = max(0.0, min(saved_top, max(0.0, float(total_h - ch))))
            self.audio_canvas.yview_moveto(clamped / float(total_h))

    def _open_voices_dir(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return
        voices_dir = os.path.join(mods_dir, "OStimGTA", "sounds", "voices")
        try:
            os.makedirs(voices_dir, exist_ok=True)
            os.startfile(voices_dir)  # type: ignore[attr-defined]
        except Exception as exc:
            messagebox.showerror(APP_TITLE, str(exc))

    def _remove_voice_pack(self, pack_name: str) -> None:
        if self.is_running or self.import_busy:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            return
        if not messagebox.askyesno(
            self.tr("audio_confirm_remove_title"),
            self.tr("audio_confirm_remove_body", name=pack_name),
        ):
            return
        target = os.path.join(mods_dir, "OStimGTA", "sounds", "voices", pack_name)
        if os.path.isdir(target):
            shutil.rmtree(target, ignore_errors=True)
        self._build_audio_rows()
        self.status_var.set(self.tr("audio_removed", name=pack_name))

    def _audio_install_github_repo(self, repo: str) -> None:
        if self.is_running or self.import_busy:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return
        self._import_set_busy(True)
        self.status_var.set(f"{repo}…")
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_voice_repo, args=(repo, mods_dir), daemon=True).start()

    def _audio_importer_link(self) -> None:
        if self.is_running or self.import_busy:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return
        repo = parse_github_repo(self.audio_import_var.get())
        if not repo:
            messagebox.showwarning(APP_TITLE, self.tr("imp_bad_url"))
            return
        self._import_set_busy(True)
        self.status_var.set(f"{repo}…")
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_voice_repo, args=(repo, mods_dir), daemon=True).start()

    def _audio_importer_archive(self) -> None:
        if self.is_running or self.import_busy:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return
        chosen = filedialog.askopenfilename(
            title=self.tr("audio_imp_archive"),
            filetypes=[
                ("Audio pack / archive", "*.zip;*.7z;*.rar;*.bsa;*.wav;*.mp3;*.ogg;*.xwm;*.fuz"),
                ("All files", "*.*"),
            ],
        )
        if not chosen:
            return
        self._import_set_busy(True)
        self.status_var.set(f"{os.path.basename(chosen)}…")
        self.cancel_event.clear()
        threading.Thread(
            target=self._bg_import_voice_archive,
            args=(os.path.abspath(chosen), mods_dir),
            daemon=True,
        ).start()

    def _bg_import_voice_repo(self, repo: str, mods_dir: str) -> None:
        try:
            dl_url = self._release_zip_without_api(repo) or f"https://github.com/{repo}/archive/HEAD.zip"
            pack_name = self._short_name(repo.split("/")[-1])
            folder = "voice_" + re.sub(r"[^a-z0-9_-]+", "_", repo.lower())
            dest = os.path.join(self.cache_root, "voices", folder)
            zips_dir = os.path.join(self.cache_root, "zips")
            os.makedirs(zips_dir, exist_ok=True)
            if os.path.isdir(dest):
                shutil.rmtree(dest, ignore_errors=True)
            self._ensure_download_and_extract(DownloadItem(key=folder, url=dl_url), dest, repo, zips_dir, 0.0, 80.0)
            self._emit("progress", (85.0, f"Installing voice pack {pack_name}…"))
            count, skipped, _out = install_voice_pack_from_dir(dest, mods_dir, pack_name,
                                                               log_cb=lambda m: self._emit("log", m))
            self._emit("audio_import_done", {"name": pack_name, "count": count, "skipped": skipped})
        except convert_ostim.ConversionCancelled:
            self._emit("audio_import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("audio_import_done", {"error": f"{repo}: {exc}"})

    def _bg_import_voice_archive(self, archive: str, mods_dir: str) -> None:
        base = os.path.basename(archive)
        ext = os.path.splitext(base)[1].lower()
        try:
            if ext in VOICE_AUDIO_EXTS or ext == ".bsa":
                # Single audio file or .bsa chosen -> import from its containing folder (or single .bsa)
                src_dir = os.path.dirname(archive)
                pack_name = self._short_name(
                    os.path.splitext(base)[0] if ext == ".bsa" else (os.path.basename(src_dir) or os.path.splitext(base)[0])
                )
            else:
                pack_name = self._short_name(os.path.splitext(base)[0])
                folder = "voice_local_" + pack_name.lower()
                src_dir = os.path.join(self.cache_root, "voices", folder)
                if os.path.isdir(src_dir):
                    shutil.rmtree(src_dir, ignore_errors=True)
                zips_dir = os.path.join(self.cache_root, "zips")
                os.makedirs(zips_dir, exist_ok=True)
                self._ensure_download_and_extract(
                    DownloadItem(key=folder, url=""), src_dir, base, zips_dir, 0.0, 80.0, override_archive=archive
                )
            self._emit("progress", (85.0, f"Installing voice pack {pack_name}…"))
            count, skipped, _out = install_voice_pack_from_dir(src_dir, mods_dir, pack_name,
                                                               log_cb=lambda m: self._emit("log", m))
            self._emit("audio_import_done", {"name": pack_name, "count": count, "skipped": skipped})
        except convert_ostim.ConversionCancelled:
            self._emit("audio_import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("audio_import_done", {"error": f"{base}: {exc}"})

    def _on_audio_import_done(self, payload: Dict[str, object]) -> None:
        self._import_set_busy(False)
        self.progress_var.set(0.0)
        if "error" in payload:
            self.status_var.set(str(payload["error"]))
            messagebox.showerror(APP_TITLE, str(payload["error"]))
            return
        name = str(payload.get("name") or "VoicePack")
        count = int(payload.get("count") or 0)
        skipped = int(payload.get("skipped") or 0)
        if count == 0:
            msg = (
                self.tr("audio_import_need_ffmpeg", name=name, skipped=skipped)
                if skipped > 0
                else self.tr("audio_import_empty", name=name)
            )
            self.status_var.set(msg)
            messagebox.showwarning(APP_TITLE, msg)
            return
        self.audio_import_var.set("")
        self._build_audio_rows()
        msg = (
            self.tr("audio_import_ok_skip", name=name, count=count, skipped=skipped)
            if skipped > 0
            else self.tr("audio_import_ok", name=name, count=count)
        )
        self.status_var.set(msg)
        self._append_log(f"[Voice] {msg}")

    @staticmethod
    def _is_sims_pack(it: object) -> bool:
        pid = str(getattr(it, "pack_id", "") or "")
        url = str(getattr(it, "page_url", "") or "").lower()
        return pid.startswith("WW_") or "wicked.cc" in url

    @staticmethod
    def _sort_tier_items(items: List[object]) -> List[object]:
        """Sort packs inside a licence tier: Skyrim packs first, Sims 4 WW packs after;
        within each game group, sort by total animation count (desc), then scenes (desc).

        Dependent component groups (shared `dep_group`, plus multi-repo entries like OSex)
        stay intact in their original internal order and are ranked by the group's sum.
        Stable sort preserves curated order among packs with equal/unknown counts.
        """
        grouped: List[List[object]] = []
        by_key: Dict[object, List[object]] = {}
        for it in items:
            gkey: object = getattr(it, "dep_group", "") or ("_single", id(it))
            bucket = by_key.get(gkey)
            if bucket is None:
                bucket = []
                by_key[gkey] = bucket
                grouped.append(bucket)
            bucket.append(it)
        grouped.sort(
            key=lambda grp: (
                1 if any(OStimLauncherApp._is_sims_pack(x) for x in grp) else 0,
                -sum(int(getattr(x, "anims", 0) or 0) for x in grp),
                -sum(int(getattr(x, "scenes", 0) or 0) for x in grp),
            )
        )
        return [it for grp in grouped for it in grp]

    def _capture_pack_scroll_anchor(self) -> Tuple[Optional[str], float, float]:
        """Remember which pack row is at the top of the viewport (plus sub-row pixel offset)
        so rebuilding the list never jumps even when new imported packs are inserted at the top."""
        try:
            top_px = max(0.0, float(self.pack_canvas.canvasy(0)))
        except Exception:
            return (None, 0.0, 0.0)
        if top_px <= 2.0 or not self._row_frames_order:
            return (None, 0.0, top_px)
        for key, frame in self._row_frames_order:
            try:
                if not frame.winfo_exists():
                    continue
                fy = float(frame.winfo_y())
                fh = max(1.0, float(frame.winfo_height()))
                if fy + fh > top_px:
                    return (key, top_px - fy, top_px)
            except Exception:
                continue
        return (None, 0.0, top_px)

    def _restore_pack_scroll_anchor(self, anchor: Tuple[Optional[str], float, float]) -> None:
        anchor_key, anchor_dy, fallback_px = anchor
        self.pack_inner.update_idletasks()
        self._fit_pack_scroll(force=True)
        total_h = max(1, self.pack_inner.winfo_reqheight())
        ch = self.pack_canvas.winfo_height()
        if total_h <= ch or ch <= 1:
            self.pack_canvas.yview_moveto(0.0)
            return
        target_px = fallback_px
        if anchor_key is not None:
            w = self.pack_row_widgets.get(anchor_key)
            frame = w.get("frame") if w else None
            if frame is not None and frame.winfo_exists():
                target_px = float(frame.winfo_y()) + anchor_dy
        max_top = max(0.0, float(total_h - ch))
        target_px = max(0.0, min(max_top, target_px))
        self.pack_canvas.yview_moveto(target_px / float(total_h))

    def _build_pack_rows(self) -> None:
        ToolTip.hide_active()
        anchor = self._capture_pack_scroll_anchor()
        self._rebuilding_packs = True
        try:
            for child in list(self.pack_inner.winfo_children()):
                child.destroy()
            self.pack_row_widgets = {}
            self._row_frames_order = []
            groups = [
                (0, "tier_imported", [p for p in PACK_CATALOG if p.generic]),
                (1, "tier1", self._sort_tier_items(
                    [p for p in PACK_CATALOG if not p.generic and p.tier == 1]
                    + [r for r in REFERENCE_PACKS if r.tier == 1]
                )),
                (2, "tier2", self._sort_tier_items([r for r in REFERENCE_PACKS if r.tier == 2])),
                (3, "tier3", self._sort_tier_items([r for r in REFERENCE_PACKS if r.tier == 3])),
                (4, "tier4", self._sort_tier_items([r for r in REFERENCE_PACKS if r.tier == 4])),
            ]
            idx = 0
            for tier, key, items in groups:
                if not items:
                    continue
                col = self.TIER_COLORS[tier]
                head = tk.Frame(self.pack_inner, bg=BG_CARD_ALT, padx=8, pady=5)
                head.pack(fill="x", pady=(6 if idx else 0, 0))
                tk.Frame(head, bg=col, width=4).pack(side="left", fill="y", padx=(0, 8))
                htxt = tk.Frame(head, bg=BG_CARD_ALT)
                htxt.pack(side="left", fill="x", expand=True)
                tk.Label(htxt, text=self.tr(key), bg=BG_CARD_ALT, fg=col, font=("Segoe UI Semibold", 9),
                         anchor="w").pack(fill="x")
                tk.Label(htxt, text=self.tr(key + "_sub"), bg=BG_CARD_ALT, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                         anchor="w", justify="left", wraplength=780).pack(fill="x")
                for it in items:
                    self._build_pack_row(it, idx, tier)
                    idx += 1
        finally:
            self._rebuilding_packs = False
        self._refresh_pack_statuses()
        self._restore_pack_scroll_anchor(anchor)

    def _copy_link(self, url: str, row_key: Optional[str] = None) -> None:
        self.root.clipboard_clear()
        self.root.clipboard_append(url)
        already = False
        if row_key:
            st = self._ref_states.get(row_key)
            if st and st[0] == "installed":
                already = True
        msg_key = "link_copied_installed" if already else "link_copied"
        self.status_var.set(self.tr(msg_key, url=url))

    def _install_edit_shortcuts(self) -> None:
        """Ctrl+V/C/X/A by physical key (Tk ignores them on a Cyrillic layout) + right-click menu in entries."""
        ops = {86: "<<Paste>>", 67: "<<Copy>>", 88: "<<Cut>>"}

        def on_ctrl(event):
            w = event.widget
            if not isinstance(w, tk.Entry) or event.keysym.lower() in ("v", "c", "x", "a"):
                return None  # Latin layout: Tk's own bindings already handle it
            if event.keycode in ops:
                w.event_generate(ops[event.keycode])
                return "break"
            if event.keycode == 65:
                w.select_range(0, "end")
                w.icursor("end")
                return "break"
            return None

        self.root.bind_all("<Control-KeyPress>", on_ctrl, add="+")
        menu = tk.Menu(self.root, tearoff=0, bg=BG_CARD_ALT, fg=TEXT_PRIMARY, activebackground=ACCENT)

        def on_menu(event):
            w = event.widget
            menu.delete(0, "end")
            for label, ev in (("Вставить / Paste", "<<Paste>>"), ("Копировать / Copy", "<<Copy>>"),
                              ("Вырезать / Cut", "<<Cut>>")):
                menu.add_command(label=label, command=lambda e=ev: w.event_generate(e))
            menu.tk_popup(event.x_root, event.y_root)

        self.root.bind_class("Entry", "<Button-3>", on_menu, add="+")

    def _move_imported(self, pid: str, delta: int) -> None:
        """Move an imported pack up/down; the order is the conversion priority and is saved."""
        if self.is_running:
            return
        records = load_imported_packs()
        ids = [r.get("pack_id") for r in records]
        if pid not in ids:
            return
        i = ids.index(pid)
        j = i + delta
        if not 0 <= j < len(records):
            return
        records[i], records[j] = records[j], records[i]
        save_imported_packs(records)
        order = [str(r.get("pack_id")) for r in records]
        rank = {p: n for n, p in enumerate(order)}
        gen = sorted((p for p in PACK_CATALOG if p.generic), key=lambda p: rank.get(p.pack_id, 1 << 30))
        PACK_CATALOG[:] = [p for p in PACK_CATALOG if not p.generic] + gen
        convert_ostim.GENERIC_PACKS.sort(key=lambda lf: rank.get(lf[0], 1 << 30))
        builtin = [l for l in convert_ostim.PACK_ORDER if l not in rank]
        convert_ostim.PACK_ORDER[:] = builtin + [l for l in order if l in convert_ostim.PACK_ORDER]
        self._build_pack_rows()

    def _remove_imported(self, pid: str) -> None:
        """Remove an imported pack from imported_packs.json, game scenes folder, and cache."""
        if self.is_running:
            return
        pk = PACK_BY_ID.get(pid)
        if not pk or not getattr(pk, "generic", False):
            return
        name = pk.display_ru if self.lang == "ru" else pk.display_en
        if not messagebox.askyesno(
            self.tr("confirm_remove_title"),
            self.tr("confirm_remove_body", name=name, pid=pid),
        ):
            return

        # 1. Remove from imported_packs.json
        records = [r for r in load_imported_packs() if str(r.get("pack_id")) != pid]
        save_imported_packs(records)

        # 2. Remove from in-memory registries
        PACK_BY_ID.pop(pid, None)
        PACK_CATALOG[:] = [p for p in PACK_CATALOG if p.pack_id != pid]
        convert_ostim.GENERIC_PACKS[:] = [lf for lf in convert_ostim.GENERIC_PACKS if lf[0] != pid]
        convert_ostim.PACK_ORDER[:] = [l for l in convert_ostim.PACK_ORDER if l != pid]
        self.imported.discard(pid)
        self.local_archives.pop(pid, None)
        self._dirty_packs.discard(pid)

        # 3. Remove installed scene folder, pack's .oanim entries, & installed_packs.json entry
        mods_dir = self.mods_dir_var.get().strip()
        if mods_dir:
            out_dir = os.path.join(mods_dir, "OStimGTA")
            scene_dir = os.path.join(out_dir, "data", "scenes", pid)
            if os.path.isdir(scene_dir):
                shutil.rmtree(scene_dir, ignore_errors=True)
            # Clean up .oanim clips owned exclusively by the removed pack
            anim_dir = os.path.join(out_dir, "animations")
            manifest_path = os.path.join(anim_dir, "manifest.json")
            if os.path.isfile(manifest_path):
                try:
                    with open(manifest_path, "r", encoding="utf-8") as mf:
                        mdata = json.load(mf)
                    anims = mdata.get("animations")
                    if isinstance(anims, dict):
                        pid_low = pid.lower()
                        drop_stems = [
                            st for st, meta in anims.items()
                            if isinstance(meta, dict) and str(meta.get("pack") or "").lower() == pid_low
                        ]
                        if drop_stems:
                            for st in drop_stems:
                                anims.pop(st, None)
                                oap = os.path.join(anim_dir, f"{st}.oanim")
                                if os.path.isfile(oap):
                                    try:
                                        os.remove(oap)
                                    except OSError:
                                        pass
                            if isinstance(mdata.get("packs"), dict):
                                for k in list(mdata["packs"].keys()):
                                    if k.lower() == pid_low:
                                        mdata["packs"].pop(k, None)
                            mdata["totalOanimFiles"] = len(anims)
                            mdata["clipCount"] = len(anims)
                            tmp_m = manifest_path + ".tmp"
                            with open(tmp_m, "w", encoding="utf-8", newline="\n") as mf:
                                json.dump(mdata, mf, separators=(",", ":"))
                            os.replace(tmp_m, manifest_path)
                except Exception:
                    pass
            mpath = installed_packs_manifest_file(mods_dir)
            if os.path.isfile(mpath):
                kept = sorted(load_installed_packs_manifest(mods_dir) - {pid})
                save_installed_packs_manifest(out_dir, kept)

        # 4. Remove unpacked cache folder & cached zip if present
        cache_root = get_cache_root()
        if pk.cache_folder and pk.cache_folder != "__base__":
            shutil.rmtree(os.path.join(cache_root, "packs", pk.cache_folder), ignore_errors=True)
        for dl in pk.downloads:
            for ext in (".zip", ".7z"):
                zp = os.path.join(cache_root, "zips", f"{dl.key}{ext}")
                if os.path.isfile(zp):
                    try:
                        os.remove(zp)
                    except OSError:
                        pass

        # 5. Refresh UI (scroll anchor preserved automatically by _build_pack_rows)
        self._build_pack_rows()
        self._update_summary()
        self._refresh_cache_button()
        self.status_var.set(self.tr("pack_removed", name=name))

    def _bake_contacts(self, out_dir: str, only_packs: Optional[Sequence[str]] = None) -> None:
        """data/contact_tracks.bin: where hands, mouth and feet touch in every scene. Without it the game runs
        solo scenes with no hand IK at all (the hand misses the body by ~10 cm)."""
        if only_packs:
            self._emit("log", f"[Contacts] Инкрементальный расчёт касаний для: {', '.join(only_packs)}...")
        else:
            self._emit("log", "[Contacts] Расчёт касаний рук, рта и ног по всем сценам...")

        def prog(done: int, total: int) -> None:
            self._emit("progress", (99.0, f"Касания: {done:,} / {total:,} сцен"))

        try:
            bake_contacts.bake_dist(out_dir, log=lambda line: self._emit("log", line), progress=prog,
                                    cancel=self.cancel_event, only_packs=only_packs)
        except Exception as exc:
            self._emit("log", f"[Contacts] ОШИБКА расчёта касаний: {exc}")
        if self.cancel_event.is_set():
            raise convert_ostim.ConversionCancelled()

    @staticmethod
    def _pack_repos(pk: object) -> List[str]:
        """Every GitHub repository listed for a pack (main repo first)."""
        if isinstance(pk, ReferencePack):
            return list(pk.repos)
        repos: List[str] = []
        for r in [getattr(pk, "repo", "")] + [parse_github_repo(d.url) or "" for d in getattr(pk, "downloads", ())]:
            if r and r.lower() not in {x.lower() for x in repos}:
                repos.append(r)
        return repos

    def _build_pack_row(self, pk: object, idx: int, tier: int) -> None:
        row_bg = BG_INPUT if idx % 2 == 0 else "#151822"
        is_info = isinstance(pk, ReferencePack)
        repos = [] if getattr(pk, "generic", False) else self._pack_repos(pk)
        parent: tk.Widget = self.pack_inner
        outer_frame: Optional[tk.Widget] = None
        if len(repos) > 1:  # pack built from several repositories: one frame around all of them
            parent = tk.Frame(self.pack_inner, bg=row_bg, highlightthickness=1,
                              highlightbackground=self.TIER_COLORS.get(tier, BORDER))
            parent.pack(fill="x", padx=2, pady=2)
            outer_frame = parent
        row = tk.Frame(parent, bg=row_bg, padx=8, pady=4)
        row.pack(fill="x")
        if outer_frame is None:
            outer_frame = row
        pid = pk.pack_id
        row_key = f"ref:{pid}" if is_info else pid
        repo = pk.repo
        url = f"https://github.com/{repo}" if repo else getattr(pk, "page_url", "")
        tier_col = self.TIER_COLORS.get(tier, TEXT_SECONDARY)

        dot = tk.Label(row, text="●", bg=row_bg, fg=tier_col,
                       font=("Segoe UI", 8), width=2)
        dot.pack(side="left")
        if getattr(pk, "generic", False):  # imported packs: order = priority, movable
            order = [r.get("pack_id") for r in load_imported_packs()]
            pos = order.index(pid) if pid in order else -1
            for txt, delta, tip in (("▲", -1, "tip_move_up"), ("▼", 1, "tip_move_down")):
                can = 0 <= pos + delta < len(order) and pos >= 0
                mb = tk.Button(row, text=txt, command=lambda d=delta: self._move_imported(pid, d), relief="flat",
                               bd=0, bg=row_bg, fg=TEXT_PRIMARY if can else BORDER, activebackground="#30364D",
                               activeforeground=TEXT_PRIMARY, disabledforeground=BORDER, font=("Segoe UI", 8),
                               width=2, cursor="hand2" if can else "arrow", state="normal" if can else "disabled")
                mb.pack(side="left", padx=(0, 2))
                ToolTip(mb, lambda t=tip: self.tr(t))
            rb = tk.Button(row, text="✕", command=lambda p=pid: self._remove_imported(p), relief="flat",
                           bd=0, bg=row_bg, fg=COLOR_RED, activebackground="#4A1D24",
                           activeforeground=COLOR_RED, font=("Segoe UI", 8, "bold"),
                           width=2, cursor="hand2")
            rb.pack(side="left", padx=(0, 4))
            ToolTip(rb, lambda: self.tr("tip_remove_pack"))

        name_box = tk.Frame(row, bg=row_bg)
        name_box.pack(side="left", fill="x", expand=True)
        title_row = tk.Frame(name_box, bg=row_bg)
        title_row.pack(fill="x")
        name = pk.display_ru if self.lang == "ru" else pk.display_en
        lbl_name = tk.Label(title_row, text=name, bg=row_bg,
                            fg=TEXT_SECONDARY if (is_info and tier == 4) else TEXT_PRIMARY,
                            font=("Segoe UI Semibold" if getattr(pk, "required", False) else "Segoe UI", 9),
                            anchor="w")
        lbl_name.pack(side="left")
        lbl_badge = tk.Label(title_row, text="", bg=row_bg, fg=COLOR_GREEN,
                             font=("Segoe UI", 8, "bold"), padx=6, pady=0)
        if is_info:
            note_txt = pk.note_ru if self.lang == "ru" else pk.note_en
        else:
            note = PACK_NOTES.get(pid)
            note_txt = (note[0] if self.lang == "ru" else note[1]) if note else getattr(pk, "note", "")
        if note_txt:
            tk.Label(name_box, text=note_txt, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8), anchor="w",
                     justify="left", wraplength=520).pack(fill="x")

        n_anims = getattr(pk, "anims", 0)
        tk.Label(row, text=f"{n_anims:,}" if n_anims else "—", bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 9),
                 width=9, anchor="e").pack(side="left", padx=(4, 0))
        meta = f"{pk.scenes:,}" if pk.scenes else "—"
        lbl_meta = tk.Label(row, text=meta, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 9), width=8, anchor="e")
        lbl_meta.pack(side="left", padx=(4, 8))

        btn_zip = None  # local archives go through the importer at the top
        sub_repo_labels: Dict[str, tk.Label] = {}

        install_link = tier == 1 or (tier == 0 and getattr(pk, "tier", 2) == 1)
        if not url:  # imported from a local archive: nothing to copy, keep the column width
            spacer = self._make_btn(row, "", lambda: None, small=True)
            spacer.configure(width=24, state="disabled", bg=row_bg, relief="flat", cursor="arrow")
            spacer.pack(side="left")
            self.pack_row_widgets[row_key] = {
                "frame": outer_frame, "dot": dot, "tier_col": tier_col, "name": lbl_name,
                "badge": lbl_badge, "meta": lbl_meta, "btn_zip": None, "btn_git": None,
                "is_ref": is_info, "pk": pk, "row_bg": row_bg, "sub_repos": sub_repo_labels,
            }
            self._row_frames_order.append((row_key, outer_frame))
            return

        def git_button(owner: tk.Widget, link: str, open_lic: bool = install_link) -> tk.Button:
            low = link.lower()
            is_nexus = "nexusmods.com" in low
            is_wicked = "wicked.cc" in low
            if tier == 0:
                lbl = "⎇ git"
            elif is_nexus:
                lbl = self.tr("btn_nexus_install" if open_lic else "btn_nexus_read")
            elif is_wicked:
                lbl = self.tr("btn_wicked_install" if open_lic else "btn_wicked_read")
            else:
                lbl = self.tr("btn_git_install" if open_lic else "btn_git_read")
            b = self._make_btn(
                owner, lbl,
                lambda u=link, rk=row_key: self._copy_link(u, row_key=rk if is_info else None),
                small=True, fg=COLOR_GREEN if open_lic else COLOR_CYAN,
            )
            b.configure(width=24)
            b.pack(side="left")
            tip_key = "tip_nexus_read" if is_nexus else ("tip_wicked_read" if is_wicked else "tip_git_read")

            def _tip_text(k=tip_key, rk=row_key, info_row=is_info) -> str:
                if info_row:
                    st = self._ref_states.get(rk)
                    if st and st[0] == "installed":
                        return self.tr("tip_already_installed")
                return self.tr(k)

            ToolTip(b, _tip_text)
            return b

        if len(repos) > 1:
            tk.Label(row, text="", bg=row_bg, width=26).pack(side="left")  # git column of the header row
            btn_git = None
            for r in repos:
                sub = tk.Frame(parent, bg=row_bg, padx=8, pady=2)
                sub.pack(fill="x")
                tk.Label(sub, text="", bg=row_bg, width=2).pack(side="left")
                sub_lbl = tk.Label(sub, text="↳  " + r, bg=row_bg, fg=TEXT_SECONDARY, font=("Segoe UI", 8),
                                   anchor="w")
                sub_lbl.pack(side="left", fill="x", expand=True)
                sub_repo_labels[r.lower()] = sub_lbl
                # the open licence is the main repository's; other parts (patches, sources) are read-only links
                b = git_button(sub, f"https://github.com/{r}", install_link and r.lower() == repo.lower())
                btn_git = btn_git or b
            tk.Frame(parent, bg=row_bg, height=3).pack(fill="x")
        else:
            btn_git = git_button(row, url)

        self.pack_row_widgets[row_key] = {
            "frame": outer_frame, "dot": dot, "tier_col": tier_col, "name": lbl_name,
            "badge": lbl_badge, "meta": lbl_meta, "btn_zip": btn_zip, "btn_git": btn_git,
            "is_ref": is_info, "pk": pk, "row_bg": row_bg, "sub_repos": sub_repo_labels,
        }
        self._row_frames_order.append((row_key, outer_frame))

    # -----------------------------------------------------------------------
    # Universal importer
    # -----------------------------------------------------------------------

    def _import_set_busy(self, busy: bool) -> None:
        self.import_busy = busy
        st = "disabled" if busy else "normal"
        self.btn_imp_do.configure(state=st)
        self.btn_imp_arch.configure(state=st)
        self.btn_audio_imp_do.configure(state=st)
        self.btn_audio_imp_arch.configure(state=st)

    def _importer_link(self) -> None:
        if self.is_running or self.import_busy:
            return
        repo = parse_github_repo(self.import_var.get())
        if not repo:
            messagebox.showerror(APP_TITLE, self.tr("imp_bad_url"))
            return
        if repo.lower() == "versuchdrei/ostimng":
            self.import_var.set("")
            messagebox.showinfo(APP_TITLE, self.tr("imp_base_already"))
            return
        self._import_set_busy(True)
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_repo, args=(repo,), daemon=True).start()

    def _importer_archive(self) -> None:
        if self.is_running or self.import_busy:
            return
        chosen = filedialog.askopenfilename(
            title=self.tr("imp_archive"),
            filetypes=[
                ("Animation packs (*.zip, *.7z, *.rar, *.bsa, *.package, *.var, *.bvh, *.json, *.vap)", "*.zip *.7z *.rar *.bsa *.package *.var *.bvh *.json *.vap"),
                ("All files", "*.*"),
            ],
        )
        if not chosen:
            return
        self._import_set_busy(True)
        self.cancel_event.clear()
        threading.Thread(target=self._bg_import_archive, args=(os.path.abspath(chosen),), daemon=True).start()

    @staticmethod
    def _short_name(name: str) -> str:
        short = re.sub(r"(?i)[-_]*(port[-_]*to|for)[-_]*ostim([-_]*(sa|se|standalone|ng))?$", "", name)
        return re.sub(r"[^A-Za-z0-9_-]+", "_", short or name).strip("_-") or "Pack"

    def _new_record(self, key_field: str, key_value: str, stem: str, folder: str) -> Dict[str, object]:
        for r in load_imported_packs():  # same source imported before: keep its id and folder
            if r.get(key_field) == key_value:
                return dict(r)
        pack_id, n = stem, 2
        taken = set(PACK_BY_ID) | set(convert_ostim.PACK_ORDER)
        while pack_id in taken:
            pack_id, n = f"{stem}{n}", n + 1
        return {"pack_id": pack_id, "folder": folder, "key": folder, "repo": "", "url": "", "tier": 0}

    def _bg_import_repo(self, repo: str) -> None:
        try:
            meta: Dict[str, object] = {}
            try:
                meta = json.loads(_http_get_bytes(f"https://api.github.com/repos/{repo}", 8.0))
            except Exception as exc:
                code = getattr(exc, "code", None) or getattr(getattr(exc, "response", None), "status_code", None)
                if code == 404:
                    self._emit("import_done", {"error": self.tr("imp_not_found", repo=repo)})
                    return
                # 403/429 = the anonymous API limit (60 requests an hour) is used up; offline -> try plain GitHub
            if meta:
                repo = str(meta.get("full_name") or repo)
                dl_url = f"https://github.com/{repo}/archive/refs/heads/{meta.get('default_branch') or 'main'}.zip"
                try:
                    rel = json.loads(_http_get_bytes(f"https://api.github.com/repos/{repo}/releases/latest", 8.0))
                    assets = [a for a in rel.get("assets", []) if str(a.get("name", "")).lower().endswith(".zip")]
                    if assets:
                        dl_url = str(max(assets, key=lambda a: int(a.get("size", 0)))["browser_download_url"])
                except Exception:
                    pass
            else:
                dl_url = self._release_zip_without_api(repo) or f"https://github.com/{repo}/archive/HEAD.zip"
            folder = "gen_" + re.sub(r"[^a-z0-9_-]+", "_", repo.lower())
            rec = self._new_record("repo", repo, self._short_name(repo.split("/")[1]), folder)
            rec.update(repo=repo, url=dl_url, title=str(meta.get("name") or repo.split("/")[1]),
                       description=str(meta.get("description") or ""))
            dest = os.path.join(self.cache_root, "packs", str(rec["folder"]))
            zips_dir = os.path.join(self.cache_root, "zips")
            os.makedirs(zips_dir, exist_ok=True)
            self._ensure_download_and_extract(DownloadItem(key=str(rec["key"]), url=dl_url), dest, repo, zips_dir,
                                              0.0, 100.0)
            self._bg_finish_import(rec, dest, repo)
        except convert_ostim.ConversionCancelled:
            self._emit("import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("import_done", {"error": f"{repo}: {exc}"})

    @staticmethod
    def _release_zip_without_api(repo: str) -> str:
        """Largest .zip of the latest release, read from github.com pages (no API quota)."""
        try:
            req = urllib.request.Request(f"https://github.com/{repo}/releases/latest", method="HEAD",
                                         headers={"User-Agent": "OStimGTA-Installer"})
            with urllib.request.urlopen(req, timeout=10) as resp:
                tag = resp.geturl().rstrip("/").split("/releases/tag/")[-1] if "/releases/tag/" in resp.geturl() else ""
            if not tag:
                return ""
            page = _http_get_bytes(f"https://github.com/{repo}/releases/expanded_assets/{tag}", 10.0).decode("utf-8", "replace")
            links = re.findall(r'href="(/[^"]+/releases/download/[^"]+\.zip)"', page)
            return f"https://github.com{links[0]}" if links else ""
        except Exception:
            return ""

    def _bg_import_archive(self, archive: str) -> None:
        name = os.path.basename(archive)
        try:
            stem = self._short_name(os.path.splitext(name)[0])
            rec = self._new_record("archive", archive, stem, "gen_local_" + stem.lower())
            rec.update(archive=archive, title=os.path.splitext(name)[0])
            if _is_direct_external_file(archive):
                self._emit("log", f"[Local] Inspecting {name} directly (no cache copy).")
                self._bg_finish_import(rec, archive, name)
                return
            dest = os.path.join(self.cache_root, "packs", str(rec["folder"]))
            zips_dir = os.path.join(self.cache_root, "zips")
            os.makedirs(zips_dir, exist_ok=True)
            self._ensure_download_and_extract(DownloadItem(key=str(rec["key"]), url=""), dest, name, zips_dir,
                                              0.0, 100.0, override_archive=archive)
            self._bg_finish_import(rec, dest, name)
        except convert_ostim.ConversionCancelled:
            self._emit("import_done", {"error": self.tr("status_cancelled")})
        except Exception as exc:
            self._emit("import_done", {"error": f"{name}: {exc}"})

    def _bg_finish_import(self, rec: Dict[str, object], dest: str, name: str) -> None:
        hkx, scenes = convert_ostim.count_generic_pack(dest)
        if hkx == 0 and scenes == 0:   # scenes-only or animations-only repos are parts of a bigger pack
            self._emit("import_done", {"error": self.tr("imp_not_ostim", repo=name, hkx=hkx, scenes=scenes)})
            return
        size_b = os.path.getsize(dest) if os.path.isfile(dest) else compute_dir_size(dest)
        rec.update(hkx=hkx, scenes=scenes, mb=max(1, size_b // (1024 * 1024)))
        self._emit("import_done", {"rec": rec})

    def _on_import_done(self, payload: Dict[str, object]) -> None:
        self._import_set_busy(False)
        self.progress_var.set(0.0)
        if "error" in payload:
            self.status_var.set(str(payload["error"]))
            messagebox.showerror(APP_TITLE, str(payload["error"]))
            return
        rec = dict(payload["rec"])  # type: ignore
        key = "archive" if rec.get("archive") else "repo"
        records = [r for r in load_imported_packs() if r.get(key) != rec[key]]
        records.append(rec)
        save_imported_packs(records)
        pk = register_generic(rec)
        PACK_CATALOG[:] = [p if p.pack_id != pk.pack_id else pk for p in PACK_CATALOG]
        PACK_BY_ID[pk.pack_id] = pk
        self.imported.add(pk.pack_id)
        if rec.get("archive"):
            self.local_archives[pk.pack_id] = str(rec["archive"])
        self._dirty_packs.add(pk.pack_id)
        self._build_pack_rows()
        self.import_var.set("")
        self._refresh_pack_statuses()
        self._update_summary()
        self._start_install()

    # -----------------------------------------------------------------------
    # UI State & Localization
    # -----------------------------------------------------------------------

    def _toggle_lang(self) -> None:
        self.lang = "en" if self.lang == "ru" else "ru"
        self._refresh_texts()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()
        self._refresh_cache_button()

    def _refresh_texts(self) -> None:
        self.lbl_subtitle.configure(text=self.tr("subtitle"))
        self.btn_support.configure(text=self.tr("btn_support"))
        self.btn_lang.configure(text=self.tr("lang_btn"))
        self.lbl_sec1.configure(text=self.tr("sec_mods"))
        self.btn_browse.configure(text=self.tr("browse"))
        self.btn_open_mods.configure(text=self.tr("open_folder"))
        self.lbl_vh_link.configure(text=self.tr("vh_download"))
        self.chk_asi.configure(text=self.tr("asi_install_cb"))
        self.lbl_sec2.configure(text=self.tr("sec_packs"))
        self.btn_install.configure(text=self.tr("btn_install"))
        self.chk_reconvert.configure(text=self.tr("reconvert_cb"))
        self.btn_cancel.configure(text=self.tr("btn_cancel"))
        self.btn_toggle_log.configure(text=self.tr("log_hide") if self.log_visible else self.tr("log_show"))

        self.lbl_imp.configure(text=self.tr("imp_label"))
        self.lbl_col_pack.configure(text=self.tr("col_pack"))
        self.lbl_col_scenes.configure(text=self.tr("col_scenes"))
        self.lbl_col_anims.configure(text=self.tr("col_anims"))
        self.btn_imp_do.configure(text=self.tr("imp_do"))
        self.btn_imp_arch.configure(text=self.tr("imp_archive"))
        self.lbl_audio_imp.configure(text=self.tr("audio_imp_label"))
        self.btn_audio_imp_do.configure(text=self.tr("imp_do"))
        self.btn_audio_imp_arch.configure(text=self.tr("audio_imp_archive"))
        self.btn_audio_open_dir.configure(text=self.tr("audio_open_voices"))
        self._update_tab_labels()
        self._build_pack_rows()
        self._build_audio_rows()
        self._refresh_pack_statuses()

        if not self.is_running and not self.status_var.get():
            self.status_var.set(self.tr("status_ready"))
        self._update_summary()

    def _bg_check_github_release(self) -> None:
        info = fetch_ostimgta_release(timeout=4.0)
        self._emit("gh_release", info)

    def _active_packs(self) -> List[PackInfo]:
        """Return all active packs (OStimNG base + every user-imported pack; no per-pack checkboxes)."""
        return [p for p in PACK_CATALOG if p.required or p.pack_id in self.imported]

    def _sync_packs_from_mods_dir(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        installed = get_installed_packs(mods_dir)
        prev = set(self.imported)
        self.imported |= installed
        if self.pack_row_widgets and self.imported != prev:
            self._build_pack_rows()
        self._update_summary()

    def _on_mods_dir_changed(self) -> None:
        self._sync_packs_from_mods_dir()
        self._refresh_env_indicators()
        self._refresh_pack_statuses()
        self._build_audio_rows()

    def _refresh_env_indicators(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        parent_dir = os.path.dirname(mods_dir) if mods_dir else ""
        _, root_redirect_kind = resolve_loader_subdir(mods_dir)
        vise_exists = bool(parent_dir) and (
            os.path.isfile(os.path.join(parent_dir, "vise_core.dll"))
            or os.path.isfile(os.path.join(parent_dir, "vise.ini"))
        )
        vh_exists = bool(mods_dir) and (
            os.path.isfile(os.path.join(mods_dir, "ViceHook.dll"))
            or os.path.isfile(os.path.join(parent_dir, "ViceHook.dll"))
            or os.path.isfile(os.path.join(parent_dir, "compat", "ViceHook.dll"))
            or vise_exists
        )
        if root_redirect_kind is not None:
            warn_key = "vise_root_warn" if root_redirect_kind == "vise_plugins" else "mods_root_warn"
            self.lbl_vh_dot.configure(fg=COLOR_AMBER)
            self.lbl_vh_text.configure(text=self.tr(warn_key), fg=COLOR_AMBER)
            self.lbl_vh_link.pack_forget()
        elif vh_exists:
            self.lbl_vh_dot.configure(fg=COLOR_GREEN)
            self.lbl_vh_text.configure(
                text=self.tr("vise_found" if vise_exists else "vh_found"),
                fg=COLOR_GREEN,
            )
            self.lbl_vh_link.pack_forget()
        else:
            self.lbl_vh_dot.configure(fg=COLOR_AMBER)
            self.lbl_vh_text.configure(text=self.tr("vh_missing"), fg=COLOR_AMBER)
            if not self.lbl_vh_link.winfo_ismapped():
                self.lbl_vh_link.pack(side="left", padx=(0, 18))

        dst_asi = os.path.join(mods_dir, ASI_NAME) if mods_dir else ""
        asi_in_mods = bool(dst_asi) and os.path.isfile(dst_asi)
        self.bundled_asi = find_bundled_asi()

        if not self.gh_check_done:
            self.lbl_asi_status.configure(text=self.tr("asi_checking"), fg=TEXT_SECONDARY)
        elif self.gh_release and self.gh_release.get("asi_url"):
            ver = str(self.gh_release.get("version") or self.gh_release.get("tag") or "?")
            gh_sha = str(self.gh_release.get("asi_sha256") or "").lower()
            is_current = False
            if asi_in_mods and gh_sha:
                try:
                    is_current = compute_file_sha256(dst_asi) == gh_sha
                except OSError:
                    is_current = False
            if is_current:
                self.lbl_asi_status.configure(text=self.tr("asi_gh_current", ver=ver), fg=COLOR_GREEN)
            else:
                self.lbl_asi_status.configure(text=self.tr("asi_gh_available", ver=ver), fg=COLOR_CYAN)
        elif self.bundled_asi:
            self.lbl_asi_status.configure(text=self.tr("asi_local_only"), fg=COLOR_AMBER)
        elif asi_in_mods:
            self.lbl_asi_status.configure(text=self.tr("asi_found_in_mods"), fg=COLOR_GREEN)
        else:
            self.lbl_asi_status.configure(text=self.tr("asi_unavailable"), fg=COLOR_AMBER)

    def _apply_pack_badge(self, badge: tk.Label, state: str, detail: str = "") -> None:
        if state == "installed":
            badge.configure(text=self.tr("badge_installed"), bg="#143326", fg=COLOR_GREEN)
            if not badge.winfo_ismapped():
                badge.pack(side="left", padx=(8, 0))
        elif state == "partial":
            badge.configure(text=self.tr("badge_partial", detail=detail), bg="#2C2514", fg=COLOR_AMBER)
            if not badge.winfo_ismapped():
                badge.pack(side="left", padx=(8, 0))
        elif state == "queued":
            badge.configure(text=self.tr("badge_queued"), bg="#2C2514", fg=COLOR_AMBER)
            if not badge.winfo_ismapped():
                badge.pack(side="left", padx=(8, 0))
        else:
            if badge.winfo_ismapped():
                badge.pack_forget()

    def _refresh_pack_statuses(self) -> None:
        mods_dir = self.mods_dir_var.get().strip()
        installed_known = get_installed_packs(mods_dir) if mods_dir else set()
        scene_folders = get_all_installed_scene_folders(mods_dir) if mods_dir else set()
        imported_recs = load_imported_packs()
        self._ref_states = {}

        for pk in PACK_CATALOG:
            w = self.pack_row_widgets.get(pk.pack_id)
            if not w:
                continue
            installed = bool(mods_dir) and (pk.pack_id in installed_known or is_pack_installed(mods_dir, pk.pack_id))
            state = "installed" if installed else ("queued" if (pk.generic or pk.required) else "")
            self._apply_pack_badge(w["badge"], state)  # type: ignore[arg-type]
            dot: tk.Label = w["dot"]  # type: ignore[assignment]
            if installed:
                dot.configure(text="✓", fg=COLOR_GREEN, font=("Segoe UI", 8, "bold"))
            else:
                dot.configure(text="●", fg=str(w["tier_col"]), font=("Segoe UI", 8))

        for ref in REFERENCE_PACKS:
            row_key = f"ref:{ref.pack_id}"
            w = self.pack_row_widgets.get(row_key)
            if not w:
                continue
            state, detail, matched_repos = match_reference_pack_status(
                ref, mods_dir, imported_records=imported_recs,
                installed_ids=installed_known, scene_folders=scene_folders,
            )
            self._ref_states[row_key] = (state, detail, matched_repos)
            self._apply_pack_badge(w["badge"], state, detail)  # type: ignore[arg-type]
            dot = w["dot"]  # type: ignore[assignment]
            if state == "installed":
                dot.configure(text="✓", fg=COLOR_GREEN, font=("Segoe UI", 8, "bold"))
            elif state == "partial":
                dot.configure(text="◐", fg=COLOR_AMBER, font=("Segoe UI", 8, "bold"))
            else:
                dot.configure(text="●", fg=str(w["tier_col"]), font=("Segoe UI", 8))
            sub_repos: Dict[str, tk.Label] = w.get("sub_repos") or {}  # type: ignore[assignment]
            for r_orig in ref.repos:
                rl = r_orig.lower()
                slbl = sub_repos.get(rl)
                if slbl is not None:
                    if rl in matched_repos:
                        slbl.configure(text="↳  ✓ " + r_orig, fg=COLOR_GREEN)
                    else:
                        slbl.configure(text="↳  " + r_orig, fg=TEXT_SECONDARY)

    def _refresh_cache_button(self) -> None:
        sz = compute_dir_size(self.cache_root)
        self.btn_clear_cache.configure(text=self.tr("btn_clear_cache", size=format_size(sz)))

    def _update_summary(self) -> None:
        sel = self._active_packs()
        total_scenes = sum(p.scenes for p in sel)
        total_mb = sum(0 if p.pack_id in self.local_archives else p.approx_mb for p in sel)

        self.lbl_summary.configure(
            text=self.tr("summary_fmt", n=len(sel), scenes=total_scenes, mb=total_mb)
        )

    def _browse_mods_dir(self) -> None:
        cur = self.mods_dir_var.get().strip()
        initial = cur if os.path.isdir(cur) else os.path.expanduser("~")
        chosen = filedialog.askdirectory(title=self.tr("select_mods_title"), initialdir=initial)
        if chosen:
            resolved, _ = resolve_loader_subdir(chosen)
            norm = os.path.normpath(resolved)
            self.mods_dir_var.set(norm)
            save_last_mods_dir(norm)

    def _open_support_dialog(self) -> None:
        win = tk.Toplevel(self.root, bg=BG_CARD)
        win.withdraw()
        win.title(self.tr("support_title"))
        win.resizable(False, False)
        win.transient(self.root)
        win.configure(highlightbackground=BORDER, highlightthickness=1)

        tk.Frame(win, bg=ACCENT, height=3).pack(fill="x")
        body = tk.Frame(win, bg=BG_CARD, padx=24, pady=18)
        body.pack(fill="both", expand=True)

        tk.Label(
            body,
            text=self.tr("support_title"),
            bg=BG_CARD,
            fg=ACCENT,
            font=("Segoe UI", 12, "bold"),
        ).pack(anchor="center")

        tk.Label(
            body,
            text=self.tr("support_desc"),
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            font=("Segoe UI", 9),
            justify="center",
            wraplength=320,
        ).pack(anchor="center", pady=(6, 14))

        mode = ["ru" if self.lang == "ru" else "en"]
        qr_cache: Dict[str, Optional[tk.PhotoImage]] = {}

        def load_qr(m: str) -> Optional[tk.PhotoImage]:
            if m in qr_cache:
                return qr_cache[m]
            fname = "tribute_qr_ru.png" if m == "ru" else "tribute_qr_en.png"
            for base in (SCRIPT_DIR, os.path.dirname(SCRIPT_DIR), getattr(sys, "_MEIPASS", "")):
                if not base:
                    continue
                p = os.path.join(base, fname)
                if os.path.isfile(p):
                    try:
                        qr_cache[m] = tk.PhotoImage(file=p)
                        return qr_cache[m]
                    except Exception:
                        pass
            qr_cache[m] = None
            return None

        qr_lbl = tk.Label(body, bg=BG_CARD, cursor="hand2")
        qr_lbl.pack(anchor="center", pady=(0, 12))

        link_lbl = tk.Label(
            body,
            text="",
            bg=BG_CARD,
            fg=COLOR_CYAN,
            cursor="hand2",
            font=("Segoe UI", 10, "underline"),
        )
        link_lbl.pack(anchor="center", pady=(0, 12))

        btn_row = tk.Frame(body, bg=BG_CARD)
        btn_row.pack(anchor="center", pady=(0, 10))

        def cur_url() -> str:
            return _SUPPORT_URLS_CACHE.get(mode[0], SUPPORT_FALLBACK_URL)

        def _fetch_support_urls() -> None:
            if "ru" in _SUPPORT_URLS_CACHE and "en" in _SUPPORT_URLS_CACHE:
                return
            try:
                req = urllib.request.Request(
                    SUPPORT_FUNDING_YML_URL,
                    headers={"User-Agent": USER_AGENT},
                )
                with urllib.request.urlopen(req, timeout=5) as resp:
                    raw = resp.read().decode("utf-8", errors="ignore")
                found = re.findall(r"https://[^\s\"']+", raw)
                if len(found) >= 2:
                    _SUPPORT_URLS_CACHE["en"] = found[0]
                    _SUPPORT_URLS_CACHE["ru"] = found[1]
                elif len(found) == 1:
                    _SUPPORT_URLS_CACHE["en"] = found[0]
                    _SUPPORT_URLS_CACHE["ru"] = found[0]
            except Exception:
                return
            try:
                if win.winfo_exists():
                    win.after(0, refresh_mode)
            except Exception:
                pass

        def open_url(_e=None) -> None:
            webbrowser.open(cur_url())

        qr_lbl.bind("<Button-1>", open_url)
        link_lbl.bind("<Button-1>", open_url)

        btn_open = tk.Button(
            btn_row,
            text=self.tr("support_open"),
            command=open_url,
            relief="flat",
            bd=0,
            cursor="hand2",
            bg=ACCENT,
            fg="#FFFFFF",
            activebackground=ACCENT_HOVER,
            activeforeground="#FFFFFF",
            font=("Segoe UI", 9, "bold"),
            padx=16,
            pady=6,
        )
        btn_open.pack(side="left", padx=(0, 8))

        btn_copy = tk.Button(
            btn_row,
            text=self.tr("support_copy"),
            relief="flat",
            bd=0,
            cursor="hand2",
            bg=BG_CARD_ALT,
            fg=TEXT_PRIMARY,
            activebackground="#30364D",
            activeforeground="#FFFFFF",
            font=("Segoe UI", 9),
            padx=12,
            pady=6,
        )

        def do_copy() -> None:
            url = cur_url()
            try:
                self.root.clipboard_clear()
                self.root.clipboard_append(url)
            except Exception:
                pass
            btn_copy.configure(text=self.tr("support_copied"), fg=COLOR_GREEN)
            win.after(1600, lambda: btn_copy.winfo_exists() and btn_copy.configure(
                text=self.tr("support_copy"), fg=TEXT_PRIMARY
            ))

        btn_copy.configure(command=do_copy)
        btn_copy.pack(side="left")

        switch_lbl = tk.Label(
            body,
            text="",
            bg=BG_CARD,
            fg=TEXT_SECONDARY,
            cursor="hand2",
            font=("Segoe UI", 8, "underline"),
        )
        switch_lbl.pack(anchor="center", pady=(2, 0))
        switch_lbl.bind("<Enter>", lambda _e: switch_lbl.configure(fg=TEXT_PRIMARY))
        switch_lbl.bind("<Leave>", lambda _e: switch_lbl.configure(fg=TEXT_SECONDARY))

        def refresh_mode() -> None:
            m = mode[0]
            url = cur_url()
            img = load_qr(m)
            if img is not None:
                qr_lbl.configure(image=img, text="")
                win._qr_img = img  # type: ignore[attr-defined]
            else:
                qr_lbl.configure(image="", text=url, fg=TEXT_PRIMARY, font=("Segoe UI", 10))
            link_lbl.configure(text=url)
            switch_lbl.configure(
                text=self.tr("support_switch_to_en") if m == "ru" else self.tr("support_switch_to_ru")
            )

        def toggle_mode(_e=None) -> None:
            mode[0] = "en" if mode[0] == "ru" else "ru"
            refresh_mode()

        switch_lbl.bind("<Button-1>", toggle_mode)
        refresh_mode()
        if "ru" not in _SUPPORT_URLS_CACHE or "en" not in _SUPPORT_URLS_CACHE:
            threading.Thread(target=_fetch_support_urls, daemon=True).start()

        win.bind("<Escape>", lambda _e: win.destroy())
        win.protocol("WM_DELETE_WINDOW", win.destroy)
        win.update_idletasks()
        try:
            x = self.root.winfo_rootx() + (self.root.winfo_width() - win.winfo_reqwidth()) // 2
            y = self.root.winfo_rooty() + (self.root.winfo_height() - win.winfo_reqheight()) // 3
            win.geometry(f"+{max(0, x)}+{max(0, y)}")
        except Exception:
            pass
        win.deiconify()
        apply_dark_titlebar(win)  # type: ignore[arg-type]
        win.grab_set()
        win.wait_window()

    def _open_mods_dir(self) -> None:
        p = self.mods_dir_var.get().strip()
        if not p:
            return
        if not os.path.isdir(p):
            try:
                os.makedirs(p, exist_ok=True)
            except OSError as exc:
                messagebox.showerror(APP_TITLE, str(exc))
                return
        if sys.platform == "win32":
            os.startfile(p)
        else:
            webbrowser.open(f"file://{p}")

    def _pick_local_archive(self, pack_id: str) -> None:
        if self.is_running:
            return
        chosen = filedialog.askopenfilename(
            title=self.tr("select_archive_title", pack=pack_id),
            filetypes=[
                ("Animation packs (*.zip, *.7z, *.rar, *.bsa, *.package, *.var, *.bvh, *.json, *.vap)", "*.zip *.7z *.rar *.bsa *.package *.var *.bvh *.json *.vap"),
                ("All files", "*.*"),
            ],
        )
        if chosen:
            self.local_archives[pack_id] = os.path.abspath(chosen)
            self.imported.add(pack_id)
            self._dirty_packs.add(pack_id)
            self._refresh_pack_statuses()
            self._update_summary()
            self._append_log(f"[Local Archive] {pack_id} -> {chosen}")

    def _toggle_log(self) -> None:
        self.log_visible = not self.log_visible
        if self.log_visible:
            self.log_frame.pack(fill="both", expand=True, pady=(8, 0))
        else:
            self.log_frame.pack_forget()
        self.btn_toggle_log.configure(text=self.tr("log_hide") if self.log_visible else self.tr("log_show"))

    def _clear_cache(self) -> None:
        if self.is_running:
            return
        if not os.path.isdir(self.cache_root):
            self._refresh_cache_button()
            return
        if not messagebox.askyesno(
            self.tr("confirm_clear_title"),
            self.tr("confirm_clear_body", path=display_path(self.cache_root)),
        ):
            return
        try:
            shutil.rmtree(self.cache_root)
            self._append_log(self.tr("cache_cleared"))
            self.status_var.set(self.tr("cache_cleared"))
        except Exception as exc:
            messagebox.showerror(APP_TITLE, str(exc))
        self._refresh_cache_button()

    def _append_log(self, line: str) -> None:
        self.txt_log.configure(state="normal")
        self.txt_log.insert("end", line + "\n")
        self.txt_log.see("end")
        self.txt_log.configure(state="disabled")

    def _set_controls_busy(self, busy: bool) -> None:
        self.is_running = busy
        state = "disabled" if busy else "normal"
        self.btn_install.configure(state=state, bg=ACCENT_DISABLED if busy else ACCENT)
        self.btn_cancel.configure(state="normal" if busy else "disabled")
        self.chk_reconvert.configure(state=state)
        self.btn_browse.configure(state=state)
        self.btn_clear_cache.configure(state=state)
        self.ent_mods.configure(state=state)
        self.chk_asi.configure(state=state)
        self.btn_imp_do.configure(state=state)
        self.btn_imp_arch.configure(state=state)
        self.ent_import.configure(state=state)
        for pk in PACK_CATALOG:
            w = self.pack_row_widgets.get(pk.pack_id)
            if not w:
                continue
            if w.get("btn_git") is not None:
                w["btn_git"].configure(state="normal")

    # -----------------------------------------------------------------------
    # Installation Worker Pipeline
    # -----------------------------------------------------------------------

    def _start_install(self) -> None:
        if self.is_running:
            return
        mods_dir = self.mods_dir_var.get().strip()
        if not mods_dir:
            messagebox.showwarning(APP_TITLE, self.tr("err_no_mods_dir"))
            return
        resolved_dir, redirect_kind = resolve_loader_subdir(mods_dir)
        if redirect_kind is not None:
            mods_dir = resolved_dir
            self.mods_dir_var.set(mods_dir)
        save_last_mods_dir(mods_dir)

        selected_ids = [p.pack_id for p in self._active_packs()]
        if "OStim" not in selected_ids:
            selected_ids.insert(0, "OStim")

        # If legacy packs from a previous version exist in mods/OStimGTA/data/scenes/, warn only when
        # a FULL rebuild will replace data/scenes/ from scratch (incremental add preserves them!).
        reconvert = bool(self.reconvert_var.get())
        installed_known = get_installed_packs(mods_dir)
        legacy_packs = stale_packs_present(mods_dir)
        dirty_packs = set(self._dirty_packs)
        pending_ids = [
            pid for pid in selected_ids
            if pid in PACK_BY_ID and (pid not in installed_known or pid in dirty_packs)
        ]
        will_skip_packs = (
            not reconvert
            and len(installed_known) > 0
            and not pending_ids
        )
        will_full_rebuild = reconvert or not has_base_ostim_installed(mods_dir)
        if legacy_packs and will_full_rebuild and not will_skip_packs:
            if not messagebox.askyesno(
                self.tr("confirm_legacy_title"),
                self.tr("confirm_legacy_body", packs=", ".join(sorted(legacy_packs))),
            ):
                return

        self.cancel_event.clear()
        self._set_controls_busy(True)
        self.progress_var.set(0.0)
        if not self.log_visible:
            self._toggle_log()

        worker = threading.Thread(
            target=self._install_worker,
            args=(
                mods_dir,
                selected_ids,
                dict(self.local_archives),
                dirty_packs,
                bool(self.install_asi_var.get()),
                bool(self.reconvert_var.get()),
            ),
            daemon=True,
        )
        worker.start()

    def _cancel_install(self) -> None:
        if not self.is_running:
            return
        self.cancel_event.set()
        self.status_var.set(self.tr("status_cancelling"))
        self.btn_cancel.configure(state="disabled")

    def _emit(self, kind: str, payload: object) -> None:
        self.ui_queue.put((kind, payload))

    def _ensure_download_and_extract(
        self,
        item: DownloadItem,
        dest_dir: str,
        display_name: str,
        zips_dir: str,
        p_start: float,
        p_end: float,
        override_archive: Optional[str] = None,
    ) -> None:
        marker_path = os.path.join(dest_dir, f".ready_{item.key}.json")
        if override_archive is None and os.path.isfile(marker_path):
            self._emit("log", f"[Cache] {display_name} ({item.key}) already unpacked — skipping download.")
            self._emit("progress", (p_end, f"Cached: {display_name}"))
            return

        local_stat = None
        if override_archive is not None:
            if not os.path.isfile(override_archive):
                if os.path.isdir(dest_dir) and any(os.scandir(dest_dir)):
                    self._emit("log", f"[Cache] Original archive moved/deleted ({os.path.basename(override_archive)}); reusing cached folder.")
                    self._emit("progress", (p_end, f"Cached: {display_name}"))
                    return
                raise FileNotFoundError(f"Local archive not found: {override_archive}")
            local_stat = os.stat(override_archive)
            if os.path.isfile(marker_path) and os.path.isdir(dest_dir):
                try:
                    with open(marker_path, "r", encoding="utf-8") as mf:
                        mdata = json.load(mf)
                    if (
                        mdata.get("src_path") == override_archive
                        and mdata.get("src_size") == local_stat.st_size
                        and mdata.get("src_mtime_ns") == local_stat.st_mtime_ns
                    ):
                        self._emit("log", f"[Cache] {display_name} (local archive) already unpacked — skipping extract.")
                        self._emit("progress", (p_end, f"Cached: {display_name}"))
                        return
                except Exception:
                    pass
            if os.path.isdir(dest_dir):
                shutil.rmtree(dest_dir, ignore_errors=True)
            archive_path = override_archive
            self._emit("log", f"[Local] Using archive: {archive_path}")
        else:
            archive_path = os.path.join(zips_dir, f"{item.key}.zip")
            if not os.path.isfile(archive_path):
                url = resolve_github_release_url(item, lambda m: self._emit("log", m))
                self._emit("log", f"[Download] {display_name} <- {url}")
                p_mid = p_start + (p_end - p_start) * 0.75

                def on_dl(done_b: int, tot_b: Optional[int], speed: float) -> None:
                    done_mb = done_b / (1024 * 1024)
                    if tot_b and tot_b > 0:
                        frac = min(1.0, done_b / tot_b)
                        tot_str = f"{tot_b / (1024 * 1024):.1f} MB"
                        msg = self.tr("dl_status", name=display_name, done=done_mb, tot=tot_str, speed=speed)
                    else:
                        frac = 0.5
                        msg = self.tr("dl_status_unk", name=display_name, done=done_mb, speed=speed)
                    self._emit("progress", (p_start + frac * (p_mid - p_start), msg))

                download_file_stream(url, archive_path, on_dl, self.cancel_event)
            else:
                self._emit("log", f"[Cache] ZIP found: {os.path.basename(archive_path)}")

        # Extract archive
        extract_target = os.path.join(dest_dir, item.extract_subdir) if item.extract_subdir else dest_dir
        self._emit("log", f"[Extract] {os.path.basename(archive_path)} -> {display_path(extract_target)}")
        p_ext_start = p_start + (p_end - p_start) * 0.75

        def on_ext(cur: int, tot: int) -> None:
            frac = min(1.0, cur / max(1, tot))
            msg = self.tr("extract_status", name=display_name, cur=cur, tot=tot)
            self._emit("progress", (p_ext_start + frac * (p_end - p_ext_start), msg))

        extract_archive(archive_path, extract_target, on_ext, self.cancel_event)

        os.makedirs(dest_dir, exist_ok=True)
        marker_payload: Dict[str, object] = {"key": item.key, "ts": time.time()}
        if override_archive is not None and local_stat is not None:
            marker_payload.update(
                src_path=override_archive,
                src_size=local_stat.st_size,
                src_mtime_ns=local_stat.st_mtime_ns,
            )
        with open(marker_path, "w", encoding="utf-8") as mf:
            json.dump(marker_payload, mf)
        self._emit("progress", (p_end, f"Ready: {display_name}"))

    def _install_or_update_asi(self, mods_dir: str) -> bool:
        """Install or update OStimGTA.asi from GitHub Releases (with local fallback & SHA-256 check).

        Returns True if OStimGTA.asi was written/updated, False if already up to date or skipped.
        """
        dst_asi = os.path.join(mods_dir, ASI_NAME)
        existing_hash = compute_file_sha256(dst_asi) if os.path.isfile(dst_asi) else None
        local_asi = find_bundled_asi()
        local_hash = compute_file_sha256(local_asi) if (local_asi and os.path.isfile(local_asi)) else None

        rel = fetch_ostimgta_release(timeout=4.0)
        if rel is not None:
            self._emit("gh_release", rel)
        elif self.gh_release is not None:
            rel = self.gh_release

        def _cleanup_sibling_dup() -> None:
            disabled = disable_sibling_duplicate_asi(mods_dir)
            if disabled:
                src_dup, bak_dup = disabled
                self._emit(
                    "log",
                    f"[ASI] Отключён дубликат OStimGTA.asi ({src_dup} -> {os.path.basename(bak_dup)}), "
                    "чтобы VISE и ViceHook не загружали 2 копии одновременно.",
                )

        if rel and rel.get("asi_url"):
            gh_url = str(rel["asi_url"])
            gh_sha = str(rel.get("asi_sha256") or "").lower() or None
            gh_ver = str(rel.get("version") or rel.get("tag") or "latest")

            if existing_hash and gh_sha and existing_hash == gh_sha:
                self._emit("log", f"[ASI] OStimGTA.asi уже актуален (v{gh_ver}, SHA-256: {existing_hash[:16]}...)")
                _cleanup_sibling_dup()
                return False

            if local_asi and local_hash and gh_sha and local_hash == gh_sha:
                tmp_dst = dst_asi + ".tmp"
                shutil.copy2(local_asi, tmp_dst)
                copied_hash = compute_file_sha256(tmp_dst)
                if copied_hash != gh_sha:
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                    raise RuntimeError(self.tr("asi_hash_mismatch"))
                os.replace(tmp_dst, dst_asi)
                self._emit("log", f"[ASI] Установлен OStimGTA.asi v{gh_ver} (локальный, SHA-256 проверен: {copied_hash})")
                _cleanup_sibling_dup()
                return True

            self._emit("log", f"[ASI] Скачивание OStimGTA.asi v{gh_ver} <- {gh_url}")
            tmp_dst = dst_asi + ".tmp"

            def on_asi_dl(done_b: int, tot_b: Optional[int], speed: float) -> None:
                done_mb = done_b / (1024 * 1024)
                if tot_b and tot_b > 0:
                    tot_str = f"{tot_b / (1024 * 1024):.1f} MB"
                    msg = self.tr("dl_status", name=ASI_NAME, done=done_mb, tot=tot_str, speed=speed)
                else:
                    msg = self.tr("dl_status_unk", name=ASI_NAME, done=done_mb, speed=speed)
                self._emit("progress", (3.0, msg))

            try:
                download_file_stream(gh_url, tmp_dst, on_asi_dl, self.cancel_event)
                dl_hash = compute_file_sha256(tmp_dst)
                if gh_sha and dl_hash != gh_sha:
                    raise RuntimeError(self.tr("asi_hash_mismatch"))
                if existing_hash and dl_hash == existing_hash:
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                    self._emit("log", f"[ASI] OStimGTA.asi уже актуален (v{gh_ver}, SHA-256: {dl_hash[:16]}...)")
                    _cleanup_sibling_dup()
                    return False
                os.replace(tmp_dst, dst_asi)
                self._emit(
                    "log",
                    f"[ASI] Обновлён OStimGTA.asi v{gh_ver} (GitHub) -> {dst_asi} "
                    f"({os.path.getsize(dst_asi):,} bytes, SHA-256: {dl_hash})",
                )
                _cleanup_sibling_dup()
                return True
            except Exception:
                if os.path.exists(tmp_dst):
                    try:
                        os.remove(tmp_dst)
                    except OSError:
                        pass
                raise

        # GitHub unreachable or no .asi asset in latest release -> fallback to local OStimGTA.asi
        if local_asi and local_hash:
            if existing_hash == local_hash:
                self._emit("log", f"[ASI] OStimGTA.asi уже актуален (SHA-256: {existing_hash[:16]}...)")
                _cleanup_sibling_dup()
                return False
            tmp_dst = dst_asi + ".tmp"
            shutil.copy2(local_asi, tmp_dst)
            copied_hash = compute_file_sha256(tmp_dst)
            if copied_hash != local_hash:
                try:
                    os.remove(tmp_dst)
                except OSError:
                    pass
                raise RuntimeError(self.tr("asi_hash_mismatch"))
            os.replace(tmp_dst, dst_asi)
            self._emit(
                "log",
                f"[ASI] Установлен локальный OStimGTA.asi -> {dst_asi} "
                f"({os.path.getsize(dst_asi):,} bytes, SHA-256: {copied_hash})",
            )
            _cleanup_sibling_dup()
            return True

        if existing_hash:
            self._emit("log", "[ASI] GitHub недоступен; оставлен существующий OStimGTA.asi в папке модов.")
            _cleanup_sibling_dup()
        else:
            self._emit("log", "[ASI] Предупреждение: GitHub недоступен и локальный OStimGTA.asi не найден.")
        return False

    def _install_worker(
        self,
        mods_dir: str,
        selected_ids: List[str],
        local_archives: Dict[str, str],
        dirty_packs: Set[str],
        install_asi: bool,
        reconvert: bool,
    ) -> None:
        try:
            os.makedirs(mods_dir, exist_ok=True)
            out_dir = os.path.join(mods_dir, "OStimGTA")

            # 1. Install / update OStimGTA.asi from GitHub Releases (or local fallback)
            asi_updated = False
            if install_asi:
                asi_updated = self._install_or_update_asi(mods_dir)

            # 2. Inspect already-installed packs to decide between:
            #    (a) Smart-skip (ASI-only update — never blocked by previously imported local packs!)
            #    (b) Incremental add/update of ONLY pending packs (zero re-download of existing packs!)
            #    (c) Full install / explicit reconvert (gracefully preserving installed packs whose
            #        original local archive was deleted and cache cleared)
            installed_packs = get_installed_packs(mods_dir)
            selected_set = {pid for pid in selected_ids if pid in PACK_BY_ID}
            legacy_packs = stale_packs_present(mods_dir)
            has_base = has_base_ostim_installed(mods_dir)
            pending_ids = [
                pid for pid in selected_ids
                if pid in PACK_BY_ID and (pid not in installed_packs or pid in dirty_packs)
            ]

            # Branch A: Smart-skip when nothing new/re-picked needs installing
            if not reconvert and len(installed_packs) > 0 and not pending_ids:
                all_kept = sorted(installed_packs | legacy_packs)
                self._emit(
                    "log",
                    f"[Packs] Существующие паки сохранены ({', '.join(all_kept)}) — пересборка не требуется.",
                )
                if not os.path.isfile(os.path.join(out_dir, "data", "contact_tracks.bin")):
                    self._bake_contacts(out_dir)  # installs made before v2.0.0 baked contact tracks
                self._emit("done_asi_only", (asi_updated, out_dir))
                return

            zips_dir = os.path.join(self.cache_root, "zips")
            base_cache = os.path.join(self.cache_root, "OStimNG")
            packs_cache = os.path.join(self.cache_root, "packs")
            os.makedirs(zips_dir, exist_ok=True)
            os.makedirs(packs_cache, exist_ok=True)

            stage_ranges = {
                "bind_pose": (45.0, 47.0),
                "discover": (47.0, 50.0),
                "convert": (50.0, 80.0),
                "verify": (80.0, 85.0),
                "scenes": (85.0, 89.0),
                "icons": (89.0, 91.0),
                "assets": (91.0, 93.0),
                "ext_packs": (45.0, 96.0),
                "crosscheck": (96.0, 98.0),
                "done": (100.0, 100.0),
            }

            def on_conv_progress(stage: str, cur: int, tot: int, msg: str) -> None:
                s0, s1 = stage_ranges.get(stage, (50.0, 95.0))
                frac = min(1.0, cur / max(1, tot))
                pct = s0 + frac * (s1 - s0)
                self._emit("progress", (pct, self.tr("convert_status", msg=msg)))

            def _prepare_pack_list(
                target_ids: List[str],
                *,
                allow_preserve_missing_local: bool,
            ) -> Tuple[Dict[str, str], Dict[str, str], Set[str]]:
                """Prepare downloads/extracts for target_ids only.
                Returns (source_path_by_pid, direct_external_files, preserved_missing_pids)."""
                jobs: List[Tuple[DownloadItem, str, str, Optional[str]]] = []
                source_by_pid: Dict[str, str] = {}
                direct_ext: Dict[str, str] = {}
                preserved_missing: Set[str] = set()

                for pid in target_ids:
                    pk = PACK_BY_ID[pid]
                    dest = base_cache if pk.cache_folder == "__base__" else os.path.join(packs_cache, pk.cache_folder)
                    local_arc = local_archives.get(pid)
                    if local_arc is not None:
                        if os.path.isfile(local_arc):
                            if _is_direct_external_file(local_arc):
                                self._emit(
                                    "log",
                                    f"[Local] {pid}: чтение файла напрямую без копирования в кэш ({os.path.basename(local_arc)})",
                                )
                                direct_ext[pid] = local_arc
                                source_by_pid[pid] = local_arc
                                continue
                            jobs.append((pk.downloads[0], dest, pk.pack_id, local_arc))
                            source_by_pid[pid] = dest
                        elif os.path.isdir(dest) and any(os.scandir(dest)):
                            self._emit(
                                "log",
                                f"[Cache] {pid}: исходный архив удалён/перемещён ({os.path.basename(local_arc)}); используется кэш.",
                            )
                            source_by_pid[pid] = dest
                        elif allow_preserve_missing_local and pid in installed_packs:
                            self._emit(
                                "log",
                                f"[WARN] {pid}: исходный архив не найден ({local_arc}) и кэш пуст — "
                                "сохранён уже установленный пак.",
                            )
                            preserved_missing.add(pid)
                        else:
                            raise FileNotFoundError(
                                f"Локальный архив не найден: {local_arc}\n"
                                f"Удалите пак «{pid}» кнопкой ✕ и импортируйте его заново."
                            )
                    else:
                        for dl_item in pk.downloads:
                            jobs.append((dl_item, dest, pk.pack_id, None))
                        source_by_pid[pid] = dest

                total_jobs = max(1, len(jobs))
                for idx, (dl_item, dest_dir, label, local_arc) in enumerate(jobs):
                    if self.cancel_event.is_set():
                        raise convert_ostim.ConversionCancelled("Cancelled")
                    p0 = 5.0 + (idx / total_jobs) * 40.0
                    p1 = 5.0 + ((idx + 1) / total_jobs) * 40.0
                    self._ensure_download_and_extract(dl_item, dest_dir, label, zips_dir, p0, p1, local_arc)

                return source_by_pid, direct_ext, preserved_missing

            # Branch B: Incremental add / update (existing base OStim intact, reconvert=False)
            if not reconvert and has_base and pending_ids:
                kept_list = sorted((installed_packs | legacy_packs) - set(pending_ids))
                self._emit(
                    "log",
                    f"[Packs] Инкрементальная установка: добавляем {', '.join(pending_ids)} "
                    f"(существующие паки сохранены без перекачки: {', '.join(kept_list) or 'OStim'}).",
                )
                source_by_pid, direct_ext, _ = _prepare_pack_list(
                    pending_ids, allow_preserve_missing_local=False
                )

                pending_external: List[Tuple[str, str]] = []
                pending_skyrim: List[str] = []
                for pid in pending_ids:
                    src_p = source_by_pid[pid]
                    if pid != "OStim" and convert_ostim.is_pure_external_pack_source(src_p):
                        pending_external.append((pid, src_p))
                    else:
                        pending_skyrim.append(pid)

                if not pending_skyrim:
                    # Fast path: 100% Sims 4 WW / VaM packs -> zero GitHub downloads, zero Skyrim pipeline!
                    result = convert_ostim.run_external_packs_incremental(
                        out_dir=out_dir,
                        pack_sources=pending_external,
                        progress_cb=on_conv_progress,
                        log_cb=lambda line: self._emit("log", line),
                        cancel_event=self.cancel_event,
                    )
                else:
                    # Incremental Skyrim OStim/SLAL (+ optional external) add:
                    # Only download OStimNG base if OStim itself is pending OR neither cache nor bind_pose_cache.json exists.
                    ref_data = find_ostimng_data_dir(base_cache)
                    bind_cache_path = os.path.join(out_dir, "animations", "bind_pose_cache.json")
                    has_bind_cache = convert_ostim.load_bind_pose_cache(bind_cache_path) is not None
                    if ("OStim" in pending_skyrim or not has_bind_cache) and not ref_data:
                        ostim_pk = PACK_BY_ID["OStim"]
                        self._emit(
                            "log",
                            "[Cache] Требуется база OStimNG для расчёта скелета (другие установленные паки не перекачиваются)...",
                        )
                        for dl_item in ostim_pk.downloads:
                            self._ensure_download_and_extract(dl_item, base_cache, "OStim", zips_dir, 40.0, 45.0, None)
                        ref_data = find_ostimng_data_dir(base_cache)
                        if not ref_data:
                            raise RuntimeError(f"Could not locate OStimNG data/ folder under {base_cache}")

                    result = convert_ostim.run_conversion(
                        ref_data=ref_data,
                        packs_dir=packs_cache,
                        out_dir=out_dir,
                        enabled_packs=set(pending_ids),
                        progress_cb=on_conv_progress,
                        log_cb=lambda line: self._emit("log", line),
                        force=False,
                        cancel_event=self.cancel_event,
                        incremental=True,
                        direct_external_files=direct_ext,
                    )

                self._bake_contacts(out_dir, only_packs=pending_ids)
                save_installed_packs_manifest(out_dir, sorted(installed_packs | set(pending_ids)))
                self._emit("done", (out_dir, result))
                return

            # Branch C: Full install (first-time base install) or explicit reconvert
            if legacy_packs:
                self._emit(
                    "log",
                    f"[Packs] Пересборка заменит паки предыдущей установки: {', '.join(sorted(legacy_packs))}",
                )

            _sources, direct_ext, preserved_missing = _prepare_pack_list(
                selected_ids, allow_preserve_missing_local=True
            )

            ref_data = find_ostimng_data_dir(base_cache)
            if not ref_data:
                raise RuntimeError(f"Could not locate OStimNG data/ folder under {base_cache}")

            build_packs = selected_set - preserved_missing
            result = convert_ostim.run_conversion(
                ref_data=ref_data,
                packs_dir=packs_cache,
                out_dir=out_dir,
                enabled_packs=build_packs,
                progress_cb=on_conv_progress,
                log_cb=lambda line: self._emit("log", line),
                force=reconvert,
                cancel_event=self.cancel_event,
                preserve_packs=preserved_missing if preserved_missing else None,
                direct_external_files=direct_ext,
            )
            self._bake_contacts(out_dir)
            save_installed_packs_manifest(out_dir, sorted(selected_set))
            self._emit("done", (out_dir, result))

        except convert_ostim.ConversionCancelled:
            self._emit("cancelled", None)
        except Exception as exc:
            self._emit("error", str(exc))

    def _poll_ui_queue(self) -> None:
        try:
            while True:
                kind, payload = self.ui_queue.get_nowait()
                if kind == "log":
                    self._append_log(str(payload))
                elif kind == "import_done":
                    self._on_import_done(payload)  # type: ignore
                elif kind == "audio_import_done":
                    self._on_audio_import_done(payload)  # type: ignore
                elif kind == "gh_release":
                    self.gh_release = payload  # type: ignore
                    self.gh_check_done = True
                    self._refresh_env_indicators()
                elif kind == "progress":
                    pct, msg = payload  # type: ignore
                    self.progress_var.set(float(pct))
                    self.status_var.set(str(msg))
                elif kind == "done_asi_only":
                    asi_updated, _out_dir = payload  # type: ignore
                    self._dirty_packs.clear()
                    self.progress_var.set(100.0)
                    msg = self.tr("status_asi_only_done" if asi_updated else "status_asi_only_current")
                    self.status_var.set(msg)
                    self._append_log(f"[Done] {msg}")
                    self._set_controls_busy(False)
                    self._refresh_env_indicators()
                    self._refresh_pack_statuses()
                    self._refresh_cache_button()
                elif kind == "done":
                    out_dir, result = payload  # type: ignore
                    self._dirty_packs.clear()
                    self.progress_var.set(100.0)
                    scenes = int(result.get("total_playable", 0))
                    sec = float(result.get("elapsed", 0.0))
                    self.status_var.set(self.tr("status_done", scenes=scenes, sec=sec))
                    self._set_controls_busy(False)
                    self._refresh_env_indicators()
                    self._refresh_pack_statuses()
                    self._refresh_cache_button()
                    messagebox.showinfo(
                        self.tr("done_dialog_title"),
                        self.tr("done_dialog_body", out=out_dir, scenes=scenes, sec=sec),
                    )
                elif kind == "cancelled":
                    self.status_var.set(self.tr("status_cancelled"))
                    self._append_log("--- CANCELLED ---")
                    self._set_controls_busy(False)
                    self._refresh_cache_button()
                elif kind == "error":
                    err_s = str(payload)
                    self.status_var.set(self.tr("status_error", err=err_s))
                    self._append_log(f"[ERROR] {err_s}")
                    self._set_controls_busy(False)
                    self._refresh_cache_button()
                    messagebox.showerror(APP_TITLE, err_s)
        except queue.Empty:
            pass
        self.root.after(80, self._poll_ui_queue)

    def _on_close(self) -> None:
        if self.is_running:
            self.cancel_event.set()
        self.root.destroy()


def _run_self_test_convert(ref_data: str, out_dir: str) -> int:
    """Hidden CLI self-test: run base OStim conversion (verifies frozen ProcessPoolExecutor)."""
    def safe_log(line: str) -> None:
        if sys.stdout is not None:
            try:
                sys.stdout.write(str(line) + "\n")
                sys.stdout.flush()
            except Exception:
                pass

    try:
        res = convert_ostim.run_conversion(
            ref_data=ref_data,
            packs_dir=None,
            out_dir=out_dir,
            enabled_packs={"OStim"},
            log_cb=safe_log,
        )
        safe_log(f"[SELF-TEST OK] scenes={res.get('total_playable', 0)} elapsed={res.get('elapsed', 0.0):.2f}s")
        return 0
    except Exception as exc:
        if sys.stderr is not None:
            try:
                sys.stderr.write(f"[SELF-TEST FAIL] {exc}\n")
                sys.stderr.flush()
            except Exception:
                pass
        return 1


def main() -> None:
    if len(sys.argv) >= 4 and sys.argv[1] == "--self-test-convert":
        sys.exit(_run_self_test_convert(sys.argv[2], sys.argv[3]))

    enable_windows_dpi_awareness()
    root = tk.Tk()
    OStimLauncherApp(root)
    root.mainloop()


if __name__ == "__main__":
    multiprocessing.freeze_support()
    main()
