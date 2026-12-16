#!/usr/bin/env python3
"""Check Vita3K log classification, input isolation and owned-process cleanup."""
import argparse
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

import vita3k as V


class BenchTests(unittest.TestCase):
    def test_guest_progress_and_trap(self):
        state = V.analyze("scene 8 lap 4368\ndraw 4500 scene 8: 10 submissions\n"
                          "Pacing: 12.5 frames per second; 4500 game frames\n"
                          "STOP: invalid target at 00900000\n", "FPS: 19.0\n")
        self.assertEqual(state["scenes_reached"], [8])
        self.assertEqual(state["max_frames_reported"], 4500)
        self.assertEqual(state["reported_fps"], 12.5)
        self.assertEqual(state["emulator_reported_fps"], 19.0)
        self.assertEqual(len(state["guest_traps"]), 1)
        self.assertEqual(V.analyze("150 frames: 50.0 frames per second", "")["reported_fps"], 50.0)

    def test_missing_shader_is_distinct_from_ignored_firmware(self):
        log = "Missing file at kd/sysmodule.skprx (target path: os0:kd/sysmodule.skprx)\n"
        log += "Failed to load preloaded module. Ignoring this error.\n"
        self.assertFalse(V.analyze("", log)["missing_shader_compiler"])
        log += "Missing file at data/libshacccg.suprx (target path: ur0:/data/libshacccg.suprx)\n"
        self.assertFalse(V.analyze("", log)["missing_shader_compiler"])
        log += "Missing file at data/external/libshacccg.suprx (target path: ur0:data/external/libshacccg.suprx)\n"
        state = V.analyze("", log)
        self.assertEqual(state["startup_stage"], "shader_compiler_initialization")
        self.assertEqual(len(state["missing_shader_compiler"]), 2)

    def test_archive_path_traversal_is_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            package = Path(tmp) / "bad.vpk"
            with zipfile.ZipFile(package, "w") as z:
                z.writestr("../../outside", b"synthetic")
            with self.assertRaisesRegex(ValueError, "unsafe archive"):
                V.vpk_info(package)

    def test_owned_rejects_external_symlink(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bench, other = root / "bench", root / "other"
            bench.mkdir()
            other.mkdir()
            (bench / "fs").symlink_to(other, target_is_directory=True)
            with self.assertRaisesRegex(ValueError, "escapes"):
                V.owned(bench / "fs/output", bench)

    def test_portable_config_supports_unicode_and_rejects_duplicate_pref(self):
        with tempfile.TemporaryDirectory() as tmp:
            bench = Path(tmp).resolve() / "bench é"
            exe = bench / "app/Vita3K.app/Contents/MacOS/Vita3K"
            exe.parent.mkdir(parents=True)
            exe.write_bytes(b"synthetic existing app")
            _, config, fs = V.bootstrap(bench, Path(tmp) / "missing.app")
            self.assertEqual(json.loads(config.read_text().splitlines()[0].split(": ", 1)[1]), str(fs))
            config.write_text(config.read_text() + "pref-path: /outside\n")
            with self.assertRaisesRegex(ValueError, "pref-path"):
                V.bootstrap(bench, Path(tmp) / "missing.app")

    def test_memory_card_is_an_independent_copy(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source, bench = root / "input", root / "bench"
            source.mkdir()
            bench.mkdir()
            (source / "save").write_bytes(b"original offline snapshot")
            target = bench / "mc0"
            hashes = V.copy_card(source, target, bench)
            (target / "save").write_bytes(b"guest changes")
            self.assertEqual((source / "save").read_bytes(), b"original offline snapshot")
            self.assertEqual(hashes["save"], V.sha256(source / "save"))

    def test_process_cleanup_does_not_stop_an_unrelated_process(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(20)"])
        other = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(20)"])
        try:
            V.stop(child)
            self.assertIsNotNone(child.poll())
            self.assertIsNone(other.poll())
        finally:
            V.stop(child)
            V.stop(other)

    def test_timeout_creates_failure_report_and_reaps_child(self):
        with tempfile.TemporaryDirectory() as tmp:
            bench = Path(tmp).resolve()
            fs = bench / "app/portable/fs"
            fs.mkdir(parents=True)
            config = bench / "app/portable/config.yml"
            config.write_text("pref-path: " + str(fs) + "\n")
            script = bench / "fake-emulator"
            script.write_text(f"#!{sys.executable}\nimport sys,time\n"
                              "if '--version' in sys.argv: print('fixture'); sys.exit(0)\n"
                              "time.sleep(20)\n")
            script.chmod(0o755)
            package, iso = bench / "fixture.vpk", bench / "fixture.iso"
            package.write_bytes(b"fixture package; installation is not reached")
            iso.write_bytes(bytes(16 * 2048 + 1) + b"CD001")
            run = bench / "runs/timeout"
            run.mkdir(parents=True)
            args = argparse.Namespace(vpk=package, iso=iso, live_dir=None, card_dir=None,
                                      debug=None, shader_compiler=None, timeout=0.1,
                                      min_frames=150, expect_scene=None)
            info = dict(app="boot", title_id="PESV00005", eboot_sha256="not installed",
                        vpk_sha256=V.sha256(package))
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(V.smoke(args, bench, script, config, fs, info, run), 1)
            result = json.loads((run / "result.json").read_text())
            self.assertEqual(result["stop_reason"], "timeout")
            self.assertEqual(result["outcome"], "failed")
            self.assertIsNotNone(result["emulator_returncode"])


if __name__ == "__main__":
    unittest.main()
