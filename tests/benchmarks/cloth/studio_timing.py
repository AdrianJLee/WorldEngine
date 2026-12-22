"""Compare live cloth timeline recording off/on in fresh hidden Editor processes.

python -B tests/benchmarks/cloth/studio_timing.py --build build/x64-Release --backend opengl
Repeat with --backend vulkan. Requires the harness, Editor and runtime from the same build.
"""

import argparse
import csv
import math
import re
import statistics
import sys
import time
from collections import defaultdict
from datetime import datetime
from pathlib import Path

from run import BUDGET, NUMBER, check, digest, distribution, pacing, write_json
from verify_controls import control_channel, private_project, run_editor, wait, widget


ASSET = "cloth/curtain.wcloth"
STROKE = [(0.09 + .42 * i / 10, .50 - .01 * i / 10) for i in range(11)]


def drive(stream, level, args, folder, recording):
    send, query, tree = control_channel(stream)

    def loaded():
        state = query("state.dump")
        return state if Path(state["scene"]) == level and state["window"] == list(map(int, args.size.split("x"))) else None

    state = wait("isolated ClothShowcase", loaded, 60)
    check(query("hello")["backend"] == args.backend, "Wrong renderer")
    send("asset.open", path=ASSET)

    def node(key):
        item = tree().get(widget(key, "cloth."))
        return item if item and item["panel"] == "cloth:" + ASSET and item["visible"] else None

    def values(key):
        item = node(key)
        return dict(re.findall(r"(\w+)=([\w.-]+)", item["value"])) if item else {}

    def click(key):
        item = wait(key, lambda: node(key))
        check(item["interactive"] and item["enabled"], item)
        send("ui.invoke", id=str(item["id"]))
        time.sleep(.15)

    def timeline():
        return values("timeline.status")

    wait("live preview", lambda: values("preview").get("playing") == "1")
    click("layout3d")
    wait("initial recording", lambda: int(timeline().get("count", "0")) > 0)
    if not recording:
        click("timeline.record")
    wait("recording toggle", lambda: timeline().get("recording") == str(int(recording)))
    click("timeline.clear")
    time.sleep(args.warmup)
    before = values("preview")
    first = timeline()
    check(before["live"] == before["playing"] == "1" and before["cuts"] == "0" and
          first["mode"] == "live" and first["recording"] == str(int(recording)), (before, first))
    view = node("preview")
    x, y, w, h = view["rect"]

    def event(action, point):
        # The hidden child's message queue owns these events. No system cursor.
        u, v = point
        send("ui.mouse." + action, window=view["window"], button="right",
             x=str(round(x + w * u)), y=str(round(y + h * v)))

    event("move", STROKE[0])
    time.sleep(.1)
    event("press", STROKE[0])
    try:
        wait("cut press consumed", lambda: node("preview")["focused"])
        for point in STROKE[1:]:
            event("move", point)
            time.sleep(.04)
    finally:
        event("release", STROKE[-1])
    # No IPC, screen capture or UI polling in the live post-cut window.
    # Analyze native start-to-start intervals afterwards, including overruns.
    time.sleep(args.seconds + 1.)
    final = values("preview")
    last = timeline()
    check(final["live"] == final["playing"] == "1" and int(final["cuts"]) > 0 and
          int(final["vertices"]) > int(before["vertices"]) and int(final["frame"]) > int(before["frame"]),
          f"Cut or live playback missing: {before} -> {final}")
    check(last["mode"] == "live" and first["recording"] == last["recording"] and
          (int(last["count"]) > 0) == recording and (int(last["bytes"]) > 0) == recording, last)
    write_json(folder / "controls.json", dict(client=state["window"], preview=view["rect"], before=before,
               after=final, timeline_before=first, timeline_after=last, stroke=STROKE))
    send("ui.close", panel="cloth:" + ASSET)
    wait("closed preview", lambda: not node("preview"))
    send("quit")


def trace(path):
    with path.open(encoding="utf-8-sig", newline="") as source:
        return [{k: float(v) if "." in v else int(v) for k, v in row.items()} for row in csv.DictReader(source)]


def stats(rows):
    if not rows:
        return None
    elapsed = sum(r["interval_ms"] for r in rows)
    check(elapsed > 0, "Invalid native frame intervals")
    added = [r for r in rows if r["appended"]]
    active = [r for r in rows if r["steps"] > 0 and r["batch_count"] > 0 and r["active_vertices"] > 0]
    moving = [r for r in active if r["max_speed"] > 0]
    fields = ("interval_ms", "update_ms", "ui_ms", "present_ms", "window_ms", "stage_ms", "cpu_ms",
              "fixed_ms", "cut_ms", "solve_ms", "collision_ms", "publish_ms", "record_ms")
    return dict(frames=len(rows), duration_ms=elapsed, fps=len(rows)*1000/elapsed,
                over_budget=sum(r["interval_ms"] > BUDGET for r in rows),
                fixed_steps=sum(int(r["steps"]) for r in rows), active_frames=len(active),
                no_step_frames=sum(not r["steps"] for r in rows), moving_frames=len(moving),
                solve_while_moving_ms=distribution(r["solve_ms"] for r in moving),
                appended=len(added), appended_bytes=sum(r["added_bytes"] for r in added),
                peak_retained_bytes=max(r["bytes"] for r in rows),
                added_sample_ms=distribution(r["record_ms"] for r in added),
                mean_record_ms=sum(r["record_ms"] for r in rows)/len(rows),
                active_fixed_ms=distribution(r["fixed_ms"] for r in active),
                **{k: distribution(r[k] for r in rows) for k in fields})


def collect(folder, args, recording):
    host = trace(folder / "frames.csv")
    studio = trace(folder / "studio.csv")
    cpu = defaultdict(list)
    with (folder / "console.log").open(encoding="utf-8", errors="replace") as source:
        for line in source:
            if "[cloth-cpu]" not in line:
                continue
            row = {key: float(v) for key, v in NUMBER.findall(line)}
            if row.get("asset_preview") == 1:
                cpu[int(row["host_frame"])].append(row)
    check(host and studio and cpu, "Missing host, studio or preview CPU trace. Rebuild Editor and WorldRuntime.")
    press = next((i for i, r in enumerate(studio) if r["cutting"]), None)
    check(press is not None and press > 0, "Missing the live press")
    release = next((i for i in range(press, len(studio)) if not studio[i]["cutting"]), None)
    check(release is not None, "Missing cut release")
    start = studio[press]["host_frame"]
    previous = studio[press-1]
    check(previous["cuts"] == 0, "Initial curtain was already cut")
    rows, post_ms = [], 0.
    for i in range(press, len(studio)):
        page = studio[i]
        frame = page["host_frame"]
        check(frame == start + len(rows) and frame <= len(host) and host[frame-1]["frame"] == frame,
              f"Missing or shifted host frame {frame}")
        check(len(cpu[frame]) == 1, f"Expected one preview CPU sample at host frame {frame}")
        main, work = host[frame-1], cpu[frame][0]
        check(main["ui_ms"] > 0 and main["ui_ms"] + .05 >= page["stage_ms"] + page["record_ms"],
              f"Workbench time outside UI interval at {frame}")
        check(work["draws"] == 1 and work["vertices"] == page["vertices"] > 0 and
              work["cuts"] == page["cuts"] >= previous["cuts"] and work["tears"] == page["tears"],
              f"Preview geometry mismatch at {frame}")
        check(page["live"] == page["playing"] == 1 and page["recording"] == int(recording),
              f"Paused, replaying or changed recording mode at {frame}")
        check(bool(page["added_bytes"]) == bool(page["appended"]) and
              (recording or not (page["appended"] or page["retained"] or page["bytes"] or page["record_ms"])),
              f"Recording state and allocation disagree at {frame}")
        new_cut = page["cuts"] - previous["cuts"]
        check(not new_cut or work["cut_ms"] > 0, f"Untimed cut at {frame}")
        # Scene CPU includes work also present in the stage or input path.
        # Keep the timings separate, never add them to derive host pacing.
        merged = {**work, **page, **main, "preview_frame": int(work["frame"]),
                  "new_segments": new_cut, "phase": "stroke" if i <= release else "post_cut"}
        rows.append(merged)
        previous = page
        if i > release:
            post_ms += main["interval_ms"]
            if post_ms >= args.seconds * 1000:
                break
    check(post_ms >= args.seconds*1000, "Short post-cut trace")
    dims = {(r["width"], r["height"]) for r in rows}
    check(len(dims) == 1 and min(next(iter(dims))) > 0, f"Unstable preview resolution {dims}")
    stroke = [r for r in rows if r["phase"] == "stroke"]
    post = rows[len(stroke):]
    cuts = [r for r in stroke if r["new_segments"]]
    check(cuts and stroke[-1]["cuts"] == post[-1]["cuts"] and
          cuts[-1]["topology"] != studio[press-1]["topology"], "No persistent new cut topology")
    check(any(r["steps"] and r["active_vertices"] and r["batch_count"] and r["max_speed"] > 0 for r in post)
          and post[-1]["revision"] > post[0]["revision"], "No moving simulated cloth after the cut")
    check(not recording or any(r["appended"] and r["added_bytes"] for r in post),
          "Enabled recording produced no post-cut samples")
    with (folder / "paired-frames.csv").open("w", encoding="utf-8", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    result = dict(recording=recording, client=args.size, preview=list(next(iter(dims))),
                  first_host_frame=start, last_host_frame=rows[-1]["host_frame"],
                  cut_segments=rows[-1]["cuts"], final_vertices=rows[-1]["vertices"], final_tears=rows[-1]["tears"],
                  stroke=stats(stroke), effective_cut_frames=stats(cuts), post_cut=stats(post),
                  pacing=pacing(post), slow_host_frames=[r["frame"] for r in rows if r["interval_ms"] > BUDGET])
    write_json(folder / "result.json", result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--config", choices=("Release", "Debug"), default="Release")
    parser.add_argument("--size", choices=("2560x1440", "1280x720"), default="2560x1440")
    parser.add_argument("--pairs", type=int, default=2, help="Alternate off/on and on/off order")
    parser.add_argument("--warmup", type=float, default=2., help="Live seconds before the stroke")
    parser.add_argument("--seconds", type=float, default=3., help="Unpolled post-cut seconds per run")
    args = parser.parse_args()
    check(sys.platform == "win32", "Windows Editor required")
    check(args.pairs > 0 and math.isfinite(args.warmup) and args.warmup >= 1 and
          math.isfinite(args.seconds) and args.seconds >= 1, "Use positive pairs and at least one second per window")
    build = args.build.resolve(strict=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    out = build / "benchmarks" / f"cloth-studio-{args.backend}-{stamp}"
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    project = private_project(args, build, out)
    source = project / "assets" / ASSET
    identity = digest(source)
    report = dict(backend=args.backend, config=args.config, asset=ASSET, asset_sha256=identity, client=args.size,
                  seconds=args.seconds, warmup=args.warmup, quantiles=["p50", "p95", "p99", "max"],
                  timing="Native host intervals. Stage includes preview submission. CPU and stage overlap. "
                         "Recording is the synchronous history update. Post-cut frames have no control traffic. "
                         "Paired host differences include runtime variance and possible cut geometry differences.",
                  pairs=[])
    preview_size = None
    for i in range(args.pairs):
        pair = {}
        for enabled in ((False, True) if i % 2 == 0 else (True, False)):
            key = "on" if enabled else "off"
            folder = out / f"{i+1:02d}-{key}"
            folder.mkdir()
            run_editor(args, build, project, folder,
                       timing_driver=lambda stream, level: drive(stream, level, args, folder, enabled))
            check(digest(source) == identity, "Live trial wrote the cloth asset")
            result = pair[key] = collect(folder, args, enabled)
            preview_size = preview_size or result["preview"]
            check(result["preview"] == preview_size, "Preview resolution changed between trials")
            print(folder.name, "pixels", preview_size, "segments", result["cut_segments"],
                  "post-cut host ms", result["post_cut"]["interval_ms"],
                  "samples", result["post_cut"]["appended"], flush=True)
        on, off = pair["on"]["post_cut"], pair["off"]["post_cut"]
        pair["matching_geometry_counts"] = all(pair["on"][key] == pair["off"][key]
                                               for key in ("cut_segments", "final_vertices", "final_tears"))
        pair["on_minus_off_ms"] = dict(host_p99=on["interval_ms"][2]-off["interval_ms"][2],
                                      ui_p99=on["ui_ms"][2]-off["ui_ms"][2],
                                      recording_per_frame=on["mean_record_ms"]-off["mean_record_ms"])
        report["pairs"].append(pair)
        report["median_paired_delta_ms"] = {k: statistics.median(p["on_minus_off_ms"][k] for p in report["pairs"])
                                            for k in pair["on_minus_off_ms"]}
        write_json(out / "summary.json", report)


if __name__ == "__main__":
    main()
