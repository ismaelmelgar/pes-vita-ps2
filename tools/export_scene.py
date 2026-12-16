#!/usr/bin/env python3
"""Extract a complete match frame from a PCSX2 save (.p2s) for drawing with OpenGL.

usage: export_scene.py GUARDADO.p2s SALIDA [FRAME]
FRAME defaults to 1 (the saved frame); subsequent frames are calculated by the game from it.
OUTPUT contains game data: keep it in build/, never Git or the VPK. Read by vita/gfx/main.c and vita/gfx/preview.c;
the format is in vita/gfx/scene.h. Meshes, bones and lights are stored as submitted by the game. See docs/GRAPHICS.md.
"""
import struct, sys
from measure_gfx import Frame, member, run

BITS = {0: 32, 0x13: 8, 0x14: 4}                # CT32, T8 and T4
SCENE, SCENE_CUT, PLAYER, PLAYER_CUT, SHADOW = range(5)
IDENTITY = struct.pack("<16f", *(i % 5 == 0 for i in range(16)))
FLAT_DEPTH = 1000                               # distance used for the scoreboard, which has no perspective
NTSC_XYOFFSET = 0x720000007000                 # 512x448 NTSC output; PAL uses 0x700000007000 (512x512)


class Pool(dict):
    """Deduplicated data blocks, consecutive in the file."""
    size = 0

    def add(self, data, unit):
        if data not in self:
            self[data], self.size = self.size, self.size + len(data)
        return self[data] // unit


class Scene(Frame):
    def __init__(self, vram):
        super().__init__()
        self.vram, self.upload, self.uploads = bytearray(vram), b"", 0

    def start(self):
        self.cache, self.images, self.draws, self.view, self.corners = {}, {}, [], None, []
        self.vertices, self.indices, self.bones, self.params = Pool(), Pool(), Pool(), Pool()

    def cells(self, psm, bp, bw, left, top, w, h):
        """Video memory position, in 4-bit units, of each image pixel."""
        for y in range(top, top + h):
            for x in range(left, left + w):     # GS page, block and column order
                if psm == 0x14:
                    bx, by, page = x >> 5 & 3, y >> 4 & 7, (y >> 7) * (bw >> 1) + (x >> 7)
                    block = by & 1 | (bx & 1) << 1 | (by & 2) << 1 | (bx & 2) << 2 | (by & 4) << 2
                else:
                    s = 4 if psm == 0x13 else 3
                    bx, by = x >> s & 7, y >> s & 3
                    page = (y >> s + 2) * (bw >> 1 if psm == 0x13 else bw) + (x >> s + 3)
                    block = bx & 1 | (by & 1) << 1 | (bx & 2) << 1 | (by & 2) << 2 | (bx & 4) << 2
                px, py, sub = x & 7, y & 7, 0
                if psm:
                    px, py = x + (y + 2 & 4) & 7, (y & 12) >> 1 | y & 1
                    sub = y >> 1 & 1 | (x >> 3 & (3 if psm == 0x14 else 1)) << 1
                word = px & 1 | (py & 1) << 1 | (px & 6) << 1 | (py & 6) << 3
                yield ((bp + page * 32 + block & 0x3FFF) * 64 + word) * 8 + sub * BITS[psm] // 4

    def image(self, target, body):
        super().image(target, body)
        self.upload += body
        to, at, size = (self.reg[r] for r in (0x50, 0x51, 0x52))
        psm, w, h = to >> 56 & 63, size & 0xFFF, size >> 32 & 0xFFF
        if len(self.upload) * 8 < w * h * BITS[psm]:
            return
        cells = self.cells(psm, target, to >> 48 & 63, at >> 32 & 0x7FF, at >> 48 & 0x7FF, w, h)
        for i, cell in enumerate(cells):
            if psm == 0x14:
                keep, value = self.vram[cell >> 1] & (15 if cell & 1 else 0xF0), self.upload[i >> 1] >> (i & 1) * 4 & 15
                self.vram[cell >> 1] = keep | value << (cell & 1) * 4
            else:
                n = BITS[psm] // 8
                self.vram[cell >> 1:(cell >> 1) + n] = self.upload[i * n:i * n + n]
        self.upload, self.uploads = b"", self.uploads + 1

    def texture(self, r):
        """RGBA texture. The game fixes the detail level (LCM=1): exporting that level is sufficient."""
        key = tex, tex1, mip, clamp, _ = r[6], r[0x14], r[0x34], r[8], self.uploads
        if key in self.cache:
            return self.cache[key]
        bp, bw, psm = tex & 0x3FFF, tex >> 14 & 63, tex >> 20 & 63
        w, h, clut = 1 << (tex >> 26 & 15), 1 << (tex >> 30 & 15), tex >> 37 & 0x3FFF
        assert psm in (0x13, 0x14) and tex >> 34 & 7 in (1, 7) and tex >> 51 & 0x3FF == 0 and clamp in (0, 5), "unsupported texture"
        level = min(tex1 >> 36 & 127, tex1 >> 2 & 7) if tex1 & 1 else 0
        assert tex1 >> 2 & 7 == 0 or tex1 & 1 and tex1 >> 32 & 15 == 0 and level < 4, "unsupported detail level"
        if level:
            bp, bw = mip >> 20 * (level - 1) & 0x3FFF, mip >> 20 * (level - 1) + 14 & 63
            w, h = w >> level, h >> level
        colors = [self.vram[c >> 1:(c >> 1) + 4] for c in self.cells(0, clut, 1, 0, 0, *((16, 16) if psm == 0x13 else (8, 2)))]
        if psm == 0x13:               # the 256-color palette is stored with bits 3 and 4 swapped
            colors = [colors[i & 0xE7 | (i & 8) << 1 | (i & 16) >> 1] for i in range(256)]
        mask = 255 if psm == 0x13 else 15
        data = b"".join(colors[self.vram[c >> 1] >> (c & 1) * 4 & mask] for c in self.cells(psm, bp, bw, 0, 0, w, h))
        self.cache[key] = self.images.setdefault((w, h, clamp, data), len(self.images)), set(data[3::4])
        return self.cache[key]

    def floats(self, at, n=1):
        return struct.unpack(f"<{n * 4}f", b"".join(struct.pack("<4I", *self.vu[a]) for a in range(at, at + n)))

    def write(self, reg, value):
        if reg == 0:
            self.corners = []
        self.xyz = value              # if it is a position, vertex() uses it next
        super().write(reg, value)

    def run_vu1(self, entry):
        assert entry in (0x02, 0x2A, 0x0C, 0x0E, 0x12, 0x1A, 0x1C, 0x26, 0x28), "unsupported VU1 program"
        self.corners = []
        if entry in (0x02, 0x2A):
            self.program, self.light, self.uv = SCENE, (0.0,) * 64, (1.0, 1.0, 0.0, 0.0)
        if entry == 0x2A:
            self.program, self.light = SHADOW, self.floats(0x1EC, 4) + self.floats(0x3EE, 2) + (0.0,) * 40
        elif entry in (0x0C, 0x0E):
            self.program, self.light = PLAYER, self.floats(self.itop, 16)
            assert self.light[61] == 128, "unsupported transparent player"
        elif entry == 0x12:
            m = self.floats(self.itop, 4)
            assert m[1] == m[4] == 0, "unsupported texture rotation"
            self.uv = m[0], m[5], m[12], m[13]
        super().run_vu1(entry)

    def vertex(self, kick):
        """A vertex arrives already projected, bypassing VU1: convert it back to camera space."""
        if self.task != "screen copy":
            r, (sx, sy, _, _, ox, oy, _, _) = self.reg, self.view[:8]
            assert r[0] & 7 == 4 and r[0x18] in (0, 0x700000007000, NTSC_XYOFFSET), "unsupported primitive"    # 0 until the first screen copy
            w, (u, v) = FLAT_DEPTH, ((r[3] >> s & 0x3FFF) / 16 / (1 << (r[6] >> b & 15)) for s, b in ((0, 26), (16, 30)))
            if not r[0] & 0x100:
                u, v, q = struct.unpack("<3f", struct.pack("<QI", r[2], r[1] >> 32))
                w, u, v = 1 / q, u / q, v / q
            # the GS uses the pixel corner as its center: hence the half pixel
            x, y = (((self.xyz >> s & 0xFFFF) / 16 + 0.5 - o) / k * w for s, o, k in ((0, ox, sx), (16, oy, sy)))
            self.corners = self.corners[-2:] + [(x, y, w, u, v, r[1] & 0xFFFFFFFF)]
        super().vertex(kick)

    def draw(self, triangles):
        super().draw(triangles)
        if self.task == "screen copy":
            return
        if self.corners:
            # the scoreboard is enlarged: half a pixel inward so filtering does not read the adjacent texture artwork
            edge = [(min(c), max(c), 0.5 / (1 << (self.reg[6] >> b & 15)) if self.reg[0] & 0x100 else 0)
                    for c, b in zip(list(zip(*self.corners))[3:5], (26, 30))]
            indices = []
            for x, y, w, *uv, color in self.corners:
                uv = [c + half * ((c == low) - (c == high)) for c, (low, high, half) in zip(uv, edge)]
                indices.append(self.vertices.add(struct.pack("<5fI3f4B4f", x, y, w, *uv, color, *[0] * 7, 1, 0, 0, 0), 56))
            self.emit(SCENE, [IDENTITY], indices, {c[5] >> 24 for c in self.corners}, (0.0,) * 64, (1.0, 1.0, 0.0, 0.0))
            return
        vu, mesh, bones, data = self.vu, self.mesh, [], []
        (_, _, first, last), (_, _, start, end) = vu[mesh], vu[mesh + 1]
        view = self.floats(0x1FE, 2) + self.floats(0x3FE, 2)
        assert self.view in (None, view[:8] + view[10:11] + view[14:15]), "multiple cameras unsupported"
        self.view, limit = view[:8] + view[10:11] + view[14:15], self.floats(0x1FD)
        for g in range(mesh + 2, first, 2):
            _, kind, begin, stop = vu[g]
            assert kind in ((8,) if self.program == SCENE else (0, 2, 4, 6)), "unsupported mesh"
            matrices = [struct.pack("<16f", *self.floats(a, 4)) for a in vu[g + 1][:1 + kind % 8 // 2]]
            bones += [m for m in dict.fromkeys(matrices) if m not in bones]
            used = ([bones.index(m) for m in matrices] + [0] * 3)[:4]
            for v in range(begin, stop, 4):
                x, y, z, nx, ny, nz, *weights = ((c ^ 1 << 31) - (1 << 31) for c in vu[v][:3] + vu[v + 1][:3] + vu.get(v + 2, (0,) * 4))
                u, t = ((c & 0xFFFF ^ 0x8000) - 0x8000 for c in vu[v + 3][:2])
                weights = [w / 4096 for w in weights[:len(matrices)]] + [0] * (4 - len(matrices)) if len(matrices) > 1 else [1, 0, 0, 0]
                color = [int(min(c, m)) for c, m in zip(vu[vu[v][3] + mesh], limit)] if kind == 8 else [128] * 4
                data.append(struct.pack("<5f4B3f4B4f", x / 16, y / 16, z / 16, u / 4096, t / 4096, *color,
                                        nx / 4096, ny / 4096, nz / 4096, *used, *weights))
        assert len(bones) <= (1 if self.program == SCENE else 22), "too many bones"
        strip, indices = [], []
        for at in (i for a in range(start, end) for i in vu[a]):
            strip.append((at & 0x7FFF) - first >> 2)
            if not at & 0x8000 and len(set(strip[-3:])) == 3:      # the game submits empty triangles
                indices += strip[-3:]
        if indices:
            base = self.vertices.add(b"".join(data), len(data[0]))
            self.emit(self.program, bones, [base + i for i in indices], {d[23] for d in data}, self.light, self.uv)

    def emit(self, program, bones, indices, alphas, light, uv):
        r, texture = self.reg, 0
        depth, tested = r[0x47] >> 17 & 3, r[0x47] & 0xF == 0xD
        assert r[0] & 0x640 == 0x40 and r[0x42] == 0x44 and depth in (1, 2), "unsupported GS state"
        if program != SHADOW:
            texture, texels = self.texture(r)
            alphas = alphas | texels
            program += tested and depth == 2 and 0 in alphas       # without depth testing, which pixels write depth does not matter
        fog = (self.view[7] / 256, self.view[3] / 256) if r[0] & 0x20 else (1.0, 0.0)
        state = (program, texture, program == SHADOW or min(alphas) < 128, depth == 2, self.bones.add(b"".join(bones), 64), len(bones),
                 self.params.add(struct.pack("<64f", *light), 256), *fog, *uv)
        first = self.indices.add(struct.pack(f"<{len(indices)}H", *indices), 2)
        if self.draws and self.draws[-1][0] == state and sum(self.draws[-1][1:]) == first:
            self.draws[-1][2] += len(indices)
        else:
            self.draws.append([state, first, len(indices)])


if len(sys.argv) not in (3, 4):
    raise SystemExit(__doc__)
p = run(sys.argv[1], Scene(member(sys.argv[1], "GS.bin")[-84 - (4 << 20):-84]), int((*sys.argv, 1)[3]))
sx, sy, _, _, _, _, _, _, depth, near = p.view
gray = [(p.reg[0x3D] >> s & 255) / 255 for s in (0, 8, 16)]
p.indices.add(b"\0\0" * (p.indices.size // 2 % 2), 2)
draws = b"".join(struct.pack("<7I6f2I", *state, first, count) for state, first, count in p.draws)
body = b"".join([draws, *p.bones, *p.params, *p.vertices, *p.indices] + [struct.pack("<3I", w, h, clamp) + data for w, h, clamp, data in p.images])
counts = len(p.images), len(p.draws), p.bones.size // 64, p.params.size // 256, p.vertices.size // 56, p.indices.size // 2
ntsc = p.reg[0x18] == NTSC_XYOFFSET
header = struct.pack("<4s7I7f", b"PES3" if ntsc else b"PES2", 60 + 4 * ntsc + len(body), *counts,
                     sx / 256, sy / (224 if ntsc else 256), depth, near, *gray)
if ntsc: header += struct.pack("<I", 448)
with open(sys.argv[2], "wb") as f:
    f.write(header + body)
print("{} textures, {} batches, {} bones, {} light sets, {} vertices and {} indices:".format(*counts), f"{len(header) + len(body):,} bytes")
