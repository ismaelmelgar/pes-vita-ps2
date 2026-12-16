#!/usr/bin/env python3
"""Check native ADXT progress and request identity using synthetic ADX data.

Usage: test_voz.py [ISO]; the ISO is opened read-only for voz_init, never copied.
"""
import ctypes as C
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "build/voz-test"
OUT.mkdir(parents=True, exist_ok=True)
lib = OUT / "voz.dylib"
subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-shared", str(ROOT / "vita/audio/voz.c"),
                str(ROOT / "vita/audio/adxt.c"), "-lm", "-o", str(lib)], check=True)
v = C.CDLL(str(lib))
U = C.c_uint32
v.voz_init.argtypes = [C.c_char_p]
v.voz_start_mem.argtypes = [C.c_int, C.c_void_p, U, U]
v.voz_mix.argtypes = [C.c_void_p, C.c_int]
v.voz_state.argtypes = [C.c_int, C.POINTER(U)]
v.voz_progress.argtypes = [C.c_int, C.POINTER(U), C.POINTER(U)]
v.adxt_sync.argtypes = [C.c_void_p]
v.adxt_time.argtypes = [C.c_void_p, U, U, U, C.c_int]
iso = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso"
assert v.voz_init(str(iso).encode())


def adx(rate, samples, loop=False):
    data = bytearray(64 + ((samples + 31) // 32) * 18)
    data[:8] = bytes.fromhex("8000003c03120401")
    struct.pack_into(">IIHBB", data, 8, rate, samples, 500, 4, 0)
    for pos in range(64, len(data), 18):
        data[pos:pos + 18] = b"\x00\x40" + b"\x12" * 16
    if loop:
        struct.pack_into(">IIIII", data, 0x24, 1, 32, 82, 96, 118)
    return data


def state():
    total = U()
    return v.voz_state(0, C.byref(total)), total.value


def progress():
    samples, rate = U(), U()
    assert v.voz_progress(0, C.byref(samples), C.byref(rate))
    return samples.value, rate.value


def mix(frames):
    pcm = (C.c_int16 * (frames * 2))()
    v.voz_mix(pcm, frames)


cases = 0
try:
    for rate in (24000, 44100, 48000, 96000):
        for samples in (1, 2, 3, 31, 32, 33, 96):
            for skip in (0, min(5, samples)):
                data = adx(rate, samples)
                buf = (C.c_ubyte * len(data)).from_buffer(data)
                assert v.voz_start_mem(0, buf, len(data), skip)
                assert progress() == (skip, rate)
                if skip == samples:
                    assert state() == (3, samples)
                    continue
                v.voz_params(0, 0, 1)
                mix(100)
                assert progress() == (skip, rate)
                v.voz_params(0, 0, 0)
                length = ((samples - skip) * 48000 + rate - 1) // rate
                for frame in range(1, length + 1):
                    mix(1)
                    assert progress() == (min(samples, skip + frame * rate // 48000), rate)
                    assert state() == (3 if frame == length else 2, samples)
                mix(100)
                assert progress() == (samples, rate)
                cases += 1
    print(f"{cases} mixer cases: exact duration, pause, resume, tail and stable PLAYEND")

    data = adx(24000, 128, loop=True)
    buf = (C.c_ubyte * len(data)).from_buffer(data)
    assert v.voz_start_mem(0, buf, len(data), 0)
    for _ in range(50):
        mix(960)
    assert state() == (2, 128) and progress() == (24000, 24000)
    v.voz_stop(0)
    assert state()[0] == 0
    print("Loop: monotonic clock across refills; explicit stop acknowledged")

    # A memory request with stale AFS fields must play the new buffer once.
    ram = bytearray(32 << 20)
    ptr = (C.c_ubyte * len(ram)).from_buffer(ram)
    put = lambda a, value: struct.pack_into("<I", ram, a, value)
    word = lambda a: struct.unpack_from("<I", ram, a)[0]
    put(0x583330, 0x1000)
    ram[0x1001:0x1003] = bytes((1, 2))
    put(0x1004, 0x2000)
    put(0x1014, 0x4000)
    put(0x2004, 0x3000)
    put(0x4014, 0x10000)
    data = adx(24000, 96)
    put(0x4018, len(data))
    ram[0x10000:0x10000 + len(data)] = data
    put(0x10B4, 0x6000)
    ram[0x6000:0x600D] = b"\\S_SOUND.AFS\0"
    put(0x10BC, 32836)
    put(0x10C0, 23)
    put(0x384CA8, 5000)
    v.adxt_reset()
    v.adxt_sync(ptr)
    assert ram[0x1001] == 3 and state() == (2, 96)
    mix(96)
    v.adxt_sync(ptr)
    assert word(0x202C) == 48 and word(0x3018) == 96
    for virtual, count, scale in ((0, 48, 24000), (1, 10, 5000)):
        assert v.adxt_time(ptr, 0x1000, 0x5000, 0x5004, virtual)
        assert (word(0x5000), word(0x5004)) == (count, scale)
    ram[0x1001] = 4  # CRI has decoded the clip, but native PCM is still draining.
    mix(95)
    v.adxt_sync(ptr)
    assert ram[0x1001] == 4
    mix(1)
    v.adxt_sync(ptr)
    assert ram[0x1001] == 5 and word(0x202C) == 96 and ram[0x2001] == 3
    for _ in range(20):
        mix(960)
        v.adxt_sync(ptr)
        assert ram[0x1001] == 5 and progress() == (96, 24000)
    ram[0x1001] = 1  # An explicit request for the same clip must still restart it.
    v.adxt_sync(ptr)
    assert ram[0x1001] == 3 and progress() == (0, 24000)
    mix(192)
    v.adxt_sync(ptr)
    assert ram[0x1001] == 5 and progress() == (96, 24000)
    print("ADXT: memory request, both time scales, counters, 3/4 -> 5 transitions and explicit restart")
finally:
    v.voz_shutdown()
