"""Read WorldEngine captures without launching a host. See SCORING.md for v1 evidence."""

import argparse
import csv
import hashlib
import itertools
import json
import math
import re
import sys
from bisect import bisect_left
from dataclasses import dataclass
from pathlib import Path


BACKENDS = ("opengl", "vulkan")
SIZES = ("1920x1080", "2560x1440")
SCENARIOS = ("normal", "cold", "preloaded", "extreme")
P99_MS, MAX_MS = 16.67, 33.33
SECOND_US = 1_000_000
RECOVERY_US = 250_000
PARTS = ("begin_ms", "update_ms", "ui_ms", "present_ms", "window_ms")
INPUT_ERRORS = (OSError, ValueError, KeyError, TypeError, OverflowError, csv.Error, RecursionError)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def integer(value, name, minimum=0):
    require(type(value) is int and value >= minimum, f"{name}: expected integer >= {minimum}")
    return value


def magnitude(value, name):
    require(type(value) in (int, float) and math.isfinite(value) and value >= 0,
            f"{name}: expected finite non-negative measurement")
    return value


def identifier(value):
    require(isinstance(value, str) and value and value == value.strip(), "invalid identifier")
    return value


def array(value):
    require(isinstance(value, list), "expected JSON array")
    return value


def ids(values, name, count=None):
    unique = {identifier(v) for v in array(values)}
    require(unique and len(unique) == len(values) and (count is None or len(unique) == count),
            f"{name}: missing, duplicate or wrong number of identifiers")
    return unique


def unique_object(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "duplicate key in JSON")
    return obj


def invalid_number(value):
    raise ValueError(f"invalid JSON number {value}")


def read_json(path):
    with path.open(encoding="utf-8-sig") as stream:
        obj = json.load(stream, object_pairs_hook=unique_object, parse_constant=invalid_number)
    require(isinstance(obj, dict), f"{path}: expected JSON object")
    return obj


def digest(path):
    with path.open("rb") as stream:
        h = hashlib.sha256()
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
        return h.hexdigest()


@dataclass(frozen=True)
class Frame:
    number: int
    start_ms: float
    interval_ms: float
    swap_ms: float = None
    window_us: int = None

    @property
    def worst_ms(self):
        return max(self.interval_ms, self.swap_ms or 0)


def read_frames(stream):
    reader = csv.DictReader(stream, strict=True)
    fields = reader.fieldnames or []
    require(len(fields) == len(set(fields)) and {"frame", "start_ms", "interval_ms", *PARTS} <= set(fields),
            "missing or duplicate frames.csv columns")
    frames = []
    end = 0.0
    offset_low, offset_high = -math.inf, math.inf
    for i, row in enumerate(reader, 1):
        require(None not in row and None not in row.values() and int(row["frame"]) == i,
                f"missing, duplicate or malformed host frame {i}")
        start, dt = float(row["start_ms"]), float(row["interval_ms"])
        parts = [magnitude(float(row[key]), key) for key in PARTS]
        require(start >= 0 and abs(start - end) < 2e-6 and dt > 0 and abs(sum(parts) - dt) < 1e-5,
                f"incomplete or discontinuous timing at host frame {i}")
        stamp = int(row["window_return_us"]) if "window_return_us" in row else None
        if stamp is not None:
            require(stamp > (frames[-1].window_us if frames else 0), f"bad window return at frame {i}")
            # Application records the steady-clock stamp inside the GLFW window
            # phase. Their (unknown) epoch offset must fit every such interval.
            lower = stamp - (start + dt) * 1000
            offset_low = max(offset_low, lower)
            offset_high = min(offset_high, lower + parts[-1] * 1000)
            require(offset_low <= offset_high + 1.01, f"window/host clock mismatch at frame {i}")
        frames.append(Frame(i, start, dt, window_us=stamp))
        end = start + dt
    require(frames, "empty frames.csv")
    return frames


def join_log(frames, lines, requested, *, formal=False):
    """Match the renderer serial, never the host frame that happened to drain it."""
    backend = host = device = device_api = hz = None
    targets = set()
    present_count, last_stamp = 0, None
    for line in lines:
        if formal and "[character-control]" in line:
            raise ValueError("garment control cannot supply formal physics evidence")
        if "RHI backend initialized:" in line:
            require(backend is None, "multiple RHI initializations")
            backend = line.partition("RHI backend initialized:")[2].strip()
        elif "Creating window " in line:
            match = re.search(r"Creating window (Runtime|Editor) \(", line)
            if match:
                require(host is None, "multiple hosts")
                host = match[1]
        elif "device created:" in line:
            match = re.search(r"(OpenGL|Vulkan) device created: (.+)", line)
            if match:
                device_api = match[1].lower()
                device = match[2].strip()
        elif "GameApp session created:" in line:
            match = re.search(r"(\d+) Hz fixed step", line)
            if match:
                hz = int(match[1])
        elif "[capture] runtime renderer=" in line:
            targets.add(line.partition("target=")[2].strip())
        elif "[present-timing]" in line:
            fields = line.partition("[present-timing]")[2].split()
            event = unique_object([field.split("=", 1) for field in fields])
            serial = int(event["frame"])
            dt = magnitude(float(event["interval_ms"]), "present interval_ms")
            magnitude(float(event["wait_ms"]), "present wait_ms")
            require(serial == present_count + 1 and serial < len(frames) and dt > 0
                    and event["deferred"] in ("0", "1"), f"invalid or shifted presentation {serial}")
            if "returned_us" in event:
                stamp = int(event["returned_us"])
                require(stamp > 0 and (last_stamp is None or
                        (stamp > last_stamp and abs(stamp - last_stamp - dt * 1000) <= 1.001)),
                        f"presentation clock mismatch at {serial}")
                last_stamp = stamp
            row = frames[serial]
            frames[serial] = Frame(row.number, row.start_ms, row.interval_ms, dt, row.window_us)
            present_count += 1
        elif any(marker in line for marker in ("falling back to OpenGL", "VUID-", "Validation Error",
                                               "script error:", "script failed:", "update error:",
                                               "runtime error:", "Assertion failed", "[error]", "[RHI-VK] device lost")):
            raise ValueError(f"host diagnostic: {line.strip()}")
    require(backend in BACKENDS and (requested is None or backend == requested),
            f"RHI mismatch: requested {requested}, initialized {backend}")
    require(device_api is None or device_api == backend, "device and RHI backend disagree")
    if backend == "vulkan":
        require(present_count == len(frames) - 1 and present_count > 0,
                "incomplete Vulkan presentation trace (enable WLD_VK_PRESENT_TIMING, include drain)")
    else:
        require(not present_count, "Vulkan presentations in OpenGL run")
    return dict(backend=backend, host=host, device=device, fixed_hz=hz, capture_targets=sorted(targets))


def read_trace(folder, backend=None, *, formal=False):
    folder = Path(folder)
    exit_path = folder / "exit.txt"
    if formal or exit_path.exists():
        require(exit_path.read_text(encoding="utf-8-sig").strip() == "0", "unsuccessful host exit")
    with (folder / "frames.csv").open(encoding="utf-8-sig", newline="") as stream:
        frames = read_frames(stream)
    with (folder / "stdout.log").open(encoding="utf-8-sig", errors="replace") as stream:
        info = join_log(frames, stream, backend, formal=formal)
    settings = folder / "settings.json"
    if settings.exists():
        config = read_json(settings)
        require(config.get("backend", info["backend"]) == info["backend"], "settings/backend mismatch")
        if formal:
            require(config.get("control", False) is False and config.get("config", "Release") == "Release",
                    "control or non-Release run")
            info["requested_size"] = config.get("size")
    return info, frames


def select(frames, first, last):
    require(1 <= first <= last <= len(frames), "invalid or truncated host frame range")
    return frames[first - 1:last]


def percentile99(samples):
    # Nearest rank, using integers even for exact multiples of 100.
    return sorted(samples)[(99 * len(samples) - 1) // 100] if samples else None


def metrics(rows):
    require(rows, "empty scoring window")
    host = [r.interval_ms for r in rows]
    swaps = [r.swap_ms for r in rows if r.swap_ms is not None]
    combined = [r.worst_ms for r in rows]
    duration = math.fsum(host)
    streak = longest = 0
    for dt in combined:
        streak = streak + 1 if dt > P99_MS else 0
        longest = max(longest, streak)
    return dict(first_frame=rows[0].number, last_frame=rows[-1].number, n=len(rows),
                duration_ms=duration, fps=1000 * len(rows) / duration,
                host_p99_ms=percentile99(host), swap_n=len(swaps), swap_p99_ms=percentile99(swaps),
                p99_ms=percentile99(combined), max_ms=max(combined),
                over_budget=sum(dt > P99_MS for dt in combined), longest_over_budget=longest)


def baseline(folder, *, backend=None, first_frame=1, last_frame=None):
    info, frames = read_trace(folder, backend)
    rows = select(frames, first_frame, len(frames) if last_frame is None else last_frame)
    return dict(mode="baseline", status="baseline_only", formal_passed=False, **info, all=metrics(rows))


@dataclass
class Load:
    steps: dict
    reactions: set
    tears: set
    ready: list
    overlap_steps: int = 0


def check_load(data, rows, hz):
    cores = ids(data["cores"], "cores", 2)
    samples = array(data["frames"])
    require(len(samples) == len(rows), "missing or surplus workload frames")
    for field in ("dropped_inputs", "dropped_steps", "hidden_fragments"):
        require(integer(data[field], field) == 0, f"nonzero {field}")

    result = Load({}, set(), set(), [])
    layer_force, body_force = set(), set()
    step = due = integer(data["previous_step"], "previous_step")
    for i, (sample, frame) in enumerate(zip(samples, rows)):
        require(integer(sample["frame"], "frame") == frame.number, "shifted workload frame")
        require(sample["render_size"] == data["size"], f"internal resolution changed at {frame.number}")
        active = ids(sample["active_npcs"], "active_npcs", 50)
        near = ids(sample["near"], "near", 8)
        require(not active & cores and near <= active, f"bad NPC roster at {frame.number}")
        due = integer(sample["due_step"], "due_step", due)
        # Integer tick counts can differ by one due to the initial accumulator phase.
        elapsed_ticks = (frame.start_ms - rows[0].start_ms) * hz / 1000
        require(abs(due - samples[0]["due_step"] - elapsed_ticks) <= 1.000001,
                f"physics clock drift at frame {frame.number}")
        for tick in array(sample["steps"]):
            step += 1
            require(integer(tick["step"], "step") == step <= due, f"missing or extra fixed step {step}")
            outfits = {}
            for actor in array(tick["cores"]):
                who = identifier(actor["id"])
                require(who in cores and who not in outfits, f"wrong core at step {step}")
                outfits[who] = ids(actor["layers"], "dynamic layers", 2)
                require({"chest", "abdomen", "hips", "thighs"} <= ids(actor["high"], "high"),
                        f"inactive or downgraded region at step {step}")
                if magnitude(actor["interlayer_ns"], "interlayer_ns") > 0:
                    layer_force.add(who)
                if magnitude(actor["body_ns"], "body_ns") > 0:
                    body_force.add(who)
            require(outfits.keys() == cores, f"both cores must solve at step {step}")
            result.steps[step] = (i, outfits, tick["cores"])
            if integer(tick["new_tears"], "new_tears") > 0:
                result.tears.add(i)

            # Reset per physics tick, even if several ticks belong to the same host frame.
            reacting = set()
            for contact in array(tick["reactions"]):
                npc, other = identifier(contact["npc"]), identifier(contact["other"])
                require(npc in near and npc not in reacting and other != npc and other in active | cores,
                        f"invalid or duplicate reaction at step {step}")
                require(data["previous_step"] < integer(contact["impact_step"], "impact_step") <= step
                        and magnitude(contact["impulse_ns"], "impulse_ns") > 0
                        and contact["full_body"] is True
                        and type(contact["support_changed"]) is bool
                        and (magnitude(contact["pose_delta"], "pose_delta") > 0
                             or contact["support_changed"] is True), f"unproven reaction at step {step}")
                reacting.add(npc)
            if len(reacting) >= 4:
                result.reactions.add(i)
                result.overlap_steps += 1
        result.ready.append(integer(sample["pending"], "pending") == 0 and step == due)

    require(result.ready[-1], "unfinished work or outstanding physics debt")
    require(layer_force == body_force == cores, "missing interlayer or body impulse on a core")
    require(result.reactions, "no four distinct reacting NPCs on the same fixed step")
    return result


def event_frame(boundaries, timestamp):
    """Boundaries include the previous frame's window return at index zero."""
    require(boundaries[0] < integer(timestamp, "event timestamp") <= boundaries[-1],
            "event outside scored frames")
    return bisect_left(boundaries, timestamp) - 1


def check_attacks(data, boundaries):
    attacks = array(data["attacks"])
    ids([a["id"] for a in attacks], "attack IDs")
    frames, completions, route = set(), [], []
    last = boundaries[0]
    edits = []
    for attack in attacks:
        t = integer(attack["input_us"], "input_us", last)
        event_frame(boundaries, t)
        last = t
        actor, target = identifier(attack["actor"]), identifier(attack["target"])
        require(actor in data["cores"] and actor != target, "invalid attack source or target")
        planned = ids(attack["layers"], "intended layers")
        route.append((attack["id"], actor, target, sorted(planned)))
        hits = array(attack["hits"])
        if not hits:
            continue  # A miss still consumes time and can be the last input.
        require(ids([h["layer"] for h in hits], "cut layers") == planned, "partial or unplanned cut")
        completed = t
        for hit in hits:
            integer(hit["new_segments"], "new_segments", 1)
            revision = integer(hit["revision"], "revision", 1)
            before = integer(hit["before"], "before")
            require(before < revision
                    and integer(hit["collision_revision"], "collision_revision") == revision,
                    "unchanged topology or stale collision")
            cut = integer(hit["cut_us"], "cut_us", t)
            edits.append((cut, target, hit["layer"], before, revision))
            collision = integer(hit["collision_us"], "collision_us", cut)
            event_frame(boundaries, integer(hit["visible_us"], "visible_us", collision))
            frames.add(event_frame(boundaries, cut))
            completed = max(completed, collision)
        completions.append(completed)  # One stroke, regardless of layers, segments or fragments.
    require(completions, "no effective cut")
    revisions = {}
    for _, target, layer, before, after in sorted(edits):
        require(before >= revisions.get((target, layer), 0), "duplicate or reversed cut revision")
        revisions[target, layer] = after
    return frames, completions, route


def check_swaps(data, boundaries, steps):
    swaps = array(data["swaps"])
    require(ids([s["actor"] for s in swaps], "swap actors", 2) == set(data["cores"]),
            "both cores must switch")
    requested = integer(swaps[0]["request_step"], "request_step")
    require(requested in steps and requested > min(steps), "missing pre-request observation")
    waits, targets = {}, {}
    for swap in swaps:
        who = swap["actor"]
        require(integer(swap["request_step"], "request_step") == requested, "different request steps")
        applied = integer(swap["effect_step"], "effect_step", requested)
        require(applied in steps and integer(swap["collision_step"], "collision_step") == applied,
                "equipment and collision did not switch together")
        old = ids(swap["old_layers"], "old outfit", 2)
        new = ids(swap["new_layers"], "new outfit", 2)
        require(not old & new, "expected a complete outfit change")
        forced = set()
        for step, (_, outfits, actors) in steps.items():
            require(outfits[who] == (old if step < applied else new), f"wrong outfit at step {step}")
            for actor in actors:
                if actor["id"] == who:
                    for field in ("interlayer_ns", "body_ns"):
                        if actor[field] > 0:
                            forced.add((step < applied, field))
        require(len(forced) == 4, "missing force before or after outfit change")

        request = integer(swap["request_us"], "request_us")
        ready = integer(swap["ready_us"], "ready_us", 1)
        effect = integer(swap["effect_us"], "effect_us", max(request, ready))
        visible = integer(swap["visible_us"], "visible_us", effect)
        retired = integer(swap["retired_us"], "retired_us", effect)
        require(event_frame(boundaries, request) == steps[requested][0]
                and event_frame(boundaries, effect) == steps[applied][0], "shifted swap timestamps")
        event_frame(boundaries, max(retired, visible))
        resources = ids(swap["exclusive"], "exclusive resources")
        if data["scenario"] == "cold":
            require(swap["prepared"] == [] and ready >= request, "cold target already cached")
        else:
            require(ids(swap["prepared"], "prepared resources") == resources and ready < request,
                    "incomplete preload")
        targets[who] = (sorted(old), sorted(new), sorted(resources))
        waits[who] = dict(wait_ms=(effect - request) / 1000, first_visible_ms=(visible - request) / 1000,
                          retired_ms=(retired - request) / 1000, ready_relative_ms=(ready - request) / 1000,
                          request_step=requested, effect_step=applied)
    return dict(actors=waits, slower_ms=max(s["wait_ms"] for s in waits.values())), targets


def smooth(stats):
    return stats["fps"] >= 60 and stats["p99_ms"] <= P99_MS and stats["max_ms"] <= MAX_MS


def check_burst(rows, boundaries, ready, attacks, completions, start):
    last = attacks[-1]["input_us"]
    require(boundaries[0] <= start <= attacks[0]["input_us"], "unobserved or shifted burst start")
    cutoff = start + SECOND_US
    count = sum(start <= stamp < cutoff for stamp in completions)
    require(last < cutoff and count >= 10, f"only {count} in-window cuts or inputs outside planned second")
    first = event_frame(boundaries, attacks[0]["input_us"])
    # Start only at a clean boundary, after all actual collision commits. The
    # next full second confirms stability but does not add to the recovery time.
    for left in range(bisect_left(boundaries, max(last, max(completions))), len(rows)):
        delay = boundaries[left] - last
        if delay > RECOVERY_US:
            break
        if not ready[left - 1]:
            continue
        right = bisect_left(boundaries, boundaries[left] + SECOND_US)
        required_end = rows[left].start_ms + 1000 - 2e-6
        while right <= len(rows) and rows[right - 1].start_ms + rows[right - 1].interval_ms < required_end:
            right += 1
        if right >= len(boundaries):
            break
        if not all(ready[left:right]):
            continue
        stable = metrics(rows[left:right])
        if smooth(stable):
            peak = max(r.worst_ms for r in rows[first:right])
            return dict(cuts_in_second=count, recovery_ms=delay / 1000,
                        max_ms=peak, stable=stable, passed=peak <= MAX_MS)
    raise ValueError("no verified recovery within 250 ms followed by a complete stable second")


def grouped(rows, groups):
    result = {}
    for name, indices in groups.items():
        require(indices, f"missing {name} sample")
        sample = [rows[i].worst_ms for i in sorted(indices)]
        p99 = percentile99(sample)
        result[name] = dict(n=len(sample), p99_ms=p99, max_ms=max(sample), passed=p99 <= P99_MS)
    return result


def score_run(folder):
    data = read_json(folder / "evidence.json")
    require(integer(data["version"], "version") == 1 and data["mode"] == "formal",
            "expected formal evidence v1")
    backend, size, scenario = data["backend"], data["size"], data["scenario"]
    require(backend in BACKENDS and size in SIZES and scenario in SCENARIOS, "unknown formal group")
    require(data["config"] == "Release" and integer(data["samples"], "samples") == 1
            and integer(data["shadow_size"], "shadow_size") == 2048
            and magnitude(data["render_scale"], "render_scale") == 1, "not default native Release quality")
    for name, key in (("frames.csv", "frames_sha256"), ("stdout.log", "stdout_sha256")):
        require(data[key] == digest(folder / name), f"{name} does not match the workload record")
    info, trace = read_trace(folder, backend, formal=True)
    require(info["host"] == "Runtime" and info["device"], "missing Runtime or device evidence")
    require(info.get("requested_size") in (None, size) and set(info["capture_targets"]) <= {size},
            "settings or captured internal size mismatch")
    hz = integer(info["fixed_hz"], "host fixed_hz", 1)
    first = integer(data["first_frame"], "first_frame", 2)
    rows = select(trace, first, integer(data["last_frame"], "last_frame", first))
    boundaries = [trace[first - 2].window_us] + [row.window_us for row in rows]
    require(None not in boundaries, "formal timing requires window_return_us")
    load = check_load(data, rows, hz)
    cuts, completions, route = check_attacks(data, boundaries)
    report = dict(**info, size=size, scenario=scenario, all=metrics(rows), steps=len(load.steps),
                  overlap_steps=load.overlap_steps, overlap_ms=1000 * load.overlap_steps / hz,
                  attacks=len(route), effective_cuts=len(completions))
    if scenario == "extreme":
        burst = check_burst(rows, boundaries, load.ready, data["attacks"], completions,
                            integer(data["burst_start_us"], "burst_start_us"))
        report.update(burst=burst, passed=burst["passed"])
    else:
        groups = grouped(rows, dict(effective_cut=cuts, new_tear=load.tears, four_reacting=load.reactions))
        report.update(groups=groups, passed=smooth(report["all"]) and all(g["passed"] for g in groups.values()))

    # Compare stable actor, asset and route identifiers, not process-local handles or measured times.
    comparisons = {"workload": (identifier(data["workload_id"]), hz, sorted(data["cores"])),
                   backend + " device": info["device"]}
    if scenario in ("cold", "preloaded"):
        report["swap"], comparisons["outfits"] = check_swaps(data, boundaries, load.steps)
    else:
        require(data.get("swaps", []) == [], "unexpected outfit change")
    script = "swap" if scenario in ("cold", "preloaded") else scenario
    comparisons[script + " input"] = (identifier(data["input_id"]), route)
    return report, comparisons, data["frames_sha256"]


def formal(folders):
    required = set(itertools.product(BACKENDS, SIZES, SCENARIOS))
    seen, traces, reference = set(), set(), {}
    runs = []
    for folder in folders:
        record = dict(folder=str(folder))
        try:
            run, comparisons, trace_id = score_run(Path(folder))
            record.update(run)
            key = run["backend"], run["size"], run["scenario"]
            require(key not in seen, "duplicate formal group")
            require(trace_id not in traces, "reused frame trace")
            for name, value in comparisons.items():
                require(name not in reference or reference[name] == value, f"inconsistent {name}")
            reference.update(comparisons)
            seen.add(key)
            traces.add(trace_id)
        except INPUT_ERRORS as exc:
            record.update(passed=False, error=str(exc))
        runs.append(record)
    missing = sorted(required - seen)
    passed = not missing and all(run["passed"] for run in runs)
    return dict(mode="formal", status="passed" if passed else "failed", formal_passed=passed,
                missing=missing, runs=runs)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def main(argv=None):
    args = sys.argv[1:] if argv is None else argv
    parser = Parser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    base = modes.add_parser("baseline", help="read timing only, never certify formal acceptance")
    base.add_argument("folder", type=Path)
    base.add_argument("--backend", choices=BACKENDS)
    base.add_argument("--first-frame", type=int, default=1)
    base.add_argument("--last-frame", type=int)
    modes.add_parser("formal", help="check all 16 captures").add_argument("folders", type=Path, nargs="+")
    try:
        options = parser.parse_args(args)
        if options.mode == "baseline":
            report = baseline(options.folder, backend=options.backend,
                              first_frame=options.first_frame, last_frame=options.last_frame)
            status = 0
        else:
            report = formal(options.folders)
            status = 0 if report["formal_passed"] else 1
        print(json.dumps(report, allow_nan=False))
        return status
    except INPUT_ERRORS as exc:
        print(json.dumps(dict(mode=args[0] if args else None, status="invalid",
                              formal_passed=False, error=str(exc))))
        return 2


if __name__ == "__main__":
    sys.exit(main())
