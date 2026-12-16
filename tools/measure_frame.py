#!/usr/bin/env python3
"""Count EE instructions used by a match frame from a PCSX2 save (.p2s).

usage: measure_frame.py GUARDADO.p2s [...]
Excludes VU1, GS, IOP and final frame submission.
"""
import struct, subprocess, sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent / "research/pes6decomp/tools"))
import r5900sim

# Calls made by the main loop (0x1201B0) on each iteration
STEPS = {"memory": 0x153E20, "logic (Scene_Dispatch)": 0x17A3C0, "drawing (Task_RunFrame)": 0x120E80}
WAIT = range(0x144A90, 0x144b50)      # wait for a DMA transfer to finish
DI_EI = range(0x105380, 0x1053B0)
DMA_HANDLER = 0x145020


def measure(ram, spr, entry):
    m = r5900sim.Machine()
    m.mem, m.scratch, m.record_writes = bytearray(ram), bytearray(spr), False
    m.io_read, m.io_write, m.syscall_hook = lambda a, n: 0, lambda a, n, v: None, lambda mm, n: None
    m.gpr[28], m.gpr[29], m.gpr[31] = 0x3EF370, 0x1FFF000, r5900sim.SENTINEL
    m.pc, m.npc = entry, entry + 4
    work = spin = 0
    while m.pc != r5900sim.SENTINEL:
        if m.pc in WAIT or m.pc in DI_EI:
            spin += 1
        else:
            work, spin = work + 1, 0
        if spin > 400 and m.pc in WAIT:   # no hardware here: simulate its interrupt
            keep = list(m.gpr), m.hi, m.lo, list(m.fpr), m.pc, m.npc, [list(v) for v in m.vf]
            for channel in (1, 2):
                m.gpr[4], m.gpr[29] = channel, 0x1FE0000
                work += m.call(DMA_HANDLER, max_steps=100_000).steps
            m.gpr, m.hi, m.lo, m.fpr, m.pc, m.npc, m.vf = keep
            spin = 0
        m.step()
        if work > 20_000_000:
            raise SystemExit(f"function {entry:08x} did not finish (pc {m.pc:08x})")
    return work


for path in sys.argv[1:]:
    ram, spr = (subprocess.run(["7zz", "e", "-so", path, n], capture_output=True, check=True).stdout
                for n in ("eeMemory.bin", "Scratchpad.bin"))
    if len(ram) != 32 << 20 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
        raise SystemExit(f"{path}: not an in-match save")
    costs = {name: measure(ram, spr, entry) for name, entry in STEPS.items()}
    print(Path(path).name, *(f"{k}: {v:,}" for k, v in costs.items()), f"TOTAL: {sum(costs.values()):,}", sep="\n  ")
