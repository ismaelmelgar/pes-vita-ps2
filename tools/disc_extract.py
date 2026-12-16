#!/usr/bin/env python3
"""Check that an ISO is a supported original disc and extract what the translator reads.

usage: disc_extract.py DISC.iso [OUTDIR [FILE ...]]   (default OUTDIR: disc/, ignored by Git)
       disc_extract.py --identify DISC.iso            (prints pes6 or pes5 after the same checks, extracts nothing)
Supported: Pro Evolution Soccer 6 PAL (SLES-54362) and Pro Evolution Soccer 5 PAL (SLES-53544), original discs only.
Reads the ISO only. Identifies the game by SYSTEM.CNF and the SHA-256 of its executable; checks the volume name too.
OVER.AFS is compared with the development dump, which may be modified: differences warn but do not reject a retail
dump. Sound/text archives are checked by size only. Matching the executable does not guarantee overlay compatibility.
Extracts the executable and OVER.AFS, skipping files already extracted with the same content, and any other root FILE
named (e.g. S_SOUND.AFS 0_SOUND.AFS for vita/audio). Exit status 1 on refusal.
"""
import hashlib, re, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Per game: executable and its SHA-256, volume name (None: not checked), OVER.AFS SHA-256 of the development dump (PES6's
# is dated 2018: not a retail-disc fingerprint) and sound/text archive sizes.
GAMES = {
    "pes6": dict(title="Pro Evolution Soccer 6 PAL (SLES-54362)", exe="SLES_543.62",
                 sha="764abd5cbafa81c0620a7d8a2a1696976b06338e0e113db98644fdf6cc1ca2f9", volume="PES6",
                 over="c7d34222fad97153d2ca7bb699f16c2df36146561a4c6e329860da43ee23b8e2",
                 sizes={"0_TEXT.AFS": 429410304, "S_TEXT.AFS": 24770560, "0_SOUND.AFS": 569624576, "S_SOUND.AFS": 420216832}),
    "pes5": dict(title="Pro Evolution Soccer 5 PAL (SLES-53544)", exe="SLES_535.44",
                 sha="5c2be4d40891379fd33094ea212f18e645fa6f796c75a8b4bc2f2a6ef87e95ab", volume=None,
                 over="b7c76796c2eb9c5497d5b19e7420ffd83a49f056bb2a22fb5b74903b1e1fafa2", sizes={}),
}


class Iso:
    def __init__(self, path):
        self.f = open(path, "rb")
        try:
            self.size = self.f.seek(0, 2)
            pvd = self.read(16 * 2048, 2048)
            self.ok = pvd[:7] == b"\x01CD001\x01"
            self.volume = pvd[40:72].decode("ascii", "replace").strip()
            self.files = self.root(*struct.unpack_from("<I", pvd, 158), *struct.unpack_from("<I", pvd, 166)) if self.ok else {}
        except Exception:
            self.f.close()
            raise

    def read(self, offset, size):
        if offset < 0 or size < 0 or offset + size > self.size:
            raise ValueError("the ISO is truncated (a file runs past its end); dump the disc again")
        self.f.seek(offset)
        data = self.f.read(size)
        if len(data) != size:
            raise ValueError("the ISO is truncated (a file runs past its end); dump the disc again")
        return data

    def root(self, lsn, size):
        """{NAME: (sector, size)} of the ISO 9660 root directory."""
        data, out, i = self.read(lsn * 2048, size), {}, 0
        while i < len(data):
            n = data[i]
            if n == 0:   # records never cross a sector: skip to the next one
                i = (i // 2048 + 1) * 2048
                continue
            if n < 34 or i + n > len(data) or data[i + 32] > n - 33:
                raise ValueError("the ISO has a malformed root directory; dump the disc again")
            name = data[i + 33:i + 33 + data[i + 32]].decode("ascii", "replace").split(";")[0].upper()
            if name not in ("\x00", "\x01") and not data[i + 25] & 2:
                out[name] = struct.unpack_from("<I", data, i + 2)[0], struct.unpack_from("<I", data, i + 10)[0]
            i += n
        return out

    def file(self, name):
        lsn, size = self.files[name]
        return self.read(lsn * 2048, size)


def refuse(why):
    print(f"error: {why}\nThis is not a supported disc: {GAMES['pes6']['title']} or {GAMES['pes5']['title']}, original\n"
          "discs only. Other regions and editions cannot work: the translated code and every address in it belong to\n"
          "those discs. To play a patched ISO, build from the original disc and copy the patched ISO to the Vita.",
          file=sys.stderr)
    return 1


def identify(iso, name):
    """(game key, executable bytes) of a supported disc, or (None, why)."""
    if not iso.ok:
        return None, f"{name} is not an ISO 9660 image (a .bin/.cue, .chd or compressed dump will not work)."
    cnf = iso.file("SYSTEM.CNF").decode("ascii", "replace") if "SYSTEM.CNF" in iso.files else ""
    for key, g in GAMES.items():
        if re.search(r"(?im)^BOOT2\s*=\s*cdrom0:\\%s;1\s*$" % re.escape(g["exe"]), cnf):
            break
    else:
        return None, "SYSTEM.CNF does not boot a supported executable."
    if not re.search(r"(?im)^VMODE\s*=\s*PAL\s*$", cnf):
        return None, f"SYSTEM.CNF does not boot {g['exe']} in PAL mode."
    if g["exe"] not in iso.files:
        return None, f"{g['exe']} is missing."
    elf = iso.file(g["exe"])
    if hashlib.sha256(elf).hexdigest() != g["sha"]:
        return None, f"{g['exe']} differs from the supported executable (SHA-256 {hashlib.sha256(elf).hexdigest()})."
    return key, elf


def main(argv):
    if argv[1:2] == ["--identify"]:
        argv = argv[1:]
        if len(argv) != 2:
            print(__doc__.strip(), file=sys.stderr)
            return 2
    elif len(argv) < 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    iso = Iso(argv[1])
    try:
        if argv[0] == "--identify":
            key, elf = identify(iso, argv[1])
            if key is None:
                return refuse(elf)
            print(key)
            return 0
        return extract(iso, argv)
    finally:
        iso.f.close()


def extract(iso, argv):
    outdir = Path(argv[2]) if len(argv) > 2 else ROOT / "disc"
    key, elf = identify(iso, argv[1])
    if key is None:
        return refuse(elf)
    g = GAMES[key]
    if "OVER.AFS" not in iso.files:
        print("error: OVER.AFS is missing; the translator needs its overlays", file=sys.stderr)
        return 1
    afs = iso.file("OVER.AFS")
    warnings = []
    if g["volume"] is not None and iso.volume != g["volume"]:
        warnings.append(f"volume name {iso.volume!r} instead of {g['volume']!r}")
    if hashlib.sha256(afs).hexdigest() != g["over"]:
        warnings.append("OVER.AFS differs from the development dump (not a verified retail reference)")
    for name, size in g["sizes"].items():
        got = iso.files.get(name, (0, None))[1]
        if got != size:
            warnings.append(f"{name}: " + (f"{got:,} bytes instead of {size:,}" if got is not None else "missing"))
    for w in warnings:
        print(f"warning: {w}")
    if warnings:
        print(f"warning: {g['exe']} matches; continuing with your own archives. Overlay addresses and native hooks\n"
              "         assume the supported game layout. Different overlay code/layout may fail to build or run;\n"
              "         different assets may behave differently. No retail OVER.AFS has been independently verified.")
    extra = [name.upper() for name in argv[3:]]
    for name in extra:
        if name not in iso.files or Path(name).name != name or "\\" in name:
            print(f"error: {name} is not a file in the ISO's root folder", file=sys.stderr)
            return 1
    outdir.mkdir(parents=True, exist_ok=True)
    for name, data in ((g["exe"], elf), ("OVER.AFS", afs)):
        dest = outdir / name
        if not dest.is_file() or dest.read_bytes() != data:
            tmp = dest.with_name(name + ".part")
            tmp.write_bytes(data)
            tmp.replace(dest)
    for name in extra:
        lsn, size = iso.files[name]
        tmp = outdir / (name + ".part")
        try:
            with open(tmp, "wb") as out:
                for at in range(0, size, 1 << 24):
                    out.write(iso.read(lsn * 2048 + at, min(1 << 24, size - at)))
            tmp.replace(outdir / name)
        finally:
            tmp.unlink(missing_ok=True)
    print(f"disc: verified {Path(argv[1]).name}, extracted {', '.join([g['exe'], 'OVER.AFS', *extra])} to {outdir}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except (OSError, ValueError, struct.error) as error:
        print(f"error: {error}", file=sys.stderr)
        sys.exit(1)
