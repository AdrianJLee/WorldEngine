"""Drive persistent damage on a staged ClothShowcase. No editor input is injected."""
import argparse
import csv
import ctypes
import os
import re
import subprocess
import sys
import time
from collections import Counter, defaultdict
from datetime import datetime
from pathlib import Path

from editor import check_diagnostics
from run import BUDGET, HERE, check, digest, display, distribution, metrics, pacing, read_trace, stage, write_json


# CountPieces separates active, sleeping and retired free components. The
# portion still attached to a rail or skeleton does not count as a fragment.
SCENE = ("active", "sleeping", "recycled", "active_vertices", "constraints", "pressure",
         "solve_ms", "collision_ms", "topology_ms", "publish_ms")
PIECES = ("live_fragments", "detached", "new_detached", "new_recycled", "lost_detached", "lost_recycled")
TIMINGS = ("interval_ms", "begin_ms", "update_ms", "ui_ms", "present_ms", "window_ms",
           "swap_interval_ms", "swap_wait_ms", "cpu_ms", "cut_ms", "cut_span_ms", "cut_present_ms",
           "cut_overlap_ms", "fixed_ms", "gpu",
           "deform_ms", "shadow_ms", "surface_ms", "velocity_ms")


class ProcessMemory(ctypes.Structure):
    # PROCESS_MEMORY_COUNTERS_EX. The process handle belongs only to this run.
    _fields_ = [("cb", ctypes.c_uint32), ("faults", ctypes.c_uint32)] + [
        (key, ctypes.c_size_t) for key in ("peak_ws", "ws", "peak_paged", "paged", "peak_nonpaged",
                                          "nonpaged", "pagefile", "peak_pagefile", "private")]


def watch_memory(proc, folder, args):
    sample = ctypes.WinDLL("kernel32", use_last_error=True).K32GetProcessMemoryInfo
    sample.argtypes = (ctypes.c_void_p, ctypes.POINTER(ProcessMemory), ctypes.c_uint32)
    sample.restype = ctypes.c_int
    mem = ProcessMemory()
    mem.cb = ctypes.sizeof(mem)
    started = time.monotonic()
    offset = 0
    last_frame = 0
    pending = b""
    # Record the last logged cloth frame as a lower bound on the sample time.
    # This keeps cold startup allocations separate from the steady window.
    with (folder / "stdout.log").open("rb") as log, (folder / "memory.csv").open(
            "w", encoding="ascii", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(("launch_s", "last_logged_frame", "working_set_bytes", "private_bytes"))
        while True:
            remaining = args.timeout - (time.monotonic() - started)
            if remaining <= 0:
                raise subprocess.TimeoutExpired(proc.args, args.timeout)
            try:
                return proc.wait(timeout=min(1, remaining))
            except subprocess.TimeoutExpired:
                data, _, pending = (pending + log.read()).rpartition(b"\n")
                if b"WLD_AUTOPLAY: entered Play" in data:
                    offset = args.warmup
                    data = data.split(b"WLD_AUTOPLAY: entered Play", 1)[1]
                    last_frame = offset
                frames = re.findall(rb"\[cloth-cpu\] frame=(\d+)", data)
                if frames:
                    last_frame = int(frames[-1]) + offset
                if not sample(int(proc._handle), ctypes.byref(mem), mem.cb):
                    if proc.poll() is not None:
                        return proc.returncode
                    raise ctypes.WinError(ctypes.get_last_error())
                writer.writerow((round(time.monotonic()-started, 4), last_frame,
                                 mem.ws, mem.private))
                out.flush()


def memory_stats(folder, start, stop, trace):
    with (folder / "memory.csv").open(encoding="ascii", newline="") as stream:
        samples = [{k: float(v) for k, v in row.items()} for row in csv.DictReader(stream)
                   if start < int(row["last_logged_frame"]) <= stop]
    if len(samples) < 2:
        return dict(samples=len(samples))
    # Report both resident and private committed memory. Working set alone
    # can shrink because Windows trims pages, even when allocation grows.
    result = {"samples": len(samples), "span_s": samples[-1]["launch_s"] - samples[0]["launch_s"],
              "max_gap_s": max(b["launch_s"]-a["launch_s"] for a, b in zip(samples, samples[1:]))}
    for key in ("working_set_bytes", "private_bytes"):
        values = [s[key] for s in samples]
        result[key] = dict(first=values[0], last=values[-1], peak=max(values), growth=values[-1]-values[0])
    minutes = defaultdict(list)
    for sample in samples:
        row = trace[int(sample["last_logged_frame"])-1]
        minutes[int((row["start_ms"]-trace[start]["start_ms"])/60000)].append(sample)
    result["minutes"] = [dict(minute=m+1, samples=len(batch), last_private_bytes=batch[-1]["private_bytes"],
                              peak_private_bytes=max(s["private_bytes"] for s in batch),
                              last_working_set_bytes=batch[-1]["working_set_bytes"])
                         for m, batch in sorted(minutes.items())]
    return result


def launch(build, folder, args):
    drive = (f"local warmup, cutGoal, duration = {args.warmup}, {args.cuts}, {args.seconds}\n"
             + (HERE / "Pile.luau").read_text(encoding="utf-8"))
    project = stage(build, folder, args, host=args.host, config=args.config, drive=drive)
    exe = build / args.host / args.config / f"{args.host}.exe"
    argv = [exe, "--project", project]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=args.client,
               WLD_CLOTH_CPU_TIMING="1", WLD_CLOTH_GPU_TIMING="1",
               WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"), WLD_LOG_FILE=str(folder / "host.log"))
    if args.step_timing:
        env["WLD_CLOTH_STEP_TIMING"] = "1"
    if args.seconds:
        env["WLD_FRAME_TIMING_CAP"] = "262144"
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    if args.host == "Editor":
        argv += ["-scene", project / "assets/scenes/ClothShowcase.wlevel"]
        env.update(WLD_HEADLESS="1", WLD_WUI_LAYOUT_PATH=str(folder / "layout.json"),
                   WLD_AUTOPLAY=str(args.warmup + 1))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    with (folder / "stdout.log").open("wb") as log, (folder / "stderr.log").open("wb") as err:
        with subprocess.Popen(argv, cwd=project, env=env, startupinfo=startup, stdout=log, stderr=err) as proc:
            try:
                code = watch_memory(proc, folder, args) if args.seconds else proc.wait(timeout=args.timeout)
            except BaseException:
                if proc.poll() is None:
                    proc.terminate()
                raise
    (folder / "exit.txt").write_text(str(code), encoding="ascii")
    check(code == 0, f"{args.host} exited with {code}, see {folder}")


def events(raw, name):
    for line in raw.splitlines():
        if f"[pile-{name}]" in line:
            event = {}
            for key, value in re.findall(r"(\w+)=([\w.+-]+)", line.split(f"[pile-{name}]", 1)[1]):
                event[key] = value if key in ("owner", "phase", "quality") else float(value)
            yield event


def score(rows):
    result = metrics(rows)
    if int(rows[-1]["frame"] - rows[0]["frame"]) + 1 == len(rows):
        result.update(pacing(rows))
    if "new_detached" in rows[0]:
        for key in SCENE + PIECES:
            # Compare active frames across versions. Old traces repeat
            # the last tick on render-only frames, new traces report zero.
            latest_tick = key in ("solve_ms", "collision_ms")
            result[key] = distribution(row[key] for row in rows if not latest_tick or row["steps"])
        result["changes"] = {key: sum(row[key] for row in rows) for key in PIECES[2:]}
    result["individual_p99_pass"] = all(not result[k] or result[k][2] <= 16.67
                                        for k in ("interval_ms", "swap_interval_ms"))
    result["worst_interval_ms"] = distribution(max(row["interval_ms"], row.get("swap_interval_ms", 0))
                                               for row in rows)
    result["worst_p99_pass"] = result["worst_interval_ms"][2] <= 16.67
    result["p99_pass"] = result["individual_p99_pass"] and result["worst_p99_pass"]
    return result


def realtime_checks(report):
    # A grip action can last hundreds of frames with only a handful of
    # fractures. Score those actual events even when the entire run passes.
    checks = {}
    for key in ("all", "effective", "torn_edges"):
        sample = report["all"] if key == "all" else report["phases"].get(key)
        checks[key] = dict(n=sample["n"] if sample else 0,
                           p99_ms=sample["worst_interval_ms"][2] if sample else None,
                           passed=bool(sample and sample["p99_pass"]))
    return dict(checks=checks, passed=all(test["passed"] for test in checks.values()))


def damage(inputs):
    last_effective = next((i for i in reversed(inputs) if i["delta"] > 0), None)
    return dict(attempts=len(inputs), effective=sum(i["delta"] > 0 for i in inputs),
                empty=sum(i["delta"] == 0 for i in inputs), segments=sum(i["delta"] for i in inputs),
                last_effective_input=last_effective["input"] if last_effective else None,
                no_faces=sum(i.get("before_faces", i["faces"]) == 0 for i in inputs),
                no_surface=sum(bool(i.get("no_surface")) for i in inputs))


def milestone(inputs, rows):
    last = rows[-1]
    return dict(damage=damage(inputs), timing=score(rows), vertices_at_end=last["sim"],
                tears_at_end=last["tears"],
                scene_at_end={key: last[key] for key in SCENE + PIECES[:2] if key in last})


def account_frames(rows, previous):
    # The displayed cloth state is published after all fixed ticks and the
    # script input. Count every frame, including falls/tears without a blade.
    # Old executables lack these counters. Never infer them from knife edges.
    extended = all(key in previous for key in SCENE)
    for row in rows:
        check(all((key in row) == extended for key in SCENE), "Incomplete scene telemetry")
        row["new_tears"] = row["tears"] - previous["tears"]
        row["new_segments"] = row["cuts"] - previous["cuts"]
        check(min(row["new_tears"], row["new_segments"]) >= 0, "Damage reset")
        row["over_budget"] = int(max(row["interval_ms"], row.get("swap_interval_ms", 0)) > BUDGET)
        if extended:
            row["live_fragments"] = row["active"] + row["sleeping"]
            row["detached"] = row["live_fragments"] + row["recycled"]
            before = previous["active"] + previous["sleeping"] + previous["recycled"]
            delta = row["detached"] - before
            retired = row["recycled"] - previous["recycled"]
            row["new_detached"], row["lost_detached"] = max(0, delta), max(0, -delta)
            row["new_recycled"], row["lost_recycled"] = max(0, retired), max(0, -retired)
            check(0 <= row["active_vertices"] <= row["sim"] and 0 <= row["pressure"] <= 1,
                  f"Invalid published scene counts at frame {row['frame']}")
        previous = row


def write_timeline(folder, rows, inputs, offset):
    # Keep the original script frame and a separate application frame for
    # matching frames.csv, particularly in Editor after the transition to Play.
    keys = ("host_frame", "frame", "start_ms", "phase", "inputs_so_far", "input", "owner", "vertex",
            "floor", "repeat_zone", "segments", "delta", "before_faces", "faces", "no_surface",
            "owner_speed", "owner_depth_mm", "stress", "contact", "owner_active", "owner_sleeping",
            "owner_recycled", "new_segments", "new_tears", "cuts", "tears", "sim", "render",
            "layer_contacts", "touching_cloths", "max_speed", "depth_mm", "steps", "over_budget",
            "quality", "budget_ms", "substeps", "iterations", "render_detail", "quality_reasons",
            "before_revision", "revision", "timing_version", "batch_count", "fixed_substeps")
    by_frame = {int(i["frame"])+offset: i for i in inputs}
    check(len(by_frame) == len(inputs), "Duplicate input on a presentation")
    count = 0
    with (folder / "inputs.csv").open("w", newline="", encoding="utf-8") as out, \
            (folder / "over-budget.csv").open("w", newline="", encoding="utf-8") as late:
        writer, over = (csv.DictWriter(stream, fieldnames=keys + SCENE + PIECES + TIMINGS,
                                       extrasaction="ignore") for stream in (out, late))
        writer.writeheader()
        over.writeheader()
        for row in rows:
            host_frame = int(row["frame"])
            event = by_frame.get(host_frame, {})
            count += bool(event)
            check(row["new_segments"] == event.get("delta", 0), f"Unattributed cuts at frame {host_frame}")
            record = {**event, **row, "host_frame": host_frame, "frame": host_frame-offset, "inputs_so_far": count}
            writer.writerow(record)
            if row["over_budget"]:
                over.writerow(record)
    check(count == len(inputs), "Missing input frame in timeline")


def input_windows(rows, inputs, offset, full):
    # Use half-open ranges ending just before the next batch's first input.
    # The final batch includes its entire recovery tail. No slow frame can
    # fall into a gap or be counted twice, even in the ten-minute run.
    result = []
    left = 0
    for first in range(0, len(inputs), 100):
        end = min(first + 100, len(inputs))
        right = (int(inputs[end]["frame"]) + offset - int(rows[0]["frame"])
                 if end < len(inputs) else len(rows))
        batch = rows[left:right]
        result.append(dict(first_input=first+1, last_input=end, first_frame=int(batch[0]["frame"]),
                           last_frame=int(batch[-1]["frame"]), **milestone(inputs[first:end], batch)))
        left = right
    for key in ("n", "over_budget_frames", "interval_ms_exceed", "swap_interval_ms_exceed"):
        check(sum(window["timing"][key] for window in result) == full[key], "Batch totals differ: " + key)
    check(sum(row["over_budget"] for row in rows) == full["over_budget_frames"], "Lost over-budget frame")
    for key, total in full.get("changes", {}).items():
        check(sum(window["timing"]["changes"][key] for window in result) == total,
              "Batch fragment counts differ: " + key)
    return result


def cycle_timing(raw, config, rows, inputs, offset):
    cycles = list(events(raw, "cycle"))
    if not cycles:
        return []  # pre-cycle logs remain readable
    rounds = config["seconds"] // 15
    first = int(rows[0]["frame"]) - offset
    origin = first
    previous = 0
    for cycle in cycles:
        count = int(cycle["total"])
        check(first == cycle["first_frame"] <= cycle["last_frame"], "Gap or overlap in timed cycles")
        check(count-previous == cycle["attempts"] and previous <= count <= cycle["goal"],
              "Invalid input count in timed cycle")
        check(cycle["goal"] == (config["cuts"]*int(cycle["cycle"])+rounds-1)//rounds, "Wrong burst target")
        check(all(first <= i["frame"] <= cycle["last_frame"] for i in inputs[previous:count]),
              "Input reported in the wrong cycle")
        frames = rows[first-origin:int(cycle["last_frame"])+1-origin]
        cycle["phase_frames"] = dict(Counter(row["phase"] for row in frames))
        check(cycle["phase_frames"].get("cut", 0) == cycle["attempts"], "Burst cadence mismatch")
        cycle["missing_phases"] = [p for p in ("tear", "rest", "layer", "release") if p not in cycle["phase_frames"]]
        cycle["over_budget_frames"] = sum(row["over_budget"] for row in frames)
        cycle["pending"] = cycle["goal"] - count
        first, previous = int(cycle["last_frame"])+1, count
    check(previous == len(inputs) and first+offset == int(rows[-1]["frame"])+1, "Incomplete cycle trace")
    return cycles


def collect(folder, config):
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    check_diagnostics(folder, config["backend"], raw)
    check("[pile-error]" not in raw and raw.count("[cloth-stress] ready persistent pile") == 1,
          "Script failed or restarted. Check stdout.log")
    cfg = config["config"]
    expected = folder / f"project/build/x64-{cfg}/bin/{cfg}/Game/{cfg}/Game.dll"
    modules = re.findall(r"\[game-module\] loaded(?: the project build)?: (.+)", raw)
    check(len(modules) == 1 and Path(modules[0].strip()) == expected, "Did not load the staged Game.dll")
    client = config.get("client", "2560x1440")
    check(f"[window] hidden client {client} (requested {client})" in raw, "Unverified hidden client area")
    window, = events(raw, "window")
    check((window["width"], window["height"]) == tuple(map(int,client.split("x"))), "Wrong window size")
    # WUI reports floating-point panel bounds. The scene target uses the
    # integer part of those bounds, independently of the outer client size.
    viewport = int(window["view_width"]), int(window["view_height"])
    check(viewport == (2560, 1440), f"Wrong {config['host']} scene viewport: {viewport}")
    offset = config["warmup"] if config["host"] == "Editor" else 0
    trace = read_trace(folder, config, host=config["host"], edit_frames=offset)
    observations = list(events(raw, "sample"))
    inputs = list(events(raw, "input"))
    check(observations and observations[0]["phase"] == "start" and observations[-1]["phase"] == "end",
          "Missing session boundaries")
    start = offset + int(observations[0]["frame"]) - 1
    stop = offset + int(observations[-1]["frame"]) - 1
    check(stop + 8 <= len(trace), "Missing GPU drain")
    rows = trace[start:stop]
    check(rows, "Empty measurement window")
    check(start == offset + config["warmup"] and rows[0]["phase"] == "cut"
          and trace[stop]["phase"] == "drain", "Shifted measurement boundaries")
    if not config["seconds"]:
        check(len(rows) == len(inputs), "Unscored frame in continuous-cut window")
    account_frames(rows, trace[start-1])
    groups = defaultdict(list)
    targets = defaultdict(list)
    milestones = {}
    effective_milestones = {goal: None for goal in (100, 500, 1000) if goal <= config["cuts"]}
    total = trace[start-1]["cuts"]
    for number, event in enumerate(inputs, 1):
        index = offset + int(event["frame"]) - 1
        check(event["input"] == number and start <= index < stop, "Non-contiguous or misplaced input")
        row = trace[index]
        total += event["delta"]
        check(event["segments"] == event["delta"] and row["cuts"] == total,
              f"Blade and CPU damage disagree at frame {index+1}")
        if config.get("quality"):
            check(event.get("quality") == config["quality"], "Project quality override not applied")
            target = {"full": 0, "adaptive": 6, "budget": config["budget_ms"]}[config["quality"]]
            check(abs(event["budget_ms"]-target) < 1.e-4, "Wrong applied budget")
            check(min(event["substeps"], event["iterations"], event["render_detail"]) > 0,
                  "Missing solver or renderer sample")
        mode = "effective" if event["delta"] else "empty"
        groups[mode].append(row)
        for key in ("active", "sleeping", "recycled"):
            event["owner_" + key] = event.pop(key, None)
        targets[event["owner"]].append(event)
        for tag in ("floor", "repeat_zone"):
            if event[tag]:
                targets[tag].append(event)
                groups[tag].append(row)
        if number in (100, 500, 1000, config["cuts"]):
            milestones[number] = milestone(inputs[:number], trace[start:index+1])
        effective = len(groups.get("effective", ()))
        if mode == "effective" and effective in effective_milestones:
            effective_milestones[effective] = milestone(inputs[:number], trace[start:index+1])
    write_timeline(folder, rows, inputs, offset)
    following_damage = False
    for row in rows:
        groups[row["phase"]].append(row)
        if row["new_tears"]:
            groups["torn_edges"].append(row)
        if following_damage and row["steps"]:
            groups["following_step"].append(row)
            if row.get("constraints", 0):
                groups["following_contacts"].append(row)
            following_damage = False
        following_damage |= bool(row["new_segments"] or row["new_tears"])
        if row["steps"] > 1:
            groups["catchup"].append(row)
        if row["steps"] and row["layer_contacts"] and row["phase"] == "layer":
            groups["loaded_grabs"].append(row)
            if row["touching_cloths"] == 3 and row["layer_contacts"] >= 2:
                groups["three_way_contact"].append(row)
    full = score(rows)
    # CSV timestamps and intervals are independently rounded to 1e-6 ms.
    span = trace[stop]["start_ms"] - rows[0]["start_ms"]
    check(abs(span - 1000*full["duration"]) <= (len(rows)+2)*1e-6, "Measurement time gap")
    windows = input_windows(rows, inputs, offset, full)
    cycles = cycle_timing(raw, config, rows, inputs, offset)
    grips = list(events(raw, "grip"))
    sleeping_grips = [g for g in grips if g["resting"] == 1 and g["accepted"]]
    awake = [g for g in sleeping_grips if g["woke"]]
    forward = [g for g in awake if g["forward_m"] > 0]
    wakes = [g for g in forward if g["forward_m"] > g["pitch_m"]]
    wake_status = "not sampled"
    if any(g["resting"] >= 0 for g in grips):
        wake_status = "no sleeping vertex grabbed"
    if sleeping_grips:
        wake_status = "verified" if len(wakes) == len(sleeping_grips) else (
            "partial" if wakes else "no verified motion")
    memory = memory_stats(folder, start, stop, trace) if config["seconds"] else None
    peaks = {key: max(rows, key=lambda row: row[key]) for key in ("max_speed", "depth_mm", "layer_contacts")}
    report = dict(settings=config, window=window, sha256=digest(folder / "frames.csv"),
                  all=full, damage=damage(inputs), milestones=milestones, samples=observations,
                  input_windows=windows, cycles=cycles, scene_telemetry="new_detached" in rows[0],
                  scored_frames=dict(first=start+1, last=stop, warmup_and_edit=start, drain=len(trace)-stop),
                  timing_scope=dict(fixed_ms="all fixed steps of this frame",
                                    solve_ms="latest coupled step, summaries omit frames without a fixed step",
                                    collision_ms="latest coupled step, summaries omit frames without a fixed step",
                                    topology_ms="latest tear time plus current blade work across cloths",
                                    publish_ms="latest publication per cloth, summed"),
                  effective_milestones=effective_milestones, peaks=peaks,
                  wake_checks=dict(status=wake_status, resting_grabs=len(sleeping_grips),
                                   awakened=len(awake), moved_forward=len(forward), verified_motion=len(wakes)),
                  memory=memory, grips=grips, newly_torn_edges=rows[-1]["tears"]-trace[start-1]["tears"],
                  no_surface=[s for s in observations if s["faces"] == 0 or s.get("no_surface")],
                  targets={k: damage(v) for k, v in targets.items()},
                  phases={k: score(v) for k, v in groups.items()})
    if rows[0].get("timing_version", 0) >= 2:
        report["timing_scope"] = dict(fixed_ms="all scene ticks including preparation and tear",
            solve_ms="all solver batches once, active frame quantiles",
            collision_ms="all collision passes once, active frame quantiles",
            topology_ms="all stress tears plus blade edits, excluding publication",
            publish_ms="all publications including immediate blade feedback",
            cut_ms="immediate blade edit including publication; overlaps topology and publish")
        check(all(r["steps"] or (r["solve_ms"] == r["collision_ms"] == 0) for r in rows),
              "Render-only frame reused stale solver time")
    if "cut_span_ms" in rows[0]:
        report["timing_scope"].update(
            cut_span_ms="entire synchronous edit, including any wait to present the previous image",
            cut_present_ms="time inside host presentation during the edit",
            cut_overlap_ms="worker kernel interval intersected with that presentation interval",
            cut_ms="cut_span_ms minus uncovered presentation wait, including immediate publication")
        check(all(0 <= r["cut_overlap_ms"] <= min(r["cut_present_ms"], r["cut_ms"]) + 1e-5 and
                  abs(r["cut_ms"] + r["cut_present_ms"] - r["cut_overlap_ms"] - r["cut_span_ms"]) < 1e-5
                  for r in rows), "Cut and presentation intervals do not reconcile")
    report["realtime"] = realtime_checks(report)
    write_json(folder / "summary.json", report)
    for window in windows:
        display(f"inputs {window['first_input']}-{window['last_input']}", window["timing"])
        if "changes" in window["timing"]:
            print("Scene fragments:", window["timing"]["changes"])
    for key, result in milestones.items():
        display(f"through {key} inputs", result["timing"])
        print(result["damage"])
    for key, result in effective_milestones.items():
        if result:
            print(f"{key} effective cuts after {result['damage']['attempts']} attempts")
        else:
            print(f"{key} effective cuts not reached")
    display("all", full)
    print("Target breakdown:", report["targets"])
    print("Peaks:", ", ".join(f"{key}={row[key]:.4f} at frame {int(row['frame'])}"
                              for key, row in peaks.items()))
    for name in ("effective", "empty", "floor", "tear", "torn_edges", "following_contacts",
                 "rest", "layer", "loaded_grabs", "release"):
        if name in report["phases"]:
            display(name, report["phases"][name])
    if memory:
        print("Sampled process memory:", {k: v for k, v in memory.items() if k != "minutes"})
        if cycles:
            print("Timed cycles:", len(cycles), "Missed burst targets:", sum(c["pending"] > 0 for c in cycles))
            print("Cycles with missing interaction phases:", sum(bool(c["missing_phases"]) for c in cycles))
        print("Resting fragment grabs:", report["wake_checks"])
    if report["no_surface"]:
        print("No remaining surface:", report["no_surface"])
    print(f"Combined P99: {full['worst_interval_ms'][2]:.4f} ms; longest late run: {full['longest_over_budget']}")
    print("All frames P99 <= 16.67 ms:", "PASS" if full["p99_pass"] else "MISSED")
    for name, value in report["realtime"]["checks"].items():
        if name == "all":
            continue
        result = f'{value["p99_ms"]:.4f} ms' if value["n"] else "not sampled"
        print(f'{name} combined P99 ({value["n"]} frames): {result}', "PASS" if value["passed"] else "MISSED")
    check(all(r["draws"] == 3 and r["sim"] > 0 for r in rows), "Missing simulated cloth")
    check(all(r["render_draws"] == 3 and r["render"] > 0 for r in rows if "gpu" in r), "Missing drawn cloth")
    check(len(inputs) == config["cuts"], "Missing attempts; see actual counts in summary.json")
    check(full["gpu_samples"] >= len(rows)*.99, "Insufficient GPU timestamp coverage")
    check(all(report["targets"].get(k, {}).get("effective", 0) for k in ("curtain", "cape", "skirt")),
          "Missing damage on at least one cloth, see summary.json")
    if config["seconds"]:
        check(full["duration"] >= config["seconds"], "Measurement ended before the requested duration")
        if cycles:
            check(len(cycles) == config["seconds"]//15 and cycles[-1]["elapsed"] >= config["seconds"],
                  "Missing timed cycle or early exit")
        check(memory["samples"] >= 2, "Missing in-session memory samples")
        check(groups["rest"] and groups["loaded_grabs"] and groups["release"], "Incomplete pile recovery cycle")
        check(len(awake) == len(sleeping_grips), "An accepted grip left a sleeping fragment asleep")
        check(not sleeping_grips or wakes, "No sleeping fragment moved by more than a mesh pitch")
        for owner in ("curtain", "cape", "skirt"):
            check(any(g["owner"] == owner and g["phase"] == "layer" and g["accepted"]
                      and g["forward_m"] > g["pitch_m"] for g in grips), "No verified pull on " + owner)
    return report["realtime"]["passed"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--host", choices=("Runtime", "Editor"), default="Runtime")
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--warmup", type=int, default=180)
    parser.add_argument("--cuts", type=int, default=1000, help="Input attempts, including empty sweeps")
    parser.add_argument("--seconds", type=int, default=0,
                        help="0 for uninterrupted cuts, 600 for ten minutes of damage, rest and re-grabbing")
    parser.add_argument("--timeout", type=int, default=1200)
    parser.add_argument("--step-timing", action="store_true", help="Log each solver batch, including catch-up steps")
    parser.add_argument("--quality", choices=("full", "adaptive", "budget"), help="Override staged project quality")
    parser.add_argument("--budget-ms", type=float, default=6.0, help="Custom scene budget in ms, for --quality budget")
    parser.add_argument("--strict", action="store_true",
                        help="Require all, effective cut and new tear frames each to have samples and P99 <= 16.67 ms")
    parser.set_defaults(every_frame=False, project_defaults=True, present_wait=None)
    args = parser.parse_args()
    if not .5 <= args.budget_ms <= 16:
        parser.error("Budget must be between 0.5 and 16 ms")
    # Account for the default Inspector and bottom dock in the hidden
    # Editor. Always verify the resulting dimensions from the live scene.
    args.client = "3369x1912" if args.host == "Editor" else "2560x1440"
    if sys.platform != "win32" or args.warmup < 2 or args.cuts < 10 or args.timeout < 1:
        parser.error("Requires Windows, at least two warmup frames, ten inputs and a positive timeout")
    if args.seconds and not 15 <= args.seconds < args.timeout:
        parser.error("--seconds needs at least 15 seconds for a cycle and must be less than --timeout")
    build = args.build.resolve(strict=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    folder = build / "benchmarks" / f"pile-{args.host}-{args.backend}-{stamp}"
    folder.mkdir(parents=True)
    print("Evidence:", folder, flush=True)
    config = {**vars(args), "build": str(build)}
    write_json(folder / "settings.json", config)
    launch(build, folder, args)
    passed = collect(folder, config)
    return int(args.strict and not passed)


if __name__ == "__main__":
    sys.exit(main())
