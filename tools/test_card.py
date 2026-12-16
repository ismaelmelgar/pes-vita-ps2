#!/usr/bin/env python3
"""Check libmc capacity, allocation and full-card replies without game data."""
import ctypes
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent


def check(mb, out):
    stub = out / "clock.c"
    stub.write_text('#include "kernel.h"\nu32 kernel_vblanks, kernel_switches;\nu64 (*kernel_clock_us)(void);\n')
    lib = out / f"card-{mb}.dylib"
    subprocess.run(["cc", "-shared", "-fPIC", "-DEE_HOST", f"-DCARD_MB={mb}",
                    f"-I{ROOT / 'runtime'}", str(ROOT / "runtime/card.c"), str(stub),
                    "-o", str(lib)], check=True)
    card = ctypes.CDLL(str(lib))
    card.card_capacity_kb.restype = ctypes.c_uint
    assert card.card_capacity_kb() == mb * 1024
    card.card_rpc.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32]
    root = out / f"root-{mb}"
    root.mkdir()
    root_bytes = str(root).encode()
    ctypes.c_char_p.in_dll(card, "card_root").value = root_bytes
    ram = bytearray(32 << 20)
    view = (ctypes.c_uint8 * len(ram)).from_buffer(ram)
    struct.pack_into("<I", ram, 0x100 + 28, 0x400)

    def info(port=0):
        struct.pack_into("<I", ram, 0x104, port)
        card.card_rpc(view, 1, 0x100, 0x200)
        return (*struct.unpack_from("<i", ram, 0x200),
                *struct.unpack_from("<II", ram, 0x400),
                *struct.unpack_from("<I", ram, 0x490))

    assert info() == (-1, 2, mb * 1000, 1)
    assert info() == (0, 2, mb * 1000, 1)
    assert info(1) == (-10, 0, 0, 0)
    (root / "mc1").mkdir()
    assert info(1) == (-1, 2, mb * 1000, 1)
    save = root / "mc0/SAVE"
    save.mkdir()
    (save / "data").write_bytes(b"x" * 1025)
    assert info() == (0, 2, mb * 1000 - 5, 1)
    # Sparse files exercise exact capacity, overcapacity and >4 GB accounting.
    for clusters in (mb * 1000 - 3, mb * 1000, (1 << 22) + 1):
        with (save / "data").open("r+b") as f:
            f.truncate(clusters * 1024)
        assert info() == (0, 2, 0, 1)
    print(f"{mb} MB: capacity, both slots, allocation and saturation passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        for mb in (8, 16, 32, 64):
            check(mb, Path(tmp))
