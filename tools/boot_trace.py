#!/usr/bin/env python3
"""Run PES6 boot from the ELF entry in the pes6decomp interpreter, with a minimal kernel and IOP,
and record syscalls, threads, SIF RPC, .IRX modules, disc reads, overlays and scene changes.

usage: boot_trace.py --iso RUTA [--steps 200000000] [--frames 2000] [--press]
The ISO is read-only. --press alternates START and X and skips the card and videos. Does not execute .IRX, GS, VU1 or IPU (videos).
"""
import argparse, collections, signal, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.append(str(ROOT / "research/pes6decomp/tools"))
import r5900sim

S = r5900sim.SENTINEL
IRQ_STACK, FAKE_SERVER, THREAD_END = 0xF0000, 0xF0000, 0xF0010   # kernel memory, free here
VBLANK = 1_000_000         # instructions between vblanks (with 80000, ~15 per match frame in runtime/kernel.c); hardware executes more: timing here is only indicative
BSS_LOOP, FRAME, SCENE = 0x100158, 0x153E20, 0x510FD0
PAD_STATE, PAD_READ = 0x111F70, 0x111EF8
ATTRACT = 0x3E983C          # title scene counter: selects video, demo or start menu
SKIP = 0x2E8AD0, 0x2D6860   # scene 2 steps: memory card (asks the player) and intro video
WATCH = {0x1201B0: "main", 0x120290: "initialization", 0x17A700: "Pes6Scene_Set", 0x1FCBE0: "Pes6Module_Load",
         0x15CF60: "ADXF_OpenAfs"}
DELAY = 0x1063D8            # DelayThread: sleeps until the next vblank here because timers are not simulated
SYSCALLS = {
    0x01: "ResetEE", 0x02: "SetGsCrt", 0x04: "Exit", 0x06: "LoadExecPS2", 0x07: "ExecPS2",
    0x10: "AddIntcHandler", 0x11: "RemoveIntcHandler", 0x12: "AddDmacHandler", 0x13: "RemoveDmacHandler",
    0x14: "_EnableIntc", 0x15: "_DisableIntc", 0x16: "_EnableDmac", 0x17: "_DisableDmac",
    0x18: "SetAlarm", 0x19: "ReleaseAlarm", 0x20: "CreateThread", 0x21: "DeleteThread", 0x22: "StartThread",
    0x23: "ExitThread", 0x24: "ExitDeleteThread", 0x25: "TerminateThread", 0x29: "ChangeThreadPriority",
    0x2B: "RotateThreadReadyQueue", 0x2D: "ReleaseWaitThread", 0x2F: "GetThreadId", 0x30: "ReferThreadStatus",
    0x32: "SleepThread", 0x33: "WakeupThread", 0x35: "CancelWakeupThread", 0x37: "SuspendThread",
    0x39: "ResumeThread", 0x3C: "SetupThread", 0x3D: "SetupHeap", 0x3E: "EndOfHeap", 0x40: "CreateSema",
    0x41: "DeleteSema", 0x42: "SignalSema", 0x43: "SignalSema", 0x44: "WaitSema", 0x45: "PollSema", 0x47: "ReferSemaStatus",
    0x4A: "SetOsdConfigParam", 0x4B: "GetOsdConfigParam", 0x4C: "GetGsHParam", 0x4D: "GetGsVParam",
    0x5C: "EnableIntcHandler", 0x5D: "DisableIntcHandler", 0x5E: "EnableDmacHandler", 0x5F: "DisableDmacHandler",
    0x64: "FlushCache", 0x70: "GsGetIMR", 0x71: "GsPutIMR", 0x73: "SetVSyncFlag", 0x74: "SetSyscall",
    0x76: "SifDmaStat", 0x77: "SifSetDma", 0x78: "SifSetDChain", 0x79: "SifSetReg", 0x7A: "SifGetReg",
    0x7C: "Deci2Call", 0x7D: "PSMode", 0x7E: "MachineType", 0x7F: "GetMemorySize",
}
RPC_NAMES = {0x80000003: "iopheap", 0x80000006: "loadfile", 0x80000001: "fileio", 0x80000100: "padman",
             0x80000101: "padman", 0x80000400: "mcserv", 0x80000592: "cdvd init", 0x80000593: "cdvd S commands",
             0x80000595: "cdvd N commands", 0x80000597: "cdvd search", 0x8000059A: "cdvd ready", 0x8000059C: "cdvd ready",
             0x80000701: "libsd", 0x80000900: "mtapman", 0x770: "SDRDRV (effects)", 0x80000211: "usbkeybd", 0x90000200: "CRI_ADXI (DTX)"}
# libsif entries: respond here instead of executing them (addresses from symbol_addrs.txt)
SIF = {0x108920: "sceSifInitRpc", 0x1090C8: "sceSifBindRpc", 0x1092A8: "sceSifCallRpc", 0x1094A8: "sceSifCheckStatRpc",
       0x10E338: "_sceSifLoadModule", 0x10EA90: "sceSifRebootIop",
       0x1086A8: "sceSifSendCmd", 0x109580: "sceSifRegisterRpc", 0x1094E8: "sceSifSetRpcQueue", 0x108048: "printf"}


class Iso:
    """Minimal read-only ISO 9660: find files by path and read 2048 B sectors."""
    def __init__(self, path):
        self.f = open(path, "rb")
        pvd = self.sector(16)
        assert pvd[1:6] == b"CD001", "not an ISO 9660"
        self.root = struct.unpack_from("<I", pvd, 156 + 2)[0], struct.unpack_from("<I", pvd, 156 + 10)[0]

    def sector(self, lsn, n=1):
        self.f.seek(lsn * 2048)
        return self.f.read(n * 2048)

    def find(self, path):
        lsn, size = self.root
        for part in path.strip("\\").upper().split("\\"):
            data, found, i = self.sector(lsn, (size + 2047) // 2048), None, 0
            while i < len(data):
                n = data[i]
                if n == 0:
                    i = (i // 2048 + 1) * 2048
                    continue
                name = data[i + 33:i + 33 + data[i + 32]].decode("ascii", "replace").split(";")[0]
                if name == part.split(";")[0]:
                    found = struct.unpack_from("<I", data, i + 2)[0], struct.unpack_from("<I", data, i + 10)[0]
                    break
                i += n
            if not found: return None
            lsn, size = found
        return lsn, size


class Machine(r5900sim.Machine):
    """The interpreter does not track ei/di: tracking is needed to avoid interrupting critical sections."""
    def _cop0(self, x, rs, rt, rd, pc):
        if rs == 16 and x & 63 == 0x38: self.cop0[12] |= 0x10000
        elif rs == 16 and x & 63 == 0x39: self.cop0[12] &= ~0x10000
        else: return super()._cop0(x, rs, rt, rd, pc)


REGS = "gpr hi lo sa fpr acc acc_of fcr31 vf vi vacc q p i r vu_status vu_mac vu_clip pc npc".split()


class Thread:
    def __init__(self, func, stack, size, gp, prio):
        self.func, self.stack, self.size, self.gp, self.prio = func, stack, size, gp, prio
        self.wait, self.ctx, self.wakeups, self.suspended = "stopped", None, 0, False


class Boot:
    def __init__(self, iso, press):
        self.iso, self.press = iso, press
        self.m = m = Machine()
        m.record_writes = False
        m.cop0[12] = 0x10001                             # Status: EIE and IE
        elf = next((ROOT / "disc").glob("SLES_*")).read_bytes()
        phoff, phnum = struct.unpack_from("<I", elf, 28)[0], struct.unpack_from("<H", elf, 44)[0]
        for i in range(phnum):
            _, off, va, _, size = struct.unpack_from("<5I", elf, phoff + 32 * i)
            if size: m.load(va, elf[off:off + size])
        m.pc = struct.unpack_from("<I", elf, 24)[0]
        m.npc = m.pc + 4
        m.syscall_hook, m.io_read, m.io_write = self.syscall, self.io_read, self.io_write
        self.log, self.counts, self.rpc, self.servers = [], collections.Counter(), collections.Counter(), {}
        self.threads, self.ready, self.current = {1: Thread(0, 0, 0, 0, 1)}, [], 1
        self.threads[1].wait = None
        self.sema, self.handlers, self.pending, self.hw = {}, [], collections.deque(), {}
        self.next_id, self.steps, self.frames, self.vblanks, self.next_vblank = 2, 0, 0, 0, VBLANK
        self.vsync_flag, self.stat, self.scene = (0, 0), 0, None
        self.irq, self.resched, self.modules, self.reads, self.unknown = 0, False, [], [], collections.Counter()

    def note(self, text):
        self.log.append(f"{self.steps:>11,} f{self.frames:<4} thread {self.current} {text}")

    def string(self, a, n=160):
        raw = bytes(self.m.mem[a & 0x1FFFFFF:(a & 0x1FFFFFF) + n])
        return raw.split(b"\0")[0].decode("latin-1")

    def stack(self, tid):
        """Apparent return addresses on a stopped thread stack, to identify what it awaits."""
        ctx = self.threads[tid].ctx
        gpr = self.m.gpr if tid == self.current or not ctx else ctx[0]
        words = [gpr[31] & 0xFFFFFFFF] + [self.m.r32((gpr[29] & 0x1FFFFF0) + i) for i in range(0, 0x200, 8) if gpr[29]]
        return " ".join(f"{w:x}" for w in words if 0x100008 <= w < 0x372AE0 and self.m.r32(w - 8) >> 26 in (0, 3))

    def new_id(self):
        self.next_id += 1
        return self.next_id - 1

    # ---- hardware: instantaneous DMA and vblank ---------------------------------------------------------

    def io_read(self, a, n):
        if a == 0x1000F000:                            # INTC_STAT; a spinning waiter advances vblank
            if not self.stat & 4: self.next_vblank -= VBLANK // 50
            return self.stat
        if a == 0x12001000: return 0xA | self.vblanks % 2 << 13   # GS CSR: FINISH, VSINT and field
        if a == 0x10000000 or a == 0x10000800: return self.steps >> 9 & 0xFFFF
        return self.hw.get(a, 0)

    def io_write(self, a, n, v):
        if 0x10008000 <= a < 0x1000E000 and a & 0xFFF == 0 or a in (0x1000B400, 0x1000C400, 0x1000C800, 0x1000D400):
            if v & 0x100:
                channel = {0x8000: 0, 0x9000: 1, 0xA000: 2, 0xB000: 3, 0xB400: 4, 0xC000: 5, 0xC400: 6, 0xC800: 7,
                           0xD000: 8, 0xD400: 9}.get(a & 0xFFFF)
                self.counts[f"DMA channel {channel}"] += 1
                self.raise_irq("dmac", channel)
            v &= ~0x100
        if a == 0x1000F000: self.stat &= ~v
        elif a != 0x1000E010: self.hw[a] = v

    def raise_irq(self, kind, cause):
        for k, c, func, arg, gp in self.handlers:
            if (k, c) == (kind, cause): self.pending.append((func, cause, arg, gp))

    def vblank(self):
        self.vblanks += 1
        self.stat |= 0xC
        flag, csr = self.vsync_flag
        if flag: self.m.w32(flag, 1)
        if csr: self.m.w32(csr, self.io_read(0x12001000, 4))
        self.vsync_flag = 0, 0
        self.next_vblank = self.steps + VBLANK
        for tid, t in self.threads.items():
            if t.wait == "DelayThread": self.wake(tid)
        for cause in (2, 3): self.raise_irq("intc", cause)

    # ---- threads --------------------------------------------------------------------------------------

    def save(self):
        out = []
        for name in REGS:
            v = getattr(self.m, name)
            out.append([list(x) if isinstance(x, list) else x for x in v] if isinstance(v, list) else v)
        return out

    def restore(self, ctx):
        for name, v in zip(REGS, ctx): setattr(self.m, name, v)

    def wake(self, tid):
        self.threads[tid].wait = None
        self.ready.append(tid)
        self.resched = True

    def block(self, why):
        assert not self.irq, f"blocking inside an interrupt: {why}"
        self.threads[self.current].wait, self.resched = why, True

    def schedule(self):
        """Switch to the highest-priority ready thread; if none, advance time to the next vblank."""
        self.resched = False
        cur = self.threads.get(self.current)
        runnable = [t for t in self.ready if not self.threads[t].suspended]
        best = min(runnable, key=lambda t: self.threads[t].prio, default=None)
        if cur and cur.wait is None and not cur.suspended:
            if best is None or self.threads[best].prio >= cur.prio: return True
            self.ready.insert(0, self.current)
        if best is None: return False
        if cur: cur.ctx = self.save()
        self.ready.remove(best)
        self.current = best
        self.restore(self.threads[best].ctx)
        self.m.cop0[12] |= 0x10001
        return True

    def call(self, func, *args, gp=None):
        """Execute an interrupt or RPC completion handler on the current thread."""
        m, keep, status = self.m, self.save(), self.m.cop0[12]
        self.irq += 1
        m.cop0[12] = status & ~0x10001
        for i, v in enumerate(args): m.gpr[4 + i] = v
        if gp: m.gpr[28] = gp
        m.gpr[29], m.gpr[31], m.pc, m.npc = IRQ_STACK - 0x4000 * self.irq, S, func, func + 4
        while m.pc != S: self.step()
        self.irq -= 1
        self.restore(keep)
        m.cop0[12] = status

    # ---- kernel -------------------------------------------------------------------------------------

    def syscall(self, m, code):
        num = m.g32(3)
        num -= (num >> 31) << 32
        n, a = abs(num), [m.g32(r) for r in (4, 5, 6, 7, 8)]
        name = SYSCALLS.get(n, f"syscall_{n:x}")
        self.counts[name] += 1
        v, me = 0, self.threads[self.current]
        if n == 0x3C: v = a[1] + a[2] - 0x100 if a[1] != 0xFFFFFFFF else 0x1FFF000; me.gp = a[0]
        elif n == 0x3D: v = a[0] + a[1] if a[1] != 0xFFFFFFFF else 0x1FD0000
        elif n == 0x3E: v = 0x1FD0000
        elif n == 0x10 or n == 0x12:
            v = self.new_id()
            kind = "intc" if n == 0x10 else "dmac"
            if not any(h[:3] == (kind, *a[:2]) for h in self.handlers):      # the game registers the DMA handler every frame
                self.handlers.append((kind, a[0], a[1], a[3], m.g32(28)))
                self.note(f"{name}({a[0]}, {a[1]:08x})")
        elif n in (0x14, 0x15, 0x16, 0x17): v = 1
        elif n == 0x20:
            v = self.new_id()
            self.threads[v] = Thread(*(m.r32(a[0] + o) for o in (4, 8, 12, 16, 20)))
            self.note(f"CreateThread -> {v}: {self.threads[v].func:08x}, priority {self.threads[v].prio}")
        elif n == 0x22:
            t, keep, cop0 = self.threads[a[0]], self.save(), m.cop0
            m.reset_regs()
            m.gpr[4], m.gpr[28], m.gpr[29], m.gpr[31] = a[1], t.gp, t.stack + t.size - 0x20 & ~15, THREAD_END
            m.pc, m.npc = t.func, t.func + 4
            t.ctx = self.save()
            self.restore(keep)
            m.cop0 = cop0
            self.wake(a[0]); v = a[0]
            self.note(f"StartThread({a[0]})")
        elif n in (0x21, 0x25): self.threads[a[0]].wait = "stopped"; self.ready = [t for t in self.ready if t != a[0]]; v = a[0]
        elif n in (0x23, 0x24): self.block("finished")
        elif n == 0x29 or n == 0x2A:
            t = self.threads[a[0] or self.current]
            v, t.prio, self.resched = t.prio, a[1], True
        elif n in (0x2B, 0x2C):
            same = [t for t in self.ready if self.threads[t].prio == a[0]]
            if same and me.prio == a[0] and not self.irq:
                self.ready.append(self.current)
                me.ctx = self.save()
                self.ready.remove(same[0]); self.current = same[0]
                m.gpr[2] = a[0]; me.ctx[0][2] = a[0]
                return self.restore(self.threads[same[0]].ctx)
        elif n == 0x2F: v = self.current
        elif n in (0x30, 0x31):
            t = self.threads[a[0] or self.current]
            v = 1 if t is me else 0x10 if t.wait in ("stopped", "finished") else 4 if t.wait else 2
            if a[1]:
                for o, x in zip(range(0, 28, 4), (v, t.func, t.stack, t.size, t.gp, t.prio, t.prio)): m.w32(a[1] + o, x)
        elif n == 0x32:
            if me.wakeups: me.wakeups -= 1
            else: self.block("SleepThread")
        elif n in (0x33, 0x34):
            t = self.threads[a[0]]; v = a[0]
            if t.wait == "SleepThread": self.wake(a[0])
            else: t.wakeups += 1
        elif n in (0x35, 0x36): t = self.threads[a[0] or self.current]; v, t.wakeups = t.wakeups, 0
        elif n in (0x37, 0x38): self.threads[a[0]].suspended = self.resched = True; v = a[0]
        elif n in (0x39, 0x3A): self.threads[a[0]].suspended = False; self.resched = True; v = a[0]
        elif n == 0x40:
            v = self.new_id()
            self.sema[v] = m.r32(a[0] + 8)
        elif n == 0x41: self.sema.pop(a[0], 0); v = a[0]
        elif n in (0x42, 0x43):
            v = a[0]
            waiting = [t for t, x in self.threads.items() if x.wait == ("sema", v)]
            if waiting: self.wake(min(waiting, key=lambda t: self.threads[t].prio))
            else: self.sema[v] = self.sema.get(v, 0) + 1
        elif n in (0x44, 0x45, 0x46):
            v = a[0]
            if self.sema.get(v, 0) > 0: self.sema[v] -= 1
            elif n == 0x44: self.block(("sema", v))
            else: v = -1
        elif n in (0x47, 0x48):
            v = a[0]
            m.w32(a[1], self.sema.get(v, 0))
            m.w32(a[1] + 12, sum(t.wait == ("sema", v) for t in self.threads.values()))   # waiting threads
        elif n == 0x4B: m.w32(a[0], 0)
        elif n == 0x83: v = 0x80010000 if a[2] == 0x10F540 else 0x8000FF5C   # Sony alarm patch: searches the kernel
        elif n == 0x76: v = -1
        elif n == 0x77: v = 1
        elif n == 0x7A: v = 0xFFFFFFFF
        elif n == 0x7F: v = 32 << 20
        elif n == 0x73: self.vsync_flag = a[0], a[1]
        elif n == 0x74: self.note(f"SetSyscall({a[0]:#x}, {a[1]:08x})")
        elif n == 0x02: self.note(f"SetGsCrt({a[0]}, {a[1]}, {a[2]})")
        elif n in (0x04, 0x06, 0x07): raise RuntimeError(f"{name}: the game exits or loads another executable «{self.string(a[0])}»")
        elif n not in SYSCALLS or n in (0x18, 0x19): self.unknown[name] += 1
        m.gpr[2] = v & (1 << 64) - 1

    # ---- IOP ----------------------------------------------------------------------------------------

    def sif(self, name):
        m = self.m
        a, v = [m.g32(r) for r in range(4, 12)], 0
        self.counts[name] += 1
        if name == "printf":
            self.note(f"printf {self.string(a[0])!r} {a[1]:x} {a[2]:x}") if self.counts[name] <= 60 else None
        elif name == "sceSifBindRpc":
            self.servers[a[0]] = a[1]
            m.w32(a[0] + 0x24, FAKE_SERVER)
        elif name == "sceSifCallRpc": self.call_rpc(a)
        elif name == "_sceSifLoadModule":
            self.modules.append(self.string(a[0])); v = len(self.modules)
            self.note(f"IOP module {self.modules[-1]}")
        elif name == "sceSifRebootIop": v = 1; self.note(f"IOP reboot with {self.string(a[0])}")
        elif name in ("sceSifSendCmd",): v = 1
        m.gpr[2] = v
        m.pc = m.g32(31)
        m.npc = m.pc + 4

    def call_rpc(self, a):
        m, (client, fno, mode, send, ssize, recv, rsize, end) = self.m, a
        server = self.servers.get(client, 0)
        key = f"{server:08x} {RPC_NAMES.get(server, '?')} function {fno:#x}"
        self.rpc[key] += 1
        if self.rpc[key] == 1: self.note(f"RPC {key}, send {ssize} B, receive {rsize} B")
        if recv and rsize and server != 0x80000100:
            m.load(recv, bytes(rsize))                  # default reply: zero
        if server == 0x80000900:                        # version 3.10; ports open and no multitap connected
            m.w32(recv, 0x310); m.w32(recv + 4, int(fno in (1, 2)))
        elif server in (0x80000100, 0x80000101): m.w32(recv + 12, 0x400 if m.r32(send) == 18 else 1)
        elif server == 0x90000200 and rsize: m.w32(recv, 0x1000 + self.new_id())      # CRI DTX: IOP identifier
        elif server == 0x770 and rsize: m.w32(recv, 7 if fno == 0x22200027 else 1)    # 7: effects driver ready
        elif server == 0x80000400 and fno == 0xFE: m.w32(recv + 4, 0x20E); m.w32(recv + 8, 0x20E)   # mcserv and mcman versions
        elif server == 0x80000003 and fno in (1, 4): m.w32(recv, 0x100000 + self.new_id() * 0x1000)
        elif server == 0x80000593 and rsize: m.w32(recv, 0x14 if fno == 3 else 0 if fno == 4 else 1)
        elif server in (0x8000059A, 0x8000059C): m.w32(recv, 2)                       # disc ready
        elif server == 0x80000597:                                                    # sceCdSearchFile
            name = self.string(send + 36)
            hit = self.iso.find(name)
            self.note(f"search {name} -> {hit}")
            if hit:
                m.w32(send, hit[0]); m.w32(send + 4, hit[1]); m.w32(recv, 1)
        elif server == 0x80000595 and fno == 1:                                       # sceCdRead
            lsn, n, buf = (m.r32(send + o) for o in (0, 4, 8))
            self.reads.append((lsn, n, buf))
            m.load(buf, self.iso.sector(lsn, n))
            m.w32(m.r32(send + 20), n * 2048)
        if end: self.pending.append((end, m.r32(m.g32(29)), 0, m.g32(28)))

    def pad(self):
        """DualShock 2 on port 0; --press alternates START and X, 4 frames out of every 40."""
        m = self.m
        mine = m.g32(4) == 0 and m.g32(5) == 0
        if m.pc == PAD_STATE: m.gpr[2] = 6 if mine else 0
        else:
            buttons = 0
            if self.press and self.frames % 40 < 4: buttons = (1 << 3, 1 << 14)[self.frames // 40 % 2]
            m.load(m.g32(6), struct.pack("<BBH4B24x", 0, 0x79, ~buttons & 0xFFFF, *[0x80] * 4))
            m.gpr[2] = 32 if mine else 0
        m.pc = m.g32(31)
        m.npc = m.pc + 4

    # ---- loop --------------------------------------------------------------------------------------

    def step(self):
        m, pc = self.m, self.m.pc
        if pc in SIF: return self.sif(SIF[pc])
        if pc in (PAD_STATE, PAD_READ): return self.pad()
        if pc in WATCH:
            self.counts[WATCH[pc]] += 1
            if self.counts[WATCH[pc]] <= 400: self.note(f"{WATCH[pc]}({m.g32(4):#x}, {m.g32(5):#x})")
        elif pc == FRAME:
            self.frames += 1
            m.w32(0x50D9C0, 6)                          # controller already configured (docs/CONTROLS.md, cold boot)
            m.write(0x3E9838, 1, m.read(0x3E9838, 1) | 1)
            if self.press and not m.r32(ATTRACT): m.w32(ATTRACT, 1)      # direct title; 0 plays the video first
            scene = m.r32(SCENE)
            if scene != self.scene:
                self.scene = scene
                self.note(f"SCENE {scene}")
        elif pc in SKIP and self.press:                 # considered finished with --press
            m.gpr[2], m.pc, m.npc = 1, m.g32(31), m.g32(31) + 4
            return
        elif pc == DELAY:
            m.gpr[2], m.pc, m.npc = 0, m.g32(31), m.g32(31) + 4
            return self.block("DelayThread")
        elif pc == BSS_LOOP: m.gpr[2] = m.gpr[4]        # BSS is already zeroed
        elif pc == THREAD_END: return self.block("finished")
        m.step()
        self.steps += 1

    def run(self, limit, frames):
        m, idle = self.m, 0
        while self.steps < limit and self.frames < frames:
            if self.steps >= self.next_vblank: self.vblank()
            if self.pending and m.cop0[12] & 0x10000:
                self.call(self.pending[0][0], *self.pending[0][1:3], gp=self.pending.popleft()[3])
            if self.resched:
                if not self.schedule():
                    idle += 1
                    self.resched = True
                    if idle > 600: return "all threads waiting"
                    self.vblank()
                    continue
                idle = 0
            self.step()
        return "step or frame limit"


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iso", required=True)
    p.add_argument("--steps", type=int, default=200_000_000)
    p.add_argument("--frames", type=int, default=2000)
    p.add_argument("--press", action="store_true")
    args = p.parse_args()
    b = Boot(Iso(args.iso), args.press)
    signal.signal(signal.SIGTERM, signal.default_int_handler)      # also prints the log with `timeout`
    hist = collections.Counter()
    try: end = b.run(args.steps, args.frames)
    except (r5900sim.Fault, r5900sim.Unimplemented, RuntimeError, AssertionError, KeyError, KeyboardInterrupt) as e: end = f"{type(e).__name__}: {e}"
    print(*b.log, sep="\n")
    for _ in range(20_000):                            # where it is spinning, if anywhere
        hist[b.m.pc] += 1
        try: b.step()
        except Exception: break
    print(f"\nend: {end}; {b.steps:,} instructions, {b.frames} loop iterations, {b.vblanks} vblanks, pc {b.m.cur:08x}, ra {b.m.g32(31):08x}")
    print("most frequent PCs:", ", ".join(f"{a:08x}×{n}" for a, n in hist.most_common(6)))
    print("calls:", ", ".join(f"{k} {v}" for k, v in b.counts.most_common()))
    print("unimplemented:", dict(b.unknown))
    print("RPC:", *(f"  {k}: {v}" for k, v in b.rpc.most_common()), sep="\n")
    print("threads:", *(f"  {k}: {t.func:08x} priority {t.prio} {t.wait or 'active'} {b.stack(k)}" for k, t in b.threads.items()), sep="\n")
    print(f"disc reads: {len(b.reads)}, {sum(n for _, n, _ in b.reads) * 2048:,} B")


if __name__ == "__main__":
    main()
