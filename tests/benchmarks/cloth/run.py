"""Measure the real Windows Runtime, including presentation, under cloth destruction.

Run from a checkout with a Release build. Each round owns a fresh project under
the build tree. No source asset, editor layout or existing game is overwritten.
Only the Python standard library is required.
"""
import argparse
import csv
import ctypes
import hashlib
import json
import math
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from datetime import datetime
from pathlib import Path

HERE = Path(__file__).resolve().parent
TEMPLATE = HERE.parents[2] / "templates/project-example"
BUDGET = 1000.0 / 60.0
QUANTILES = (0.50, 0.95, 0.99, 1.0)
NUMBER = re.compile(r"(\w+)=([-+\d.]+)")


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_json(path, obj):
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def stage(build, folder, args):
    project = folder / "project"
    shutil.copytree(TEMPLATE, project, ignore=shutil.ignore_patterns("build", ".we", ".vscode", ".luau-lsp"))
    game = build / "bin/Release/Game/Release/Game.dll"
    target = project / "build/x64-Release/bin/Release/Game/Release"
    target.mkdir(parents=True)
    shutil.copy2(game, target / game.name)

    manifest = project / "project.we.yaml"
    level = project / "assets/scenes/ClothShowcase.wlevel"
    script = project / "assets/scripts/levels/ClothStress.luau"
    shutil.copyfile(HERE / "Drive.luau", script)
    text = manifest.read_text(encoding="utf-8")
    for old, new in [
        ("start_scene: scenes/3DTest.wlevel", "start_scene: scenes/ClothShowcase.wlevel"),
        ("renderer: opengl", f"renderer: {args.backend}"),
        ("  vsync: true", "  vsync: false"),
        ("  shadow_map_size: 2048", "  shadow_map_size: 1024"),
        ("rendering:\n", f"rendering:\n  {args.backend}_present_wait_ms: {args.present_wait}\n"),
    ]:
        check(text.count(old) == 1, f"Template changed, review benchmark override {old!r}")
        text = text.replace(old, new)
    manifest.write_text(text, encoding="utf-8")
    text = level.read_text(encoding="utf-8")
    old_script = "level_script: scripts/levels/ClothShowcase.luau"
    check(text.count(old_script) == 1, "Showcase level script does not match")
    level.write_text(text.replace(old_script, "level_script: scripts/levels/ClothStress.luau"), encoding="utf-8")
    files = [game, manifest, level, script, build / "Runtime/Release/Runtime.exe",
             build / "Runtime/Release/WorldRuntime.dll"]
    for name in ("levels/ClothShowcase/entities", "cloth", "materials/cloth", "textures/cloth"):
        files.extend(sorted(p for p in (project / "assets" / name).glob("*") if p.is_file()))
    write_json(folder / "hashes.json", {str(p.relative_to(build)): digest(p) for p in files})
    return project


def launch(build, folder, args):
    folder.mkdir()
    project = stage(build, folder, args)
    config = dict(backend=args.backend, workers=args.workers, mask=args.mask,
                  present_wait=args.present_wait, frames=args.frames, seconds=args.seconds,
                  warmup=args.warmup, size="2560x1440", bench=True, stress=True)
    write_json(folder / "settings.json", config)
    exe = build / "Runtime/Release/Runtime.exe"
    # Disable inherited debugging and profiling switches that could silently
    # change the scene, select a different backend or disable a rendering pass.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=config["size"],
               WLD_JOB_THREADS=str(args.workers), WLD_CLOTH_CPU_TIMING="1",
               WLD_CLOTH_GPU_TIMING="1", WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"),
               WLD_LOG_FILE=str(folder / "runtime.log"), WLD_CAPTURE_PRESENT_QUIT="0",
               WLD_CAPTURE_PRESENT=str(folder / "present.ppm"),
               WLD_CAPTURE_PRESENT_FRAME=str(args.frames))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    with (folder / "stdout.log").open("wb") as log:
        with subprocess.Popen([exe, "--project", project], cwd=project, env=env, startupinfo=startup,
                              stdout=log, stderr=subprocess.STDOUT) as proc:
            try:
                if args.mask:
                    # Grant affinity changes to this child only. The calling shell
                    # and any other running editor instances keep their masks.
                    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                    handle = ctypes.c_void_p(int(proc._handle))
                    if not kernel.SetProcessAffinityMask(handle, ctypes.c_size_t(args.mask)):
                        raise ctypes.WinError(ctypes.get_last_error())
                code = proc.wait(timeout=args.timeout)
            except BaseException:
                if proc.poll() is None:
                    proc.terminate()
                raise
    (folder / "exit.txt").write_text(str(code), encoding="ascii")
    check(code == 0, f"Runtime exited with {code}, see {folder / 'stdout.log'}")
    with (folder / "present.ppm").open("rb") as image:
        check(image.readline().strip() == b"P6" and image.readline().split() == [b"2560", b"1440"],
              "Presented image was not 2560 by 1440")


def distribution(values):
    ordered = sorted(values)
    if not ordered:
        return None
    return [ordered[math.ceil(q * len(ordered)) - 1] for q in QUANTILES]


def metrics(rows):
    result = {"n": len(rows)}
    for key in ("interval_ms", "begin_ms", "update_ms", "ui_ms", "present_ms", "window_ms",
                "cpu_ms", "fixed_ms", "cut_ms", "depth_mm", "max_speed", "steps", "sim", "render",
                "gpu", "deform_ms", "shadow_ms", "surface_ms", "velocity_ms"):
        result[key] = distribution(row[key] for row in rows if key in row)
    result["cpu_active"] = distribution(row["cpu_ms"] for row in rows if row["steps"] > 0)
    result["gpu_samples"] = sum("gpu" in row for row in rows)
    for key, limit in (("interval_ms", BUDGET), ("cpu_ms", 4.0), ("gpu", 1.5), ("depth_mm", 2.0)):
        result[key + "_exceed"] = sum(row.get(key, 0) > limit for row in rows)
    result["duration"] = sum(row["interval_ms"] for row in rows) / 1000.0
    result["fps"] = len(rows) / result["duration"]
    result["slowest"] = sorted(rows, key=lambda r: -r["interval_ms"])[:3]
    return result


def collect(folder):
    config = json.loads((folder / "settings.json").read_text(encoding="utf-8"))
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    for required in ("Creating window Runtime (2560, 1440)", "[game-module] loaded:",
                     "[cloth-stress] ready ", "RHI backend initialized: " + config["backend"],
                     "ClothDeform compute pipeline ready on " + config["backend"]):
        check(required in raw, "Missing " + required)
    for failure in ("VUID-", "Validation Error", "script error:", "script failed:", "update error:"):
        check(failure not in raw, "Error in Runtime log: " + failure)

    cpu, gpu, swipes = {}, {}, set()
    phase = "startup"
    for line in raw.splitlines():
        if "[cloth-stress] phase=" in line:
            phase = re.search(r"phase=(\w+)", line)[1]
        elif "[cloth-stress] swipe16=" in line:
            check(int(re.search(r"swipe16=(\d+)", line)[1]) > 0, "Empty 16-segment swipe")
            swipes.add(int(re.search(r"frame=(\d+)", line)[1]))
        elif "[cloth-cpu]" in line or ("[cloth-gpu]" in line and "total_ms=" in line):
            # An unavailable asynchronous timestamp is not a zero-cost draw.
            # Keep the complete CPU/host sample and audit GPU coverage below.
            sample = {k: float(v) for k, v in NUMBER.findall(line)}
            frame = int(sample.pop("frame"))
            if "[cloth-cpu]" in line:
                sample["sim"] = sample.pop("vertices")
                sample["phase"] = phase
                sample["publish_interval_ms"] = sample.pop("interval_ms")
                cpu[frame] = sample
            else:
                sample["render_draws"] = sample.pop("draws")
                sample["render"] = sample.pop("vertices")
                sample["gpu"] = sample.pop("total_ms")
                gpu[frame] = sample

    with (folder / "frames.csv").open(encoding="utf-8-sig", newline="") as stream:
        frames = [{k: float(v) for k, v in rec.items()} for rec in csv.DictReader(stream)]
    check(len(frames) == len(cpu) and frames, "Runtime and cloth frame counters differ")
    seconds = 0.0
    rows, groups = [], defaultdict(list)
    # Capture starts on the requested frame. Keep asynchronous GPU readback
    # and the capture outside the measured interval, including the final swap.
    for i, row in enumerate(frames, 1):
        check(i == row["frame"] and i in cpu, "Missing or shifted CPU frame")
        if i <= config["warmup"]:
            continue
        if seconds >= config["seconds"] or i > len(frames) - 6:
            break
        total = sum(row[k] for k in ("begin_ms", "update_ms", "ui_ms", "present_ms", "window_ms"))
        check(abs(total - row["interval_ms"]) < 1e-5, "Incomplete Runtime timing record")
        row.update(cpu[i])
        row.update(gpu.get(i, {}))
        row["round"] = folder.name
        if row["phase"] == "fast_cut" and i not in swipes:
            row["phase"] = "fast_fall"
        rows.append(row)
        seconds += row["interval_ms"] / 1000
        groups[row["phase"]].append(row)
        for event in ("cuts", "tears"):
            current = row[event]
            previous = cpu[i-1][event]
            if current > previous:
                groups["changed_" + event].append(row)
                if previous == 0:
                    groups["first_" + event].append(row)
                if previous > cpu[i-2][event]:
                    groups["consecutive_" + event].append(row)

    check(seconds >= config["seconds"], "Not enough frames for this machine. Raise --frames.")
    for name in ("settle", "grab", "fast_cut", "consecutive_cuts", "consecutive_tears"):
        check(groups[name], "Stress phase did not execute: " + name)
    check(all(r["draws"] == 3 and r["sim"] > 0 for r in rows), "Missing simulated fabric")
    check(all(r["render_draws"] == 3 and r["render"] > 0 for r in rows if "gpu" in r),
          "Missing cape, skirt or curtain drawing")
    check(any(r["steps"] > 0 for r in rows), "No fixed-step simulation recorded")
    check(all(r["cut_ms"] > 0 for r in groups["fast_cut"]), "Swipe did not reach the timed cut path")
    full = metrics(rows)
    check(full["gpu_samples"] >= len(rows) * .99, "Missing GPU timestamps")
    result = dict(settings=config, sha256=digest(folder / "frames.csv"), frame_offset=0,
                  full_window=True, all=full, phases={k: metrics(v) for k, v in groups.items()})
    write_json(folder / "metrics.json", result)
    return result, rows, groups


def display(name, data):
    times = " / ".join(f"{v:.3f}" for v in data["interval_ms"])
    print(f"{name:<20} {data['fps']:>7.2f} FPS    {times} ms    "
          f"over 60 Hz budget: {data['interval_ms_exceed']}/{data['n']}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="CMake Release build tree")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--rounds", default=3, type=int)
    parser.add_argument("--seconds", default=120, type=int, help="Measured seconds per round")
    parser.add_argument("--warmup", default=800, type=int)
    parser.add_argument("--frames", default=16000, type=int, help="Capture after this many frames")
    parser.add_argument("--timeout", default=600, type=int, help="Per-process timeout in seconds")
    parser.add_argument("--workers", default=8, type=int)
    parser.add_argument("--mask", default=0, type=lambda s: int(s, 0),
                        help="Optional affinity mask for the child process only")
    parser.add_argument("--present-wait", type=int, choices=range(9),
                        help="Optional frame wait in milliseconds (default OpenGL 4, Vulkan 6)")
    parser.add_argument("--strict", action="store_true", help="Fail if any frame exceeds 1/60 second")
    args = parser.parse_args()
    if args.present_wait is None:
        args.present_wait = 4 if args.backend == "opengl" else 6
    if sys.platform != "win32":
        parser.error("This benchmark launches the Windows Runtime")
    if min(args.workers, args.rounds, args.timeout) <= 0 or args.seconds < 7 or args.mask < 0:
        parser.error("Positive worker, round and timeout counts and at least 7 measured seconds required")
    if args.warmup < 2 or not args.warmup + 6 < args.frames < 65536:
        parser.error("Need 2 or more warmup frames and a capture before the 65536-frame trace limit")
    build = args.build.resolve(strict=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = build / "benchmarks" / f"cloth-{args.backend}-{stamp}"
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    all_rows, all_groups, individual = [], defaultdict(list), {}
    print("Frame time P50 / P95 / P99 / max")
    for index in range(1, args.rounds + 1):
        folder = out / f"run-{index}"
        launch(build, folder, args)
        result, rows, groups = collect(folder)
        display(folder.name, result["all"])
        all_rows.extend(rows)
        for name, batch in groups.items():
            all_groups[name].extend(batch)
        individual[folder.name] = result
    full = metrics(all_rows)
    phases = {k: metrics(v) for k, v in all_groups.items()}
    write_json(out / "summary.json", dict(individual=individual, all=full, phases=phases))
    display("all", full)
    for name in ("changed_cuts", "consecutive_cuts", "fast_cut", "changed_tears", "consecutive_tears"):
        display(name, phases[name])
    print("Strict 60 Hz target:", "MISSED" if full["interval_ms_exceed"] else "PASS")
    if args.strict and full["interval_ms_exceed"]:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
