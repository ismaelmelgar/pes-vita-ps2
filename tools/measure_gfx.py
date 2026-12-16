#!/usr/bin/env python3
"""Measure what a match frame draws, starting from a PCSX2 save (.p2s).

usage: measure_gfx.py GUARDADO.p2s [...]
Run the game code and analyze its VIF1 and GIF submissions. VU1 is not executed: triangles are counted as
submitted, before clipping and back-face culling. See docs/GRAPHICS.md.
"""
import collections, struct, subprocess, sys
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent / "research/pes6decomp/tools"))
import r5900sim

# One main-loop iteration (0x1201B0): memory, logic, drawing and frame submission
STEPS = 0x153E20, 0x17A3C0, 0x120E80, 0x1210E0
# Drawing tasks
TASKS = {0x142A60: "microcode", 0x182900: "grass and ground", 0x17B2C0: "shadows", 0x1828D0: "stadium",
         0x17B1B0: "players", 0x182860: "extras", 0x2B88D0: "other", 0x1EC120: "scoreboard", 0x13BE40: "other",
         0x1210E0: "screen copy"}
WAIT = range(0x144A90, 0x144B50)      # wait for a DMA transfer to finish
DI_EI = range(0x105380, 0x1053B0)
DMA_SEND, DMA_HANDLER = 0x144CA0, 0x145020
FRAME_SKIP = 0x4FDC12                 # 3: do not wait for screen refresh
FORMATS = {0: ("CT32", 32), 1: ("CT24", 24), 2: ("CT16", 16), 10: ("CT16S", 16), 0x13: ("T8", 8), 0x14: ("T4", 4)}


def capture(ram, spr, frames=1):
    """Return [(task, channel, data)] per frame in game submission order."""
    m = r5900sim.Machine()
    m.mem, m.scratch, m.record_writes = bytearray(ram), bytearray(spr), False
    m.mem[FRAME_SKIP] = 3
    io, owner, sent, task = {}, {}, [[] for _ in range(frames)], ""

    def read(a, n):
        if a >> 31 or a >> 28 == 7:
            return bytes(m.scratch[a & 0x3FFF:(a & 0x3FFF) + n])
        return bytes(m.mem[a & 0x1FFFFFF:(a & 0x1FFFFFF) + n])

    def chain(tadr, with_tags):
        out, calls, kind = [], [], None
        while kind not in (0, 7):
            tag, addr, a, b = struct.unpack("<4I", read(tadr, 16))
            size, kind = (tag & 0xFFFF) * 16, tag >> 28 & 7
            if with_tags:
                out.append(struct.pack("<2I", a, b))
            by_ref = kind in (0, 3, 4)
            out.append(read(addr if by_ref else tadr + 16, size))
            tadr += 16 if by_ref else 16 + size
            if kind == 2:
                tadr = addr
            elif kind == 5:
                calls.append(tadr)
                tadr = addr
            elif kind == 6:
                if not calls:
                    break
                tadr = calls.pop()
        return b"".join(out)

    def write(a, n, v):
        io[a] = v
        if not (0x10008000 <= a < 0x1000E000 and a & 0xFF == 0 and v & 0x100):
            return
        io[a] = v & ~0x100
        madr, qwc, tadr, sadr = (io.get(a + o, 0) for o in (0x10, 0x20, 0x30, 0x80))
        sadr &= 0x3FF0
        if a == 0x1000D000:           # scratchpad to memory
            m.mem[madr & 0x1FFFFFF:(madr & 0x1FFFFFF) + qwc * 16] = m.scratch[sadr:sadr + qwc * 16]
            return
        data = chain(tadr, v >> 6 & 1) if v >> 2 & 3 else read(madr, qwc * 16)
        if a == 0x1000D400:           # memory to scratchpad
            data = data[:0x4000 - sadr]
            m.scratch[sadr:sadr + len(data)] = data
        else:
            sent[frame].append((owner.get(tadr & 0x1FFFFFF, task), {0x10009000: "VIF1", 0x1000A000: "GIF"}[a], data))

    m.io_read, m.io_write, m.syscall_hook = lambda a, n: io.get(a, 0), write, lambda mm, n: None
    for frame, entry in ((i, e) for i in range(frames) for e in STEPS):
        m.gpr[28], m.gpr[29], m.gpr[31] = 0x3EF370, 0x1FFF000, r5900sim.SENTINEL
        m.pc, m.npc = entry, entry + 4
        steps = spin = 0
        while m.pc != r5900sim.SENTINEL:
            task = TASKS.get(m.pc, task)
            if m.pc == DMA_SEND:
                owner[m.gpr[6] & 0x1FFFFFF] = task
            spin = spin + 1 if m.pc in WAIT or m.pc in DI_EI else 0
            if spin > 400 and m.pc in WAIT:   # no hardware here: simulate its interrupt
                keep = list(m.gpr), m.hi, m.lo, list(m.fpr), m.pc, m.npc, [list(v) for v in m.vf]
                for channel in (1, 2):
                    m.gpr[4], m.gpr[29] = channel, 0x1FE0000
                    m.call(DMA_HANDLER, max_steps=100_000)
                m.gpr, m.hi, m.lo, m.fpr, m.pc, m.npc, m.vf = keep
                spin = 0
            m.step()
            steps += 1
            if steps > 20_000_000:
                raise SystemExit(f"function {entry:08x} did not finish (pc {m.pc:08x})")
    return sent


class Frame:
    def __init__(self):
        self.reg, self.vu, self.uploaded = collections.Counter(), {}, {}
        self.calls, self.effects, self.sizes = (collections.Counter() for _ in range(3))
        self.blocks = collections.defaultdict(collections.Counter)
        self.textures = collections.defaultdict(set)
        self.task, self.row, self.add, self.base, self.itop, self.mesh, self.cycle, self.strip = "", (0,) * 4, 0, 0, 0, 0, 1, 0
        self.mask = 0

    def start(self):
        """Start a frame."""

    def draw(self, triangles):
        """Record triangles (or rectangles) with the current GS state."""
        r, prim = self.reg, self.reg[0]
        ctx = prim >> 9 & 1
        tex, test = r[6 + ctx], r[0x47 + ctx]
        self.blocks[self.task]["triangles"] += triangles
        used = {"alpha blending": prim >> 6 & 1, "fog": prim >> 5 & 1, "texture": prim >> 4 & 1,
                "specular highlight texture (HIGHLIGHT2)": prim >> 4 & 1 and tex >> 35 & 3 == 3,
                "alpha test > 0": test & 0xF == 0xD, "depth test": test >> 17 & 3 > 1,
                "destination alpha test": test >> 14 & 1, f"target {FORMATS[r[0x4C + ctx] >> 24 & 63][0]}": 1}
        self.effects.update({k: triangles for k, v in used.items() if v})
        if prim >> 4 & 1:
            psm, clut = tex >> 20 & 63, tex >> 37 & 0x3FFF
            pixels = self.uploaded.get(tex & 0x3FFF, tex & 0x3FFF), psm, 1 << (tex >> 26 & 15), 1 << (tex >> 30 & 15)
            self.textures[pixels].add(self.uploaded.get(clut, clut) if psm in (0x13, 0x14) else None)

    def write(self, reg, value):
        self.reg[reg] = value
        if reg == 0:
            self.strip = 0
        elif reg in (4, 5, 0xC, 0xD):
            self.vertex(reg < 6)
        elif reg == 0x53:
            self.uploaded[self.reg[0x50] >> 32 & 0x3FFF] = 0
            self.blocks[self.task]["texture or palette uploads"] += 1

    def image(self, target, body):
        self.uploaded[target] = hash((self.uploaded.get(target), body))
        self.blocks[self.task]["image bytes"] += len(body)

    def vertex(self, kick):
        self.strip += 1
        kind = self.reg[0] & 7
        if self.strip >= (2 if kind == 6 else 3):
            self.strip = 0 if kind in (3, 6) else self.strip
            if kick:
                self.draw(1)

    def gif(self, data):
        """Process complete packets and return the remainder: a packet may span several DIRECT commands."""
        p = 0
        while p + 16 <= len(data):
            lo, hi = struct.unpack_from("<2Q", data, p)
            loops, mode, regs = lo & 0x7FFF, lo >> 58 & 3, [hi >> 4 * i & 15 for i in range(lo >> 60 or 16)]
            assert mode != 1 and (mode > 1 or set(regs) == {14})   # the game only sends A+D registers and images
            size = loops * 16 * (1 if mode > 1 else len(regs))
            if p + 16 + size > len(data):
                break
            body, p = data[p + 16:p + 16 + size], p + 16 + size
            if mode > 1:
                self.image(self.reg[0x50] >> 32 & 0x3FFF, body)
                continue
            if lo >> 46 & 1:
                self.write(0, lo >> 47 & 0x7FF)
            for i in range(0, size, 16):
                value, reg = struct.unpack_from("<2Q", body, i)
                self.write(reg & 255, value)
        return data[p:]

    def run_vu1(self, entry):
        self.calls[entry] += 1
        if entry in (0x02, 0x2A):                  # transform the mesh
            self.mesh = self.base
            _, _, start, end = self.vu[self.mesh]
            self.blocks[self.task]["vertices"] += (end - start) // 4
        elif entry in (0x1A, 0x1C, 0x26, 0x28):    # draw it: GS state and strip index list
            at = self.itop + 1
            loops = self.vu[at][0] & 0x7FFF
            self.gif(b"".join(struct.pack("<4I", *self.vu[a]) for a in range(at, at + 1 + loops)))
            _, _, start, end = self.vu[self.mesh + 1]
            self.draw(sum(not i & 0x8000 for a in range(start, end) for i in self.vu[a]))

    def vif(self, data):
        w, p, pending = struct.unpack(f"<{len(data) // 4}I", data), 0, b""
        while p < len(w):
            code, p = w[p], p + 1
            cmd, num, imm = code >> 24 & 0x7F, code >> 16 & 255 or 256, code & 0xFFFF
            if cmd == 0x01:
                self.cycle = imm & 255
                assert imm >> 8 == 1
            elif cmd == 0x02:
                assert imm == 0        # no double buffering: TOPS is always BASE
            elif cmd == 0x03:
                self.base = imm
            elif cmd == 0x04:
                self.itop = imm
            elif cmd == 0x05:
                self.add = imm == 1
            elif cmd == 0x14:
                self.run_vu1(imm)
            elif cmd == 0x20:
                self.mask, p = w[p], p + 1
            elif cmd == 0x30:
                self.row, p = w[p:p + 4], p + 4
            elif cmd == 0x4A:
                self.blocks[self.task]["microcode bytes"] += num * 8
                p += num * 2
            elif cmd in (0x50, 0x51):
                size = (imm or 65536) * 4
                pending = self.gif(pending + struct.pack(f"<{size}I", *w[p:p + size]))
                p += size
            elif cmd >= 0x60:
                parts, bits = (cmd >> 2 & 3) + 1, 32 >> (cmd & 3)
                size, addr = (parts * bits * num + 31) // 32, (imm & 0x3FF) + (self.base if imm >> 15 else 0)
                if bits > 4:
                    kind = {32: "i", 16: "h", 8: "b"}[bits]
                    values = struct.unpack_from(f"<{num * parts}{kind.upper() if imm >> 14 & 1 else kind}", struct.pack(f"<{size}I", *w[p:p + size]))
                    for i in range(num):
                        v = values[i * parts:(i + 1) * parts]
                        v = (v * 4)[:4] if parts < 3 else (*v, 0)[:4]
                        v = [a + b & 0xFFFFFFFF for a, b in zip(v, self.row if self.add else (0,) * 4)]
                        at = addr + i * self.cycle
                        if cmd & 16:           # mask: 0 writes the data and 3 preserves the previous value
                            old = self.vu.get(at, (0,) * 4)
                            v = [old[j] if self.mask >> 2 * j & 3 else v[j] for j in range(4)]
                        self.vu[at] = tuple(v)
                p += size
            elif cmd not in (0x00, 0x06, 0x07, 0x10, 0x11, 0x13):
                raise SystemExit(f"unknown VIF code {code:08x}")
        assert not pending, "incomplete GIF packet"


def member(path, name):
    return subprocess.run(["7zz", "e", "-so", path, name], capture_output=True, check=True).stdout


def load(path, frames=1):
    """Game submissions from the save, frame by frame."""
    ram, spr = member(path, "eeMemory.bin"), member(path, "Scratchpad.bin")
    if len(ram) != 32 << 20 or struct.unpack_from("<4sI", ram, 0x930000) != (b"MWo3", 17):
        raise SystemExit(f"{path}: not an in-match save")
    return capture(ram, spr, frames)


def run(path, f, frames=1):
    """Pass all game submissions in those frames through f."""
    for packets in load(path, frames):
        f.start()
        for f.task, channel, data in packets:
            if channel == "VIF1":
                f.vif(data)
            else:
                assert not f.gif(data), "incomplete GIF packet"
    return f


for path in sys.argv[1:] if __name__ == "__main__" else ():
    f = run(path, Frame())
    total = sum(f.blocks.values(), collections.Counter())
    print(Path(path).name)
    print("  VU1 calls:", f.calls.total(), {hex(k): n for k, n in f.calls.most_common()})
    for name, c in [*f.blocks.items(), ("TOTAL", total)]:
        print(f"  {name}:", ", ".join(f"{k} {n:,}" for k, n in c.items()))
    print("  triangles per effect:", dict(f.effects.most_common()))
    print(f"  distinct textures: {len(f.textures)}; including palettes: {sum(map(len, f.textures.values()))};",
          f"{sum(w * h * FORMATS[t][1] // 8 for _, t, w, h in f.textures):,} bytes")
    print("  ", dict(collections.Counter(f"{FORMATS[t][0]} {w}x{h}" for _, t, w, h in f.textures).most_common()))
