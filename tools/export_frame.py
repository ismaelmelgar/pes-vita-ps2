#!/usr/bin/env python3
"""Export RAM, scratchpad and Mac C results to build/frame-NN.*.bin.

Copy the four files per save to ux0:data/pes6vita/; they are not included in the VPK.
--code-only prepares C units for vita/build.sh without exporting data.
"""
import argparse, ctypes, re, struct, subprocess
from pathlib import Path
import test_frame

ROOT = test_frame.ROOT


def split_source():
    source = (ROOT / "build/frame.c").read_text()
    funcs = list(re.finditer(r"^void f_(?:\d+_)?[0-9a-f]{8}\(EE \*(?:restrict )?c\) \{", source, re.M))
    header, end = source[:funcs[0].start()], source.index("/* EE_DISPATCH */")
    parts = ROOT / "build/vita-frame"
    parts.mkdir(exist_ok=True)
    names = {f"{i // 128}.c" for i in range(0, len(funcs), 128)} | {"dispatch.c"}
    for path in parts.glob("*.c"):
        if path.name not in names:
            path.unlink()
            path.with_suffix(".o").unlink(missing_ok=True)
    for i in range(0, len(funcs), 128):
        stop = funcs[i + 128].start() if i + 128 < len(funcs) else end
        (parts / f"{i // 128}.c").write_text(header + source[funcs[i].start():stop])
    (parts / "dispatch.c").write_text(header + source[end:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--code-only", action="store_true")
    parser.add_argument("paths", nargs="*")
    args = parser.parse_args()
    if args.code_only:
        (ROOT / "build").mkdir(exist_ok=True)
        test_frame.recomp.main(ROOT / "build/frame.c", [test_frame.ENTRY, test_frame.TASK, test_frame.DMA_HANDLER], indirect=True)
    elif not args.paths:
        parser.error("specify saves 01 and 04")
    else:
        run = test_frame.build(False, 2, fast_fpu=True)  # as in vita/build.sh
        for path in args.paths:
            slot = re.search(r"\.(01|04)\.p2s$", Path(path).name)
            if not slot:
                parser.error(f"{path}: expected save 01 or 04")
            ram, spr = (subprocess.run(["7zz", "e", "-so", str(Path(path).expanduser()), name],
                                      capture_output=True, check=True).stdout
                        for name in ("eeMemory.bin", "Scratchpad.bin"))
            if len(ram) != 32 << 20 or len(spr) != 0x4000 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
                raise SystemExit(f"{path}: not an in-match save")
            outputs = [("ram", ram), ("spr", spr)]
            for kind, entry in (("expected", test_frame.ENTRY), ("task-expected", test_frame.TASK)):
                buf = (ctypes.c_uint8 * len(ram)).from_buffer_copy(ram)
                trap = run(buf, spr, entry, test_frame.HOOK())
                if trap:
                    raise SystemExit(f"{kind}: unknown target/unsupported instruction: {trap & 0xFFFFFFFF:08x}")
                outputs.append((kind, bytes(buf)))
            for kind, data in outputs:
                out = ROOT / f"build/frame-{slot[1]}.{kind}.bin"
                out.write_bytes(data)
                print(f"{out.relative_to(ROOT)}: {len(data)} bytes")
    split_source()


if __name__ == "__main__":
    main()
