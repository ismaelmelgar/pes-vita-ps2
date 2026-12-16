#!/usr/bin/env python3
"""Compare cost and results with/without profiling in an already built live-mac.

Does not rebuild. Alternate both variants from the same data, compare submissions and
final RAM/scratch, and leave private logs and profiles next to the data.
"""
import argparse
import hashlib
from pathlib import Path
import re
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("data", type=Path)
    parser.add_argument("--frames", type=int, default=3000)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--iso", default=str(ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso"))
    args = parser.parse_args()
    data = args.data.resolve()
    reference = None
    times = [[], []]
    for repeat in range(args.repeats):
        for enabled in (0, 1):
            name = f"profile-{'on' if enabled else 'off'}-{repeat + 1}"
            checkpoint = data / f"{name}.ram"
            run = subprocess.run([str(ROOT / "build/live/live-mac"), str(data), str(args.frames), "--iso", args.iso,
                                  "-r", str(checkpoint), *(["--profile"] if enabled else [])], capture_output=True, text=True)
            (data / f"{name}.log").write_text(run.stdout + run.stderr)
            run.check_returncode()
            # Match the mac.c frame contract documented in docs/LOG_FORMAT.md.
            frames = re.findall(r"frame (\d+): (\d+) submissions, (\d+) bytes, digest ([0-9a-f]+); ([^;]+); vblank (\d+), counter (\d+)", run.stdout)
            assert len(frames) == args.frames and "trap:" not in run.stdout, name
            digests = tuple(hashlib.sha256(p.read_bytes()).hexdigest() for p in (checkpoint, Path(str(checkpoint) + ".spr")))
            results = frames, digests
            if reference is None: reference = results
            assert results == reference, f"{name}: results differ between variants"
            checkpoint.unlink(); Path(str(checkpoint) + ".spr").unlink()
            # Use per-frame times without the two-decimal rounding of the printed average.
            ms = [float(m) for m in re.findall(r"; ([\d.]+) ms\n", run.stdout)]
            times[enabled].append(statistics.mean(ms))
            if enabled:
                (data / f"perfil-mac-{repeat + 1}.txt").write_bytes((data / "perfil.txt").read_bytes())
            print(f"{name}: {times[enabled][-1]:.6f} ms/frame, {len(frames)} frames without traps; identical RAM, scratch and submissions", flush=True)
    off, on = map(statistics.median, times)
    summary = (f"Host Mac, {args.frames} frames, {args.repeats} alternating pairs; exact arithmetic, no OpenGL.\n"
               f"Without profiling: {off:.6f} ms/frame (median); with profiling: {on:.6f} ms/frame.\n"
               f"Enabled cost: {on - off:+.6f} ms/frame, {(on / off - 1) * 100:+.2f}%.\n"
               f"Averages without profiling: {times[0]}; with profiling: {times[1]}.\n"
               "All frames, submissions and final RAM/scratch match between runs; 0 traps.\n"
               "Normal copy without per-call marks; boundaries and selectable dispatcher shared by both variants.\n"
               "Actual Vita cost awaits a profile=0/1 comparison on hardware.\n")
    (data / "profile-cost.txt").write_text(summary)
    print(summary, end="")


if __name__ == "__main__":
    main()
