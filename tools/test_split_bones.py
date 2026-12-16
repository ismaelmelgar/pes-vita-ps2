#!/usr/bin/env python3
"""Compare raw per-model bone matrices with serial and deliberately ordered split.

Build with tools/live.py first. Example:
  python3 tools/test_split_bones.py build/live/05 --frames 2000 --lod 1 \
      --press 50-55:8 --press 80-81:10 --press 100-101:10 --press 120-121:4000

This checks world matrices, draw palettes and model transforms each frame, including
inactive models. It detects a changed bone even when a whole-RAM hash is unavailable.
It does not prove that the console race has been reproduced on the host.
"""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess

ROOT = Path(__file__).resolve().parent.parent
HEADER = struct.Struct("<8I")
MODES = {"off": ("0", "", "0"), "main-first": ("1", "main-first", "0"),
         "worker-first": ("1", "worker-first", "0"),
         "delay-main": ("1", "", "-100"), "delay-worker": ("1", "", "100")}


def read_frame(stream, expected):
    records = {}
    while True:
        raw = stream.read(HEADER.size)
        if len(raw) != HEADER.size:
            raise ValueError(f"Missing frame {expected} or truncated bone header")
        frame, node, kind, bone, address, slot, active, size = HEADER.unpack(raw)
        if frame != expected or size > 256 * 64 or kind not in (0, 1, 2, 3):
            raise ValueError(f"Invalid bone record in frame {expected}")
        data = stream.read(size)
        if len(data) != size:
            raise ValueError(f"Truncated bone payload in frame {expected}")
        if not kind:
            return records
        key = node, kind, bone
        if key in records:
            raise ValueError(f"Duplicate bone record {key} in frame {frame}")
        records[key] = (address, slot, active, data)


def compare(reference, candidate, frames):
    counts = {"frames": 0, "records": 0, "keeper_records": 0, "active_keeper_records": 0}
    with reference.open("rb") as ref, candidate.open("rb") as got:
        for frame in range(1, frames + 1):
            a, b = read_frame(ref, frame), read_frame(got, frame)
            if a.keys() != b.keys():
                raise ValueError(f"Model/bone set differs in frame {frame}")
            keepers = set()
            for key, value in a.items():
                address, slot, active, data = value
                if key[1] == 1 and slot in (2, 13):  # encoded roster slots 1 and 12
                    keepers.add(slot)
                    counts["keeper_records"] += 1
                    counts["active_keeper_records"] += bool(active)
                if value != b[key]:
                    other = b[key]
                    offset = next((i for i, (x, y) in enumerate(zip(data, other[3])) if x != y), None)
                    raise ValueError(f"Frame {frame}, model {key[0]:08x}, roster slot {slot - 1}, "
                                     f"kind {key[1]}, bone {key[2]}, address {address:08x}, "
                                     f"first changed byte {offset}; metadata {value[:3]} / {other[:3]}")
                counts["records"] += 1
            if keepers != {2, 13}:
                raise ValueError(f"Missing goalkeeper bone coverage in frame {frame}: {keepers}")
            counts["frames"] += 1
        if ref.read(1) or got.read(1):
            raise ValueError("Unexpected extra bone frames")
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/live/live-mac")
    parser.add_argument("--iso", type=Path, default=ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso")
    parser.add_argument("--frames", type=int, default=2000)
    parser.add_argument("--lod", type=int, default=0)
    parser.add_argument("--press", action="append", default=[])
    parser.add_argument("--output", type=Path, default=ROOT / "build/split-bones")
    args = parser.parse_args()
    if args.frames < 1:
        parser.error("--frames must be positive")
    args.output.mkdir(parents=True, exist_ok=True)
    (args.output / "summary.json").unlink(missing_ok=True)
    reference = args.output / "off.bones"
    results = {}
    for mode, (split, order, delay) in MODES.items():
        capture = args.output / f"{mode}.bones"
        env = dict(os.environ, LIVE_SPLIT=split, LIVE_SPLIT_ORDER=order,
                   LIVE_SPLIT_DELAY_US=delay, LIVE_BONE_DUMP=str(capture.resolve()),
                   LIVE_LOD=str(args.lod), LIVE_LOD_MS="0", LIVE_LHILOS="0")
        cmd = [str(args.exe.resolve()), str(args.data.resolve()), str(args.frames), "--iso", str(args.iso.resolve())]
        cmd += [arg for press in args.press for arg in ("-p", press)]
        with (args.output / f"{mode}.log").open("w") as log:
            subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
        results[mode] = compare(reference, capture, args.frames)
        print(f"{mode}: {results[mode]}", flush=True)
        if mode != "off":
            capture.unlink()
    (args.output / "summary.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
