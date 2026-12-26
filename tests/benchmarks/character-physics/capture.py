"""Run the Character Physics Lab control on an isolated copy of a built project."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from project import HERE, LOCAL_SCENES, SCENES, VOLUME_SCENES, check, read, replace_field, sha, write


def run(args):
    volume = args.scene in LOCAL_SCENES
    if args.unloaded and args.scene not in VOLUME_SCENES:
        raise ValueError("Only the volume scenes have pressure-free references")
    project = args.project.resolve()
    check(project)
    out = args.out.resolve()
    runtime = args.build.resolve() / "Runtime" / args.config / "Runtime.exe"
    game_rel = Path(f"build/x64-{args.config}/bin/{args.config}/Game/{args.config}/Game.dll")
    game = project / game_rel
    for path in (runtime, game, runtime.with_name("WorldRuntime.dll")):
        if not path.is_file():
            raise ValueError(f"Missing build product {path}")
    if out.is_relative_to(project) or out.is_relative_to(args.build.resolve()/"Runtime"):
        raise ValueError("Choose a fresh evidence folder outside of the project and binaries")
    out.mkdir(parents=True, exist_ok=False)
    width, height = map(int, args.size.split("x"))
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=args.size,
               WLD_FRAME_TIMING_CSV=str(out/"frames.csv"),
               WLD_LOG_FILE=str(out/"runtime.log"), WLD_CAPTURE_PRESENT_QUIT="0",
               WLD_CAPTURE_PRESENT=str(out/"present.ppm"),
               WLD_CAPTURE_PRESENT_FRAME=str(args.frames))
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    if args.scene == "LocalLab":
        # The host schedules keys in presentation frames. Leave a long recovery
        # window before switching sides, including on fast Release builds.
        n = args.frames
        env["WLD_INPUT_SCRIPT"] = f"{n//12}:P:{n//8},{n//2}:M:{n//24},{n*7//12}:P:{n//8}"
    with tempfile.TemporaryDirectory(prefix="we-char-") as temp:
        temp = Path(temp)
        shutil.copytree(project/"assets", temp/"assets")
        if args.unloaded:
            # Keep the same component, material and mesh. Only remove the driver.
            path = temp/f"assets/scenes/{args.scene}.wlevel"
            world = f"World:\n  level_script: scripts/levels/{args.scene}.luau\n"
            if world not in read(path):
                raise ValueError("No pressure driver in this level")
            write(path, read(path).replace(world, ""))
        (temp/game_rel).parent.mkdir(parents=True)
        shutil.copy2(game, temp/game_rel)
        manifest = replace_field(read(project/"project.we.yaml"), "renderer", args.backend)
        manifest = replace_field(manifest, "start_scene", f"scenes/{args.scene}.wlevel")
        write(temp/"project.we.yaml", manifest)
        write(out/"manifest.yaml", manifest)
        write(out/"settings.json", json.dumps(dict(control=True, config=args.config, backend=args.backend,
              size=args.size, scene=args.scene, unloaded=args.unloaded, frames=args.frames, project=sha(project/"baseline.json"),
              runtime=sha(runtime), core=sha(runtime.with_name("WorldRuntime.dll")), game=sha(game)), indent=2))
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = 0
        with (out/"stdout.log").open("wb") as log:
            result = subprocess.run([runtime, "--project", temp], env=env, cwd=temp, startupinfo=startup,
                                    stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout)
        write(out/"exit.txt", str(result.returncode))
        result.check_returncode()
    output = (out/"stdout.log").read_text(encoding="utf-8", errors="replace")
    required = [f"Creating window Runtime ({width}, {height})", "[game-module] loaded:",
                f"RHI backend initialized: {args.backend}", f"ClothDeform compute pipeline ready on {args.backend}",
                f"[character-control] actors={SCENES[args.scene]+2} garments=4",
                "[character-control] released live=4"]
    if volume:
        required = required[:3]
        if args.scene == "LocalLab":
            required.extend(["[local-lab] left compressed", "[local-lab] left released",
                             "[local-lab] right compressed", "[local-lab] right released"])
        elif args.scene == "MotionControl":
            required.extend(["[motion-control] PASS", "[motion-control] moving", "[motion-control] stop"])
        elif not args.unloaded and args.scene == "CushionControl":
            required.extend(["[cushion-control] PASS", "[cushion-control] loaded", "[cushion-control] recovered"])
        elif not args.unloaded:
            required.extend(["[volume-control] PASS tick=136", "stage=loaded", "stage=recovered",
                             "stage=off-immediate", "stage=restarted", "stage=control-held"])
        elif "[volume-control]" in output or "[cushion-control]" in output:
            raise ValueError("Reference capture ran the pressure script")
    problems = ["missing "+s for s in required if s not in output]
    for s in ("VUID-", "Validation Error", "script error:", "script failed:", "update error:",
              "runtime error:", "Assertion failed", "[error]"):
        if s in output:
            problems.append(s)
    layers = re.findall(r"\[character-layer\] group=(\d+) peak_m=([\d.eE+-]+) contacts=(\d+)", output)
    if not volume and sorted(g for g, _, _ in layers) != ["1", "1", "2", "2"]:
        problems.append("missing garment observations")
    for g in (() if volume else ("1", "2")):
        if not any(int(n) > 0 for group, _, n in layers if group == g):
            problems.append(f"no layer contacts in group {g}")
    if problems:
        raise ValueError(f"{out}: " + ", ".join(problems))
    with (out/"present.ppm").open("rb") as stream:
        if (stream.readline().strip() != b"P6" or stream.readline().split() != [str(width).encode(),str(height).encode()]
                or stream.readline().strip() != b"255" or len(stream.read()) != width*height*3):
            raise ValueError("Presented frame is incomplete or has the wrong dimensions")
    if not (out/"frames.csv").is_file():
        raise ValueError("No frame times")
    if args.score:
        with (out/"baseline-score.json").open("wb") as report:
            subprocess.run([sys.executable, "-B", HERE/"score.py", "baseline", out, "--backend", args.backend],
                           stdout=report, check=True)
    print("Character control passed (not a formal physics result):", out)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backend", choices=("opengl","vulkan"), default="opengl")
    parser.add_argument("--scene", choices=SCENES, default="GarmentPair")
    parser.add_argument("--config", choices=("Debug","Release"), default="Debug")
    parser.add_argument("--size", choices=("1920x1080","2560x1440"), default="1920x1080")
    parser.add_argument("--frames", type=int)
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--score", action="store_true")
    parser.add_argument("--unloaded", action="store_true", help="Capture the stationary, pressure-free volume reference.")
    args = parser.parse_args()
    if args.frames is None:
        args.frames = 900 if args.scene in LOCAL_SCENES and args.config == "Release" else (
            360 if args.scene in LOCAL_SCENES else 150)
    if os.name != "nt" or args.frames < 90 or args.timeout < 1:
        parser.error("Windows and at least 90 capture frames are required")
    run(args)
