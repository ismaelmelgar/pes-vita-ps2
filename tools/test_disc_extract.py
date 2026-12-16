#!/usr/bin/env python3
"""Exercise disc identification and extraction with small synthetic ISO 9660 images; no game data required."""
import contextlib
import hashlib
import io
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

import disc_extract as disc


class DiscExtractTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.iso = self.root / "disc.iso"
        self.out = self.root / "out"
        self.elf = b"synthetic executable"
        self.files = {"SYSTEM.CNF": b"BOOT2 = cdrom0:\\SLES_543.62;1\r\nVMODE = PAL\r\n",
                      "SLES_543.62": self.elf, "OVER.AFS": b"different overlay code and data",
                      "S_SOUND.AFS": b"synthetic audio"}
        for game in ("pes6", "pes5"):
            mock = patch.dict(disc.GAMES[game], sha=hashlib.sha256(self.elf).hexdigest())
            mock.start()
            self.addCleanup(mock.stop)

    def image(self, volume="PES6"):
        image = bytearray(32 * 2048)
        image[16 * 2048:16 * 2048 + 7] = b"\x01CD001\x01"
        image[16 * 2048 + 40:16 * 2048 + 72] = volume.encode().ljust(32, b" ")
        struct.pack_into("<I", image, 16 * 2048 + 158, 20)
        struct.pack_into("<I", image, 16 * 2048 + 166, 2048)
        at = 20 * 2048
        for lsn, (name, data) in enumerate(self.files.items(), 21):
            name = (name + ";1").encode()
            length = (33 + len(name) + 1) & ~1
            image[at], image[at + 32] = length, len(name)
            image[at + 33:at + 33 + len(name)] = name
            struct.pack_into("<I", image, at + 2, lsn)
            struct.pack_into("<I", image, at + 10, len(data))
            image[lsn * 2048:lsn * 2048 + len(data)] = data
            at += length
        self.iso.write_bytes(image)

    def run_extract(self, *extra):
        output = io.StringIO()
        with contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
            status = disc.main(["disc_extract.py", str(self.iso), str(self.out), *extra])
        return status, output.getvalue()

    def test_different_archives_warn_and_extract(self):
        self.image()
        status, output = self.run_extract("s_sound.afs")
        self.assertEqual(status, 0, output)
        self.assertIn("warning: OVER.AFS differs", output)
        self.assertIn("Different overlay code/layout may fail", output)
        self.assertIn("0_TEXT.AFS: missing", output)
        self.assertEqual((self.out / "OVER.AFS").read_bytes(), self.files["OVER.AFS"])
        self.assertEqual((self.out / "S_SOUND.AFS").read_bytes(), self.files["S_SOUND.AFS"])
        self.assertFalse(list(self.out.glob("*.part")))
        # A second disc with the same executable must replace cached overlays.
        self.files["OVER.AFS"] = b"another overlay"
        self.image()
        self.assertEqual(self.run_extract()[0], 0)
        self.assertEqual((self.out / "OVER.AFS").read_bytes(), b"another overlay")

    def test_wrong_executable_refused_before_writing(self):
        self.files["SLES_543.62"] = b"different edition"
        self.image()
        status, output = self.run_extract()
        self.assertEqual(status, 1)
        self.assertIn("differs from the supported executable", output)
        self.assertFalse(self.out.exists())

    def test_missing_executable_refused(self):
        del self.files["SLES_543.62"]
        self.image()
        self.assertEqual(self.run_extract()[0], 1)

    def test_system_cnf_must_boot_correct_game(self):
        self.files["SYSTEM.CNF"] = b"BOOT2 = cdrom0:\\SLUS_000.00;1\nVMODE = PAL\n# SLES_543.62"
        self.image()
        self.assertEqual(self.run_extract()[0], 1)

    def pes5(self):
        self.files = {"SYSTEM.CNF": b"BOOT2 = cdrom0:\\SLES_535.44;1\r\nVER = 1.02\r\nVMODE = PAL\r\n",
                      "SLES_535.44": self.elf, "OVER.AFS": b"pes5 overlays"}
        self.image(volume="")

    def test_pes5_identified_and_extracted(self):
        self.pes5()
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(disc.main(["disc_extract.py", "--identify", str(self.iso)]), 0)
        self.assertEqual(output.getvalue(), "pes5\n")
        status, output = self.run_extract()
        self.assertEqual(status, 0, output)
        self.assertNotIn("volume name", output)
        self.assertEqual((self.out / "SLES_535.44").read_bytes(), self.elf)

    def test_pes5_patched_executable_refused(self):
        self.pes5()
        self.files["SLES_535.44"] = b"fan-patched edition"
        self.image(volume="")
        output = io.StringIO()
        with contextlib.redirect_stderr(output):
            self.assertEqual(disc.main(["disc_extract.py", "--identify", str(self.iso)]), 1)
        self.assertIn("SLES_535.44 differs from the supported executable", output.getvalue())
        self.assertIn("Pro Evolution Soccer 5 PAL (SLES-53544)", output.getvalue())

    def test_changed_volume_warns(self):
        self.image(volume="REMASTERED")
        status, output = self.run_extract()
        self.assertEqual(status, 0)
        self.assertIn("volume name 'REMASTERED'", output)

    def test_extra_file_cannot_escape_output_folder(self):
        self.image()
        self.assertEqual(self.run_extract("../OVER.AFS")[0], 1)
        self.assertFalse(self.out.exists())

    def test_truncated_iso_refused(self):
        self.image()
        self.iso.write_bytes(self.iso.read_bytes()[:20 * 2048 + 20])
        with self.assertRaisesRegex(ValueError, "truncated"):
            self.run_extract()

    def test_malformed_root_refused(self):
        self.image()
        image = bytearray(self.iso.read_bytes())
        image[20 * 2048] = 1
        self.iso.write_bytes(image)
        with self.assertRaisesRegex(ValueError, "malformed root"):
            self.run_extract()


if __name__ == "__main__":
    unittest.main()
