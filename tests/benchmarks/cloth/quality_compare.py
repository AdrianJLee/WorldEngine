"""Paired full-quality ClothShowcase runs in the hidden 2560x1440 Release Runtime.

python -B tests/benchmarks/cloth/quality_compare.py --backend opengl --rounds 2
python -B tests/benchmarks/cloth/quality_compare.py --backend vulkan --action tear
python -B tests/benchmarks/cloth/quality_compare.py --backend opengl --action contact --ticks 120
python -B tests/benchmarks/cloth/quality_compare.py --compare BEFORE_DIR AFTER_DIR

Each action starts from a fresh studio. Warmup and duration are simulation
ticks at 60 Hz. --compare only reads two existing session directories.
"""
import argparse
import csv
import json
import math
import os
import re
import subprocess
import sys
from collections import defaultdict
from datetime import datetime
from pathlib import Path
from statistics import mean

from editor import check_diagnostics
from pile import account_frames, events, score
from run import HERE, check, digest, distribution, read_trace, stage, write_json


# Like the shared loaded-contact window, an event ratio needs at least
# ten observations. A narrow intersection cannot represent either run.
MIN_PAIRED_TICKS = 10
MIN_PAIRED_FRACTION = .5


def prepare(build, folder, args, action):
    drive = (f'local warmup, ticks, action = {args.warmup}, {args.ticks}, "{action}"\n'
             + (HERE / "Quality.luau").read_text(encoding="utf-8"))
    project = stage(build, folder, args, drive=drive)
    manifest = (project / "project.we.yaml").read_text(encoding="utf-8")
    check(re.findall(r"^\s*fixed_step_hz:\s*([\d.]+)", manifest, re.M) == ["60"],
          "Review the input trajectories for the changed studio fixed rate")
    # The old manifest reader ignores the new full-mode fields. Lock its
    # per-instance controls too, using identical files on both sides.
    hashes = json.loads((folder / "hashes.json").read_text(encoding="utf-8"))
    for suffix in (5, 6, 7):
        panel = project / f"assets/levels/ClothShowcase/entities/98615000000000000{suffix}.entity"
        text = panel.read_text(encoding="utf-8")
        marker = "  World::ClothDamageComponent:\n"
        fields = ("AutoPerformance", "FragmentSleep", "SimplifyMesh", "RecycleDust")
        check(text.count(marker) == 1 and all(f"    {k}:" not in text for k in fields)
              and "    AutoLod: 0" in text and "    Detail: 5" in text, "Review changed studio defaults")
        panel.write_text(text.replace(marker, marker+"".join(f"    {k}: 0\n" for k in fields)), encoding="utf-8")
        hashes[str(panel.relative_to(build))] = digest(panel)
    write_json(folder / "hashes.json", hashes)
    # The manifest, camera, level, all cloth assets, materials, textures
    # and the exact driver must match. Game and engine binaries may differ.
    assets = {str((build / key).relative_to(project)): sha for key, sha in hashes.items()
              if (build / key).is_relative_to(project)}
    check("project.we.yaml" in assets and len(assets) > 10, "Missing staged project hashes")
    return project, assets


def launch(build, folder, project, args):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    # Capture during warmup. The script owns shutdown after a fixed-tick
    # window and a GPU drain, even though presentation counts vary.
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="2560x1440",
               WLD_CLOTH_CPU_TIMING="1", WLD_CLOTH_GPU_TIMING="1",
               WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"), WLD_LOG_FILE=str(folder / "host.log"),
               WLD_CAPTURE_PRESENT=str(folder / "present.ppm"), WLD_CAPTURE_PRESENT_FRAME="6",
               WLD_CAPTURE_PRESENT_QUIT="65536")
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0  # SW_HIDE
    with (folder / "stdout.log").open("wb") as out, (folder / "stderr.log").open("wb") as err:
        proc = subprocess.run([build / "Runtime/Release/Runtime.exe", "--project", project], cwd=project,
                              env=env, startupinfo=startup, stdout=out, stderr=err, timeout=args.timeout)
    (folder / "exit.txt").write_text(str(proc.returncode), encoding="ascii")
    check(proc.returncode == 0, f"Runtime exited with {proc.returncode}")


def longest_run(ticks):
    longest = streak = 0
    previous = None
    for tick in sorted(ticks):
        streak = streak+1 if previous == tick-1 else 1
        longest = max(longest, streak)
        previous = tick
    return longest


def contact_window(rows, warmup, gathers, cycles):
    # The last tick's contact counters repeat on no-step presentations.
    # Neither those nor catch-up totals prove an individual loaded tick.
    idle = [r["layer_contacts"] for r in warmup if r["steps"] == 1][-30:]
    check(len(idle) >= 15, "Insufficient single-tick warmup for a contact reference")
    threshold = distribution(idle)[1]
    phases = defaultdict(list)
    issues = []
    for row in rows:
        t = (int(row["last_tick"])-1)%120+1
        stage = ("pull" if t <= 32 else "loaded" if t <= 52 else "release" if t <= 60
                 else "stress" if t <= 90 else "recovery")
        row["gesture"] = stage if row["steps"] == 1 else "catchup" if row["steps"] else "no_step"
        row["contact_peak"] = int(row["gesture"] == "loaded" and row["touching_cloths"] >= 2
                                  and row["layer_contacts"] > threshold)
        if row["steps"] == 1:
            phases[stage].append(row)
        if row["contact_peak"]:
            phases["contact_peak"].append(row)
    for index in range(cycles):
        first = 120*index

        def ticks(label):
            return [r["last_tick"] for r in phases[label] if first < r["last_tick"] <= first+120]

        if longest_run(ticks("contact_peak")) < 3:
            issues.append(f"cycle {index+1} lacks sustained loaded ticks above warmup P95")
        if not ticks("release") or not ticks("recovery"):
            issues.append(f"cycle {index+1} lacks observed release or recovery")
        if not any(first+61 <= r["last_tick"] <= first+90 and r["new_tears"] for r in phases["stress"]):
            issues.append(f"cycle {index+1} lacks a confirmed tear during the stress pulls")
    for g in gathers:
        if (g["accepted"] <= 0 or g["forward_m"] <= g["pitch_m"]
                or g["release_radius_m"] + g["pitch_m"] >= g["initial_radius_m"]):
            issues.append(f"cloth {g['owner']} did not move toward the common target at tick {g['tick']}")
    peak = phases["contact_peak"]
    load = dict(warmup_layer_p95=threshold, loaded_single_ticks=len(phases["loaded"]),
                peak_ticks=len(peak), three_way_peak_ticks=sum(r["touching_cloths"] == 3 for r in peak),
                gather_targets=sum(g["accepted"] for g in gathers),
                gather_forward_m=sum(g["forward_m"] for g in gathers),
                gather_initial_radius_m=sum(g["initial_radius_m"] for g in gathers),
                gather_release_radius_m=sum(g["release_radius_m"] for g in gathers),
                loaded_mean_contacts=mean(r["layer_contacts"] for r in phases["loaded"]) if phases["loaded"] else None,
                loaded_mean_constraints=mean(r["constraints"] for r in phases["loaded"]) if phases["loaded"] else None)
    return load, issues, phases


def owner_damage(samples, rows, previous, ticks, version):
    # PreFixed reads the last published surface. The drain observation is
    # taken one display frame after the last scoring tick. A multi-step
    # frame may also have a blade publication between its physics ticks.
    by_frame = {r["frame"]:r for r in rows}
    by_frame[previous["frame"]] = previous
    owners = {}
    for n, (name, shape) in enumerate((("curtain",0), ("cape",2), ("skirt",3)), 1):
        group = [s for s in samples if s["owner"] == str(n)]
        first, last = group[0], group[-1]
        check(first["frame"] == rows[0]["frame"] and last["frame"] == rows[-1]["frame"]+1,
              f"Shifted damage boundaries on {name}")
        for s in group:
            check(s.get("shape",shape) == shape and s["pressure"] == 0 and
                  all(math.isfinite(s[k]) and s[k]>=0 for k in ("stress_edges","torn_m","cuts")),
                  f"Invalid damage or owner on {name}")
            if "requested_detail" in s:
                check((s["requested_detail"],s["requested_substeps"],s["requested_iterations"]) == (5,2,3),
                      f"Changed authored quality on {name}")
            if version >= 2:
                check((s["detail"],s["substeps"],s["iterations"]) == (5,2,3) and
                      s.get("target_ms",0) == 0 and not int(s.get("reasons",0)) & (1+2+16+32),
                      f"Full quality not applied on {name}")
            if s["tick"] != ticks+1:
                r = by_frame.get(s["frame"])
                check(r and r.get("first_tick") is not None and r["first_tick"] <= s["tick"] <= r["last_tick"],
                      f"Shifted observation on {name} at tick {s['tick']}")
        for a,b in zip(group,group[1:]):
            check(all(b[k]>=a[k] for k in ("stress_edges","torn_m","cuts")), f"Damage reset on {name}")
        change = {out:last[k]-first[k] for out,k in
                  (("torn_edges","stress_edges"),("torn_m","torn_m"),("segments","cuts"))}
        check(bool(change["torn_edges"]) == bool(change["torn_m"]), f"Inconsistent torn length on {name}")
        owners[str(n)] = dict(garment=name, samples=len(group), quality=first["quality"],
                               effective_quality_observed=version >= 2, **change)
    for offset in range(0,len(samples),3):
        group = samples[offset:offset+3]
        frame = group[0]["frame"]
        check(all(s["frame"] == frame for s in group), "Owner samples straddle publications")
        if frame in by_frame and group[0]["tick"] != by_frame[frame].get("first_tick"):
            continue  # A same-frame edit may have published in the preceding tick.
        prior = by_frame[frame-1]
        check(sum(s["stress_edges"] for s in group) == prior["tears"] and
              sum(s["cuts"] for s in group) == prior["cuts"], f"Unaligned cloth publication at {frame}")
    for counter, key in (("new_tears","torn_edges"),("new_segments","segments")):
        check(sum(r[counter] for r in rows)==sum(o[key] for o in owners.values()),
              f"Per-owner {key} does not reconcile with the frame trace")
    check(not owners["2"]["segments"] and not owners["3"]["segments"], "Cut landed on the wrong cloth")
    return owners


def verify_timeline(path, rows):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        required = {"frame","first_tick","last_tick","steps","cpu_ms","fixed_ms","new_segments",
                    "new_tears","interval_ms","over_budget","inputs","effective"}
        check(required.issubset(reader.fieldnames or ()), f"Missing frame fields in {path}")
        for r in rows:
            saved = next(reader,None)
            check(saved is not None, f"Missing recorded frame {r['frame']}")
            for k,v in saved.items():
                actual = r.get(k)
                if isinstance(actual,(float,int)):
                    ok = bool(v) and float(v)==actual
                else:
                    ok = (v or None) == (actual or None)
                check(ok, f"Frame {r['frame']} differs in {k} in {path}")
        check(next(reader,None) is None, f"Extra frames in {path}")


def collect(folder, args, action, assets, *, recorded=None):
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    check_diagnostics(folder, args.backend, raw)
    check("[quality-error]" not in raw and raw.count("[cloth-stress] ready equal quality "+action) == 1,
          "Quality driver failed or restarted, see stdout.log")
    modules = re.findall(r"\[game-module\] loaded: (.+)", raw)
    game = folder / "project/build/x64-Release/bin/Release/Game/Release/Game.dll"
    check(len(modules) == 1 and Path(modules[0].strip()) == game, "Wrong Game.dll")
    check("[window] hidden client 2560x1440 (requested 2560x1440)" in raw, "Unverified hidden client")
    window, = events(raw, "window")
    check(tuple(window[k] for k in ("width", "height", "view_width", "view_height")) == (2560, 1440)*2,
          "Wrong window or viewport size")
    with (folder / "present.ppm").open("rb") as image:
        check(image.readline().strip() == b"P6" and image.readline().split() == [b"2560", b"1440"]
              and image.readline().strip() == b"255" and len(image.read()) == 2560*1440*3, "Bad presentation")

    trace = read_trace(folder, vars(args))
    end, = events(raw, "end")
    start = next((i for i, r in enumerate(trace) if r["phase"] == action), -1)
    stop = int(end["frame"])
    check(6 < start < stop <= len(trace)-8 and trace[stop]["phase"] == "drain", "Missing warmup or drain")
    rows = trace[start:stop]
    check(all(r.get("host_frame",r["frame"]) == r["frame"] and not r.get("asset_preview",0)
              for r in rows), "Cloth samples belong to a different host frame or preview")
    check(all(r["phase"] == action and r["draws"] == 3 and r["sim"] == r["active_vertices"] > 0
              and not (r["sleeping"] or r["recycled"] or r["pressure"]) for r in rows),
          "Unexpected scene state, pressure, sleeping or retired fabric")
    gpu = [r for r in rows if "gpu" in r]
    check(all(r["render_draws"] == 3 and r["render"] > 0 for r in gpu), "Missing cloth render")
    account_frames(rows, trace[start-1])
    samples = list(events(raw, "sample"))
    inputs = list(events(raw, "input"))
    grips = list(events(raw, "grip"))
    gathers = list(events(raw, "gather"))
    sample_ticks = [*range(1, args.ticks+1, 15), args.ticks+1]
    check([(s["tick"], s["owner"]) for s in samples] == [(k, str(i)) for k in sample_ticks for i in (1, 2, 3)],
          "Incomplete per-cloth telemetry")
    version = int(rows[0].get("timing_version", 1))
    check(all(r.get("timing_version", 1) == version for r in rows)
          and all(s["quality"] == ("legacy" if version == 1 else "full") for s in samples),
          "Wrong quality mode or telemetry version")
    cycles = range(0, args.ticks, 120) if action == "contact" else ()
    pulls = (list(range(10, args.ticks+1, 10)) if action == "tear"
             else [base+k for base in cycles for k in (70,80,90)])
    check([e["tick"] for e in inputs] == (list(range(1, args.ticks+1, 3)) if action == "cut" else [])
          and [e["tick"] for e in grips] == pulls and [(e["tick"], e["owner"]) for e in gathers] ==
          [(base+53, str(i)) for base in cycles for i in (1,2,3)],
          "Missing or misplaced inputs")
    by_frame = defaultdict(list)
    check(all(e.get("owner","1")=="1" for e in inputs+grips), "Input owner mismatch")
    for event in inputs+grips+gathers:
        by_frame[event["frame"]].append(event)
    step = sum(r["steps"] for r in trace[:start])-args.warmup
    before = -step
    adjacent = False
    previous_tore = False
    for row in rows:
        batch = by_frame.get(row["frame"], [])
        row["first_tick"] = step+1 if row["steps"] else None
        check(all(step < e["tick"] <= step+row["steps"] for e in batch), "Input outside its physical tick")
        step += row["steps"]
        row["last_tick"] = step
        row["inputs"] = len(batch)
        row["effective"] = sum(e.get("delta", 0) > 0 for e in batch)
        check(row["new_segments"] == sum(e.get("delta", 0) for e in batch), "Blade and published damage differ")
        if row["steps"]:
            # A catch-up total cannot prove which individual tick tore.
            tore = row["steps"] == 1 and row["new_tears"] > 0
            adjacent |= tore and previous_tore
            previous_tore = tore
    check(step+args.warmup == end["ticks"] and 0 <= before < rows[0]["steps"]
          and 0 <= step-args.ticks < rows[-1]["steps"] and sum(r["inputs"] for r in rows) == len(inputs+grips+gathers),
          "Incomplete or shifted tick window")
    owners = owner_damage(samples, rows, trace[start-1], args.ticks, version)
    extra_load, issues, extra_phases = {}, [], {}
    if action == "contact":
        extra_load, issues, extra_phases = contact_window(rows, trace[:start], gathers, len(cycles))
    fields = list(dict.fromkeys(k for row in rows for k in row))
    for name, records in (("timeline", rows), ("over-budget", [r for r in rows if r["over_budget"]])):
        if recorded is not None:
            verify_timeline(folder/(name+".csv"), records)
            continue
        with (folder / (name+".csv")).open("w", encoding="utf-8", newline="") as out:
            writer = csv.DictWriter(out, fieldnames=fields)
            writer.writeheader()
            writer.writerows(records)

    fixed = [r for r in rows if r["steps"]]
    hits = [r for r in rows if r["new_segments"]]
    tears = [r for r in rows if r["new_tears"]]
    contacts = [r for r in fixed if r["layer_contacts"]]
    moves = [g for g in grips if g["accepted"] and g["forward_m"] > g["pitch_m"]]
    steps = sum(r["steps"] for r in rows)
    expected = (rows[-1]["start_ms"]-trace[start-1]["start_ms"])*.06
    timing = score(rows)
    timing["separate_p99_pass"] = timing["individual_p99_pass"]
    # Both versions accumulate fixed_ms, cut_ms and cpu_ms per presentation.
    # Their solve/collision/topology/publish fields have different scopes.
    # Do not sum those fields or add any component to its enclosing CPU time.
    # A faster host may publish more images during the same fixed window.
    # Keep that presentation cost separate from work per simulated tick.
    cost = dict(cloth_cpu_ms_per_step=sum(r["cpu_ms"] for r in rows)/steps,
                cloth_cpu_ms_per_frame=mean(r["cpu_ms"] for r in rows),
                fixed_ms_per_step=sum(r["fixed_ms"] for r in rows)/steps,
                blade_ms_per_attempt=sum(r["cut_ms"] for r in rows)/len(inputs) if inputs else None,
                cloth_gpu_ms_per_frame=mean(r["gpu"] for r in gpu) if gpu else None,
                host_ms_per_frame=mean(r["interval_ms"] for r in rows),
                host_p99_ms=timing["interval_ms"][2],
                present_p99_ms=timing["swap_interval_ms"][2] if timing["swap_interval_ms"] else None)
    load = dict(steps=steps, expected_steps=expected, extra_start_ticks=before, extra_end_ticks=step-args.ticks,
                multi_step_frames=sum(r["steps"] > 1 for r in rows), multi_input_frames=sum(r["inputs"] > 1 for r in rows),
                attempts=len(inputs), effective=sum(e["delta"] > 0 for e in inputs),
                segments=sum(r["new_segments"] for r in rows), torn_edges=sum(r["new_tears"] for r in rows),
                torn_m=sum(o["torn_m"] for o in owners.values()), owners=owners, adjacent_tear_steps=adjacent,
                pulls=len(grips), moved_pulls=len(moves), accepted_targets=sum(g["accepted"] for g in grips),
                forward_m=sum(g["forward_m"] for g in moves), peak_stress=max(e["stress"] for e in inputs+grips),
                initial_sim=trace[start-1]["sim"], initial_render=trace[start-1].get("render"),
                mean_sim=mean(r["sim"] for r in fixed), mean_render=mean(r["render"] for r in gpu) if gpu else None,
                final_sim=rows[-1]["sim"], final_render=rows[-1].get("render"),
                contact_frames=len(contacts), fixed_frames=len(fixed),
                mean_constraints=mean(r["constraints"] for r in fixed),
                mean_layer_contacts=mean(r["layer_contacts"] for r in fixed), **extra_load)
    if before or step != args.ticks or abs(steps-expected) > 1.01:
        issues.append("mixed warmup/exit boundary or physics did not keep pace")
    if len(rows) < 100 or len(gpu) < len(rows)*.99 or not load["initial_render"] or not load["final_render"]:
        issues.append("insufficient presentation or GPU samples")
    if action == "cut" and (load["effective"] < len(inputs)*.8 or not cost["blade_ms_per_attempt"]):
        issues.append("insufficient verified cuts")
    if action in ("tear", "contact") and (len(moves) < max(2, len(grips)*.8) or not adjacent
                                          or load["torn_m"] <= 0 or load["peak_stress"] <= 0):
        issues.append("no verified repeated pulls and consecutive fixed-step tears")
    phases = {"effective": hits, "tears": tears, "layer_contacts": contacts, **extra_phases}
    return dict(action=action, timing_version=version, assets=assets, load=load, cost=cost, issues=issues,
                timing=timing, samples=samples, inputs=inputs, grips=grips, frame_sha256=digest(folder / "frames.csv"),
                phases={name: score(group) for name, group in phases.items() if group},
                **({"gathers": gathers} if action == "contact" else {}))


# Symmetric tolerances for comparing short, chaotic trajectories. Always
# preserve both original counts. Missing evidence never becomes a speedup.
LIMITS = dict(effective=.05, segments=.10, moved_pulls=.10, accepted_targets=.10, forward_m=.15,
              mean_sim=.05, mean_render=.05, final_sim=.10, final_render=.10, mean_constraints=.25,
              mean_layer_contacts=.25)
CONTACT_LIMITS = dict(gather_targets=.10, gather_forward_m=.15, gather_initial_radius_m=.15,
                      gather_release_radius_m=.15, loaded_mean_contacts=.25, loaded_mean_constraints=.25,
                      peak_ticks=.25)


def damage_cpu(timelines, runs, *, equal_counts=False):
    # Frame CPU time includes publication. fixed_ms covers the fixed loop.
    # Keep CPU samples even if the asynchronous GPU timestamp is missing.
    cut = runs[0]["action"] == "cut"
    counter, load_key = ("new_segments", "segments") if cut else ("new_tears", "torn_edges")
    events_by_tick, sides = [], []
    for rows, run in zip(timelines, runs):
        tick = -run["load"]["extra_start_ticks"]
        for r in rows:
            steps = float(r["steps"])
            check(tick+steps == float(r["last_tick"]) and (not steps or float(r["first_tick"]) == tick+1),
                  f"Shifted physical tick at frame {r['frame']}")
            tick += steps
        check(math.isclose(mean(float(r["cpu_ms"]) for r in rows), run["cost"]["cloth_cpu_ms_per_frame"])
              and math.isclose(sum(float(r["fixed_ms"]) for r in rows)/run["load"]["steps"],
                               run["cost"]["fixed_ms_per_step"]), "Timeline CPU costs differ from summary")
        changed = [r for r in rows if float(r[counter]) > 0]
        amount = sum(int(float(r[counter])) for r in changed)
        check(len(rows) == run["timing"]["n"] and amount == run["load"][load_key],
              "Timeline and summary damage totals disagree")
        singles = {}
        for row in changed:
            if float(row["steps"]) == 1:
                tick = int(float(row["last_tick"]))
                check(float(row["first_tick"]) == tick and tick not in singles, "Ambiguous single-tick event")
                singles[tick] = row
        events_by_tick.append(singles)
        sides.append(dict(event_frames=len(changed), total_changes=amount,
                          all_event_cpu_mean_ms=mean(float(r["cpu_ms"]) for r in changed) if changed else None,
                          non_single_step_frames=[int(float(r["frame"])) for r in changed if float(r["steps"]) != 1]))
    ticks = sorted(events_by_tick[0].keys() & events_by_tick[1].keys())
    if equal_counts:
        # Matching aggregate counts can conceal a light cut on one side
        # paired with a heavy cut on the other. Require the same damage
        # for both mechanisms on this particular physical tick.
        ticks = [t for t in ticks if all(
            float(events_by_tick[0][t][k]) == float(events_by_tick[1][t][k])
            for k in ("new_segments", "new_tears"))]
    fields = ("cpu_ms", "fixed_ms", "cut_ms") if cut else ("cpu_ms", "fixed_ms")
    for side, events in zip(sides, events_by_tick):
        side.update(unmatched_single_ticks=sorted(events.keys()-set(ticks)),
                    paired_changes=sum(int(float(events[t][counter])) for t in ticks),
                    paired_means={k: mean(float(events[t][k]) for t in ticks) for k in fields} if ticks else None)
        side.update(single_step_events=len(events),
                    paired_event_fraction=len(ticks)/side["event_frames"] if side["event_frames"] else None,
                    paired_change_fraction=side["paired_changes"]/side["total_changes"] if side["total_changes"] else None)
    return dict(counter=counter, n=len(ticks), ticks=ticks, before=sides[0], after=sides[1],
                minimum_ticks=MIN_PAIRED_TICKS, minimum_fraction_each_side=MIN_PAIRED_FRACTION)


def matched_ticks(timelines, action):
    # These are diagnostic subsets only. A multi-step frame cannot be split
    # across several tick indices and a missing GPU sample is never zero.
    groups = [{int(float(r["last_tick"])): r for r in rows if float(r["steps"]) == 1 and r.get("gpu")}
              for rows in timelines]
    common = groups[0].keys() & groups[1].keys()
    changed = "new_segments" if action == "cut" else "new_tears"
    active = {tick for tick in common if all(float(g[tick][changed]) > 0 for g in groups)}
    result = {}
    samples = {"one_step": common, "both_changed": active}
    keys = ("cpu_ms", "fixed_ms", "cut_ms", "gpu", "interval_ms", "new_segments", "new_tears")
    if action == "contact":
        samples["contact_peak"] = {tick for tick in common
                                   if all(int(g[tick]["contact_peak"]) for g in groups)
                                   and float(groups[0][tick]["touching_cloths"]) ==
                                   float(groups[1][tick]["touching_cloths"])}
        keys += ("layer_contacts", "constraints", "touching_cloths")
    for label, ticks in samples.items():
        field = {"contact_peak":"contact_peak","both_changed":changed}.get(label)
        candidates = [sum((float(r[field]) > 0 if field else float(r["steps"])==1) for r in rows)
                      for rows in timelines]
        result[label] = dict(n=len(ticks), candidates=candidates,
            paired_fractions=[len(ticks)/n if n else None for n in candidates], means=[
            {k: mean(float(g[tick][k]) for tick in ticks) for k in keys} for g in groups
        ] if ticks else None)
        if label == "contact_peak":
            result[label]["ticks"] = sorted(ticks)
    return result


def frame_summary(run):
    frames = {k: run["timing"][k] for k in (
        "n", "gpu_samples", "duration", "fps", "interval_ms", "swap_interval_ms", "worst_interval_ms",
        "p99_pass", "individual_p99_pass", "separate_p99_pass", "worst_p99_pass",
        "over_budget_frames", "longest_over_budget")}
    load = run["load"]
    frames["kept_pace"] = (not load["extra_start_ticks"] and not load["extra_end_ticks"]
                             and abs(load["steps"] - load["expected_steps"]) <= 1.01)
    frames["realtime_pass"] = frames["kept_pace"] and frames["fps"] >= 60 and frames["p99_pass"]
    # Keep rare damage bursts visible even when the idle frames dominate.
    # Only consecutive host timelines can be used to evaluate simulation rate.
    frames["events"] = {name: {key: phase[key] for key in (
        "n", "worst_interval_ms", "over_budget_frames", "p99_pass")}
        for name, phase in run["phases"].items() if name in ("effective", "tears", "layer_contacts")}
    return frames


def replay(folder, settings, action, saved):
    check((folder/"exit.txt").read_text().strip()=="0" and digest(folder/"frames.csv")==saved["frame_sha256"],
          f"Run failed or recorded frames changed in {folder}")
    check(saved["action"] == action, f"Wrong action in {folder}")
    project = (folder/"project").resolve()
    for key, expected in saved["assets"].items():
        path = (project/key).resolve()
        check(project in path.parents and digest(path)==expected, f"Changed asset {key} in {folder}")
    observed = collect(folder, argparse.Namespace(**settings), action, saved["assets"], recorded=saved)
    for key in ("inputs","grips","samples","gathers","timing_version"):
        check(observed.get(key)==saved.get(key), f"Saved {key} differs from raw records in {folder}")
    # Earlier reports did not store CPU per step. Recompute it from the
    # verified timeline, without accepting a mismatch in any saved cost.
    costs = dict(observed["cost"])
    if "cloth_cpu_ms_per_step" not in saved["cost"]:
        del costs["cloth_cpu_ms_per_step"]
    check(costs == saved["cost"], f"Saved cost differs from raw records in {folder}")
    for key in ("n","interval_ms","swap_interval_ms","worst_interval_ms","over_budget_frames","longest_over_budget"):
        check(observed["timing"][key]==saved["timing"][key], f"Saved {key} differs from trace in {folder}")
    for key,value in saved["load"].items():
        # The old total used only the curtain. Keep it for auditing while
        # comparing the recomputed all-owner load on both sides.
        if key=="torn_m" and "owners" not in saved["load"]:
            check(value==observed["load"]["owners"]["1"]["torn_m"], "Changed legacy curtain tear length")
            observed["load"]["legacy_curtain_torn_m"] = value
        else:
            check(observed["load"][key]==value, f"Saved load {key} differs from trace in {folder}")
    return observed


def score_damage_pair(damage, limit, issues):
    left, right = damage["before"], damage["after"]
    x, y = left["paired_changes"], right["paired_changes"]
    damage["speedup_before_over_after"] = None
    if damage["n"] < MIN_PAIRED_TICKS:
        damage["reason"] = f"fewer than {MIN_PAIRED_TICKS} common single-tick damage events"
    elif any((side[k] or 0)<MIN_PAIRED_FRACTION for side in (left,right)
             for k in ("paired_event_fraction","paired_change_fraction")):
        damage["reason"] = "less than half the event frames or damage on one side was paired"
    elif abs(x-y) > limit*max(x,y):
        damage["reason"] = "paired damage counts exceed the whole-run tolerance"
    elif issues:
        damage["reason"] = "whole-run comparison failed"
    else:
        damage["speedup_before_over_after"] = {
            k: v/right["paired_means"][k] if v and right["paired_means"][k] else None
            for k, v in left["paired_means"].items()}


def compare(roots, before, after):
    check(before["settings"] == after["settings"], "Different backend, script length, actions or warmup")
    settings = before["settings"]
    pair = [re.fullmatch(r"quality-(\w+)-(\d{8}-\d{6}-\d{6})-"+side, root.name)
            for root,side in zip(roots,("before","after"))]
    check(all(pair) and pair[0].groups()==pair[1].groups() and pair[0][1]==settings["backend"] and
          settings.get("pair_id",pair[0][2])==pair[0][2], "Not the two sides of one quality session")
    actions = ("cut", "tear") if settings["action"] == "both" else (settings["action"],)
    result = {}
    for key in (f"{action}-{i+1}" for i in range(settings["rounds"]) for action in actions):
        a, b = before["runs"].get(key), after["runs"].get(key)
        if not a or not b:
            result[key] = dict(comparable=False, issues=["missing paired run"], speedup_before_over_after=None)
            continue
        a,b = (replay(root/key,settings,key.split("-")[0],saved) for root,saved in zip(roots,(a,b)))
        issues = [f"{side}: {issue}" for side, run in (("before", a), ("after", b)) for issue in run["issues"]]
        if a["assets"] != b["assets"] or a["action"] != b["action"]:
            issues.append("project, camera, driver or asset mismatch")
        if b["timing_version"] != 2:
            issues.append("candidate did not provide full-mode telemetry")
        if [(e["tick"], e["vertex"]) for e in a["inputs"]+a["grips"]] != [
                (e["tick"], e["vertex"]) for e in b["inputs"]+b["grips"]]:
            issues.append("different gesture sequence")
        limits = {**LIMITS, "initial_sim": 0, "initial_render": 0, "steps": 0}
        timelines = []
        for root in roots:
            with (root / key / "timeline.csv").open(encoding="utf-8", newline="") as stream:
                timelines.append(list(csv.DictReader(stream)))
        paired = matched_ticks(timelines, a["action"])
        damage = damage_cpu(timelines, (a, b))
        peak_ratios = {}
        if a["action"] in ("tear", "contact"):
            limits.update(torn_edges=.15, torn_m=.15)
            if a["action"] == "contact":
                limits.update(CONTACT_LIMITS)
                if [(g["tick"],g["owner"],g["vertex"]) for g in a["gathers"]] != [
                        (g["tick"],g["owner"],g["vertex"]) for g in b["gathers"]]:
                    issues.append("different gather gesture sequence")
                for x,y in zip(a["gathers"], b["gathers"]):
                    axes = ("target_x", "target_y", "target_z")
                    if math.dist([x[k] for k in axes], [y[k] for k in axes]) > min(x["pitch_m"], y["pitch_m"]):
                        issues.append(f"gather target shifted by more than a material pitch at tick {x['tick']}")
                        break
                peak = paired["contact_peak"]
                if any((fraction or 0)<MIN_PAIRED_FRACTION for fraction in peak["paired_fractions"]):
                    issues.append("insufficient shared coverage of the peak-contact frames")
                for base in range(0, settings["ticks"], 120):
                    shared = [t for t in peak["ticks"] if base+33 <= t <= base+52]
                    if len(shared) < 10 or longest_run(shared) < 3:
                        issues.append(f"cycle {base//120+1} has insufficient shared peak-contact ticks")
                if peak["means"]:
                    left, right = peak["means"]
                    for field in ("layer_contacts", "constraints"):
                        if abs(left[field]-right[field]) > .25*max(left[field],right[field]):
                            issues.append(f"paired peak {field} differs by more than 25%")
                    peak_ratios = {k: left[k]/right[k] if left[k] and right[k] else None
                                   for k in ("cpu_ms", "fixed_ms", "gpu", "interval_ms")}
        else:
            # A few collateral tears are normal. A new fracture workload
            # comparable to the blade itself is not the same experiment.
            shares = [r["load"]["torn_edges"]/max(1, r["load"]["segments"]) for r in (a, b)]
            if abs(shares[0]-shares[1]) > .05:
                issues.append("collateral fracture load differs by >5% of the blade work")
        differences = {}
        owner_differences = {}
        for owner, x in a["load"]["owners"].items():
            y = b["load"]["owners"][owner]
            check(x["garment"]==y["garment"], "Mismatched cloth owner")
            diff = owner_differences[owner] = {}
            for metric in ("torn_edges","torn_m","segments"):
                change = abs(x[metric]-y[metric])/max(x[metric],y[metric],1e-12)
                diff[metric] = change
                # Incidental cuts can trigger one or two tears. Keep the
                # existing collateral-work tolerance for the blade action.
                if metric in limits and change>limits[metric]:
                    issues.append(f"{x['garment']} {metric} differs by more than {limits[metric]:.0%}")
            if a["action"]=="cut":
                counts = [o["torn_edges"]/max(1,r["load"]["segments"]) for o,r in ((x,a),(y,b))]
                if abs(counts[0]-counts[1])>.05:
                    issues.append(f"{x['garment']} collateral fracture load differs by >5% of blade work")
        for name, limit in limits.items():
            x, y = a["load"][name], b["load"][name]
            change = None if x is None or y is None else abs(x-y)/max(abs(x), abs(y), 1e-12)
            differences[name] = change
            if change is None or change > limit:
                issues.append(f"{name} differs by more than {limit:.0%} or unavailable")
        ratios = {k: v/b["cost"][k] if v and b["cost"][k] else None for k, v in a["cost"].items()}
        identical_counts = damage_cpu(timelines, (a, b), equal_counts=True)
        limit = limits["segments" if a["action"] == "cut" else "torn_edges"]
        score_damage_pair(damage, limit, issues)
        score_damage_pair(identical_counts, limit, issues)
        result[key] = dict(comparable=not issues, issues=issues, relative_difference=differences,
                           pair_id=pair[0][2], owner_relative_difference=owner_differences,
                           before=a["cost"], after=b["cost"], before_load=a["load"], after_load=b["load"],
                           before_frames=frame_summary(a), after_frames=frame_summary(b),
                           matched_ticks_before_after=paired, paired_damage_cpu=damage,
                           equal_damage_cpu=identical_counts,
                           speedup_before_over_after=None if issues else ratios)
        if a["action"] == "contact":
            result[key]["paired_peak_speedup_before_over_after"] = None if issues else peak_ratios
    return result


def local_dir(path):
    root = HERE.parents[2]
    check(Path(os.path.abspath(path)).is_relative_to(root), "Expected a path inside the engine checkout")
    path = path.resolve(strict=True)
    check(path.is_relative_to(root) and path.is_dir(), "Invalid build or evidence directory")
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--before", type=Path, default=Path("build/cloth-pacing/baseline"))
    parser.add_argument("--after", type=Path, default=Path("build/x64-Release"))
    parser.add_argument("--compare", nargs=2, type=Path, metavar=("BEFORE_DIR", "AFTER_DIR"))
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--action", choices=("cut", "tear", "both", "contact"), default="both",
                        help="both runs cut and tear. contact measures three hems, release and stress pulls")
    parser.add_argument("--warmup", type=int, default=90, help="Unscored physics steps")
    parser.add_argument("--ticks", type=int, default=120, help="Scored physics steps, a multiple of 30")
    parser.add_argument("--rounds", type=int, default=1, help="Alternate the order of builds in repeated pairs")
    parser.add_argument("--strict", action="store_true",
                        help="Also require the candidate to sustain 60 Hz in every round and pass damage-frame P99")
    parser.add_argument("--timeout", type=int, default=180)
    parser.set_defaults(every_frame=False, project_defaults=True, present_wait=None, quality="full", budget_ms=6)
    args = parser.parse_args()
    if args.compare:
        roots = [local_dir(path) for path in args.compare]
        result = compare(roots, *(json.loads((path / "summary.json").read_text(encoding="utf-8")) for path in roots))
    else:
        if (sys.platform != "win32" or args.warmup < 60 or args.ticks < 30 or args.ticks%30
                or args.rounds < 1 or args.timeout < 1):
            parser.error("Requires Windows, warmup >=60, positive rounds and timeout, ticks a positive multiple of 30")
        if args.action == "contact" and args.ticks%120:
            parser.error("Contact needs a whole number of 120-tick cycles")
        builds = [local_dir(args.before), local_dir(args.after)]
        stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
        roots = [build / "benchmarks" / f"quality-{args.backend}-{stamp}-{side}"
                 for build, side in zip(builds, ("before", "after"))]
        for root in roots:
            root.mkdir(parents=True)
            print("Evidence:", root, flush=True)
        config = dict(backend=args.backend, pair_id=stamp, warmup=args.warmup, ticks=args.ticks, action=args.action,
                      rounds=args.rounds, viewport="2560x1440", mode="full", fixed_hz=60)
        reports = [dict(settings=config, runs={}) for _ in roots]
        for i in range(args.rounds):
            for action in (("cut", "tear") if args.action == "both" else (args.action,)):
                name = f"{action}-{i+1}"
                for side in ((0, 1) if i%2 == 0 else (1, 0)):
                    folder = roots[side] / name
                    folder.mkdir()
                    print(folder, flush=True)
                    project, assets = prepare(builds[side], folder, args, action)
                    launch(builds[side], folder, project, args)
                    data = collect(folder, args, action, assets)
                    reports[side]["runs"][name] = data
                    write_json(roots[side] / "summary.json", reports[side])
                    print(data["load"], data["issues"], flush=True)
                result = compare(roots, *reports)
                write_json(roots[1] / "comparison.json", result)
    print(json.dumps(result, indent=2))
    if not result or any(not pair["comparable"] for pair in result.values()):
        return 1
    if args.strict:
        for pair in result.values():
            timing = pair["after_frames"]
            if not timing["realtime_pass"] or any(not event["p99_pass"]
                    for name, event in timing["events"].items() if name in ("effective", "tears")):
                return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
