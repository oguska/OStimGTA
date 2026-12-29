#!/usr/bin/env python3
"""Helper to inject synthetic XINPUT_STATE commands into OStimGTA_gamepad_inject.json
for live VODKA testing without a physical gamepad.

Examples:
    python tools/gamepad_inject.py --buttons LB,RB --duration 180
    python tools/gamepad_inject.py --buttons A --duration 120
    python tools/gamepad_inject.py --rx 0.85 --ry 0.25 --duration 800
    python tools/gamepad_inject.py --clear
"""
import argparse
import json
import os
import time
from pathlib import Path


def default_inject_path() -> Path:
    local_app = os.environ.get("LOCALAPPDATA", "")
    if local_app:
        return Path(local_app) / "VODKA" / "mods" / "OStimGTA_gamepad_inject.json"
    return Path("OStimGTA_gamepad_inject.json")


def write_command(path: Path, payload: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".json.tmp")
    tmp.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    tmp.replace(path)


def main() -> int:
    ap = argparse.ArgumentParser(description="Inject synthetic gamepad input into OStimGTA")
    ap.add_argument("--path", type=Path, default=default_inject_path(), help="Path to OStimGTA_gamepad_inject.json")
    ap.add_argument("--buttons", type=str, default="", help="Comma-separated buttons (e.g. LB,RB or A or DPAD_DOWN)")
    ap.add_argument("--lt", type=float, default=0.0, help="Left trigger (0..1 or 0..255)")
    ap.add_argument("--rt", type=float, default=0.0, help="Right trigger (0..1 or 0..255)")
    ap.add_argument("--lx", type=float, default=0.0, help="Left stick X (-1..1)")
    ap.add_argument("--ly", type=float, default=0.0, help="Left stick Y (-1..1)")
    ap.add_argument("--rx", type=float, default=0.0, help="Right stick X (-1..1)")
    ap.add_argument("--ry", type=float, default=0.0, help="Right stick Y (-1..1)")
    ap.add_argument("--duration", type=int, default=220, help="Auto-expire duration in ms (16..5000)")
    ap.add_argument("--seq", type=int, default=0, help="Explicit sequence number (default: ms timestamp)")
    ap.add_argument("--clear", action="store_true", help="Immediately clear active synthetic state")
    ap.add_argument("--wait", action="store_true", help="Sleep for duration + 60ms after writing")
    args = ap.parse_args()

    seq = args.seq if args.seq > 0 else int(time.time() * 1000) & 0x7FFFFFFF
    if args.clear:
        payload = {"seq": seq, "clear": True}
    else:
        btns = [b.strip().upper() for b in args.buttons.split(",") if b.strip()]
        payload = {
            "seq": seq,
            "buttons": btns,
            "lt": args.lt,
            "rt": args.rt,
            "lx": args.lx,
            "ly": args.ly,
            "rx": args.rx,
            "ry": args.ry,
            "duration_ms": max(16, min(5000, args.duration)),
        }

    write_command(args.path, payload)
    print(f"Injected -> {args.path}: {json.dumps(payload)}")
    if args.wait and not args.clear:
        time.sleep((payload["duration_ms"] + 60) / 1000.0)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
