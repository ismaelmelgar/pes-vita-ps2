#!/usr/bin/env python3
"""Record EE sound requests: run match frames in the interpreter from a PCSX2 save
(.p2s) and record each IOP call (SIF RPC, sceSdRemote, DTX, SIF DMA) and each SoundDriver_Command.

usage: audio_rpc.py GUARDADO.p2s [...] [--frames N]
No IOP here: RPCs return immediately with a zeroed reply and the driver is never busy.
"""
import argparse, collections, struct, subprocess, sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent / "research/pes6decomp/tools"))
import r5900sim

# Main loop (0x1201B0): "memory" (0x153E20) includes sound update 0x26E950, which drains the
# command queue filled by logic in the previous frame.
STEPS = {"memory": 0x153E20, "logic": 0x17A3C0, "drawing": 0x120E80}
WAIT = range(0x144A90, 0x144B50)
DI_EI = range(0x105380, 0x1053B0)
DMA_HANDLER = 0x145020
CLIENTS = {0x58C690: "SoundDriver(0x770)"}

SIF_CALL_RPC, SIF_CHECK_STAT = 0x1092A8, 0x1094A8
STUBS = {0x112ED8: "sceSdRemote", 0x16E848: "DTX_CallUrpc", 0x1086A8: "sceSifSendCmd",
         0x105720: "sceSifSetDma", 0x105730: "isceSifSetDma", 0x1090C8: "sceSifBindRpc"}
# Record and allow execution: the effects driver command and ADX requests (music, crowd,
# commentary), decoded by the EE on another thread (ADXM) that these frames do not run.
WATCH = {0x24FA00: "SoundDriver_Command", 0x24F030: "Sound_StartAdx(channel,asset,buf)",
         0x168378: "ADXT_StartAfs(adxt,afs,n)", 0x165968: "ADXT_Stop", 0x166770: "ADXT_SetOutVol"}


def run(m, entry, log, step):
    m.gpr[29], m.gpr[31] = 0x1FFF000, r5900sim.SENTINEL
    m.pc, m.npc = entry, entry + 4
    work = spin = 0
    while m.pc != r5900sim.SENTINEL:
        pc = m.pc
        if pc in (SIF_CALL_RPC, SIF_CHECK_STAT) or pc in STUBS:
            a = [m.g32(r) for r in (4, 5, 6, 7, 8, 9, 10, 11)]
            if pc == SIF_CALL_RPC:
                client, fno, mode, send, ssize, recv, rsize = a[:7]
                words = [m.r32(send + 4 * i) for i in range(min(ssize, 32) // 4)] if send else []
                log.append((step, "sceSifCallRpc", CLIENTS.get(client, f"client {client:08x}"), fno, mode, ssize,
                            rsize, words))
                for i in range(0, rsize, 4):
                    m.w32(recv + i, 0)
            elif pc in STUBS:
                log.append((step, STUBS[pc], *a[:4]))
            m.set64(2, 1 if pc in (0x1086A8, 0x105720, 0x105730) else 0)   # SetDma/SendCmd: nonzero id
            ra = m.g32(31)
            m.pc, m.npc = ra, ra + 4
            continue
        if pc in WATCH:
            log.append((step, WATCH[pc], *[m.g32(r) for r in (4, 5, 6, 7)]))
        if pc in WAIT or pc in DI_EI:
            spin += 1
        else:
            work, spin = work + 1, 0
        if spin > 400 and pc in WAIT:   # simulate the DMA interrupt, as in measure_frame.py
            keep = list(m.gpr), m.hi, m.lo, list(m.fpr), m.pc, m.npc, [list(v) for v in m.vf]
            for channel in (1, 2):
                m.gpr[4], m.gpr[29] = channel, 0x1FE0000
                m.call(DMA_HANDLER, max_steps=100_000)
            m.gpr, m.hi, m.lo, m.fpr, m.pc, m.npc, m.vf = keep
            spin = 0
        m.step()
        if work > 30_000_000:
            raise SystemExit(f"{entry:08x} no termina (pc {m.pc:08x})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("saves", nargs="+")
    ap.add_argument("--frames", type=int, default=3)
    args = ap.parse_args()
    for path in args.saves:
        ram, spr = (subprocess.run(["7zz", "e", "-so", path, n], capture_output=True, check=True).stdout
                    for n in ("eeMemory.bin", "Scratchpad.bin"))
        if len(ram) != 32 << 20 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
            raise SystemExit(f"{path}: not an in-match save")
        m = r5900sim.Machine()
        m.mem, m.scratch, m.record_writes = bytearray(ram), bytearray(spr), False
        m.io_read, m.io_write, m.syscall_hook = lambda a, n: 0, lambda a, n, v: None, lambda mm, n: None
        m.gpr[28] = 0x3EF370
        log = []
        for f in range(args.frames):
            for name, entry in STEPS.items():
                run(m, entry, log, f"f{f}:{name}")
        print(f"== {Path(path).name}: {args.frames} frames")
        for e in log:
            print("  ", e[0], e[1], *(x if isinstance(x, (str, list)) else f"{x:#x}" for x in e[2:]))
        per = collections.Counter((e[1]) for e in log)
        print("  totals:", dict(per), f"-> {per['sceSifCallRpc'] / args.frames:.1f} RPC per frame")


if __name__ == "__main__":
    main()
