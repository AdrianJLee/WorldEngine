"""Capture an isolated right-button cut and a left-button stress tear for visual review.

python -B tests/benchmarks/cloth/visible_damage.py --build build/x64-Release --backend opengl

Requires Windows, Pillow and the matching Editor, WorldRuntime and Game build.
Full-screen readback and tracing perturb simulation cadence. Do not score FPS here.
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
from collections import defaultdict
from datetime import datetime
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageStat

from run import HERE, NUMBER, check, digest, write_json
from studio_timing import ASSET, trace
from verify_controls import control_channel, private_project, wait, widget


SIZE = (2560, 1440)
SCALE = 1.5  # Set explicitly in the private child. Accessibility rects use design units.
PRE, POST, LIMIT = 4, 24, 240
# One pointer displacement per shot. A horizontal cut starts and ends off the
# linen. The pull starts below the pinned rail and stretches away from it.
SHOTS = {"cut": ("right", (.09, .50), (.89, .50)), "tear": ("left", (.43, .30), (.61, .64))}


def box(width, height, u0, v0, u1, v1):
    return round(width*u0), round(height*v0), round(width*u1), round(height*v1)


def drive(stream, level, backend, shot, screens):
    send, query, tree = control_channel(stream)
    button, start, end = SHOTS[shot]

    def loaded():
        state = query("state.dump")
        return Path(state["scene"]) == level and state["window"] == list(SIZE)

    def preview():
        item = tree().get(widget("preview", "cloth."))
        if item and item["visible"] and item["panel"] == "cloth:" + ASSET:
            return item

    def values(item=None):
        item = item or preview()
        return dict(re.findall(r"(\w+)=([\w.-]+)", item["value"])) if item else {}

    def captured():
        return len(list(screens.glob("screen-*.ppm")))

    def advance(count):
        goal = captured() + count
        check(goal < LIMIT, "Capture limit reached before end of shot")
        wait("continuous screen sequence", lambda: captured() >= goal, 30)

    wait("private ClothShowcase", loaded, 60)
    check(query("hello")["backend"] == backend, "Unexpected renderer")
    send("asset.open", path=ASSET)
    wait("live cloth page", lambda: values().get("playing") == "1")
    send("ui.invoke", id=str(widget("layout3d", "cloth.")))
    advance(16)
    view = wait("3D viewport", preview)
    x, y, w, h = view["rect"]
    check(view["interactive"] and view["enabled"] and w > 1.5*h, view)

    def pointer(action, point):
        send("ui.mouse." + action, window=view["window"], button=button,
             x=str(round(x+w*point[0])), y=str(round(y+h*point[1])))

    def pressed():
        item = preview()
        if item and item["focused"]:
            state = values(item)
            if shot == "cut" or state.get("grabbing") == "1":
                return state

    def damaged():
        state = values()
        return state if int(state.get("cuts" if shot == "cut" else "torn", 0)) else None

    # WuiInputCollector expires injected holds after five wall-clock seconds.
    # A synchronous Vulkan readback can take hundreds of milliseconds. Gather
    # all negative controls before pressing and release on the first positive
    # acknowledgement instead of keeping the button down for a frame quota.
    pointer("move", start)
    advance(PRE+1)
    pointer("press", start)
    try:
        before = wait("accepted press on preview", pressed)
        check(before["cuts"] == before["torn"] == before["weights"] == "0" and
              before["live"] == before["playing"] == "1", before)
        pointer("move", end)
        held = wait("damage during drag", damaged)
    finally:
        pointer("release", end)
    advance(POST+2)
    after = values()
    check(preview()["rect"] == view["rect"], "Preview moved during shot")
    send("ui.close", panel="cloth:" + ASSET)
    wait("closed preview", lambda: not preview())
    send("quit")
    return dict(button=button, start=start, end=end, rect=view["rect"], ui_scale=SCALE,
                before=before, held=held, after=after)


def launch(build, args, folder, screens, shot):
    project = private_project(args, build, folder)
    level = project / "assets/scenes/ClothShowcase.wlevel"
    exe = build / "Editor" / args.config / "Editor.exe"
    inputs = [level, project / "assets" / ASSET, project / "project.we.yaml", exe,
              exe.with_name("WorldRuntime.dll"), build / f"bin/{args.config}/Game/{args.config}/Game.dll"]
    hashes = {str(p.relative_to(build)): digest(p) for p in inputs}
    write_json(folder / "hashes.json", hashes)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="2560x1440", WLD_HEADLESS="1", WLD_UI_SCALE=str(SCALE),
               WLD_WUI_LAYOUT_PATH=str(folder / "layout.json"), WLD_LOG_FILE=str(folder / "editor.log"),
               WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"), WLD_FRAME_TRACE="1",
               WLD_CLOTH_STUDIO_TIMING_CSV=str(folder / "studio.csv"),
               WLD_CLOTH_CPU_TIMING="1", WLD_CLOTH_GPU_TIMING="1",
               WLD_SCREEN_CAPTURE_DIR=str(screens), WLD_SCREEN_CAPTURE_START="1",
               WLD_SCREEN_CAPTURE_EVERY="1", WLD_SCREEN_CAPTURE_COUNT=str(LIMIT))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    argv = [exe, "--project", project, "-scene", level, f"--ai-control={port}"]
    console = folder / "console.log"
    with console.open("wb") as log, subprocess.Popen(
            argv, cwd=project, env=env, startupinfo=startup, stdout=log, stderr=subprocess.STDOUT) as proc:
        def connect():
            check(proc.poll() is None, f"Editor stopped, see {console}")
            if f"[ai] control channel listening on 127.0.0.1:{port}".encode() in console.read_bytes():
                return socket.create_connection(("127.0.0.1", port), timeout=10)

        try:
            with wait("private Editor control channel", connect, 90) as client:
                client.settimeout(60)
                with client.makefile("rwb") as stream:
                    controls = drive(stream, level, args.backend, shot, screens)
                    write_json(folder / "controls.json", controls)
            check(proc.wait(timeout=30) == 0, f"Editor failed, see {console}")
        finally:
            if proc.poll() is None:
                proc.terminate()
    check(all(digest(build / name) == value for name, value in hashes.items()), "Input changed during capture")
    return controls


def read_frames(folder):
    # Bracket writes with the native frame trace. The file counter, Lua ticks,
    # socket replies and asynchronous GPU query delivery are not host clocks.
    host = trace(folder / "frames.csv")
    rows = defaultdict(dict)
    frame, active = 0, False
    with (folder / "console.log").open(encoding="utf-8", errors="replace") as stream:
        for line_no, line in enumerate(stream, 1):
            check("VUID-" not in line and "[capture] cannot" not in line, f"Diagnostics at line {line_no}")
            if line.rstrip().endswith("[frame-trace] Renderer::BeginFrame"):
                check(not active, "Missing end of native frame")
                frame += 1
                active = True
            elif line.rstrip().endswith("[frame-trace] Renderer::EndFramePresent"):
                check(active, "Missing start of native frame")
                active = False
            elif "[capture] wrote " in line:
                match = re.search(r"[/\\](screen-\d+\.ppm) \(2560x1440\)", line)
                check(active and match and "screen" not in rows[frame], f"Unexpected screenshot at {line_no}")
                rows[frame].update(screen=match[1], capture_line=line_no)
            elif "[cloth-cpu]" in line and "asset_preview=1" in line:
                cpu = {k: int(v) for k, v in NUMBER.findall(line)
                       if k in ("host_frame", "draws", "vertices", "cuts", "tears", "steps")}
                check(active and cpu["host_frame"] == frame, f"Shifted preview at {line_no}")
                # Opening a page prepares its initial mesh several times in
                # one host frame. Require uniqueness throughout the shot.
                rows[frame].setdefault("preview_samples", []).append((cpu, line_no))
            elif "[cloth-blade]" in line or "[cloth-present-mesh]" in line:
                check(active, f"Event outside host frame at {line_no}")
                item = {k: int(v) for k, v in NUMBER.findall(line)}
                item["line"] = line_no
                if "[cloth-blade]" in line:
                    check("blade" not in rows[frame], "More than one effective sweep in a frame")
                    rows[frame]["blade"] = item
                else:
                    check(item["frame"]+1 == frame, "Mesh and host frame disagree")
                    rows[frame].setdefault("meshes", []).append(item)
    check(not active and frame == len(host) and frame > 0, "Native trace and CSV disagree")
    pages = trace(folder / "studio.csv")
    check(pages and all(a["host_frame"] < b["host_frame"] for a, b in zip(pages, pages[1:])),
          "Missing or unordered studio trace")
    for page in pages:
        f = page["host_frame"]
        check(host[f-1]["frame"] == f, "Shifted host timing")
        rows[f].update(host=host[f-1], page=page)
    return rows, pages


def linen(image, luma):
    red, _, blue = image.split()
    return ImageChops.darker(image.convert("L").point(lambda v: 255 if v > luma else 0),
                             ImageChops.subtract(red, blue).point(lambda v: 255 if v >= 6 else 0))


def calibrate(image, controls):
    # Sample the actual unlit backdrop beside this curtain and the warm linen
    # inside it. Reject exposures, overlays or layouts that defeat separation.
    w, h = image.size
    left = ImageStat.Stat(image.crop(box(w, h, .04, .18, .12, .75))).median
    right = ImageStat.Stat(image.crop(box(w, h, .88, .18, .96, .75))).median
    cloth = ImageStat.Stat(image.crop(box(w, h, .3, .2, .7, .73))).median
    if max(abs(a-b) for a, b in zip(left, right)) > 8 or min(cloth)-max(left) < 45 or cloth[0]-cloth[2] < 6:
        return None
    threshold = (max(left)+min(cloth))//2
    mask = Image.new("L", (w, h))
    draw = ImageDraw.Draw(mask)
    material = linen(image, threshold)
    if controls["button"] == "right":
        # A horizontal cut can first open near the free hems. Measure the
        # original span at blade height and keep an inward safety margin.
        y = round(h*controls["start"][1])
        span = material.crop((0, y-4, w, y+4)).getbbox()
        if not span or span[2]-span[0] < .4*w:
            return None
        inset = max(8, round(.02*h))
        roi = (span[0]+inset, y-round(.06*h), span[2]-inset, y+round(.06*h))
    else:
        roi = box(w, h, .26, .17, .74, .77)
    draw.rectangle(roi, fill=255)
    reference = ImageChops.darker(material, mask)
    if reference.histogram()[255] < mask.histogram()[255] * .85:
        return None
    return dict(background_rgb=left, opposite_rgb=right, cloth_rgb=cloth, luma_threshold=threshold,
                roi=roi, pointer_positions=[controls["start"], controls["end"]]), reference


def gap_candidate(image, calibration):
    # A narrow new patch of backdrop with warm material on opposite sides.
    # Requiring adjacent cross-sections rejects isolated noise. Screen colour
    # alone cannot disambiguate every fold, exterior contour or moving shadow.
    colors, prior = calibration
    material = linen(image, colors["luma_threshold"])
    delta = ImageChops.difference(image, Image.new("RGB", image.size, tuple(colors["background_rgb"])))
    r, g, b = delta.split()
    matches = ImageChops.lighter(r, ImageChops.lighter(g, b)).point(lambda v: 255 if v <= 6 else 0)
    # The ground grid can subdivide a gap. Trace the dark span between the
    # lips but require a core of adjacent pixels matching the real backdrop.
    dark = image.convert("L").point(lambda v: 255 if v < colors["luma_threshold"] else 0)
    gap = ImageChops.darker(dark, prior)
    # Detect the actual saturated amber/red cursor. Permanently excluding
    # the old grip position would mask the very opening left by a pull.
    w, h = image.size
    for u, v in colors["pointer_positions"]:
        x, y, radius = round(w*u), round(h*v), round(.09*h)
        region = (x-radius, y-radius, x+radius, y+radius)
        red, _, blue = image.crop(region).split()
        if ImageChops.subtract(red, blue).point(lambda n: 255 if n > 70 else 0).histogram()[255] >= 12:
            ImageDraw.Draw(gap).ellipse(region, fill=0)
    if not gap.getbbox():
        return None
    # Search both axes. A minimum 2 px gap must span three adjacent scanlines
    # and have at least two cloth pixels within 8 px of either lip on each.
    for vertical in (True, False):
        holes, fabric, backdrop = gap, material, matches
        if vertical:
            holes, fabric, backdrop = (im.transpose(Image.Transpose.TRANSPOSE) for im in (holes, fabric, backdrop))
        w = holes.width
        _, y0, _, y1 = holes.getbbox()
        runs, surface, core = holes.tobytes(), fabric.tobytes(), backdrop.tobytes()
        previous = []
        for y in range(y0, y1):
            current = []
            for run in re.finditer(b"\xff{2,}", runs[y*w:(y+1)*w]):
                a, b = run.span()
                if a < 8 or b+8 > w or b-a > .12*image.height or b"\xff\xff" not in core[y*w+a:y*w+b]:
                    continue
                if (surface[y*w+a-8:y*w+a].count(255) < 2 or
                        surface[y*w+b:y*w+b+8].count(255) < 2):
                    continue
                n = 1 + max((depth for lo, hi, depth in previous if lo < b and hi > a), default=0)
                if n >= 3:
                    return dict(axis="vertical" if vertical else "horizontal",
                                preview_xy=[y, (a+b)//2] if vertical else [(a+b)//2, y],
                                gap_px=b-a, consecutive_lines=n)
                current.append((a, b, n))
            previous = current
    return None


def collect(folder, screens, shot, controls):
    rows, pages = read_frames(folder)
    field = "cuts" if shot == "cut" else "tears"
    event = next((p["host_frame"] for p in pages if p[field] > 0), None)
    check(event is not None, f"No effective {shot}, see {folder / 'controls.json'}")
    for f in range(event-PRE, event+POST+1):
        samples = rows[f].pop("preview_samples", [])
        check(len(samples) == 1, f"Expected one preview sample at frame {f}, found {len(samples)}")
        rows[f]["cpu"], rows[f]["cpu_line"] = samples[0]
    check(sum("blade" in row for row in rows.values()) == int(shot == "cut"), "Unexpected effective cut count")
    page = rows[event]["page"]
    check(page["topology"] != rows[event-1]["page"]["topology"], "Damage left the topology unchanged")
    matches = [m for m in rows[event].get("meshes", []) if m["revision"] == page["topology"]
               and m["cuts"] == page["cuts"] and m["tears"] == page["tears"]]
    check(len(matches) == 1, "No unique same-frame mesh for this topology")
    mesh = matches[0]
    check(mesh["line"] < rows[event]["capture_line"], "Readback preceded mesh preparation")
    if shot == "cut":
        blade = rows[event]["blade"]
        check(page["cutting"] and blade["segments"] == blade["cuts"] == mesh["cuts"] and
              blade["id"] == mesh["id"] and blade["revision"] == mesh["revision"] and
              blade["start_us"] <= blade["published_us"] <= mesh["ready_us"], "Shifted blade event")
    else:
        check(rows[event]["cpu"]["steps"] > 0 and controls["before"]["grabbing"] == controls["held"]["grabbing"] == "1"
              and controls["after"]["grabbing"] == "0" and
              int(controls["held"]["torn"]) > 0 and not any(p["cuts"] for p in pages),
              "Unconfirmed held stress fracture")
    x, y, width, height = controls["rect"]
    rect = tuple(round(v*SCALE) for v in (x, y, x+width, y+height))
    check(0 <= rect[0] < rect[2] <= SIZE[0] and 0 <= rect[1] < rect[3] <= SIZE[1], "Viewport outside screen")
    evidence = []
    calibration = None
    used = set()
    for f in range(event-PRE, event+POST+1):
        row = rows[f]
        check(all(k in row for k in ("page", "cpu", "host", "screen")), f"Incomplete event coverage at {f}")
        cpu, p = row["cpu"], row["page"]
        check(p["live"] == p["playing"] == cpu["draws"] == 1 and cpu["vertices"] == p["vertices"] > 0
              and cpu["cuts"] == p["cuts"] and cpu["tears"] == p["tears"] and
              (p["width"], p["height"]) == (int(width), int(height)), f"Unexpected preview at {f}")
        check(row["cpu_line"] < row["capture_line"] and row["screen"] not in used, f"Invalid image join at {f}")
        used.add(row["screen"])
        path = screens / row["screen"]
        with Image.open(path) as im:
            check(im.mode == "RGB" and im.size == SIZE, f"Invalid screen at {f}")
            preview = im.crop(rect)
        # Preserve every original-colour viewport, including all negatives.
        target = folder / f"preview-{f:05d}.png"
        preview.save(target, compress_level=1)
        if f in (event-1, event, event+1):
            shutil.copyfile(path, folder / row["screen"])
        if f == event-PRE:
            calibration = calibrate(preview, controls)
        row.update(image=target.name, image_sha256=digest(target), source_sha256=digest(path),
                   candidate=gap_candidate(preview, calibration) if calibration else None)
        evidence.append(row)
    negative = [r["host"]["frame"] for r in evidence[:PRE] if r["candidate"]]
    first = next((r for r in evidence[PRE:] if r["candidate"]), None)
    mixed = next((r["host"]["frame"] for r in evidence if r["page"]["tears"] and r["page"]["cuts"]), None)
    reason = ("cannot separate linen and background" if not calibration else
              "candidate before damage" if negative else "no candidate in window" if not first else
              "tear and cut both present" if mixed and mixed <= first["host"]["frame"] else None)
    candidate = first["host"]["frame"] if not reason else None
    # A tear can occur anywhere within this frame's fixed ticks. Bound it by
    # the preceding host window return. Neither bound measures monitor latency.
    lower = rows[event]["blade"]["start_us"] if shot == "cut" else rows[event-1]["host"]["window_return_us"]
    upper = rows[candidate]["host"]["window_return_us"] if candidate else None
    if candidate:
        check(lower <= mesh["ready_us"] <= upper, "Non-monotonic evidence stamps")
    result = dict(shot=shot, event_host_frame=event, mesh=mesh, preview_pixels=rect,
                  calibration=calibration[0] if calibration else None, negative_candidates=negative,
                  first_mixed_frame=mixed, first_candidate_frame=candidate, inconclusive=reason,
                  candidate_frame_delta=candidate-event if candidate else None,
                  capture_run_upper_ms=(upper-lower+1)/1000 if candidate else None,
                  first_visible_pixel_ms=None, monitor_refresh_ms=None)
    write_json(folder / "evidence.json", dict(**result, frames=evidence))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("build/x64-Release"))
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--shot", choices=(*SHOTS, "both"), default="both")
    args = parser.parse_args()
    build = args.build.resolve(strict=True)
    check(sys.platform == "win32" and HERE.parents[2] in build.parents, "Use a Windows build in this checkout")
    out = build / "benchmarks" / f"visible-{args.backend}-{datetime.now():%Y%m%d-%H%M%S-%f}"
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    report = dict(backend=args.backend, config=args.config, client=SIZE, shots={},
                  method="Hidden Editor, live curtain page, main target after UI and before swap. "
                         "First new backdrop-coloured gap candidate in the interior ROI only. "
                         "Inspect unannotated PNGs to reject folds and silhouette changes. "
                         "Upper bound includes tracing and readback, from blade edit or pre-tear window return "
                         "through candidate window return. No monitor observation or pacing score.")
    for shot in SHOTS if args.shot == "both" else (args.shot,):
        folder = out / shot
        folder.mkdir()
        # Keep raw images if the join fails so even the failing host frame
        # can be inspected. Only prune this child's captures after archiving.
        screens = folder / "raw"
        screens.mkdir()
        controls = launch(build, args, folder, screens, shot)
        result = collect(folder, screens, shot, controls)
        report["shots"][shot] = result
        write_json(out / "summary.json", report)
        for path in screens.glob("screen-*.ppm"):
            path.unlink()
        screens.rmdir()
        print(shot, "event", result["event_host_frame"], "gap candidate", result["first_candidate_frame"],
              result["inconclusive"] or "review required", flush=True)


if __name__ == "__main__":
    main()
