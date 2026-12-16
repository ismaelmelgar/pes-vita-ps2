#!/usr/bin/env python3
"""Read sound files without extracting the disc: list an AFS and decode entries to WAV.

usage: audio_afs.py ISO AFS                      format summary and entry list
     audio_afs.py ISO AFS N [N ...] -o DIR     decode those entries to DIR/AFS_N.wav (ADX or VAG)
     audio_afs.py --test                       decoder self-test

Formats follow public specifications: CRI ADX (0x8000 header, 4-bit ADPCM with a
high-pass predictor) and Sony VAG / PS-ADPCM (16-byte frames, five filters). The disc is read-only.
"""
import argparse, collections, math, struct, sys, wave
from pathlib import Path

sys.path.append(str(Path(__file__).resolve().parent.parent / "research/pes6decomp/tools"))
from iso_extract import root_entries, SECTOR


class Afs:
    def __init__(self, iso, name):
        self.f = open(iso, "rb")
        e = next((e for e in root_entries(self.f) if e["name"].upper() == name.upper()), None)
        if e is None:
            raise SystemExit(f"{name}: not on the disc")
        self.base, self.size = e["lba"] * SECTOR, e["size"]
        magic, count = struct.unpack("<4sI", self.read(0, 8))
        if magic != b"AFS\0":
            raise SystemExit(f"{name}: not an AFS")
        self.entries = list(struct.iter_unpack("<II", self.read(8, count * 8)))
        names_off, names_size = struct.unpack("<II", self.read(8 + count * 8, 8))
        if names_off == 0:   # some AFS files store the pointer just before the first entry
            names_off, names_size = struct.unpack("<II", self.read(self.entries[0][0] - 8, 8))
        end = max(o + s for o, s in self.entries)
        valid = end <= names_off and names_off + names_size <= self.size and names_size >= count * 48
        raw = self.read(names_off, count * 48) if valid else b""
        self.names = [raw[i * 48:i * 48 + 32].split(b"\0")[0].decode("latin-1") for i in range(count)] if raw \
            else [""] * count

    def read(self, off, n):
        assert 0 <= off and off + n <= self.size, "outside the AFS"
        self.f.seek(self.base + off)
        return self.f.read(n)

    def entry(self, i):
        off, size = self.entries[i]
        return self.read(off, size)


def kind(head):
    if head[:4] == b"VAGp":
        return "VAG"
    if head[:2] == b"\x80\x00":
        off = struct.unpack_from(">H", head, 2)[0]
        if head[off - 2:off + 4] == b"(c)CRI":
            return {3: "ADX", 4: "ADX-exp", 0x10: "AHX", 0x11: "AHX"}.get(head[4], f"ADX-enc{head[4]}")
    if head[:4] == b"AFS\0":
        return "AFS"
    if head[:4] == b"aPDT":
        return "aPDT"
    return "?" + head[:4].hex()


# ---- ADX ---------------------------------------------------------------------------------------------

def adx_info(data):
    off, enc, block, bits, ch, rate, total, cutoff, ver, flags = struct.unpack_from(">HBBBBIIHBB", data, 2)
    return dict(data_off=off + 4, enc=enc, block=block, bits=bits, channels=ch, rate=rate, samples=total,
                cutoff=cutoff, version=ver, encrypted=bool(flags & 8))


def adx_decode(data):
    """Standard ADX (encoding 3, 18-byte blocks, 4 bits). Return (channels, rate, pcm16)."""
    h = adx_info(data)
    if h["enc"] != 3 or h["bits"] != 4 or h["encrypted"]:
        raise ValueError(f"Nonstandard ADX: {h}")
    a = math.sqrt(2) - math.cos(2 * math.pi * h["cutoff"] / h["rate"])
    b = math.sqrt(2) - 1
    c = (a - math.sqrt((a + b) * (a - b))) / b
    k1, k2 = int(c * 8192), int(c * c * -4096)
    ch, bs, per = h["channels"], h["block"], (h["block"] - 2) * 2
    hist = [[0, 0] for _ in range(ch)]
    out = [[] for _ in range(ch)]
    pos, left = h["data_off"], h["samples"]
    while left > 0 and pos + bs * ch <= len(data):
        for c_ in range(ch):
            blk = data[pos + c_ * bs:pos + (c_ + 1) * bs]
            scale = struct.unpack_from(">H", blk)[0]
            if scale & 0x8000:   # end block
                left = 0
                break
            h1, h2 = hist[c_]
            o = out[c_]
            for i in range(min(per, left)):
                n = (blk[2 + i // 2] >> (0 if i & 1 else 4)) & 15
                n -= 16 if n & 8 else 0
                s = max(-32768, min(32767, n * scale + ((k1 * h1 + k2 * h2) >> 12)))
                o.append(s)
                h1, h2 = s, h1
            hist[c_] = [h1, h2]
        pos += bs * ch
        left -= per
    return ch, h["rate"], out


# ---- VAG / PS-ADPCM ----------------------------------------------------------------------------------

FILTERS = ((0, 0), (60, 0), (115, -52), (98, -55), (122, -60))


def psx_decode(data, stop_at_end=True):
    """Mono PS-ADPCM: 16-byte frames (filter and shift, flags, 28 4-bit samples)."""
    out, h1, h2 = [], 0, 0
    for p in range(0, len(data) - 15, 16):
        shift, filt, flags = data[p] & 15, min(data[p] >> 4, 4), data[p + 1]
        f0, f1 = FILTERS[filt]
        for i in range(28):
            n = (data[p + 2 + i // 2] >> (4 if i & 1 else 0)) & 15
            n = (n - 16 if n & 8 else n) << 12 >> shift if shift <= 12 else 0
            s = max(-32768, min(32767, n + ((h1 * f0 + h2 * f1) >> 6)))
            out.append(s)
            h1, h2 = s, h1
        if stop_at_end and flags & 1 and p:   # sample end (with or without looping)
            break
    return out


def vag_decode(data):
    size, rate = struct.unpack_from(">II", data, 0x0C)
    return 1, rate, [psx_decode(data[0x30:0x30 + size])]


def pdt_samples(data):
    """Konami aPDT bank: after a 0x80-byte header, consecutive PS-ADPCM samples ending with the
    end flag. Shortcut: ignore the effects table (rate, loops); split by flags, assuming 24 kHz."""
    out, start = [], 0x80
    for p in range(0x80, len(data) - 15, 16):
        if data[p + 1] & 1:
            pcm = psx_decode(data[start:p + 16], False)
            if any(pcm):
                out.append(pcm)
            start = p + 16
    return out


def write_wav(path, ch, rate, chans):
    n = min(len(c) for c in chans)
    pcm = bytearray()
    for i in range(n):
        for c in chans:
            pcm += struct.pack("<h", c[i])
    with wave.open(str(path), "wb") as w:
        w.setnchannels(ch)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(pcm))
    return n


def self_test():
    # PS-ADPCM: filter 0, shift 12 -> the sample is the nibble itself; low nibble first.
    frame = bytes([0x0C, 0x01, 0x21]) + bytes(13)
    assert psx_decode(frame, False)[:3] == [1, 2, 0], psx_decode(frame, False)[:3]
    # ADX: one mono block with scale 1; the first sample has no prediction (zero history).
    head = bytearray(b"\x80\x00\x00\x1c\x03\x12\x04\x01" + struct.pack(">IIH", 22050, 32, 500) + b"\x04\x00")
    head += bytes(0x1a - len(head)) + b"(c)CRI"
    blk = b"\x00\x01" + bytes([0x7F]) + bytes(15)
    _, rate, (pcm,) = adx_decode(bytes(head) + blk + b"\x80\x01" + bytes(16))
    assert rate == 22050 and pcm[0] == 7 and len(pcm) == 32, (rate, pcm[:2], len(pcm))
    print("ok")


def main():
    if "--test" in sys.argv:
        return self_test()
    ap = argparse.ArgumentParser()
    ap.add_argument("iso")
    ap.add_argument("afs")
    ap.add_argument("entries", nargs="*", type=int)
    ap.add_argument("-o", "--out", default="build/audio")
    ap.add_argument("--list", action="store_true", help="list all entries")
    args = ap.parse_args()
    afs = Afs(args.iso, args.afs)
    if not args.entries:
        stats = collections.defaultdict(lambda: [0, 0, collections.Counter(), collections.Counter(), 0.0])
        for i, (off, size) in enumerate(afs.entries):
            head = afs.read(off, min(size, 0x1000)) if size else b""
            k = kind(head) if size else "empty"
            s = stats[k]
            s[0], s[1] = s[0] + 1, s[1] + size
            info = ""
            if k.startswith(("ADX", "AHX")):
                h = adx_info(head)
                s[2][(h["channels"], h["rate"])] += 1
                s[4] += h["samples"] / h["rate"]
                info = f"{h['channels']}ch {h['rate']} Hz {h['samples'] / h['rate']:.1f} s"
            elif k == "VAG":
                info = f"{struct.unpack_from('>I', head, 0x10)[0]} Hz"
            if args.list:
                print(f"{i:5} {afs.names[i]:24} {off:#11x} {size:10} {k:8} {info}")
        print(f"{args.afs}: {len(afs.entries)} entries, {afs.size / 2**20:.1f} MiB")
        for k, (n, size, fmts, _, secs) in sorted(stats.items(), key=lambda x: -x[1][1]):
            extra = f", {secs / 60:.0f} min, " + ", ".join(f"{c}ch/{r} Hz x{v}" for (c, r), v in fmts.most_common(4)) \
                if secs else ""
            print(f"  {k:9} {n:5} entries {size / 2**20:8.1f} MiB{extra}")
        return
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for i in args.entries:
        data = afs.entry(i)
        k = kind(data[:0x1000])
        if k == "aPDT":
            samples = pdt_samples(data)
            print(f"{i}: aPDT with {len(samples)} samples; writing the longest")
            data, k = None, "aPDT"
            ch, rate, chans = 1, 24000, [max(samples, key=len)]
        else:
            ch, rate, chans = adx_decode(data) if k == "ADX" else vag_decode(data) if k == "VAG" else (0, 0, None)
        if chans is None:
            print(f"{i}: format {k}, skipping decoding")
            continue
        dest = out / f"{Path(args.afs).stem}_{i}.wav"
        n = write_wav(dest, ch, rate, chans)
        print(f"{i}: {k} {ch}ch {rate} Hz {n / rate:.2f} s -> {dest}")


if __name__ == "__main__":
    main()
