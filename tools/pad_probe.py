#!/usr/bin/env python3
"""Test controller injection into an in-match PCSX2 save (.p2s) with the pes6decomp interpreter.

usage: pad_probe.py GUARDADO.p2s [FRAMES=3] [funciones|dma]
  funciones: replace scePadGetState/scePadRead (recommended). dma: write the IOP buffer before each frame.
Each frame runs the same calls as the main loop before Scene_Dispatch: 0x153E20 (input and system) and 0x17A3C0
(logic). Replace scePadGetState (0x111F70) and scePadRead (0x111EF8) by address for port 0, slot 0, and
compare three scenarios: idle controller, cross pressed and left stick left. Does not use PCSX2 or write anything.
"""
import struct, subprocess, sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent / "research/pes6decomp/tools"))
import r5900sim

GET_STATE, PAD_READ = 0x111F70, 0x111EF8
STEPS = (0x153E20, 0x17A3C0)
WAIT, DI_EI, DMA_HANDLER = range(0x144A90, 0x144B50), range(0x105380, 0x1053B0), 0x145020
PAD_OUT, PAD_STRIDE = 0x50D4B0, 88            # processed state, one record per controller (8)
DMA_AREA = 0x50D8C0                           # 2 records of 0x80 B for port 0, slot 0 (D_003F3250[0][0].area)
CROSS = 1 << 14                               # libpad bits (active high): see INFORME.md

SCENARIOS = {                                 # name -> (active buttons, LX, LY)
    "idle": (0, 0x80, 0x80),
    "cross": (CROSS, 0x80, 0x80),
    "stick left": (0, 0x00, 0x80),
}


def rdata(buttons, lx, ly):
    """The 32 bytes returned by scePadRead: ok, DualShock2 mode (0x79), active-low buttons, RX RY LX LY, pressures."""
    d = bytearray(32)
    d[1] = 0x79
    d[2:4] = struct.pack("<H", ~buttons & 0xFFFF)
    d[4:8] = bytes((0x80, 0x80, lx, ly))
    d[8:20] = bytes(12)
    return bytes(d)


def run(ram, spr, pad, frames, mode="funciones"):
    m = r5900sim.Machine()
    m.mem, m.scratch, m.record_writes = bytearray(ram), bytearray(spr), False
    m.io_read, m.io_write, m.syscall_hook = lambda a, n: 0, lambda a, n, v: None, lambda mm, n: None
    m.reads, in_logic = set(), set()
    for _ in range(frames):
        if mode == "dma":                     # write the buffer the IOP would fill: both 0x80 B records
            for k in range(2):
                m.load(DMA_AREA + 0x80 * k, pad)
        for entry in STEPS:
            m.gpr[28], m.gpr[29], m.gpr[31] = 0x3EF370, 0x1FFF000, r5900sim.SENTINEL
            m.pc, m.npc = entry, entry + 4
            spin = 0
            if entry == STEPS[1]:
                m.reads.clear()
            while m.pc != r5900sim.SENTINEL:
                if mode == "funciones" and m.pc == GET_STATE and m.gpr[4] & 0xFFFFFFFF == 0:      # scePadGetState(0, 0) = 6 (stable)
                    m.gpr[2], m.pc, m.npc = 6, m.gpr[31] & 0xFFFFFFFF, (m.gpr[31] & 0xFFFFFFFF) + 4
                    continue
                if mode == "funciones" and m.pc == PAD_READ and m.gpr[4] & 0xFFFFFFFF == 0:       # scePadRead(0, 0, dst)
                    m.load(m.gpr[6] & 0xFFFFFFFF, pad)
                    m.gpr[2], m.pc, m.npc = 32, m.gpr[31] & 0xFFFFFFFF, (m.gpr[31] & 0xFFFFFFFF) + 4
                    continue
                spin = spin + 1 if m.pc in WAIT or m.pc in DI_EI else 0
                if spin > 400 and m.pc in WAIT:                           # simulated DMA, as in measure_frame
                    keep = list(m.gpr), m.hi, m.lo, list(m.fpr), m.pc, m.npc, [list(v) for v in m.vf]
                    for channel in (1, 2):
                        m.gpr[4], m.gpr[29] = channel, 0x1FE0000
                        m.call(DMA_HANDLER, max_steps=100_000)
                    m.gpr, m.hi, m.lo, m.fpr, m.pc, m.npc, m.vf = keep
                    spin = 0
                m.step()
            if entry == STEPS[1]:
                in_logic |= {a for a in m.reads if PAD_OUT <= a < PAD_OUT + 8 * PAD_STRIDE}
    return m.mem, in_logic


def main():
    path, frames = sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 3
    mode = sys.argv[3] if len(sys.argv) > 3 else "funciones"
    ram, spr = (subprocess.run(["7zz", "e", "-so", path, n], capture_output=True, check=True).stdout
                for n in ("eeMemory.bin", "Scratchpad.bin"))
    if len(ram) != 32 << 20 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
        raise SystemExit(f"{path}: not an in-match save")
    out = {name: run(ram, spr, rdata(*args), frames, mode) for name, args in SCENARIOS.items()}
    idle = out["idle"][0]
    for name, (mem, in_logic) in out.items():
        pad = mem[PAD_OUT:PAD_OUT + PAD_STRIDE]
        print(f"{name}: controller 0 record = buttons(active low) {struct.unpack_from('<H', pad)[0]:04x}, "
              f"sticks {pad[2:6].hex()}, byte18 {pad[18]:02x}; logic reads {len(in_logic)} record words")
        print("  controlled player candidate (save 04 only) x,z at 0x58EF90/98:",
              *(f"{struct.unpack_from('<f', mem, a)[0]:.2f}" for a in (0x58EF90, 0x58EF98)))
        if name == "idle":
            continue
        diff = [a for a in range(0, 32 << 20, 4) if mem[a:a + 4] != idle[a:a + 4]
                and not PAD_OUT <= a < PAD_OUT + 8 * PAD_STRIDE and not 0x50D8C0 <= a < 0x50E400]
        blocks = sorted({a & ~0xFF for a in diff})
        print(f"  {len(diff)} differing words from 'idle' outside controller state, in {len(blocks)} blocks of 256 B")
        print("  first:", " ".join(f"{a:06x}" for a in blocks[:12]))
    # success criterion: controller 0 is processed and input changes something in the logic
    ok = all(struct.unpack_from("<H", out[n][0], PAD_OUT)[0] == ~SCENARIOS[n][0] & 0xFFFF for n in out)
    ok &= out["stick left"][0][PAD_OUT + 4] == 0x00
    print("input visible in processed record:", "YES" if ok else "NO")


if __name__ == "__main__":
    main()
