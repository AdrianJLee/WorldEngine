"""Audit pile.py evidence offline. Use an unused directory for the report.

    python -B impact_report.py --out build/impact <pile-dir> [<pile-dir> ...]
    python -B impact_report.py --stdout <log-with-Evidence-line>

Each input is scored independently. Never concatenate runs or use an async
GPU log line's arrival time as the time the image was drawn.
"""
import argparse
import csv
import json
import math
import re
from collections import Counter, defaultdict, deque
from pathlib import Path
from statistics import mean, median

from pile import account_frames, damage, events, memory_stats
from run import HERE, check, digest, distribution, read_trace


ROOT = HERE.parents[2]
FIELDS = """
run host_frame script_frame start_ms phase input owner effective empty new_segments new_tears
cycle prior_attempts prior_effective prior_segments prior_torn_edges history_pair_host_frame fragment_pair_host_frame
steps constraints layer_contacts touching_cloths active_vertices active sleeping recycled sim render
following_step following_contacts following_cut_contacts following_tear_contacts following_layer_contacts
next_step_host_frame next_step_start_delta_ms
quality substeps iterations render_detail timing_version batch_count fixed_substeps pressure
cpu_ms fixed_ms cut_ms cut_span_ms cut_present_ms cut_overlap_ms gpu surface_ms
interval_ms swap_interval_ms swap_wait_ms deferred worst_ms over_budget previous_loop_ms physics_minus_wall_ms
window matched_host_frame before_revision revision id blade_cuts blade_start_us published_us
mesh_host_frame mesh_ready_us to_publish_ms to_mesh_ms mesh_frame_surface_ms mesh_frame_swap_interval_ms
mesh_frame_returned_us mesh_frame_window_return_us to_present_return_ms to_swap_upper_ms
input_line cpu_line gpu_line present_line blade_line mesh_line mesh_gpu_line mesh_present_line
""".split()


def evidence(path):
    path = path.resolve()
    check(ROOT in path.parents, f"Expected evidence in this checkout: {path}")
    if path.is_file():
        with path.open(encoding="utf-8-sig", errors="replace") as stream:
            line = next((line for line in stream if line.startswith("Evidence: ")), None)
        check(line, f"No pile Evidence line in {path}")
        path = Path(line.split(":", 1)[1].strip()).resolve()
    check(ROOT in path.parents and path.is_dir(), f"Invalid evidence directory: {path}")
    return path


def load_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def staged_inputs(folder):
    manifest = folder / "project/project.we.yaml"
    hashes = load_json(folder / "hashes.json")
    signatures = {}
    for file in (manifest, folder / "project/assets/scripts/levels/ClothStress.luau",
                 folder / "project/assets/scenes/ClothShowcase.wlevel"):
        expected, = [v for k, v in hashes.items() if Path(k).name == file.name]
        check(digest(file) == expected, f"Staged input changed since measurement: {file}")
        signatures[file.name] = expected
    hz, = re.findall(r"^\s+fixed_step_hz:\s*([\d.]+)\s*(?:#.*)?$",
                     manifest.read_text(encoding="utf-8"), re.M)
    check(0 < float(hz) < math.inf, "Invalid fixed rate")
    return float(hz), signatures


def scan(folder, trace, offset):
    # Keep exact integer timestamps, entity IDs and topology revisions. The
    # serials printed by the renderer are zero-based, including in Editor.
    inputs, blades, meshes = {}, {}, {}
    grips, samples, windows, cycles = [], [], [], []
    play, ready = not offset, 0
    with (folder / "stdout.log").open(encoding="utf-8", errors="replace") as stream:
        for number, line in enumerate(stream, 1):
            check("[pile-error]" not in line, f"Pile failure on stdout line {number}")
            if "WLD_AUTOPLAY: entered Play" in line:
                play = True
            if "[cloth-stress] ready persistent pile" in line:
                ready += 1
            if "[pile-input]" in line:
                item, = events(line, "input")
                frame = int(item["frame"]) + offset
                check(frame not in inputs, f"Duplicate input on frame {frame}")
                inputs[frame] = item
                trace[frame-1]["input_line"] = number
            elif "[pile-grip]" in line:
                grips.extend(events(line, "grip"))
            elif "[pile-sample]" in line:
                samples.extend(events(line, "sample"))
            elif "[pile-window]" in line:
                windows.extend(events(line, "window"))
            elif "[pile-cycle]" in line:
                cycles.extend(events(line, "cycle"))
            elif "[cloth-blade]" in line or "[cloth-present-mesh]" in line:
                sample = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}
                sample["line"] = number
                revision = sample["revision"]
                if "[cloth-blade]" in line:
                    check(revision not in blades, f"Duplicate blade revision {revision}")
                    blades[revision] = sample
                else:
                    # Reuploads of the same topology can occur. Select the
                    # first completed mesh for the exact published revision.
                    old = meshes.get(revision)
                    if not old or sample["ready_us"] < old["ready_us"]:
                        meshes[revision] = sample
            elif "[cloth-cpu]" in line or "[present-timing]" in line or (
                    "[cloth-gpu]" in line and "total_ms=" in line):
                serial = int(re.search(r"\bframe=(\d+)", line)[1])
                if "[cloth-cpu]" in line:
                    trace[serial-1 + (offset if play else 0)]["cpu_line"] = number
                elif "[cloth-gpu]" in line:
                    trace[serial]["gpu_line"] = number
                else:
                    trace[serial]["present_line"] = number
                    returned = re.search(r"\breturned_us=(\d+)", line)
                    if returned:
                        trace[serial]["returned_us"] = int(returned[1])
    check(ready == 1 and len(windows) == 1, "Missing or repeated pile startup")
    return inputs, blades, meshes, grips, samples, windows[0], cycles


def read_run(folder):
    config, summary = (load_json(folder / name) for name in ("settings.json", "summary.json"))
    check((folder / "exit.txt").read_text().strip() == "0", "Unsuccessful host exit")
    check(config == summary["settings"] and digest(folder / "frames.csv") == summary["sha256"],
          "Settings or frame trace changed since collection")
    offset = config["warmup"] if config["host"] == "Editor" else 0
    trace = read_trace(folder, config, host=config["host"], edit_frames=offset)
    inputs, blades, meshes, grips, samples, window, cycles = scan(folder, trace, offset)
    check(window == summary["window"] and (int(window["view_width"]), int(window["view_height"])) ==
          (2560, 1440) and (window["width"], window["height"]) ==
          tuple(map(int, config["client"].split("x"))), "Scene or client size mismatch")
    check(samples == summary["samples"] and samples[0]["phase"] == "start" and
          samples[-1]["phase"] == "end" and grips == summary["grips"], "Script events disagree")
    check(len(cycles) == len(summary["cycles"]) and
          all(c.items() <= reported.items() for c, reported in zip(cycles, summary["cycles"])),
          "Reported cycle boundaries disagree with stdout")
    start = int(samples[0]["frame"]) + offset - 1
    stop = int(samples[-1]["frame"]) + offset - 1
    check(start == config["warmup"] + offset and 0 < start < stop <= len(trace)-8 and
          trace[stop]["phase"] == "drain" and summary["scored_frames"] ==
          dict(first=start+1, last=stop, warmup_and_edit=start, drain=len(trace)-stop),
          "Invalid warmup, scoring or drain window")
    rows = trace[start:stop]
    account_frames(rows, trace[start-1])
    count = 0
    with (folder / "inputs.csv").open(encoding="utf-8-sig", newline="") as timeline, \
            (folder / "over-budget.csv").open(encoding="utf-8-sig", newline="") as late:
        records, delayed = csv.DictReader(timeline), csv.DictReader(late)
        for host, row in enumerate(rows, start+1):
            record = next(records, None)
            check(record and int(record["host_frame"]) == host and int(record["frame"]) == host-offset,
                  f"Missing or shifted input record at frame {host}")
            check(abs(trace[host]["start_ms"] - row["start_ms"] - row["interval_ms"]) < 2e-6,
                  f"Timing gap at frame {host}")
            previous = trace[host-2]
            row["previous_loop_ms"] = previous["interval_ms"]
            if "returned_us" in row and "returned_us" in previous:
                interval_us = row["returned_us"] - previous["returned_us"]
                check(abs(interval_us-row["swap_interval_ms"]*1000) <= 1.001,
                      f"Vulkan return stamps disagree with interval at frame {host}")
            check(row["draws"] == 3 and row["sim"] > 0 and row["steps"].is_integer() and
                  row["steps"] >= 0 and ("gpu" not in row or
                  (row["render_draws"] == 3 and row["render"] > 0)), f"Missing cloth at frame {host}")
            event = inputs.get(host, {})
            count += bool(event)
            check(int(record["inputs_so_far"]) == count and bool(record["input"]) == bool(event) and
                  row["new_segments"] == event.get("segments", 0) == event.get("delta", 0),
                  f"Unattributed cut at frame {host}")
            if event:
                check(event["input"] == count and row["phase"] == "cut", f"Misplaced input {count}")
                if "revision" in event and event["delta"]:
                    check(event["revision"] != event["before_revision"], f"Unpublished cut {count}")
                for key in ("input", "owner", "quality", "before_revision", "revision",
                            "substeps", "iterations", "render_detail", "segments", "delta"):
                    if key in event:
                        row[key] = event[key]
            for key in ("phase", "owner", "quality", "start_ms", "input", "segments", "delta",
                        "revision", "before_revision", "new_segments", "new_tears", "cuts", "tears",
                        "active_vertices", "constraints", "steps", "layer_contacts", "over_budget",
                        "fixed_substeps", "batch_count", "substeps", "iterations", "render_detail",
                        "touching_cloths", "active", "sleeping", "recycled", "pressure",
                        "interval_ms", "swap_interval_ms", "cpu_ms", "gpu", "surface_ms"):
                value = record.get(key) or None
                if value and key not in ("phase", "owner", "quality"):
                    value = float(value)
                check(value == row.get(key), f"inputs.csv {key} mismatch at frame {host}")
            if row["over_budget"]:
                check(next(delayed, None) == record, f"Wrong over-budget entry for frame {host}")
            row.update(host_frame=host, script_frame=host-offset, effective=int(row["new_segments"] > 0),
                       empty=int(bool(event) and not row["new_segments"]),
                       worst_ms=max(row["interval_ms"], row.get("swap_interval_ms", 0)))
        check(next(records, None) is None and next(delayed, None) is None, "Trailing CSV rows")
    check(count == len(inputs) and damage(list(inputs.values())) == summary["damage"] and
          sum(r["new_tears"] for r in rows) == summary["newly_torn_edges"], "Damage totals disagree")
    check(count == config["cuts"] and (config["seconds"] or len(rows) == count), "Incomplete cut sequence")
    return config, summary, trace, rows, blades, meshes


def quantiles(values):
    stats = distribution(values)
    return dict(p50=stats[0], p99=stats[2], peak=stats[3]) if stats else None


def score(rows):
    late = longest = streak = 0
    previous = None
    for row in rows:
        if row["over_budget"]:
            streak = streak + 1 if previous == row["host_frame"]-1 else 1
            longest = max(streak, longest)
            late += 1
            previous = row["host_frame"]
    worst = quantiles(r["worst_ms"] for r in rows)
    return dict(frames=len(rows), worst_ms=worst, late=late, longest_late=longest,
                peak_host_frame=max(rows, key=lambda r: r["worst_ms"])["host_frame"] if rows else None,
                p99_within_16_67_ms=worst["p99"] <= 16.67 if len(rows) >= 100 else None,
                effective=sum(r["effective"] for r in rows), empty=sum(r["empty"] for r in rows),
                cut_segments=int(sum(r["new_segments"] for r in rows)),
                torn_edges=int(sum(r["new_tears"] for r in rows)))


def groups(rows):
    actions = defaultdict(list)
    pending = []
    consecutive = longest = 0
    for row in rows:
        actions[row["phase"]].append(row)
        row.update(following_step=0, following_contacts=0, following_layer_contacts=0,
                   following_cut_contacts=0, following_tear_contacts=0)
        if row["steps"]:
            # A multi-tick frame does not say which tick tore or made contact.
            consecutive = consecutive + 1 if row["steps"] == 1 and row["new_tears"] else 0
            longest = max(longest, consecutive)
            if pending:
                row.update(following_step=1, following_contacts=int(row["constraints"] > 0),
                           following_layer_contacts=int(row["layer_contacts"] > 0))
                if row["following_contacts"]:
                    row["following_cut_contacts"] = int(any(event["new_segments"] for event in pending))
                    row["following_tear_contacts"] = int(any(event["new_tears"] for event in pending))
                for event in pending:
                    event.update(next_step_host_frame=row["host_frame"],
                                 next_step_start_delta_ms=round(row["start_ms"]-event["start_ms"], 6))
                pending.clear()
        if row["new_segments"] or row["new_tears"]:
            pending.append(row)
    result = {key: score([r for r in rows if r[key]]) for key in
              ("effective", "empty", "new_tears", "following_step", "following_contacts",
               "following_layer_contacts", "following_cut_contacts", "following_tear_contacts")}
    result["catchup"] = score([r for r in rows if r["steps"] > 1])
    result["torn_with_input"] = score([r for r in rows if r["new_tears"] and r.get("input")])
    result["torn_without_input"] = score([r for r in rows if r["new_tears"] and not r.get("input")])
    result["torn_in_tear_phase"] = score([r for r in rows if r["new_tears"] and r["phase"] == "tear"])
    return dict(events=result, actions={k: score(v) for k, v in actions.items()},
                longest_confirmed_tearing_ticks=longest, pending_damage_frames=len(pending))


def clock(rows, previous, hz):
    # Application supplies the start-to-start delta to OnUpdate. The scored
    # interval, on the other hand, runs from this frame to the next one.
    steps, low, high = 0, 0., 0.
    for row in rows:
        steps += int(row["steps"])
        wall = row["start_ms"] - previous["start_ms"]
        gap = steps * 1000 / hz - wall
        row["physics_minus_wall_ms"] = round(gap, 6)
        low, high = min(low, gap), max(high, gap)
    return dict(hz=hz, fixed_steps=steps, scored_wall_ms=round(sum(r["interval_ms"] for r in rows), 6),
                aligned_wall_ms=round(wall, 6), physics_ms=round(steps*1000/hz, 6),
                physics_minus_wall_ms=round(gap, 6), min_gap_ms=round(low, 6), max_gap_ms=round(high, 6),
                largest_abs_gap_host=max(rows, key=lambda r: abs(r["physics_minus_wall_ms"]))["host_frame"],
                frames_beyond_tick=sum(abs(r["physics_minus_wall_ms"]) > 1000/hz for r in rows),
                tick_ms=round(1000/hz, 6), final_gap_exceeds_tick=abs(gap) > 1000/hz)


def surface(row):
    return row.get("surface_ms", 0) > 0 and row.get("render_draws", 0) > 0


def latency(rows, trace, blades, meshes, summary):
    backend = summary["settings"]["backend"]
    owners = {}
    totals = {s["owner"]: int(s["cuts"]) for s in summary["samples"] if s["phase"] == "start"}
    cuts = [row for row in rows if row["effective"]]
    for row in cuts:
        owner = row["owner"]
        totals[owner] += int(row["new_segments"])
        revision = row.get("revision")
        blade = blades.get(revision)
        if not blade:
            continue
        entity, start, published = blade["id"], blade["start_us"], blade["published_us"]
        check(owners.setdefault(owner, entity) == entity and len(set(owners.values())) == len(owners),
              f"Cloth identity changed at revision {revision}")
        check(blade["segments"] == row["new_segments"] and blade["cuts"] == totals[owner] and
              start <= published and blade["line"] < row["input_line"],
              f"Bad blade counters or timestamps at revision {revision}")
        if row.get("window_return_us"):
            check(trace[row["host_frame"]-2]["window_return_us"] <= start <= published <= row["window_return_us"],
                  f"Blade timestamps outside host frame at revision {revision}")
        row.update(id=entity, blade_cuts=blade["cuts"], blade_line=blade["line"], blade_start_us=start,
                   published_us=published, to_publish_ms=(published-start)/1000)
        mesh = meshes.get(revision)
        if not mesh:
            continue
        host, ready = mesh["frame"]+1, mesh["ready_us"]
        check(mesh["id"] == entity and mesh["cuts"] == blade["cuts"] and
              row["host_frame"] <= host <= len(trace) and ready >= published,
              f"Wrong mesh or time order at revision {revision}")
        target = trace[host-1]
        row.update(mesh_host_frame=host, mesh_line=mesh["line"], mesh_ready_us=ready,
                   to_mesh_ms=(ready-start)/1000, mesh_gpu_line=target.get("gpu_line"),
                   mesh_frame_surface_ms=target.get("surface_ms"), mesh_present_line=target.get("present_line"),
                   mesh_frame_swap_interval_ms=target.get("swap_interval_ms"))
        if backend == "vulkan" and target.get("returned_us"):
            returned = target["returned_us"]
            check(returned >= ready, f"Vulkan return before mesh completion at revision {revision}")
            row.update(mesh_frame_returned_us=returned, to_present_return_ms=(returned-start)/1000)
        elif backend == "opengl" and target.get("window_return_us"):
            end = int(target["window_return_us"])
            check(end >= ready, f"Window update before mesh completion at revision {revision}")
            # The engine truncates each timestamp to integer microseconds.
            row.update(mesh_frame_window_return_us=end, to_swap_upper_ms=(end-start+1)/1000)

    matched = [r for r in cuts if "mesh_host_frame" in r]
    scene_pass = [r for r in matched if surface(trace[r["mesh_host_frame"]-1])]
    result = dict(effective=len(cuts), revision_changed=sum("revision" in r for r in cuts),
                  same_frame_scene_rebuild_and_surface=sum(r.get("rebuilt", 0) > 0 and surface(r) for r in cuts),
                  blade_records=len(blades), exact_mesh=len(matched),
                  same_frame_mesh=sum(r["host_frame"] == r["mesh_host_frame"] for r in matched),
                  mesh_frame_scene_surface=len(scene_pass),
                  mesh_frame_swap_intervals=sum(r["mesh_frame_swap_interval_ms"] is not None for r in matched),
                  unresolved_host_frames=[r["host_frame"] for r in cuts if "mesh_host_frame" not in r]
                  if blades or meshes else None, first_visible_pixel_ms=None, monitor_refresh_ms=None)
    for key in ("to_publish_ms", "to_mesh_ms", "to_present_return_ms", "to_swap_upper_ms"):
        values = [r[key] for r in cuts if key in r]
        result[key] = dict(n=len(values), ms=quantiles(values))
    return result


def load_bin(value, shift=0):
    # Equal log bins bound max/min symmetrically. Keep zero separate.
    return math.floor(math.log(value, 1.10) + shift) if value else -1


def load_key(row, vertex_shift, contact_shift):
    return (row["phase"], row.get("owner"), row["effective"], row["empty"], bool(row["new_tears"]),
            row["steps"], load_bin(row["active_vertices"], vertex_shift), load_bin(row["constraints"], contact_shift))


def window_stats(rows):
    result = dict(frames=len(rows))
    for key in ("worst_ms", "cpu_ms", "cut_ms", "gpu", "active_vertices", "constraints",
                "render", "new_segments"):
        values = [r[key] for r in rows if key in r]
        result[key] = quantiles(values)
    return result


def trend(rows, cycles):
    # A 15-second action loop has disjoint phases. Compare complete loops
    # where possible to avoid pairing a cutting burst with a release tail.
    if len(cycles) >= 2:
        count = max(1, len(cycles)//4)
        first = [r for r in rows if r["script_frame"] <= cycles[count-1]["last_frame"]]
        last = [r for r in rows if r["script_frame"] >= cycles[-count]["first_frame"]]
        mode = f"{count} complete cycles per end"
    else:
        n = len(rows)//4
        first, last = rows[:n], rows[-n:]
        mode = "first and last quarter by frame count"
    check(first and last and first[-1]["host_frame"] < last[0]["host_frame"], "Invalid comparison windows")
    for row in first:
        row["window"] = "first"
    for row in last:
        row["window"] = "last"
    before, after = [], []
    # Retry unpaired rows across bin boundaries, never relaxing the ratio
    # or looking at the time measurements when choosing a partner.
    for shifts in ((0, 0), (.5, 0), (0, .5), (.5, .5)):
        pool = defaultdict(deque)
        for row in first:
            if "matched_host_frame" not in row:
                pool[load_key(row, *shifts)].append(row)
        for row in last:
            if "matched_host_frame" not in row and (candidates := pool.get(load_key(row, *shifts))):
                partner = candidates.popleft()
                partner["matched_host_frame"] = row["host_frame"]
                row["matched_host_frame"] = partner["host_frame"]
                before.append(partner)
                after.append(row)
    a, b = window_stats(before), window_stats(after)
    changes = {k: round(b[k]["p99"] - a[k]["p99"], 6) for k in ("worst_ms", "cpu_ms", "cut_ms", "gpu")
               if a[k] and b[k]}
    return dict(mode=mode, first=window_stats(first), last=window_stats(last),
                pairs=len(before), first_fraction=round(len(before)/len(first), 4),
                last_fraction=round(len(after)/len(last), 4), matched_first=a, matched_last=b,
                matched_p99_delta_ms=changes or None, fewer_than_100_pairs=len(before) < 100)


def history_stats(pairs):
    if not pairs:
        return dict(pairs=0)
    gaps = [b["prior_effective"]-a["prior_effective"] for a,b in pairs]
    stats = dict(pairs=len(pairs), fewer_than_100_pairs=len(pairs) < 100,
                 extra_effective=dict(min=min(gaps), median=median(gaps), max=max(gaps)),
                 extra_segments_median=median(b["prior_segments"]-a["prior_segments"] for a,b in pairs))
    # A within-pair slope. Match without looking at timing, then use every
    # pair with both measurements, including outliers and negative deltas.
    for key in ("worst_ms", "cpu_ms", "fixed_ms", "cut_ms", "gpu", "active_vertices", "constraints",
                "active", "sleeping", "render"):
        values = [(a[key],b[key],gap) for (a,b),gap in zip(pairs,gaps) if key in a and key in b]
        if not values:
            continue
        lhs, rhs, _ = zip(*values)
        data = dict(first_mean=round(mean(lhs), 6), last_mean=round(mean(rhs), 6))
        if key.endswith("_ms") or key == "gpu":
            data.update(n=len(values), first_p99=distribution(lhs)[2], last_p99=distribution(rhs)[2],
                        ms_per_100_effective=round(100*sum((b-a)*gap for a,b,gap in values) /
                                                   sum(gap*gap for _,_,gap in values), 6))
        stats[key] = data
    return stats


def history(rows):
    attempts = effective = segments = tears = 0
    buckets = defaultdict(list)
    for row in rows:
        row.update(prior_attempts=attempts, prior_effective=effective,
                   prior_segments=segments, prior_torn_edges=tears)
        attempts += row["effective"] + row["empty"]
        effective += row["effective"]
        segments += int(row["new_segments"])
        tears += int(row["new_tears"])
        if row["steps"] != 1:
            continue
        # Only a fresh single tick identifies its own contact load. Compare
        # the observed quality fields, leaving unreported fields unknown.
        key = load_key(row, 0, 0) + tuple(row.get(k) for k in
            ("touching_cloths", "fixed_substeps", "quality", "substeps", "iterations", "render_detail", "new_tears"))
        key += (load_bin(row["layer_contacts"]), load_bin(row["new_segments"]))
        buckets[key].append(row)

    def pair(groups, field):
        pairs = []
        for group in groups:
            for left, right in zip(group, reversed(group)):
                if left["prior_effective"] >= right["prior_effective"]:
                    break
                left[field], right[field] = right["host_frame"], left["host_frame"]
                pairs.append((left, right))
        return pairs

    # Outside-in matching maximizes history separation within each bucket.
    # Run a separate sensitivity check with active fragment count held close.
    pairs = pair(buckets.values(), "history_pair_host_frame")
    fragments = defaultdict(list)
    for key, group in buckets.items():
        for row in group:
            fragments[key, load_bin(row["active"])].append(row)
    strict = pair(fragments.values(), "fragment_pair_host_frame")
    phases, spans = defaultdict(list), defaultdict(list)
    for a,b in pairs:
        delta = b["prior_effective"] - a["prior_effective"]
        phases[a["phase"]].append((a,b))
        spans["1-99" if delta < 100 else "100-499" if delta < 500 else
              "500-999" if delta < 1000 else "1000+"].append((a,b))
    eligible = sum(len(g) for g in buckets.values())
    return dict(single_tick_frames=eligible, unpaired_single_tick_frames=eligible-2*len(pairs),
                matched=history_stats(pairs),
                also_matching_active_fragments=history_stats(strict),
                by_phase={k: history_stats(v) for k,v in phases.items()},
                by_extra_effective={k: history_stats(v) for k,v in spans.items()})


def memory_window(samples):
    if not samples:
        return dict(samples=0)
    times = [s["launch_s"] for s in samples]
    centre = mean(times)
    variance = sum((t-centre)**2 for t in times)
    result = dict(samples=len(samples), span_s=round(times[-1]-times[0], 4))
    for key in ("private_bytes", "working_set_bytes"):
        values = [s[key] for s in samples]
        slope = sum((t-centre)*(v-values[0]) for t,v in zip(times,values))/variance if variance else None
        result[key] = dict(first=values[0], last=values[-1], low=min(values), median=median(values),
                           peak=max(values), growth=values[-1]-values[0],
                           mib_per_min=round(slope*60/1048576, 5) if slope is not None else None)
    return result


def memory_report(folder, trace, rows, original):
    path = folder / "memory.csv"
    if not path.is_file():
        return dict(samples=0, available=False), []
    first, last = rows[0]["host_frame"], rows[-1]["host_frame"]
    with path.open(encoding="ascii", newline="") as stream:
        samples = [dict(launch_s=float(s["launch_s"]), last_logged_frame=int(s["last_logged_frame"]),
                        private_bytes=int(s["private_bytes"]), working_set_bytes=int(s["working_set_bytes"]))
                   for s in csv.DictReader(stream) if first <= int(s["last_logged_frame"]) <= last]
    if not samples:
        return dict(samples=0, available=True), []
    minutes = defaultdict(list)
    resting = []
    for sample in samples:
        row = trace[sample["last_logged_frame"]-1]
        sample["elapsed_ms"] = row["start_ms"]-rows[0]["start_ms"]
        minutes[int(sample["elapsed_ms"]//60000)+1].append(sample)
        if row["phase"] == "rest":
            resting.append(sample)
    duration = trace[last]["start_ms"]-rows[0]["start_ms"]
    result = memory_window(samples)
    result.update(available=True, matches_original=memory_stats(folder, first-1, last, trace) == original,
                  first_logged_offset_s=round(samples[0]["elapsed_ms"]/1000, 4),
                  last_logged_gap_s=round((duration-samples[-1]["elapsed_ms"])/1000, 4),
                  max_gap_s=round(max((b["launch_s"]-a["launch_s"] for a,b in zip(samples,samples[1:])), default=0), 4),
                  repeated_frame_samples=len(samples)-len({s["last_logged_frame"] for s in samples}),
                  second_half=memory_window([s for s in samples if s["elapsed_ms"] >= duration/2]),
                  logged_during_rest=memory_window(resting),
                  minutes={k: memory_window(v) for k,v in minutes.items()})
    return result, samples


def timed_report(folder, trace, rows, summary, hz):
    seconds = summary["settings"]["seconds"]
    memory, samples = memory_report(folder, trace, rows, summary.get("memory"))
    cycles = []
    origin = rows[0]["script_frame"]
    for c in summary["cycles"]:
        first, last = int(c["first_frame"])-origin, int(c["last_frame"])-origin
        batch = rows[first:last+1]
        for row in batch:
            row["cycle"] = int(c["cycle"])
        amounts = Counter(r["phase"] for r in batch)
        tear_frames = [r for r in batch if r["new_tears"]]
        a,b = batch[0]["host_frame"], batch[-1]["host_frame"]
        prior = trace[a-2]["start_ms"]
        steps = sum(int(r["steps"]) for r in batch)
        wall = batch[-1]["start_ms"]-prior
        # Release is logged on entry to the next phase, possibly even the
        # unscored drain. Attribute the grip to its preceding held frame.
        grips = [g for g in summary["grips"] if c["first_frame"] <= g["frame"]-1 <= c["last_frame"]]
        observed = [s for s in samples if a <= s["last_logged_frame"] <= b]
        cycles.append(dict(cycle=int(c["cycle"]), first_host=a, last_host=b,
                           elapsed_s=c["elapsed"], pending=int(c["goal"]-c["total"]),
                           missing_phases=[k for k in ("cut","fall","tear","rest","layer","release") if not amounts[k]],
                           phase_frames=dict(amounts), attempts=sum(bool(r.get("input")) for r in batch),
                           effective=sum(r["effective"] for r in batch), prior_effective=batch[0]["prior_effective"],
                           tear_frames=len(tear_frames), torn_edges=int(sum(r["new_tears"] for r in tear_frames)),
                           torn_in_tear_phase=int(sum(r["new_tears"] for r in tear_frames if r["phase"] == "tear")),
                           loaded_layer_frames=sum(r["phase"] == "layer" and r["steps"] > 0 and
                                                   r["layer_contacts"] > 0 for r in batch),
                           accepted_grips=sum(bool(g["accepted"]) for g in grips),
                           moved_grips=sum(g["accepted"] and g["forward_m"] > g["pitch_m"] for g in grips),
                           release_ms=round(sum(r["interval_ms"] for r in batch if r["phase"] == "release"), 6),
                           worst_ms=quantiles(r["worst_ms"] for r in batch), late=sum(r["over_budget"] for r in batch),
                           steps=steps, aligned_wall_ms=round(wall,6),
                           physics_minus_wall_ms=round(steps*1000/hz-wall,6),
                           cumulative_gap_ms=batch[-1]["physics_minus_wall_ms"],
                           memory=memory_window(observed)))
    scored_wall_ms = trace[rows[-1]["host_frame"]]["start_ms"]-rows[0]["start_ms"]
    elapsed = cycles[-1]["elapsed_s"] if cycles else None
    return dict(requested_s=seconds, expected_cycles=seconds//15, observed_cycles=len(cycles),
                script_elapsed_s=elapsed, wall_minus_requested_ms=round(scored_wall_ms-seconds*1000, 6),
                script_minus_wall_ms=round(elapsed*1000-scored_wall_ms, 6) if elapsed is not None else None,
                frames_outside_cycles=sum("cycle" not in r for r in rows),
                cycles_without_torn_edges=[c["cycle"] for c in cycles if not c["torn_edges"]],
                cycles_without_loaded_layer=[c["cycle"] for c in cycles if not c["loaded_layer_frames"]],
                cycles=cycles, tail_action=rows[-1]["phase"], drain_frames=summary["scored_frames"]["drain"],
                wake_checks=summary.get("wake_checks"), memory=memory)


def audit(folder, run, writer):
    config, summary, trace, rows, blades, meshes = read_run(folder)
    full, original = score(rows), summary["all"]
    for key, metric in (("frames", "n"), ("late", "over_budget_frames"), ("longest_late", "longest_over_budget")):
        check(full[key] == original[metric], f"summary.json mismatch in {metric}")
    for key in ("interval_ms", "swap_interval_ms", "worst_interval_ms"):
        field = "worst_ms" if key == "worst_interval_ms" else key
        values = distribution(r[field] for r in rows if field in r)
        if key in original:
            check(original[key] == values, f"summary.json mismatch in {key}")
    full.update(attempts=full["effective"]+full["empty"], loop_ms=quantiles(r["interval_ms"] for r in rows),
                swap_ms=quantiles(r["swap_interval_ms"] for r in rows if "swap_interval_ms" in r),
                gpu_samples=sum("gpu" in r for r in rows),
                late_host_frames=[r["host_frame"] for r in rows if r["over_budget"]])
    check(full["gpu_samples"] == original["gpu_samples"] and full["gpu_samples"] >= len(rows)*.99,
          "Insufficient or inconsistent GPU timestamp coverage")
    grips = defaultdict(Counter)
    for event in summary["grips"]:
        counts = grips[event["phase"]]
        counts.update(attempts=1, accepted=int(event["accepted"]), slipped=int(event["slipped"]),
                      moved_beyond_pitch=int(event["accepted"] and event["forward_m"] > event["pitch_m"]))
    settings = {k: config.get(k) for k in ("host", "backend", "config", "client", "warmup", "seconds",
                                          "cuts", "quality", "project_defaults", "present_wait")}
    settings["step_timing"] = bool(config.get("step_timing"))
    settings["fixed_step_hz"], signatures = staged_inputs(folder)
    if config.get("quality") == "budget":
        settings["budget_ms"] = config["budget_ms"]
    report = dict(run=run, evidence=str(folder), settings=settings, input_sha256=signatures, all=full, grips=grips,
                  **groups(rows), clock=clock(rows, trace[rows[0]["host_frame"]-2], settings["fixed_step_hz"]),
                  latency=latency(rows, trace, blades, meshes, summary), trend=trend(rows, summary["cycles"]),
                  history=history(rows))
    if config["seconds"]:
        report["timed"] = timed_report(folder, trace, rows, summary, settings["fixed_step_hz"])
    if writer:
        for row in rows:
            row["run"] = run
            writer.writerow(row)
    return report


def compare(runs):
    # Group by requested scenario. Report instrumentation and staged-input
    # differences explicitly, even when both hosts used project defaults.
    reference = {}
    for run in runs:
        key = tuple(run["settings"][k] for k in ("host", "backend", "config", "client", "warmup",
                                                  "seconds", "cuts", "fixed_step_hz"))
        base = reference.setdefault(key, run)
        if base is run:
            continue
        a, b = base["all"], run["all"]
        changes = [k for section in ("settings", "input_sha256")
                   for k in sorted(base[section].keys() | run[section].keys())
                   if base[section].get(k) != run[section].get(k)]
        yield dict(reference=base["run"], run=run["run"],
                   different_inputs_or_settings=changes,
                   worst_p99_delta_ms=round(b["worst_ms"]["p99"]-a["worst_ms"]["p99"], 6),
                   peak_delta_ms=round(b["worst_ms"]["peak"]-a["worst_ms"]["peak"], 6),
                   **{k + "_delta": b[k]-a[k] for k in
                      ("frames", "late", "longest_late", "effective", "empty", "cut_segments", "torn_edges")})


def generate(folders, output=None):
    writer = csv.DictWriter(output, fieldnames=FIELDS, extrasaction="ignore") if output else None
    if writer:
        writer.writeheader()
    runs = [audit(folder, index, writer) for index, folder in enumerate(folders, 1)]
    return dict(runs=runs, scenario_differences=list(compare(runs)), method=dict(
        comparison="Run minus first matching host, backend, build type, client, warmup, duration, cut goal "
                   "and tick rate. Check settings, script, damage and timing coverage before interpreting.",
        pacing="Nearest rank of per-frame max(loop, available swap interval). Late > 1000/60 ms. "
               "Streaks require adjacent host frames. P99 verdict null below 100 frames.",
        events="new_tears counts torn edges, independent of action. Following contacts use the next "
               "scored frame with fixed ticks, counted once. Catch-up can hide intermediate ticks.",
        clock="Physics minus aligned wall uses the previous frame start through the last scored start. "
              "Endpoint phase can differ by one tick.",
        trend="FIFO pairs without reuse. Same phase, owner, hit/miss, tearing flag and tick count. "
              "Active vertices and constraints each in the same 1.10-ratio bin. Retry unmatched rows "
              "with half-bin shifts per axis. Zero separate. "
              "Render totals and cut sizes can vary. Differences are descriptive, not causal.",
        history="Each single-tick stratum pairs its earliest and latest frames without reuse, requiring "
                "different prior effective counts. Same action, outcome, torn edge count, touching cloth "
                "count and observed quality fields. Active vertices, constraints, layer contacts and new "
                "segments use 1.10-ratio bins. The second pairing also bins active fragments. "
                "ms_per_100_effective = 100 * sum(delta_history * delta_ms) / sum(delta_history^2). "
                "This is a descriptive paired slope, not a causal estimate.",
        timed="Memory uses the latest logged host frame as a time lower bound. MiB/min fits bytes against "
              "launch seconds. Growth is not a leak diagnosis. Cycle gaps use start-to-start physics time.",
        latency="Steady clock from blade edit to CPU publication and exact entity/revision/cut-count mesh. "
                "Surface is scene-wide. Vulkan measures main present return, OpenGL window return bounds "
                "swap completion from above with 1 us for truncation. No pixel or monitor observation. "
                "Missing samples stay null.",
        sources="*_line fields count stdout.log from one. Host frames count frames.csv data rows from one."))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inputs", type=Path, nargs="+")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--out", type=Path, help="New directory for report.json and frames.csv")
    mode.add_argument("--stdout", action="store_true", help="Print JSON only and create no files")
    args = parser.parse_args()
    try:
        folders = [evidence(path) for path in args.inputs]
        check(len(set(folders)) == len(folders), "Repeated evidence directory")
        if args.stdout:
            print(json.dumps(generate(folders), allow_nan=False))
        else:
            out = args.out.resolve()
            check(ROOT in out.parents and not any(f in out.parents for f in folders),
                  "Output must be in this checkout and outside the input directories")
            out.mkdir(parents=True, exist_ok=False)
            partial = out / "frames.csv.partial"
            with partial.open("x", encoding="utf-8", newline="") as stream:
                report = generate(folders, stream)
            data = json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)
            partial.rename(out / "frames.csv")
            (out / "report.json").write_text(data+"\n", encoding="utf-8")
            print(out / "report.json")
    except (OSError, RuntimeError, ValueError, KeyError, IndexError, TypeError, csv.Error) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
