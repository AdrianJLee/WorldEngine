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


def stage(build, folder, args, *, host="Runtime", config="Release", drive=None):
    project = folder / "project"
    shutil.copytree(TEMPLATE, project, ignore=shutil.ignore_patterns("build", ".we", ".vscode", ".luau-lsp"))
    game = build / f"bin/{config}/Game/{config}/Game.dll"
    target = project / f"build/x64-{config}/bin/{config}/Game/{config}"
    target.mkdir(parents=True)
    shutil.copy2(game, target / game.name)

    manifest = project / "project.we.yaml"
    level = project / "assets/scenes/ClothShowcase.wlevel"
    script = project / "assets/scripts/levels/ClothStress.luau"
    garments = getattr(args, "garment_fold", False)
    if drive is None:
        drive = (HERE / ("Garments.luau" if garments else "Drive.luau")).read_text(encoding="utf-8")
    if garments:
        check(drive.count("local warmup = 240") == 1, "Missing garment warmup setting")
        drive = drive.replace("local warmup = 240", f"local warmup = {args.warmup}")
    if args.every_frame:
        marker = "local driveEveryFrame = false"
        check(drive.count(marker) == 1, "Missing benchmark input cadence setting")
        drive = drive.replace(marker, "local driveEveryFrame = true")
    script.write_text(drive, encoding="utf-8")
    text = manifest.read_text(encoding="utf-8")
    overrides = [
        ("start_scene: scenes/3DTest.wlevel", "start_scene: scenes/ClothShowcase.wlevel"),
        ("renderer: opengl", f"renderer: {args.backend}"),
    ]
    if not args.project_defaults:
        overrides.extend([("  vsync: true", "  vsync: false"),
                          ("  shadow_map_size: 2048", "  shadow_map_size: 1024")])
    if args.present_wait is not None:
        overrides.append(("rendering:\n", f"rendering:\n  {args.backend}_present_wait_ms: {args.present_wait}\n"))
    if getattr(args, "quality", None):
        overrides.append(("physics:\n", f"physics:\n  cloth_quality: {args.quality}\n"
                          f"  cloth_budget_ms: {args.budget_ms}\n"))
    for old, new in overrides:
        check(text.count(old) == 1, f"Template changed, review benchmark override {old!r}")
        text = text.replace(old, new)
    manifest.write_text(text, encoding="utf-8")
    text = level.read_text(encoding="utf-8")
    old_script = "level_script: scripts/levels/ClothShowcase.luau"
    check(text.count(old_script) == 1, "Showcase level script does not match")
    level.write_text(text.replace(old_script, "level_script: scripts/levels/ClothStress.luau"), encoding="utf-8")
    binaries = build / host / config
    files = [game, manifest, level, script, binaries / f"{host}.exe", binaries / "WorldRuntime.dll"]
    for name in ("levels/ClothShowcase/entities", "cloth", "materials/cloth", "textures/cloth"):
        files.extend(sorted(p for p in (project / "assets" / name).glob("*") if p.is_file()))
    write_json(folder / "hashes.json", {str(p.relative_to(build)): digest(p) for p in files})
    return project


def launch(build, folder, args):
    folder.mkdir()
    project = stage(build, folder, args)
    config = dict(backend=args.backend, workers=args.workers, mask=args.mask,
                  present_wait=args.present_wait, frames=args.frames, seconds=args.seconds,
                  project_defaults=args.project_defaults, every_frame=args.every_frame,
                  frame_timing=args.frame_timing, garment_fold=args.garment_fold,
                  warmup=args.warmup, size="2560x1440", bench=True, stress=True)
    write_json(folder / "settings.json", config)
    exe = build / "Runtime/Release/Runtime.exe"
    # Disable inherited debugging and profiling switches that could silently
    # change the scene, select a different backend or disable a rendering pass.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=config["size"],
               WLD_CLOTH_CPU_TIMING="1",
               WLD_CLOTH_GPU_TIMING="1", WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"),
               WLD_LOG_FILE=str(folder / "runtime.log"), WLD_CAPTURE_PRESENT_QUIT="0",
               WLD_CAPTURE_PRESENT=str(folder / "present.ppm"),
               WLD_CAPTURE_PRESENT_FRAME=str(args.frames))
    if args.frame_timing:
        env["WLD_FRAME_TIMING"] = "1"
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    if args.workers is not None:
        env["WLD_JOB_THREADS"] = str(args.workers)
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
                "swap_interval_ms", "swap_wait_ms",
                "cpu_ms", "fixed_ms", "cut_ms", "cut_span_ms", "cut_present_ms", "cut_overlap_ms",
                "depth_mm", "max_speed", "steps", "sim", "render",
                "layer_contacts", "touching_cloths", "gpu", "deform_ms", "shadow_ms", "surface_ms", "velocity_ms"):
        result[key] = distribution(row[key] for row in rows if key in row)
    result["cpu_active"] = distribution(row["cpu_ms"] for row in rows if row["steps"] > 0)
    result["gpu_samples"] = sum("gpu" in row for row in rows)
    result["stream_growths"] = sum(row.get("stream_growths", 0) for row in rows)
    result["deferred_presents"] = sum(row.get("deferred", 0) for row in rows)
    result["swap_interval_ms_exceed"] = sum(row.get("swap_interval_ms", 0) > BUDGET for row in rows)
    result["over_budget_frames"] = sum(max(row["interval_ms"], row.get("swap_interval_ms", 0)) > BUDGET for row in rows)
    for key, limit in (("interval_ms", BUDGET), ("cpu_ms", 4.0), ("gpu", 1.5), ("depth_mm", 2.0)):
        result[key + "_exceed"] = sum(row.get(key, 0) > limit for row in rows)
    result["duration"] = sum(row["interval_ms"] for row in rows) / 1000.0
    result["fps"] = len(rows) / result["duration"]
    result["slowest"] = sorted(rows, key=lambda r: -max(r["interval_ms"], r.get("swap_interval_ms", 0)))[:3]
    return result


def pacing(rows):
    # Count completions in each full rolling second, including windows that
    # start at a frame boundary. Never concatenate the end and start of runs.
    elapsed, first, lowest = 0.0, 0, len(rows)
    streak = longest = 0
    for i, row in enumerate(rows):
        dt = row["interval_ms"]
        elapsed += dt
        streak = streak + 1 if max(dt, row.get("swap_interval_ms", 0)) > BUDGET else 0
        longest = max(longest, streak)
        while elapsed > 1000.0:
            lowest = min(lowest, i - first)
            elapsed -= rows[first]["interval_ms"]
            first += 1
    return dict(rolling_fps_min=lowest, longest_over_budget=longest)


def read_trace(folder, config, *, host="Runtime", edit_frames=0):
    # The engine's regular file sink rolls over every 5 MiB. Redirected
    # stdout keeps the complete run, including startup and mode switches.
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    loaded = "[game-module] loaded the project build:" if host == "Editor" else "[game-module] loaded:"
    width, height = config.get("client", "2560x1440").split("x")
    for required in (f"Creating window {host} ({width}, {height})", loaded,
                     "[cloth-stress] ready ", "RHI backend initialized: " + config["backend"],
                     "ClothDeform compute pipeline ready on " + config["backend"]):
        check(required in raw, "Missing " + required)
    for failure in ("VUID-", "Validation Error", "script error:", "script failed:", "update error:"):
        check(failure not in raw, f"Error in {host} log: " + failure)
    if config.get("garment_fold"):
        check(raw.count("[garment-fold] cut=") == 2 and "[garment-fold] completed=20" in raw,
              "Both garments must be cut and complete 20 alternating pulls")

    cpu, gpu, swaps, swipes = {}, {}, {}, set()
    growths = defaultdict(int)
    phase = "edit" if edit_frames else "startup"
    # Play makes a new simulation scene. Renderer and application frames keep
    # counting, while the solver and the level script both start again at one.
    offset = 0
    for line in raw.splitlines():
        if edit_frames and "WLD_AUTOPLAY: entered Play" in line:
            check(len(cpu) == edit_frames and not offset, "Unexpected Play boundary")
            offset = edit_frames
            phase = "startup"
        elif "[cloth-stress] phase=" in line:
            phase = re.search(r"phase=(\w+)", line)[1]
        elif "[cloth-stress] swipe16=" in line:
            check(int(re.search(r"swipe16=(\d+)", line)[1]) > 0, "Empty 16-segment swipe")
            swipes.add(offset + int(re.search(r"frame=(\d+)", line)[1]))
        elif "[cloth-stream] grow " in line or "[cloth-stream] resize " in line:
            growths[int(re.search(r"frame=(\d+)", line)[1]) + 1] += 1
        elif "[present-timing]" in line:
            sample = {k: float(v) for k, v in NUMBER.findall(line)}
            frame = int(sample["frame"]) + 1
            check(frame not in swaps and sample["interval_ms"] > 0, "Invalid or duplicate main presentation")
            swaps[frame] = dict(swap_interval_ms=sample["interval_ms"], swap_wait_ms=sample["wait_ms"],
                                deferred=int(sample["deferred"]))
        elif "[cloth-cpu]" in line or ("[cloth-gpu]" in line and "total_ms=" in line):
            # An unavailable asynchronous timestamp is not a zero-cost draw.
            # Keep the complete CPU/host sample and audit GPU coverage below.
            sample = {k: float(v) for k, v in NUMBER.findall(line)}
            frame = int(sample.pop("frame"))
            if "[cloth-cpu]" in line:
                frame += offset
                check(frame == len(cpu) + 1, "Missing, duplicate or shifted cloth frame")
                sample["sim"] = sample.pop("vertices")
                sample["phase"] = phase
                sample["publish_interval_ms"] = sample.pop("interval_ms")
                cpu[frame] = sample
            else:
                # Renderer::FrameNumber starts at zero. CSV frames start at one.
                # The first rendered frame can be missing a timestamp, and the
                # renderer does not reset its serial on an Edit -> Play switch.
                frame += 1
                check(frame not in gpu, "Duplicate cloth GPU frame")
                sample["render_draws"] = sample.pop("draws")
                sample["render"] = sample.pop("vertices")
                sample["gpu"] = sample.pop("total_ms")
                gpu[frame] = sample

    with (folder / "frames.csv").open(encoding="utf-8-sig", newline="") as stream:
        frames = [{k: float(v) for k, v in rec.items()} for rec in csv.DictReader(stream)]
    check(offset == edit_frames and len(frames) == len(cpu) and frames,
          f"{host} and cloth frame counters differ")
    check(gpu.keys() <= cpu.keys(), "GPU frame outside the recorded application trace")
    if config["backend"] == "vulkan":
        # EndFrame may queue the previous image for the next submit. Require
        # every completed interval, including the final drain, exactly once.
        check(swaps.keys() == set(range(2, len(frames) + 1)), "Missing or shifted Vulkan main presentation")
    for i, row in enumerate(frames, 1):
        check(i == row["frame"] and i in cpu, "Missing or shifted CPU frame")
        total = sum(row[k] for k in ("begin_ms", "update_ms", "ui_ms", "present_ms", "window_ms"))
        check(abs(total - row["interval_ms"]) < 1e-5, f"Incomplete {host} timing record")
        row.update(cpu[i])
        row["stream_growths"] = growths.get(i, 0)
        row.update(gpu.get(i, {}))
        row.update(swaps.get(i, {}))
        row["round"] = folder.name
        if row["phase"] == "fast_cut" and i not in swipes:
            row["phase"] = "fast_fall"
    return frames


def destruction_groups(frames, rows):
    groups = defaultdict(list)
    previous_step_tore = False
    previous_input_cut = False
    for row in rows:
        index = int(row["frame"]) - 1
        groups[row["phase"]].append(row)
        # Count load-bearing contacts only on fresh fixed ticks. Interpolated
        # render frames otherwise repeat the last step's contact statistics.
        # Exactly three active cloths with no isolated vertex form a connected
        # contact graph. Two garments touching alone do not qualify.
        if (row["phase"] in ("entangle", "untangle") and row["steps"] > 0
                and row["draws"] == row["touching_cloths"] == 3 and row["layer_contacts"] >= 2):
            groups["three_way_contact"].append(row)
        # At >120 FPS there can be several display frames between two 60 Hz
        # tears. Also report adjacent physics steps, separately from adjacent
        # display frames. A reset or a multi-step catch-up breaks the chain
        # because the per-frame totals cannot prove which step tore.
        previous_tears = frames[index - 1]["tears"]
        # A 60 Hz input stream can produce no adjacent *render* frames
        # with cuts on a fast GPU. A timed cut attempt that misses the
        # sheet breaks this chain, as does leaving the continuous stroke.
        if row["phase"] != "cut":
            previous_input_cut = False
        elif row["cut_ms"] > 0:
            cut = row["cuts"] > frames[index-1]["cuts"]
            if cut and previous_input_cut:
                groups["consecutive_cut_inputs"].append(row)
            previous_input_cut = cut
        if row["steps"] or row["tears"] != previous_tears:
            tore = row["steps"] == 1 and row["tears"] > previous_tears
            if tore and previous_step_tore:
                groups["consecutive_tear_steps"].append(row)
            previous_step_tore = tore
        for event in ("cuts", "tears"):
            current = row[event]
            previous = frames[index-1][event]
            if current > previous:
                check("gpu" not in row or row["rebuilt"] > 0,
                      f"Topology change without a matching GPU rebuild at frame {index + 1}")
                groups["changed_" + event].append(row)
                if previous == 0:
                    groups["first_" + event].append(row)
                if previous > frames[index-2][event]:
                    groups["consecutive_" + event].append(row)

    for name in ("settle", "grab", "fast_cut", "consecutive_cut_inputs", "consecutive_tear_steps",
                 "entangle", "untangle", "three_way_contact"):
        check(groups[name], "Stress phase did not execute: " + name + ". Try more frames.")
    check(all(r["cut_ms"] > 0 for r in groups["fast_cut"]), "Swipe did not reach the timed cut path")
    return groups


def window_metrics(rows):
    check(all(r["draws"] == 3 and r["sim"] > 0 for r in rows), "Missing simulated fabric")
    check(all(r["render_draws"] == 3 and r["render"] > 0 for r in rows if "gpu" in r),
          "Missing cape, skirt or curtain drawing")
    check(any(r["steps"] > 0 for r in rows), "No fixed-step simulation recorded")
    full = metrics(rows)
    full.update(pacing(rows))
    check(full["gpu_samples"] >= len(rows) * .99, "Missing GPU timestamps")
    return full


GARMENT_PHASES = ("garment_cut", "garment_pull", "loaded_pulls", "garment_release",
                  "garment_recovery", "garment_settled")


def garment_groups(rows):
    groups = defaultdict(list)
    for row in rows:
        groups[row["phase"]].append(row)
        if row["steps"] and row["layer_contacts"] > 0 and row["phase"] == "garment_pull":
            groups["loaded_pulls"].append(row)
    for name in GARMENT_PHASES:
        check(groups[name], "Missing damaged garment phase: " + name + ". Try more frames.")
    check(sum(r["steps"] for r in groups["garment_recovery"]) >= 295, "Missing post-release ticks")
    check(min(r["cuts"] for r in groups["garment_recovery"]) > 0, "Garments reset after release")
    return groups


def collect(folder):
    config = json.loads((folder / "settings.json").read_text(encoding="utf-8"))
    frames = read_trace(folder, config)
    seconds = 0.0
    rows = []
    # Keep asynchronous GPU readback and the capture outside the measured
    # interval, including the final swap. Never shorten the requested window.
    for row in frames[config["warmup"]:-6]:
        if seconds >= config["seconds"]:
            break
        rows.append(row)
        seconds += row["interval_ms"] / 1000
    check(seconds >= config["seconds"], "Not enough frames for this machine. Raise --frames.")
    groups = garment_groups(rows) if config.get("garment_fold") else destruction_groups(frames, rows)
    full = window_metrics(rows)
    result = dict(settings=config, sha256=digest(folder / "frames.csv"), frame_offset=0,
                  full_window=True, all=full, phases={k: metrics(v) for k, v in groups.items()})
    write_json(folder / "metrics.json", result)
    return result, rows, groups


def display(name, data):
    times = " / ".join(f"{v:.3f}" for v in data["interval_ms"])
    extra = ""
    if data["swap_interval_ms"]:
        extra = "   Vulkan return P99/max {:.3f}/{:.3f} ms, over: {} host / {} return".format(
            *data["swap_interval_ms"][2:], data["interval_ms_exceed"], data["swap_interval_ms_exceed"])
    print(f"{name:<20} {data['fps']:>7.2f} FPS    {times} ms    "
          f"over 60 Hz budget: {data['over_budget_frames']}/{data['n']}{extra}   "
          f"stream growths: {data['stream_growths']}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="CMake Release build tree")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--rounds", default=3, type=int)
    parser.add_argument("--seconds", default=120, type=int, help="Measured seconds per round")
    parser.add_argument("--warmup", default=800, type=int)
    parser.add_argument("--frames", default=22000, type=int, help="Capture after this many frames")
    parser.add_argument("--timeout", default=600, type=int, help="Per-process timeout in seconds")
    parser.add_argument("--project-defaults", action="store_true",
                        help="Keep template quality, VSync, wait and worker defaults unless explicitly overridden")
    parser.add_argument("--every-frame", action="store_true",
                        help="Drive a stroke or grab every rendered frame, keeping the simulation at 60 Hz")
    parser.add_argument("--garment-fold", action="store_true",
                        help="Cut both garments, pull 20 times and track recovery for five seconds")
    parser.add_argument("--frame-timing", action="store_true", help="Also log renderer frame timing breakdowns")
    parser.add_argument("--workers", type=int)
    parser.add_argument("--mask", default=0, type=lambda s: int(s, 0),
                        help="Optional affinity mask for the child process only")
    parser.add_argument("--present-wait", type=int, choices=range(9),
                        help="Optional frame wait in milliseconds (default OpenGL 4, Vulkan 6)")
    parser.add_argument("--strict", action="store_true", help="Fail if any frame exceeds 1/60 second")
    args = parser.parse_args()
    if args.garment_fold and (args.every_frame or args.seconds < 26):
        parser.error("--garment-fold requires fixed-rate input and at least 26 measured seconds")
    if args.workers is None and not args.project_defaults:
        args.workers = 8
    if args.present_wait is None and not args.project_defaults:
        args.present_wait = 4 if args.backend == "opengl" else 6
    if sys.platform != "win32":
        parser.error("This benchmark launches the Windows Runtime")
    if ((args.workers is not None and args.workers <= 0) or min(args.rounds, args.timeout) <= 0
            or args.seconds < 10 or args.mask < 0):
        parser.error("Positive worker, round and timeout counts and at least one 10-second cycle required")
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
    full["rolling_fps_min"] = min(run["all"]["rolling_fps_min"] for run in individual.values())
    full["longest_over_budget"] = max(run["all"]["longest_over_budget"] for run in individual.values())
    phases = {k: metrics(v) for k, v in all_groups.items()}
    write_json(out / "summary.json", dict(individual=individual, all=full, phases=phases))
    display("all", full)
    print("Minimum completions in a rolling second:", full["rolling_fps_min"],
          "Longest over-budget streak:", full["longest_over_budget"])
    names = GARMENT_PHASES if args.garment_fold else (
        "changed_cuts", "consecutive_cuts", "consecutive_cut_inputs", "fast_cut", "changed_tears", "consecutive_tears",
        "consecutive_tear_steps", "entangle", "untangle", "three_way_contact")
    for name in names:
        if name in phases:
            display(name, phases[name])
        else:
            print(name, "no adjacent display frames with this event")
    print("Strict 60 Hz target:", "MISSED" if full["over_budget_frames"] else "PASS")
    if args.strict and full["over_budget_frames"]:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
