#!/usr/bin/env python3
"""Compare complete DMA packets and final RAM/scratchpad between two host builds.

Both executables must support LIVE_DMA_DUMP (vita/live/mac.c). Packet streams use
inherited pipes, so no frame-sized game data is retained on disk. Tests run with
split and the copy queue both enabled and disabled; timings are not measured.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
HEADER = struct.Struct("<II")


def packets(stream, frame):
    raw = stream.read(HEADER.size)
    if len(raw) != HEADER.size:
        raise ValueError(f"Missing DMA header for frame {frame}")
    number, words = HEADER.unpack(raw)
    if number != frame or words > 16 << 20:
        raise ValueError(f"Invalid DMA header for frame {frame}: {number}, {words}")
    data = stream.read(words * 4)
    if len(data) != words * 4:
        raise ValueError(f"Truncated DMA payload for frame {frame}")
    return data


def check(args, data, split, queue, output):
    children, streams = [], []
    try:
        with tempfile.TemporaryDirectory(prefix="packets-", dir=output) as temp:
            temp = Path(temp)
            for kind, exe in (("reference", args.reference), ("candidate", args.exe)):
                read_fd, write_fd = os.pipe()
                env = dict(os.environ, LIVE_DMA_DUMP=f"/dev/fd/{write_fd}", LIVE_SPLIT=str(split),
                           LIVE_COPIACOLA=str(queue), LIVE_LHILOS="0", LIVE_LOD="0", LIVE_LOD_MS="0")
                log = output / f"{data.name}-split{split}-queue{queue}-{kind}.log"
                with log.open("wb") as file:
                    child = subprocess.Popen([str(exe.resolve()), str(data.resolve()), str(args.frames),
                                              "--iso", str(args.iso.resolve()), "-r", str(temp / kind)],
                                             env=env, stdout=file, stderr=subprocess.STDOUT, pass_fds=(write_fd,))
                os.close(write_fd)
                children.append(child)
                streams.append(os.fdopen(read_fd, "rb"))
            digest, size = hashlib.sha256(), 0
            for frame in range(1, args.frames + 1):
                a, b = [packets(stream, frame) for stream in streams]
                if a != b:
                    offset = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                    raise ValueError(f"Frame {frame}: DMA differs at byte {offset}; lengths {len(a)}, {len(b)}")
                digest.update(a)
                size += len(a)
            if any(stream.read(1) for stream in streams):
                raise ValueError("Unexpected extra DMA frames")
            for child in children:
                if child.wait():
                    raise ValueError("Host execution failed; see logs")
            a, b = [(temp / name).read_bytes() for name in ("reference", "candidate")]
            # The translated/worker temporary stack is excluded by the existing RAM comparator too.
            if len(a) != 32 << 20 or len(b) != len(a) or a[:0x1FEF000] != b[:0x1FEF000] or a[0x1FFF000:] != b[0x1FFF000:]:
                raise ValueError("Final RAM differs outside the temporary stack")
            if (temp / "reference.spr").read_bytes() != (temp / "candidate.spr").read_bytes():
                raise ValueError("Final scratchpad differs")
            return {"frames": args.frames, "bytes": size, "sha256": digest.hexdigest(), "ram": "equal", "scratchpad": "equal"}
    finally:
        for stream in streams:
            stream.close()
        for child in children:
            if child.poll() is None:
                child.terminate()  # only this check's own processes
                child.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path, nargs="+")
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/live/live-mac")
    parser.add_argument("--iso", type=Path, default=ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso")
    parser.add_argument("--frames", type=int, default=40)
    parser.add_argument("--output", type=Path, default=ROOT / "build/live-packets")
    args = parser.parse_args()
    if args.frames < 1:
        parser.error("--frames must be positive")
    args.output.mkdir(parents=True, exist_ok=True)
    results = {}
    for data in args.data:
        for split in (0, 1):
            for queue in (0, 1):
                key = f"{data.name}-split{split}-queue{queue}"
                results[key] = check(args, data, split, queue, args.output)
                print(f"{key}: {results[key]}", flush=True)
    (args.output / "summary.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
