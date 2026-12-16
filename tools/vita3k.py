#!/usr/bin/env python3
"""Install and smoke-test a PES6 VPK in an isolated portable Vita3K on macOS.

Exit codes: 0 smoke checkpoint reached, 1 crash/trap/no checkpoint, 2 setup or
missing dependency. No firmware is downloaded; emulator FPS is diagnostic only.
"""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import struct
import subprocess
import sys
import time
import zipfile

ROOT = Path(__file__).resolve().parent.parent
TITLE_IDS = {"PESV00005": "boot", "PESV00003": "live"}
SNAPSHOTS = {"ram.bin": ("live-ram.bin", 32 << 20),
             "spr.bin": ("live-spr.bin", 0x4000), "vram.bin": ("live-vram.bin", 4 << 20)}


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def owned(path, bench):
    """Check every writable destination, including existing symlink ancestors."""
    if not path.resolve().is_relative_to(bench.resolve()):
        raise ValueError(f"destination escapes the private bench: {path}")
    return path


def environment(bench):
    home = owned(bench / "home", bench)
    tmp = owned(bench / "tmp", bench)
    home.mkdir(exist_ok=True)
    tmp.mkdir(exist_ok=True)
    return {**os.environ, "HOME": str(home), "CFFIXED_USER_HOME": str(home),
            "XDG_CONFIG_HOME": str(home / ".config"), "XDG_CACHE_HOME": str(home / ".cache"),
            "TMPDIR": str(tmp)}


def bootstrap(bench, source):
    app = owned(bench / "app/Vita3K.app", bench)
    exe = owned(app / "Contents/MacOS/Vita3K", bench)
    portable = owned(bench / "app/portable", bench)
    fs = owned(portable / "fs", bench)
    config = owned(portable / "config.yml", bench)
    if not app.exists():
        if not source.is_dir() or source.suffix != ".app":
            raise ValueError(f"source app bundle is missing: {source}; supply --source-app")
        source_exe = source / "Contents/MacOS/Vita3K"
        digest = sha256(source_exe)
        app.parent.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source, app, symlinks=True)
        if sha256(exe) != digest:
            raise ValueError("copied emulator executable failed SHA-256 verification")
        (bench / "emulator-source.json").write_text(json.dumps({
            "source": str(source.resolve()), "executable_sha256": digest,
            "method": "Local app bundle copy; no firmware or other installation data copied."
        }, indent=2) + "\n")
    if not exe.is_file() or exe.is_symlink():
        raise ValueError(f"private emulator executable is missing or is a symlink: {exe}")
    origin = owned(bench / "emulator-source.json", bench)
    source_exe = source / "Contents/MacOS/Vita3K"
    if not origin.exists() and source_exe.is_file() and sha256(source_exe) == sha256(exe):
        origin.write_text(json.dumps({"source": str(source.resolve()),
                                     "executable_sha256": sha256(exe),
                                     "method": "Existing private copy verified against the read-only source app."}, indent=2) + "\n")
    portable.mkdir(parents=True, exist_ok=True)
    fs.mkdir(exist_ok=True)
    if not config.exists():
        config.write_text(f"pref-path: {json.dumps(str(fs))}\nbackend-renderer: Vulkan\nlog-level: 2\n")
    prefs = re.findall(r"^pref-path:\s*(.*?)\s*$", config.read_text(), re.M)
    value = prefs[0] if len(prefs) == 1 else ""
    pref = json.loads(value) if value.startswith('"') else value.strip("'")
    if len(prefs) != 1 or Path(pref).resolve() != fs.resolve():
        raise ValueError("portable config pref-path must point to this bench's app/portable/fs")
    return exe, config, fs


def vpk_info(path):
    with zipfile.ZipFile(path) as archive:
        for item in archive.infolist():
            p = PurePosixPath(item.filename)
            if p.is_absolute() or ".." in p.parts or "\\" in item.filename:
                raise ValueError(f"unsafe archive path: {item.filename}")
            if (item.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError(f"archive symlink is not allowed: {item.filename}")
        if archive.testzip():
            raise ValueError("VPK CRC verification failed")
        sfo = archive.read("sce_sys/param.sfo")
        magic, _, keys, values, count = struct.unpack_from("<5I", sfo)
        if magic != 0x46535000:
            raise ValueError("invalid param.sfo")
        fields = {}
        for i in range(count):
            key, fmt, size, _, offset = struct.unpack_from("<HHIII", sfo, 20 + i * 16)
            name = sfo[keys + key:].split(b"\0", 1)[0].decode()
            if fmt == 0x204:
                fields[name] = sfo[values + offset:values + offset + size].rstrip(b"\0").decode()
        title = fields.get("TITLE_ID")
        if title not in TITLE_IDS:
            raise ValueError(f"expected a PES6 boot/live VPK; found title ID {title!r}")
        return {"title_id": title, "app": TITLE_IDS[title], "title": fields.get("TITLE"),
                "vpk_sha256": sha256(path), "eboot_sha256": hashlib.sha256(archive.read("eboot.bin")).hexdigest()}


def copy_card(source, target, bench):
    owned(target, bench)
    if target.is_symlink():
        raise ValueError("the emulated memory card must be a real private directory")
    if source and source.exists():
        if source.resolve().is_relative_to(target.resolve()) or target.resolve().is_relative_to(source.resolve()):
            raise ValueError("the card input must be an independent offline snapshot")
        if not source.is_dir() or any(p.is_symlink() for p in source.rglob("*")):
            raise ValueError("card input must be a directory without symlinks")
    elif source:
        raise ValueError(f"card snapshot not found: {source}")
    if target.exists():
        shutil.rmtree(target)
    if source:
        shutil.copytree(source, target)
    else:
        target.mkdir()
    return {str(p.relative_to(target)): sha256(p) for p in sorted(target.rglob("*")) if p.is_file()}


def prepare(args, bench, fs, run, info):
    owned(fs / "ux0/app" / info["title_id"], bench)
    for path in fs.rglob("*"):
        if path.is_symlink() and path != fs / "ux0/data/pes6vita/pes6.iso":
            owned(path, bench)
    data = owned(fs / "ux0/data/pes6vita", bench)
    data.mkdir(parents=True, exist_ok=True)
    iso = args.iso.resolve(strict=True)
    if not iso.is_file():
        raise ValueError(f"ISO input is not a file: {iso}")
    with iso.open("rb") as stream:
        stream.seek(16 * 2048 + 1)
        if stream.read(5) != b"CD001":
            raise ValueError(f"ISO input has no ISO 9660 volume descriptor: {iso}")
    dest = data / "pes6.iso"
    # This one read-only input link intentionally points outside the private FS.
    if dest.exists() or dest.is_symlink():
        if not dest.is_symlink():
            raise ValueError(f"refusing to overwrite an existing ISO copy: {dest}")
        dest.unlink()
    dest.symlink_to(iso)
    inputs = {"iso": str(iso), "iso_bytes": iso.stat().st_size, "iso_read_only_input": True}
    if info["app"] == "live":
        inputs["snapshots"] = {}
        for name, (output, size) in SNAPSHOTS.items():
            src = args.live_dir / name
            if not src.is_file():
                src = args.live_dir / output
            if not src.is_file() or src.stat().st_size != size:
                raise ValueError(f"missing or wrong-size live snapshot: {src}; use --live-dir")
            dst = owned(data / output, bench)
            if dst.is_symlink():
                raise ValueError(f"snapshot destination must not be a symlink: {dst}")
            shutil.copy2(src, dst)
            inputs["snapshots"][output] = sha256(dst)
    inputs["card_source"] = str(args.card_dir.resolve()) if args.card_dir else None
    inputs["card_sha256"] = copy_card(args.card_dir, data / "mc0", bench)
    debug = owned(data / "debug.txt", bench)
    if args.debug:
        shutil.copyfile(args.debug, debug)
    else:
        debug.write_text("# Vita3K smoke test; emulator FPS is not a hardware performance measurement.\n")
    inputs["debug_sha256"] = sha256(debug)
    if args.shader_compiler:
        compiler = owned(fs / "ur0/data/external/libshacccg.suprx", bench)
        compiler.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(args.shader_compiler, compiler)
    inputs["shader_compilers"] = {str(path.relative_to(fs)): sha256(path) for path in (
        fs / "ur0/data/libshacccg.suprx", fs / "ur0/data/external/libshacccg.suprx") if path.is_file()}
    for path in (data / "boot.txt", data / "live.txt", data / "perfil.txt",
                 bench / "app/portable/vita3k.log"):
        owned(path, bench)
        if path.exists():
            previous = run / "previous"
            previous.mkdir(exist_ok=True)
            shutil.copy2(path, previous / path.name)
            path.unlink()
    return data, inputs


def read(path):
    return path.read_text(errors="replace") if path.is_file() else ""


def analyze(guest, native):
    scenes = sorted({int(n) for n in re.findall(r"(?:scene)\s+(\d+)", guest, re.I)})
    frames = [int(value) for pair in re.findall(r"(?:draw|frame)\s+(\d+)|(?<![.\d])(\d+)\s+frames", guest, re.I)
              for value in pair if value]
    fps = [float(n) for n in re.findall(r"([\d.]+)\s+(?:frames per second|fps)", guest, re.I)]
    traps = re.findall(r"^.*(?:STOP:|trap:).*$", guest, re.M | re.I)
    missing = list(dict.fromkeys(re.findall(r"Missing file at .*?\(target path: (.*?)\)", native)))
    shader_probes = [p for p in missing if "libshacccg.suprx" in p.lower()]
    expected = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"}
    # shark_init(NULL) normally misses its first path when the external fallback exists.
    both_missing = expected.issubset({path.replace("ur0:/", "ur0:") for path in shader_probes})
    shader_missing = shader_probes if both_missing else []
    fatal = re.findall(r"^.*(?:Unhandled exception|Access violation|SIGSEGV|Segmentation fault|\|C\|).*$", native, re.M | re.I)
    loaded = bool(re.search(r"Main executable [^\n]+ loaded", native))
    emulator_fps = [float(n) for n in re.findall(r"\bFPS:\s*([\d.]+)", native)]
    stage = ("shader_compiler_initialization" if shader_missing else "guest_trap" if traps else
             "EE_scene_execution" if scenes else "frame_reporting" if frames else
             "main_executable_loaded" if loaded else "before_guest_load")
    return {"scenes_reached": scenes, "max_frames_reported": max(frames, default=0),
            "reported_fps": fps[-1] if fps else None, "guest_traps": traps,
            "missing_guest_files": missing, "missing_shader_compiler": shader_missing,
            "shader_probe_misses": shader_probes,
            "emulator_fatal_lines": fatal,
            "firmware_font_warning": "install the firmware font package" in native,
            "main_executable_loaded": loaded, "startup_stage": stage,
            "emulator_reported_fps": emulator_fps[-1] if emulator_fps else None}


def stop(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=3)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait(timeout=3)


def smoke(args, bench, exe, config, fs, info, run):
    package = run / "input.vpk"
    shutil.copy2(args.vpk, package)
    if sha256(package) != info["vpk_sha256"]:
        raise ValueError("VPK changed while preparing the run; retry with a stable package")
    data, inputs = prepare(args, bench, fs, run, info)
    command = [str(exe), "--config-location", str(config), "--load-config", "--keep-config",
               "--console", "--frontend", "sdl", str(package)]
    env = environment(bench)
    version = subprocess.run([str(exe), "--version"], cwd=run, env=env, capture_output=True,
                             text=True, timeout=10, check=True).stdout.strip()
    result = {**info, "vpk_source": str(args.vpk.resolve()), "inputs": inputs, "command": command, "emulator_version": version,
              "emulator_sha256": sha256(exe), "config_sha256": sha256(config),
              "note": "Vita3K diagnostic only; not hardware validation or performance evidence."}
    shutil.copy2(config, run / "config-before.yml")
    native_log = bench / "app/portable/vita3k.log"
    started = time.monotonic()
    with (run / "emulator.log").open("w") as log:
        child = subprocess.Popen(command, cwd=run, env=env, stdout=log, stderr=subprocess.STDOUT,
                                 start_new_session=True)
        result["pid"] = child.pid
        try:
            while True:
                state = analyze(read(data / f"{info['app']}.txt"), read(native_log) + "\n" + read(run / "emulator.log"))
                if state["missing_shader_compiler"]:
                    reason = "missing_dependency"
                elif state["guest_traps"] or state["emulator_fatal_lines"]:
                    reason = "trap_or_crash"
                elif child.poll() is not None:
                    reason = "emulator_exited"
                elif state["max_frames_reported"] >= args.min_frames and (
                        args.expect_scene is None or args.expect_scene in state["scenes_reached"]):
                    reason = "checkpoint_reached"
                elif time.monotonic() - started >= args.timeout:
                    reason = "timeout"
                else:
                    time.sleep(0.25)
                    continue
                break
        except KeyboardInterrupt:
            reason = "interrupted"
        finally:
            stop(child)  # Only the PID created above; never a name-based process kill.
    result.update(seconds=round(time.monotonic() - started, 3), stop_reason=reason,
                  emulator_returncode=child.returncode)
    for path in (data / "boot.txt", data / "live.txt", data / "perfil.txt", native_log):
        if path.is_file():
            shutil.copy2(path, run / path.name)
    result.update(analyze(read(run / f"{info['app']}.txt"), read(run / "vita3k.log") + "\n" + read(run / "emulator.log")))
    shutil.copy2(config, run / "config-after.yml")
    result["config_sha256_after"] = sha256(config)
    installed = owned(fs / "ux0/app" / info["title_id"] / "eboot.bin", bench)
    result["installed_eboot_matches"] = installed.is_file() and sha256(installed) == info["eboot_sha256"]
    checkpoint = result["max_frames_reported"] >= args.min_frames and (
        args.expect_scene is None or args.expect_scene in result["scenes_reached"])
    if result["missing_shader_compiler"]:
        reason = result["stop_reason"] = "missing_dependency"
    passed = (reason == "checkpoint_reached" or (reason == "emulator_exited" and child.returncode == 0))
    passed = passed and checkpoint and result["installed_eboot_matches"] and not (
        result["guest_traps"] or result["emulator_fatal_lines"] or result["missing_shader_compiler"])
    result["outcome"] = "passed" if passed else "blocked" if reason == "missing_dependency" else "failed"
    (run / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps({"outcome": result["outcome"], "title_id": info["title_id"],
                      "startup_stage": result["startup_stage"],
                      "scenes_reached": result["scenes_reached"], "frames": result["max_frames_reported"],
                      "fps_diagnostic_only": result["reported_fps"], "stop_reason": reason,
                      "missing_shader_compiler": result["missing_shader_compiler"], "report": str(run / "result.json")}, indent=2))
    return 0 if passed else 2 if reason == "missing_dependency" else 1


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("vpk", type=Path, help="PES6 boot/live VPK to install and launch")
    p.add_argument("--bench", type=Path, help="Private area (default: main repository build/vita3k)")
    p.add_argument("--source-app", type=Path,
                   help="Read-only source app bundle, copied only on first setup")
    p.add_argument("--iso", type=Path, help="Default: main repository ps2-rom/Pro Evolution Soccer 6 (Europe).iso")
    p.add_argument("--live-dir", type=Path, help="Default: main repository build/live/01")
    p.add_argument("--card-dir", type=Path, help="Offline memory-card snapshot to copy; default is a fresh empty test card")
    p.add_argument("--debug", type=Path, help="Optional debug.txt input to copy")
    p.add_argument("--shader-compiler", type=Path, help="User-provided libshacccg.suprx; never downloaded")
    p.add_argument("--timeout", type=float, default=60)
    p.add_argument("--min-frames", type=int, default=150)
    p.add_argument("--expect-scene", type=int, help="Also require this boot scene to appear in the guest log")
    p.add_argument("--label", help="New report-directory name (default: timestamp and title ID)")
    args = p.parse_args()
    try:
        common = Path(subprocess.check_output(["git", "rev-parse", "--git-common-dir"], cwd=ROOT, text=True).strip())
        repository = (ROOT / common).resolve().parent
        args.bench = args.bench or repository / "build/vita3k"
        args.source_app = args.source_app or repository.parent / "pes6-pc-vita/work/pes6/vita3k/app/Vita3K.app"
        args.iso = args.iso or repository / "ps2-rom/Pro Evolution Soccer 6 (Europe).iso"
        args.live_dir = args.live_dir or repository / "build/live/01"
        bench = args.bench.resolve()
        if not bench.is_relative_to(repository / "build") or bench == repository / "build":
            raise ValueError("the private bench must be below this repository's build directory")
        if args.timeout <= 0 or args.min_frames <= 0:
            raise ValueError("timeout and min-frames must be positive")
        bench.mkdir(parents=True, exist_ok=True)
        with owned(bench / "smoke.lock", bench).open("a") as lock:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                raise ValueError("another run is using this portable bench") from None
            exe, config, fs = bootstrap(bench, args.source_app)
            info = vpk_info(args.vpk)
            label = args.label or time.strftime("%Y%m%d-%H%M%S-") + info["title_id"] + f"-{time.time_ns() % 1000000000:09d}"
            if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", label):
                raise ValueError("label must be a simple directory name")
            run = owned(bench / "runs" / label, bench)
            run.mkdir(parents=True, exist_ok=False)
            return smoke(args, bench, exe, config, fs, info, run)
    except (OSError, ValueError, KeyError, struct.error, zipfile.BadZipFile, subprocess.SubprocessError) as error:
        print(f"Setup error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
