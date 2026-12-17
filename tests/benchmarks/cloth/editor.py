"""Exercise Edit and Play in the native Windows editor, including UI and presentation."""

import argparse
import os
import subprocess
import sys
from datetime import datetime
from pathlib import Path

from run import (GARMENT_PHASES, check, destruction_groups, digest, display, garment_groups,
                 metrics, read_trace, stage, window_metrics, write_json)


def check_diagnostics(folder, backend, raw):
    diagnostics = (folder / "stderr.log").read_text(encoding="utf-8", errors="replace").splitlines()
    if not diagnostics:
        return
    # The pinned Slang compiler also emits E50011 for an empty compute
    # kernel targeting ARB_gl_spirv (SPIR-V 1.0). Accept it only on a
    # successful cold GL compile. Keep the original file and report it.
    compiled = raw.count("[shader] opengl module compiled:")
    expected = "warning[E50011]: SPIR-V version too old"
    check(backend == "opengl" and len(diagnostics) <= compiled and
          all(line.strip() == expected for line in diagnostics),
          f"Unexpected editor diagnostics in {folder / 'stderr.log'}: {diagnostics[0]}")
    print(f"Cold OpenGL compilation: {len(diagnostics)} Slang E50011 warning(s), see stderr.log")


def launch(build, folder, args):
    project = stage(build, folder, args, host="Editor", config=args.config)
    exe = build / "Editor" / args.config / "Editor.exe"
    count = args.warmup + args.frames
    # The hierarchy test closes the editor after it has selected a real entity.
    # Leave room for pending GPU timestamps before touching selection or reading
    # the back buffer. The complete trace, including the transition, is retained.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="2560x1440", WLD_HEADLESS="1",
               WLD_WUI_LAYOUT_PATH=str(folder / "layout.json"),
               WLD_AUTOPLAY=str(count + 1), WLD_HIERARCHY_CLICK=str(count + 10),
               WLD_CLOTH_CPU_TIMING="1", WLD_CLOTH_GPU_TIMING="1",
               WLD_LOG_FILE=str(folder / "editor.log"),
               WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"),
               WLD_SCREEN_CAPTURE_DIR=str(folder), WLD_SCREEN_CAPTURE_COUNT="1",
               WLD_SCREEN_CAPTURE_START=str(2 * count + 8))
    if args.frame_timing:
        env["WLD_FRAME_TIMING"] = "1"
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    # The environment flag guards persisted browser state. The --headless
    # service command would also open a control socket on the default port.
    argv = [exe, "--project", project, "-scene", project / "assets/scenes/ClothShowcase.wlevel"]
    with (folder / "stdout.log").open("wb") as stdout, (folder / "stderr.log").open("wb") as stderr:
        proc = subprocess.run(argv, cwd=project, env=env, startupinfo=startup,
                              stdout=stdout, stderr=stderr, timeout=args.timeout)
    (folder / "exit.txt").write_text(str(proc.returncode), encoding="ascii")
    check(proc.returncode == 0, f"Editor exited with {proc.returncode}, check stderr.log and editor.log")
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    check_diagnostics(folder, args.backend, raw)
    for marker in ("[window] hidden client 2560x1440 (requested 2560x1440)",
                   f"WLD_AUTOPLAY: entered Play after {count + 1} frames",
                   "hierarchy-click check: PASS", "JobSystem shutdown successfully"):
        check(marker in raw, "Missing " + marker)
    with (folder / "screen-0.ppm").open("rb") as image:
        check(image.readline().strip() == b"P6" and image.readline().split() == [b"2560", b"1440"]
              and image.readline().strip() == b"255" and len(image.read()) == 2560 * 1440 * 3,
              "Editor back buffer was not 2560 by 1440")


def collect(folder, config):
    warmup = config["warmup"]
    count = config["frames"] + warmup
    trace = read_trace(folder, config, host="Editor", edit_frames=count)
    check(len(trace) >= 2 * count + 10, "Truncated editor trace")
    edit = trace[warmup:count]
    play = trace[count + warmup:2 * count]
    groups = garment_groups(play) if config.get("garment_fold") else destruction_groups(trace, play)
    result = dict(settings=config, sha256=digest(folder / "frames.csv"),
                  edit=window_metrics(edit), play=window_metrics(play),
                  enter_play=trace[count], phases={name: metrics(rows) for name, rows in groups.items()})
    write_json(folder / "summary.json", result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path, help="CMake build tree containing Editor and Game")
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--frames", type=int, default=3600, help="Scored frames in each mode")
    parser.add_argument("--warmup", type=int, default=320, help="Warmup frames in each mode")
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--frame-timing", action="store_true", help="Also log renderer frame timing breakdowns")
    parser.add_argument("--strict", action="store_true", help="Fail on any over-budget scored frame")
    parser.add_argument("--garment-fold", action="store_true",
                        help="Cut and pull both garments in unison with the 60 Hz physics ticks")
    parser.set_defaults(every_frame=True, project_defaults=True, present_wait=None)
    args = parser.parse_args()
    if args.garment_fold:
        args.every_frame = False
    if sys.platform != "win32" or args.timeout <= 0:
        parser.error("Requires Windows and a positive timeout")
    if args.frames < 1200 or args.warmup < 2 or 2 * (args.frames + args.warmup) + 13 >= 65536:
        parser.error("Need 2 warmup frames, two full 600-frame cycles and space in the 65536-frame trace")
    build = args.build.resolve(strict=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = build / "benchmarks" / f"cloth-editor-{args.backend}-{stamp}"
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    config = {**vars(args), "build": str(build), "size": "2560x1440"}
    write_json(out / "settings.json", config)
    launch(build, out, args)
    summary = collect(out, config)
    print("Frame time P50 / P95 / P99 / max")
    for mode in ("edit", "play"):
        display(mode, summary[mode])
    print("Enter Play (outside scored windows):", summary["enter_play"]["interval_ms"], "ms")
    names = GARMENT_PHASES if args.garment_fold else (
        "consecutive_cuts", "consecutive_cut_inputs", "fast_cut", "consecutive_tears", "consecutive_tear_steps",
        "entangle", "untangle", "three_way_contact")
    for name in names:
        if name in summary["phases"]:
            display(name, summary["phases"][name])
        else:
            print(name, "no adjacent display frames with this event")
    missed = any(summary[mode]["over_budget_frames"] for mode in ("edit", "play"))
    print("Strict 60 Hz target:", "MISSED" if missed else "PASS")
    return int(args.strict and missed)


if __name__ == "__main__":
    sys.exit(main())
