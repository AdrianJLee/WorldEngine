"""Measure simultaneous active cloths in the hidden 1440p Release Runtime.

python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --scene both --max-count 8
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --backend vulkan --counts 2 3 4
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --scene groups --counts 1 2 3
python -B tests/benchmarks/cloth/capacity.py --build build/x64-Release --ticks 180 --counts 2 3 4 5
python -B tests/benchmarks/cloth/capacity.py --rescore <capacity-dir-or-log>

Automatic search doubles from one spread curtain or two colliding curtains,
and checks the next rung after a miss before bisecting. Explicit counts are independent probes. Only
observed passes are reported. Each rung retains the project and frame trace.
Use --require-quality on a build with adaptive quality telemetry. Older
executables still report the authored settings, pressure and GPU vertex count.
For groups, each count is one animated mannequin with cape, skirt and curtain.
The first group keeps its original camera distance. Rear groups are smaller
on screen. Report group capacity and verified active piece counts separately.
--ticks scores full 180-step pull cycles with one shared 20 Hz blade and a
protected foreground. --frames retains the historical display-frame cadence.
"""
import argparse
import csv
import json
import math
import os
import re
import subprocess
import sys
from collections import Counter, defaultdict
from datetime import datetime
from pathlib import Path

from editor import check_diagnostics
from pile import account_frames, damage, events, score
from run import BUDGET, HERE, check, digest, distribution, read_trace, stage, write_json


def replace(text, old, new):
    check(text.count(old) == 1, f"Review changed ClothShowcase field: {old}")
    return text.replace(old, new)


def layout(count, dense, stagger=False):
    # Keep the original camera and foreground curtain at studio distance at
    # every rung. In camera space the left side of the foreground curtain is
    # x/depth=-.06 and the left edge of the frustum is about -.64. Fit the
    # other independent rails into that open half of the view, at full size.
    yield .61, 1.78, -.09
    if count == 1:
        return
    if dense:
        # 17 cm clears the full depth of the pleats and the 15.4 cm rails.
        # Stagger in X too, exposing a strip of each layer to the camera.
        spacing = min(.30, (.57*(3.18+.17*(count-1))-.19)/(count-1))
        for index in range(1, count):
            yield .61-index*spacing, 1.78, -.09-.17*index
    else:
        cols = math.ceil(math.sqrt(count-1))
        rows = math.ceil((count-1)/cols)
        # A 40-degree vertical FOV and the authored downward pitch leave
        # about 0.29 * depth above the eye. Preserve clearance for the rail.
        distance = max((4.7 if stagger else 4.1)*cols, (1.78+1.55*(rows-1)-1.17+.15)/.27)
        for index in range(count-1):
            row, col = divmod(index, cols)
            x = -.35*distance+(col-(cols-1)/2)*(2.25 if stagger else 1.90)
            y = 1.78+row*1.55
            # Torn pieces can fall onto the rail directly below. Move each
            # upper row farther along the same camera rays, without scaling
            # the cloth or altering any collision group.
            if stagger:
                depth = distance+row*2.4
                check(depth+2 < 100, "Rear curtains would cross the camera far plane")
                yield x*depth/distance, 1.17+(y-1.17)*depth/distance, 3.09-depth
            else:
                yield x, y, 3.09-distance


def group_layout(count):
    # Keep the original 40-degree camera, mannequin and foreground curtain.
    # The curtain's right return projects to x/depth=.46. Fit the other
    # stages in the two side strips, inside tan(20 deg)*16/9=.647.
    yield 0., 0., 0.
    if count == 1:
        return
    top = ((count-2)//2)*5.
    depth = max(28., (top+1.2)/.255)
    check(depth+2 < 100, "Rear groups would cross the authored camera far plane")
    for index in range(count-1):
        # A 5 m storey clears the lower wind's 3.5 m radius at y=1.2.
        yield (-1 if index % 2 else 1)*.553*depth, (index//2)*5., 3.09-depth


def group_entities(sources, offsets):
    # UUID arithmetic stays in Python. Luau numbers cannot distinguish
    # adjacent 64-bit entity UUIDs. Garment transforms are local to their
    # target in ClothSystem, so only translate the actual target once.
    check('Mesh: "engine/models/characters/mannequin.wmodel"' in sources[4] and
          'AnimGraphAsset: "engine/animation/mannequin_locomotion.wanimgraph"' in sources[4],
          "Changed mannequin or animation graph")
    for n, name in ((5, "cape"), (6, "skirt"), (7, "curtain")):
        check(f'Fabric: "cloth/{name}.wcloth"' in sources[n], "Changed studio garment")
    check("Radius: 3.5" in sources[11] and "Location: [0.3, 1.2, 0.0]" in sources[11],
          "Review stage clearance for the studio wind")
    for group, offset in enumerate(offsets):
        for n, source in sources.items():
            if not group and (n != 2 or len(offsets) == 1):
                continue
            text = source
            if group:
                text = replace(text, f"m_UUID: {986150000000000000+n}",
                               f"m_UUID: {986150000000000000+group*100+n}")
                if n in (5, 6):
                    text = replace(text, "TargetEntityUuid: 986150000000000004",
                                   f"TargetEntityUuid: {986150000000000004+group*100}")
                else:
                    location, = re.findall(r"Location: \[([^\]]+)\]", text)
                    values = [float(x) for x in location.split(",")]
                    check(len(values) == 3, "Unexpected transform in ClothShowcase")
                    new = ", ".join(f"{a+b:.6f}" for a, b in zip(values, offset))
                    text = replace(text, f"Location: [{location}]", f"Location: [{new}]")
            if n == 2:
                # The full-width foreground wall would occlude both wings.
                text = replace(text, "Scale: [5.0, 2.0, 0.06]", "Scale: [2.1, 2.0, 0.06]")
            elif n == 1:
                text = replace(text, "Scale: [5.0, 0.06, 4.0]", "Scale: [2.1, 0.06, 1.55]")
            yield group*100+n, text


def stage_rung(build, folder, args, scene, count):
    dense = scene == "dense"
    groups = list(group_layout(count)) if scene == "groups" else []
    origins = "{" + ",".join(f"{{x={x},y={y},z={z}}}" for x, y, z in groups) + "}" if groups else "nil"
    pieces = 3*count if groups else count
    drive = (f"local warmup, frames, count, dense = {args.warmup}, {args.frames}, {pieces}, {str(dense).lower()}\n"
             + f"local ticks, protect = {args.ticks or 'nil'}, {str(args.protect_foreground).lower()}\n"
             + f"local groups = {origins}\n"
             + (HERE / "Capacity.luau").read_text(encoding="utf-8"))
    project = stage(build, folder, args, drive=drive)
    level = project / "assets/scenes/ClothShowcase.wlevel"
    entities = project / "assets/levels/ClothShowcase/entities"
    label = "Name: Character and garments\n    DefaultActive: true"

    def entity(n):
        return entities / f"{986150000000000000+n}.entity"

    def edit(n, old, new):
        path = entity(n)
        path.write_text(replace(path.read_text(encoding="utf-8"), old, new), encoding="utf-8")

    def vector(x, y, z):
        return f"[{x:.6f}, {y:.6f}, {z:.6f}]"

    camera = entity(3).read_text(encoding="utf-8")
    check("Location: [0, 1.17, 3.09]" in camera and "m_PerspectiveFOV: 40" in camera,
          "Review changed studio camera")
    if groups:
        check(label in level.read_text(encoding="utf-8") and "Rotation: [-0.033, 0, 0, 0.99945535]" in camera
              and "m_PerspectiveFarClip: 100" in camera, "Review changed studio layers or camera")
        originals = {n: entity(n).read_text(encoding="utf-8") for n in (1, 2, *range(4, 12))}
        for n, text in group_entities(originals, groups):
            path = entity(n)
            check(n == 2 or not path.exists(), "Group UUID collision")
            path.write_text(text, encoding="utf-8")
        layout_info = dict(groups=groups, group_size=3, pieces=pieces, foreground_group=1,
                           group_offsets_m="world XYZ relative to the original studio",
                           assets=["cloth/curtain.wcloth","cloth/cape.wcloth","cloth/skirt.wcloth"])
    else:
        level.write_text(replace(level.read_text(encoding="utf-8"), label, label.replace("true", "false")),
                         encoding="utf-8")
        layout_info = stage_curtains(count, dense, entity, edit, vector, bool(args.ticks))
    # Clone first. Garments use ClothComponent.AutoLod=0 in the template.
    # Priority belongs to ClothDamageComponent, available on both engines.
    if args.protect_foreground:
        for n in ((5,6,7) if groups else (7,)):
            edit(n, "  World::ClothDamageComponent:\n",
                 "  World::ClothDamageComponent:\n    InteractionPriority: 4\n")
    layout_info.update(protect_foreground=args.protect_foreground, stagger=bool(args.ticks and scene=="spread"))
    # run.stage hashes the original copy. Include all final edits and clones.
    hashes = json.loads((folder / "hashes.json").read_text(encoding="utf-8"))
    for path in (level, *sorted(entities.glob("*.entity"))):
        hashes[str(path.relative_to(build))] = digest(path)
    write_json(folder / "hashes.json", hashes)
    write_json(folder / "layout.json", dict(eye=[0,1.17,3.09], camera_sha256=digest(entity(3)), fov_deg=40,
                                            **layout_info))
    return project


def stage_curtains(count, dense, entity, edit, vector, stagger=False):
    positions = list(layout(count, dense, stagger))
    width = max(5, max(abs(x) for x,y,z in positions)+1.8)
    height = max(2, max(y for x,y,z in positions)/2+.2)
    depth = -min(z for x,y,z in positions)-.09
    # The original short returns are attached to the old, single rail.
    for n in (9, 10):
        edit(n, "DataLayerMask: 4", "DataLayerMask: 2")
    edit(2, "Location: [0, 2, -1.52]", "Location: "+vector(0, height, -1.52-depth))
    edit(2, "Scale: [5.0, 2.0, 0.06]", "Scale: "+vector(width, height, .06))
    edit(1, "Scale: [5.0, 0.06, 4.0]", "Scale: "+vector(width, .06, 4+depth))
    sources = {n: entity(n).read_text(encoding="utf-8") for n in (7, 8)}
    check('Fabric: "cloth/curtain.wcloth"' in sources[7], "Expected studio linen")
    for index, (x,y,z) in enumerate(positions):
        for n, offset, old_y in ((7, 0, "1.78"), (8, .0225, "1.8025")):
            path = entity(n if not index else 100+index*2+n)
            text = replace(sources[n], f"Location: [0.61, {old_y}, -0.09]", "Location: "+vector(x,y+offset,z))
            if index:
                check(not path.exists(), "Unexpected template UUID collision")
                text = replace(text, entity(n).stem, path.stem)
            path.write_text(text, encoding="utf-8")
    return dict(curtains=sorted(positions, key=lambda p:(p[1],p[0])), asset="cloth/curtain.wcloth")


def launch(build, project, folder, args):
    env = {k: v for k,v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="2560x1440",
               WLD_CLOTH_CPU_TIMING="1", WLD_CLOTH_GPU_TIMING="1",
               WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"), WLD_LOG_FILE=str(folder / "host.log"),
               WLD_FRAME_TIMING_CAP=str(args.warmup+args.frames+32),
               WLD_CAPTURE_PRESENT=str(folder / "present.ppm"), WLD_CAPTURE_PRESENT_QUIT="3",
               WLD_CAPTURE_PRESENT_FRAME=str(args.warmup+args.frames+6))
    if args.backend == "vulkan":
        env["WLD_VK_PRESENT_TIMING"] = "1"
    if args.ticks:
        # The number of displays is deliberately unconstrained. Capture
        # during warmup and let the driver finish and drain GPU timestamps.
        env.update(WLD_CAPTURE_PRESENT_FRAME="6", WLD_CAPTURE_PRESENT_QUIT="65536",
                   WLD_FRAME_TIMING_CAP="262144")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0  # SW_HIDE, in addition to the engine's hidden-window switch
    with (folder / "stdout.log").open("wb") as out, (folder / "stderr.log").open("wb") as err:
        proc = subprocess.run([build / "Runtime/Release/Runtime.exe", "--project", project], cwd=project,
                              env=env, startupinfo=startup, stdout=out, stderr=err, timeout=args.timeout)
    (folder / "exit.txt").write_text(str(proc.returncode), encoding="ascii")
    check(proc.returncode == 0, f"Runtime exited with {proc.returncode}")


def quality_samples(samples):
    # The legacy executable does not expose effective quality. An absent
    # value must stay unknown instead of falling back to the authored value.
    keys = ("requested_detail", "requested_substeps", "requested_iterations",
            "adaptive", "budget_ms", "target_ms", "substeps", "iterations", "render_detail", "reasons")
    result = {key: sorted({s[key] for s in samples if s.get(key,-1) >= 0}) or None for key in keys}
    requested = ("requested_detail","requested_substeps","requested_iterations")
    actual = ("render_detail","substeps","iterations")
    measured = [s for s in samples if s.get("adaptive")==1 and 0<=s.get("reasons",-1)<=63
                and 0<s.get("budget_ms",0)<=16 and ("target_ms" not in s or s["target_ms"]==6)
                and all(s.get(k,0)>0 and s[k]==int(s[k]) for k in actual+requested)]
    exact = sum(all(s[k]==s[r] for k,r in zip(actual,requested)) for s in measured)
    result.update(samples=len(samples), effective_samples=len(measured), matching_samples=exact,
                  effective_coverage=len(measured)/len(samples),
                  matches_request=(exact==len(samples)) if len(measured)==len(samples) else None,
                  reduced_samples={k:sum(s[k]<s[r] for s in measured) if measured else None
                                   for k,r in zip(actual,requested)})
    return result


def work_quality(observed, binding, frames, steps):
    # Solver safety floors can exceed the request. Keep exact equality
    # separate from the foreground's no-reduction requirement.
    check((observed["frames"],observed["steps"]) == (frames,steps)
          and observed["priority"] == binding["priority"], "Wrong owner coverage or priority")
    result = {}
    detail,substeps,iterations = binding["request"]
    for key,field,unit,request,total,minimum in (
            ("render_detail","detail","frames",detail,frames,observed["min_detail"]),
            ("substeps","step","steps",substeps,steps,observed["min_steps"]),
            ("iterations","iter","steps",iterations,steps,observed["min_iters"])):
        seen = observed["measured_"+unit]
        drops,boosts = observed[field+"_drops"],observed[field+"_boosts"]
        check(0<=seen<=total and 0<=drops<=seen and 0<=boosts<=seen-drops and
              ((not seen and minimum==-1) or (seen and minimum>0 and (minimum<request)==bool(drops)
               and (minimum>request)==(boosts==seen))), f"Inconsistent {key} quality counters")
        result[key] = dict(unit=unit, expected=total, measured=seen, minimum=minimum if seen else None,
                           reduced=drops if seen else None, above_request=boosts if seen else None,
                           coverage=seen/total if total else None)
    complete = all(m["coverage"]==1 for m in result.values())
    meets = all(not m["reduced"] for m in result.values()) if complete else None
    matches = all(not m["above_request"] for m in result.values()) if meets else meets
    return dict(metrics=result, complete=complete, meets_request=meets, matches_request=matches)


def stage_evidence(folder, scene, count, ticks=None, protect=False):
    # The closest curtain is the original studio entity. Additional rails
    # sort ahead of it in material-owner order, especially in dense runs.
    layout_data = json.loads((folder/"layout.json").read_text(encoding="utf-8"))
    check(layout_data.get("protect_foreground",False)==protect and
          layout_data.get("stagger",False)==bool(ticks and scene=="spread"), "Wrong foreground or rail settings")
    entities = folder/"project/assets/levels/ClothShowcase/entities"
    def entity(n):
        return entities/f"{986150000000000000+n}.entity"
    def field(text, key):
        value, = re.findall(r"^\s*"+key+r":\s*(.+)$", text, re.M)
        return value.strip()
    def location(text):
        return tuple(float(x) for x in field(text,"Location").strip("[]").split(","))
    camera = entity(3).read_text(encoding="utf-8")
    eye = location(camera)
    fov = float(field(camera,"m_PerspectiveFOV"))
    check(digest(entity(3))==layout_data["camera_sha256"] and list(eye)==layout_data["eye"]==[0,1.17,3.09]
          and fov==layout_data["fov_deg"]==40 and "Rotation: [-0.033, 0, 0, 0.99945535]" in camera,
          "Unverified foreground camera")
    curtain = entity(7).read_text(encoding="utf-8")
    origin = location(curtain)
    check(origin==(.61,1.78,-.09) and field(curtain,"m_UUID")==entity(7).stem and
          field(curtain,"Fabric")=='"cloth/curtain.wcloth"', "Original studio curtain was replaced or moved")
    grouped = scene=="groups"
    if grouped:
        positions = list(group_layout(count))
        check(layout_data["foreground_group"]==1 and layout_data["pieces"]==count*3 and
              layout_data["groups"]==[list(p) for p in positions], "Wrong studio group layout")
        foreground = [1,2,3]
        ordered = [(100*g+n) for g in range(count) for n in (7,5,6)]
    else:
        positions = list(layout(count,scene=="dense",bool(ticks)))
        order = sorted(range(count),key=lambda j:(positions[j][1],positions[j][0]))
        check(layout_data["curtains"]==[list(positions[j]) for j in order], "Wrong curtain layout")
        foreground = [order.index(0)+1]
        ordered = [7 if j==0 else 107+2*j for j in order]
    bindings = {}
    for i,n in enumerate(ordered,1):
        text = entity(n).read_text(encoding="utf-8")
        pos = location(text)
        if not grouped:
            check(math.dist(pos,positions[order[i-1]])<2e-6, f"Wrong rail transform for owner {i}")
        shape = int(field(text,"Shape"))
        request = tuple(int(field(text,k)) for k in ("Detail","Substeps","Iterations"))
        check(field(text,"m_UUID")==entity(n).stem and shape==((0,2,3)[(i-1)%3] if grouped else 0) and
              request==(5,2,3) and int(field(text,"AutoLod"))==0, f"Unexpected cloth or quality for owner {i}")
        priority = 4 if protect and i in foreground else 1
        check((float(field(text,"InteractionPriority")) if "InteractionPriority:" in text else 1)==priority
              and ("AutoPerformance:" not in text or int(field(text,"AutoPerformance"))==1)
              and all(int(field(text,k))==1 for k in ("InterCollision","SelfCollision","CollideWorld")),
              f"Wrong priority, adaptive controls or collisions on owner {i}")
        bindings[i] = dict(uuid=entity(n).stem, location=pos, shape=shape, request=request, priority=priority,
                           columns=int(field(text,"Columns")), foreground=i in foreground)
    # Both pinned ends straddle the optical axis. The rail's depth envelope
    # and the vertical camera offset bound the farthest possible eye depth.
    rail = entity(8).read_text(encoding="utf-8")
    half_depth = float(field(rail,"Scale").strip("[]").split(",")[2])
    depth = math.hypot(eye[2]-origin[2]+half_depth,origin[1]-eye[1])
    min_span = float(field(curtain,"Width"))*720/(depth*math.tan(math.radians(fov*.5)))
    return bindings,foreground,min_span


def projected_samples(group, binding, min_span):
    spans, areas = [], []
    for s in group:
        check(0<=s["x_px"]<2560 and 0<=s["y_px"]<1440 and 1<=s["span_px"]<=2560,
              f"Invalid projected cloth {binding['uuid']}")
        if "foreground" in s:
            check(s["foreground"]==binding["foreground"] and s["shape"]==binding["shape"] and
                  math.dist([s[k] for k in ("root_x","root_y","root_z")],binding["location"])<2e-5,
                  f"Runtime binding differs from staged entity {binding['uuid']}")
            ax,ay,bx,by = (s[k] for k in ("left_x_px","left_y_px","right_x_px","right_y_px"))
            check(0<=ax<2560 and 0<=bx<2560 and 0<=ay<1440 and 0<=by<1440 and
                  math.isclose(abs(ax-bx),s["span_px"],abs_tol=1.e-4), "Invalid projected endpoints")
            areas.append(abs((bx-ax)*(s["y_px"]-ay)-(by-ay)*(s["x_px"]-ax))*.5)
        spans.append(s["span_px"])
    required = (min_span if binding["shape"]==0 else binding["columns"]-1) if binding["foreground"] else 1
    check(min(spans)>=required and (not areas or
          (len(areas)==len(group) and (not binding["foreground"] or min(areas)>=1))),
          f"Insufficient projected coverage on cloth {binding['uuid']}")
    return dict(span_px=distribution(spans), required_span_px=required, triangle_area_px2=distribution(areas),
                evidence="published endpoints and centre" if areas else "legacy projected span and centre")


def validate_recording(folder, recorded, rows):
    check(digest(folder / "frames.csv") == recorded["frame_sha256"] and recorded["all"]["n"] == len(rows),
          f"Changed trace or window in {folder}")
    with (folder / "timeline.csv").open(encoding="utf-8-sig", newline="") as stream, \
            (folder / "over-budget.csv").open(encoding="utf-8-sig", newline="") as slow:
        timeline, late = csv.DictReader(stream), csv.DictReader(slow)
        fields = ["frame", "start_ms", "interval_ms", "over_budget", "steps", "new_segments", "new_tears"]
        if "swap_interval_ms" in rows[0]:
            fields.append("swap_interval_ms")
        # Early captures stored both intervals but no redundant maximum.
        if "host_or_swap_ms" in timeline.fieldnames:
            fields.append("host_or_swap_ms")
        for row in rows:
            saved = next(timeline, None)
            check(saved and all(float(saved[k]) == row[k] for k in fields),
                  f"Changed timeline at frame {row['frame']} in {folder}")
            if row["over_budget"]:
                check(next(late, None) == saved, f"Changed slow-frame list in {folder}")
        check(next(timeline, None) is None and next(late, None) is None, f"Extra frames in {folder}")


def capacity_score(rows):
    # A late loop and a late deferred swap can land on different serials.
    # Taking the max of the two P99s would lose those distinct slow frames.
    full = score(rows)
    full["host_or_swap_ms"] = full["worst_interval_ms"]
    full["p99_ms"] = dict(host=full["interval_ms"][2],
                          swap=full["swap_interval_ms"][2] if full["swap_interval_ms"] else None,
                          combined=full["host_or_swap_ms"][2])
    full["separate_p99_pass"] = full["individual_p99_pass"]
    full["p99_pass"] = full["worst_p99_pass"]
    return full


def account_inputs(rows, inputs, ticks, first_owner, pieces):
    # A catch-up display can contain more than one physical blade event.
    # Keep each event and reconcile the sum with the published counter once.
    by_frame = defaultdict(list)
    for j,e in enumerate(inputs):
        check(e["input"]==j+1 and e["owner"]==str((first_owner-1+j)%pieces+1)
              and e["delta"]==e["segments"]>=0 and (not e["delta"] or e["visible"]==1),
              "Unexpected stroke order, visibility or cut count")
        by_frame[e["frame"]].append(e)
    if ticks:
        check([e["tick"] for e in inputs]==list(range(1,ticks+1,3)), "Wrong 20 Hz blade schedule")
    else:
        check([e["frame"] for e in inputs]==[r["frame"] for r in rows[::5]], "Wrong display blade schedule")
    step = 0
    for row in rows:
        batch = by_frame.pop(row["frame"], [])
        if ticks:
            check(all(step<e["tick"]<=step+row["steps"] for e in batch), "Blade outside its physical tick")
        row["first_tick"] = step+1 if row["steps"] else None
        step += int(row["steps"])
        row["last_tick"] = step
        check(row["new_segments"] == sum(e["delta"] for e in batch), "Blade and published damage disagree")
        for key in ("owner","input","group","shape"):
            row[key] = "|".join(str(e[key]) for e in batch if key in e)
        row["effective_blades"] = sum(e["delta"]>0 for e in batch)
        row["host_or_swap_ms"] = max(row["interval_ms"], row.get("swap_interval_ms",0))
        # These are independent measured overruns. The largest host phase
        # is context, not attribution to a particular subsystem or driver.
        row["late_intervals"] = "|".join(k for k in ("interval_ms","swap_interval_ms") if row.get(k,0)>BUDGET)
        if row["over_budget"]:
            row["largest_host_phase"] = max(("begin_ms","update_ms","ui_ms","present_ms","window_ms"),
                                            key=row.get)
    check(not by_frame, "Blade outside scored frame range")
    return step


def owner_work(owner, observed, pulls, binding, frames, steps, fresh, actions, duration):
    check(observed["cuts"]==owner["segments"] and observed["tears"]>=0 and observed["torn_m"]>=0
          and 0<=observed["longest"]<=observed["touching"]<=fresh
          and [p["tick"] for p in pulls]==list(range(1,actions+1,60)), "Invalid owner activity or contact totals")
    for p in pulls:
        check(p["grip"] in (0,1) and 0<=p["accepted"]<=43*p["grip"] and p["forward_m"]>=0 and
              p["release"]==(p["tick"]+44 if p["tick"]+44<=actions else 0), "Invalid grip sequence")
    check(sum(p["grip"] for p in pulls)==owner["accepted_grips"], "Grip totals disagree")
    owner["active"] &= any(p["accepted"]>0 and p["forward_m"]>owner["pitch_m"] for p in pulls)
    owner.update(pulls=pulls, accepted_moving_targets=sum(p["accepted"] for p in pulls),
                 torn_edges=observed["tears"], torn_m=observed["torn_m"], peak_layer_contacts=observed["peak"],
                 interaction_priority=observed["priority"], work_quality=work_quality(observed,binding,frames,steps),
                 contacts=dict(published_steps=fresh, unobserved_steps=steps-fresh,
                     touching_steps=observed["touching"], fraction=observed["touching"]/fresh if fresh else None,
                     longest_consecutive_steps=observed["longest"], layer_sum=observed["layers"],
                     all_constraint_sum=observed["constraints"], peak_all_constraints=observed["peak_constraints"]))
    owner["per_second"] = {k:owner[k]/duration for k in
                           ("attempts","effective","segments","accepted_moving_targets","torn_edges","torn_m")}


def collect(folder, args, scene, count, *, recorded=None):
    grouped = scene == "groups"
    pieces = count*3 if grouped else count
    ticks = getattr(args,"ticks",None)
    protect = getattr(args,"protect_foreground",False)
    bindings,foreground,min_span = stage_evidence(folder,scene,count,ticks,protect)
    check((folder/"exit.txt").read_text().strip()=="0","Unsuccessful capacity host exit")
    raw = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    check_diagnostics(folder, args.backend, raw)
    errors = re.findall(r"\[capacity-error\] (.*)",raw)
    check(not errors, "Capacity driver failed: "+" | ".join(errors[:3]))
    check(raw.count("[cloth-stress] ready capacity ") == 1,
          "Capacity driver failed or restarted, see stdout.log")
    modules = re.findall(r"\[game-module\] loaded: (.+)", raw)
    game = folder / "project/build/x64-Release/bin/Release/Game/Release/Game.dll"
    check(len(modules) == 1 and Path(modules[0].strip()) == game, "Wrong Game.dll")
    check("[window] hidden client 2560x1440 (requested 2560x1440)" in raw, "Wrong hidden client")
    window, = events(raw, "window")
    check(tuple(window[k] for k in ("width","height","view_width","view_height")) == (2560,1440)*2,
          "Unexpected client or viewport")
    with (folder / "present.ppm").open("rb") as image:
        check(image.readline().strip() == b"P6" and image.readline().split() == [b"2560", b"1440"]
              and image.readline().strip() == b"255" and len(image.read()) == 2560*1440*3,
              "Incomplete 1440p presentation")
    trace = read_trace(folder, vars(args))
    ends = list(events(raw,"end"))
    check(len(ends)==1 or (not ends and recorded is not None and not hasattr(args,"ticks")), "Missing end marker")
    end = ends[0] if ends else None
    if ticks:
        start,stop = int(end["first"])-1,int(end["frame"])
        check(6<start<stop and end["ticks"]==ticks and end["warm_steps"]>=args.warmup and
              sum(r["steps"] for r in trace[:start-1])<args.warmup, "Shifted fixed-step measurement window")
    else:
        start, stop = args.warmup, args.warmup+args.frames
    if end:
        check(end["first"]==start+1 and end["frame"]==stop and
              end["warm_steps"]==sum(r["steps"] for r in trace[:start]), "Shifted capacity frame markers")
    rows = trace[start:stop]
    check(len(trace) >= stop+8 and all(r["phase"] == "capacity" and
          r.get("host_frame",r["frame"])==r["frame"] and not r.get("asset_preview",0) for r in rows)
          and trace[stop]["phase"] == "drain", "Incomplete scoring window")
    account_frames(rows, trace[start-1])
    inputs, samples = list(events(raw,"input")), list(events(raw,"sample"))
    steps = account_inputs(rows,inputs,ticks,foreground[0] if ticks else 1,pieces)
    actions = ticks or steps
    check(not end or end["ticks"]==actions, "Action tick count differs from trace")
    check(not ticks or 0<=steps-actions<rows[-1]["steps"], "Missing steps or extra displays after action cycle")
    observed = list(events(raw,"owner"))
    pulls = list(events(raw,"grip"))
    if end:
        check([s["owner"] for s in observed]==[str(i+1) for i in range(pieces)] and
              len(pulls)==pieces*math.ceil(actions/60), "Missing per-piece observations")
    if recorded is not None:
        validate_recording(folder, recorded, rows)
    else:
        sample_name = "cloths" if grouped else "curtains"
        for name, records in (("timeline",rows), ("over-budget",[r for r in rows if r["over_budget"]]),
                              (sample_name,samples)):
            fields = list(dict.fromkeys(k for r in (samples if name == sample_name else rows) for k in r))
            with (folder / (name+".csv")).open("w", encoding="utf-8", newline="") as stream:
                writer = csv.DictWriter(stream,fieldnames=fields)
                writer.writeheader()
                writer.writerows(records)

    full = capacity_score(rows)
    full["over_budget_by_interval"] = Counter(r["late_intervals"] for r in rows if r["over_budget"])
    check(all(r["draws"] == pieces and 0 < r["active_vertices"] <= r["sim"] for r in rows),
          "Missing simulation or extra active cloth")
    check(all(r["render_draws"] == pieces and r["render"] > 0 for r in rows if "gpu" in r),
          "Missing GPU draw or extra active cloth")
    fresh = [r for r in rows if r["steps"]]
    # Fixed steps advance by the preceding application interval. Allow the
    # accumulator's fractional tick at either boundary, never a slow-motion pass.
    expected = (rows[-1]["start_ms"]-trace[start-1]["start_ms"])*.06
    contacts = [r for r in rows if r["steps"] and r["touching_cloths"] >= 2 and r["layer_contacts"] > 0]
    effective = [r for r in rows if r["new_segments"]]
    blades = damage(inputs)
    torn = [r for r in rows if r["new_tears"]]
    issues = []
    if len(rows) < 100 or steps < 75 or full["gpu_samples"] < len(rows)*.99:
        issues.append("insufficient frame, physics or GPU samples")
    if not torn:
        issues.append("no new torn edge during the measurement")
    if scene == "dense" and len(contacts) < 2:
        issues.append("no sustained inter-cloth contact on fresh fixed steps")
    if blades["effective"]*2 < len(inputs):
        issues.append("more than half the blade inputs missed")
    owners = {}
    sample_frames = sorted(set(range(start+1,stop+1,15)) | {stop})
    check(len(samples) == pieces*len(sample_frames), "Wrong number of activity samples")
    for i in range(1,pieces+1):
        group = [s for s in samples if s["owner"] == str(i)]
        check([s["frame"] for s in group] == sample_frames, f"Incomplete activity samples for {i}")
        binding = bindings[i]
        check(all((s["requested_detail"],s["requested_substeps"],s["requested_iterations"])==binding["request"]
                  and 0<=s["pressure"]<=1 and 0<s["active_vertices"]<=s["vertices"] for s in group),
              f"Incorrect requested quality, pressure or activity on cloth {i}")
        strokes = [e for e in inputs if e["owner"] == str(i)]
        owner = damage(strokes)
        owner.update(max_forward_m=group[-1]["forward_m"], pitch_m=group[-1]["pitch_m"],
                     accepted_grips=group[-1]["grips"], min_active_vertices=min(s["active_vertices"] for s in group),
                     max_speed=max(s["speed"] for s in group), min_span_px=min(s["span_px"] for s in group),
                     peak_layer_contacts=group[-1]["peak_contact"], quality=quality_samples(group),
                     entity_uuid=binding["uuid"], foreground=binding["foreground"],
                     projection=projected_samples(group,binding,min_span))
        if "cuts" in group[-1]:
            check(all(s["cuts"]==sum(e["delta"] for e in strokes if e["frame"]<=s["frame"]) for s in group),
                  f"Per-owner cut totals differ at sampled frames on cloth {i}")
            owner["torn_edges"] = group[-1]["tears"]
        owners[i] = owner
        owner["active"] = (owner["accepted_grips"] > 0 and owner["max_forward_m"] > owner["pitch_m"]
                           and owner["min_active_vertices"] > 0 and owner["max_speed"] > 0)
        if grouped:
            stage_no, slot = divmod(i-1, 3)
            shape = (0, 2, 3)[slot]
            check(all(s["group"] == stage_no+1 and s["shape"] == shape for s in group+strokes),
                  f"Wrong binding on cloth {i}")
            owner.update(group=stage_no+1, garment=("curtain","cape","skirt")[slot],
                         distance_m=distribution(s["distance_m"] for s in group),
                         anchor_motion_m=group[-1]["anchor_motion_m"], torn_edges=group[-1]["tears"],
                         visible_attempts=sum(bool(e["visible"]) for e in strokes))
            # One millimetre exceeds floating-point noise even at the far
            # clip. A static bind pose cannot qualify as an animated actor.
            if shape and owner["anchor_motion_m"] <= .001:
                owner["active"] = False
                issues.append(f"no verified skeletal anchor motion on cloth {i}")
        if end:
            owner_work(owner,observed[i-1],[p for p in pulls if p["owner"]==str(i)],binding,
                       len(rows),steps,len(fresh),actions,full["duration"])
        if not owner["effective"] or not owner["active"]:
            issues.append(f"no verified cut and pull on cloth {i}")
        if scene == "dense" and not owner["peak_layer_contacts"]:
            issues.append(f"no observed inter-cloth contact on curtain {i}")
    if end:
        # Positive layer impulses count once at each owner and once in
        # the scene. ContactConstraints includes non-layer contacts too.
        for source,key,factor in (("layers","layer_contacts",2),("touching","touching_cloths",1),
                                  ("constraints","constraints",1),("tears","new_tears",1)):
            check(sum(s[source] for s in observed)==factor*sum(r[key] for r in (rows if source=="tears" else fresh)),
                  f"Published owner totals differ from scene {key}")
    quality = quality_samples(samples)
    quality["pressure"] = distribution(r["pressure"] for r in rows)
    quality["foreground_owner"] = foreground[0]
    quality["foreground_owners"] = foreground
    quality["foreground"] = {i:{k:owners[i].get(k) for k in ("entity_uuid","projection","quality","work_quality",
                                                               "interaction_priority")} for i in foreground}
    # Old runs have complete requested settings and physical activity, but
    # no effective work fields. Keep their adaptive capacity distinguishable
    # from any measured pass at the original requested settings.
    legacy = all(r.get("timing_version",1)==1 for r in rows) and all(
        s.get(k,-1)<0 for s in samples for k in ("adaptive","budget_ms","substeps","iterations","render_detail","reasons"))
    sampled = quality["effective_samples"]==len(samples)
    targets = sorted({r["target_ms"] for r in rows if "target_ms" in r})
    if not legacy:
        sampled &= all(r.get("target_ms")==6 for r in rows)
    measured = bool(sampled and end and all(o["work_quality"]["complete"] for o in owners.values()))
    quality.update(mode="adaptive" if sampled else None, target_ms_trace=targets or None,
                   sample_frames=sample_frames, scope="solver ticks and completed displays" if end else "periodic samples only",
                   evidence="all_steps_and_displays" if measured else "legacy_authored_only" if legacy
                            else "effective_samples" if sampled and not end else "incomplete",
                   foreground_protection=dict(enabled=protect,priority=4 if protect else 1,auto_lod=0,
                                              runtime_checked=bool(end)),
                   foreground_meets_request=all(owners[i]["work_quality"]["meets_request"] for i in foreground)
                       if measured else None,
                   foreground_matches_request=all(owners[i]["work_quality"]["matches_request"] for i in foreground)
                       if measured else None,
                   same_quality_verified=all(o["work_quality"]["matches_request"] for o in owners.values())
                       if measured else None)
    if not (measured if end else sampled) and (args.require_quality or not legacy):
        issues.append("adaptive quality telemetry unavailable or incomplete")
    misses = []
    if not full["p99_pass"]:
        misses.append("combined P99 above 16.67 ms")
    if full["fps"] < 60:
        misses.append("mean below 60 FPS")
    if steps < expected-1.01:
        misses.append("physics did not keep pace with elapsed time")
    status = "inconclusive" if issues else "miss" if misses else "pass"
    verified = sum(o["active"] and o["effective"] > 0 for o in owners.values())
    counts = dict(active_curtains=sum(o["active"] and o.get("garment","curtain") == "curtain"
                                     for o in owners.values()), active_cloths=sum(o["active"] for o in owners.values()),
                  verified_cloths=verified, requested_cloths=pieces)
    if grouped:
        counts["verified_groups"] = sum(all(owners[j]["active"] and owners[j]["effective"]
                                            for j in range(i,i+3)) for i in range(1,pieces+1,3))
        counts["foreground_group"] = 1
    return dict(count=count, scene=scene, status=status, issues=issues+misses, all=full, damage=blades,
                adaptive_pass=status=="pass",
                foreground_quality_pass=(status=="pass" and quality["foreground_meets_request"]) if measured else None,
                same_quality_pass=(status=="pass" and quality["same_quality_verified"]) if measured else None,
                workload=dict(cadence="one shared blade every 3 fixed ticks" if ticks else "one shared blade every 5 displays",
                    action_ticks=actions, tail_steps=steps-actions, warmup_steps=sum(r["steps"] for r in trace[:start]),
                    fixed_cycles=actions//180 if ticks else None, attempts_per_second=blades["attempts"]/full["duration"],
                    effective_per_second=blades["effective"]/full["duration"], attempts_per_owner=[o["attempts"] for o in owners.values()]),
                observed_load=dict(sim_vertices=distribution(r["sim"] for r in rows),
                    render_vertices=distribution(r["render"] for r in rows if "gpu" in r),
                    active_vertices=distribution(r["active_vertices"] for r in rows),
                    fixed_frames=len(fresh), unobserved_contact_steps=steps-len(fresh),
                    contact_fraction=len(contacts)/len(fresh) if fresh else None,
                    touching_cloths_when_stepping=distribution(r["touching_cloths"] for r in fresh),
                    constraints_when_stepping=distribution(r["constraints"] for r in rows if r["steps"]),
                    layer_contacts_when_stepping=distribution(r["layer_contacts"] for r in rows if r["steps"])),
                scored_frames=dict(first=start+1, last=stop, count=len(rows)),
                late_host_frames=[int(r["frame"]) for r in rows if r["over_budget"]],
                quality=quality, owners=owners, steps=steps, expected_steps=expected,
                new_torn_edges=int(sum(r["new_tears"] for r in rows)), contact_frames=len(contacts),
                **counts,
                active_vertices=distribution(r["active_vertices"] for r in rows),
                phases={name: capacity_score(batch) for name,batch in (("contact",contacts),("effective",effective),
                                                                       ("tear",torn)) if batch},
                frame_sha256=digest(folder / "frames.csv"))


def ladder(first, limit, probe):
    seen = {}
    retryable = ("miss","inconclusive","timeout")
    def try_rung(n):
        if n not in seen:
            seen[n] = probe(n)
        return seen[n]

    def with_neighbor(n):
        status = try_rung(n)
        if status in retryable and n < limit and try_rung(n+1)=="pass":
            return n+1, "pass"
        return n, status

    low, high = None, first
    while True:
        high,status = with_neighbor(high)
        if status in retryable:
            break
        if status != "pass" or high >= limit:
            return
        low, high = high, min(2*high,limit)
    while low is not None and high-low > 1:
        middle,status = with_neighbor((low+high)//2)
        if status == "pass":
            low = middle
        elif status in retryable:
            high = middle
        else:
            return


def add_rung(summary, result, folder):
    n, status = result["count"], result["status"]
    record = dict(count=n, status=status, issues=result["issues"], folder=folder.name)
    for gate in ("adaptive_pass","foreground_quality_pass","same_quality_pass"):
        record[gate] = result.get(gate)
        key = "highest_"+gate
        summary.setdefault(key,None)
        if record[gate]:
            summary[key] = max(summary[key] or 0,n)
    if "all" in result:
        full = result["all"]
        record.update(fps=full["fps"], interval_ms=full["interval_ms"], swap_interval_ms=full["swap_interval_ms"],
                      host_or_swap_ms=full["host_or_swap_ms"], p99_ms=full["p99_ms"], p99_pass=full["p99_pass"],
                      separate_p99_pass=full["separate_p99_pass"], scored_frames=result["scored_frames"],
                      over_budget=full["over_budget_frames"], longest_over_budget=full["longest_over_budget"],
                      over_budget_by_interval=full["over_budget_by_interval"],
                      active=result["active_cloths"], effective=result["damage"]["effective"],
                      empty=result["damage"]["empty"], cuts=result["damage"]["segments"],
                      new_torn_edges=result["new_torn_edges"], active_vertices=result["active_vertices"],
                      contact_frames=result["contact_frames"], steps=result["steps"],
                      quality_mode=result["quality"]["mode"], quality_evidence=result["quality"]["evidence"],
                      workload=result["workload"], observed_load=result["observed_load"],
                      foreground_protection=result["quality"]["foreground_protection"],
                      foreground_meets_request=result["quality"]["foreground_meets_request"],
                      foreground_owner=result["quality"]["foreground_owner"],
                      foreground=result["quality"]["foreground"],
                      foreground_matches_request=result["quality"]["foreground_matches_request"])
        if result["scene"] == "groups":
            record.update(verified_groups=result["verified_groups"], verified_cloths=result["verified_cloths"],
                          requested_cloths=result["requested_cloths"])
    summary["runs"].append(record)
    if status == "pass":
        summary["highest_observed_pass"] = max(summary["highest_observed_pass"] or 0, n)
        if result["scene"] == "groups":
            summary["highest_verified_cloths"] = max(summary["highest_verified_cloths"] or 0,
                                                    result["verified_cloths"])
    summary["misses_below_highest_pass"] = sorted(r["count"] for r in summary["runs"]
        if r["status"] == "miss" and r["count"] < (summary["highest_observed_pass"] or 0))
    return record


def rescore(path):
    # Replay only measured rungs. A changed verdict must never fabricate
    # the missing measurements of a different binary-search trajectory.
    root = path.resolve(strict=True)
    check(HERE.parents[2] in root.parents, "Evidence must be inside this checkout")
    if root.is_file():
        with root.open(encoding="utf-8-sig", errors="replace") as stream:
            line = next((s for s in stream if s.startswith("Evidence: ")), None)
        check(line, "Missing Evidence path")
        root = Path(line.split(":", 1)[1].strip()).resolve(strict=True)
    check(HERE.parents[2] in root.parents and root.is_dir(), "Invalid capacity directory")
    original = json.loads((root / "summary.json").read_text(encoding="utf-8"))
    settings = argparse.Namespace(**{"require_quality": False, **original["settings"]})
    report = dict(evidence=str(root), settings=original["settings"], quantiles=original["quantiles"],
                  capacity="Only the original measured rungs. Combined P99 uses the per-frame maximum.",
                  scenes={})
    for name, previous in original["scenes"].items():
        check(name in ("spread", "dense", "groups"), "Unknown capacity scene")
        summary = report["scenes"][name] = dict(highest_observed_pass=None, runs=[],
                                                 original_highest_observed_pass=previous["highest_observed_pass"])
        if name == "groups":
            summary.update(unit=previous["unit"], highest_verified_cloths=None)
        for old in previous["runs"]:
            n = int(old["count"])
            folder = (root / f"{name}-{n}").resolve(strict=True)
            check(folder.parent == root and folder.name == old["folder"], "Unexpected rung directory")
            saved = json.loads((folder / "summary.json").read_text(encoding="utf-8"))
            check(saved["scene"] == name and saved["count"] == n and saved["status"] == old["status"],
                  f"Inconsistent rung metadata in {folder}")
            result = collect(folder, settings, name, n, recorded=saved) if "all" in saved else saved
            record = add_rung(summary, result, folder)
            record.update(original_status=old["status"], original_issues=old["issues"])
            if "all" in result:
                record["late_host_frames"] = result["late_host_frames"]
    return report


def timeout_detail(folder, seconds):
    # A wall-clock timeout is not a measured low-FPS result. Preserve
    # progress and any explicit runtime failure, without guessing a cause.
    raw = (folder/"stdout.log").read_text(encoding="utf-8",errors="replace")
    def last(pattern):
        values = re.findall(pattern,raw)
        return values[-1] if values else "unknown"
    phase = last(r"\[cloth-stress\] phase=(\w+)")
    frame = last(r"\[cloth-cpu\] frame=(\d+)")
    blade = last(r"\[pile-input\].*? input=(\d+)")
    error = last(r"\[capacity-error\] (.*)")
    return (f"Runtime exceeded {seconds}s wall time, last phase={phase}, "
            f"published frame={frame}, blade={blade}, driver error={error}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--build", type=Path)
    mode.add_argument("--rescore", type=Path, help="Recompute existing capacity evidence, printing JSON only")
    parser.add_argument("--backend", choices=("opengl","vulkan"), default="opengl")
    parser.add_argument("--scene", choices=("spread","dense","both","groups"), default="both",
                        help="both runs the two curtain scenes. groups counts animated studio groups of three cloths")
    parser.add_argument("--max-count", type=int, default=8, help="Last automatic rung to try")
    parser.add_argument("--counts", type=int, nargs="+", help="Probe listed counts, skipping dense 1 in both mode")
    parser.add_argument("--warmup", type=int, default=120, help="Display frames, or minimum physical steps with --ticks")
    cadence = parser.add_mutually_exclusive_group()
    cadence.add_argument("--frames", type=int, default=360, help="Historical display-frame window (default 360)")
    cadence.add_argument("--ticks", type=int, help="Score full 180-step action cycles, protect the foreground")
    parser.add_argument("--protect-foreground", action="store_true", help="Also use priority 4 in --frames mode")
    parser.add_argument("--timeout", type=int, default=240, help="Seconds per child process")
    parser.add_argument("--strict", action="store_true", help="Fail on any measured miss")
    parser.add_argument("--require-quality", action="store_true", help="Require the new adaptive quality fields")
    parser.set_defaults(every_frame=False, project_defaults=True, present_wait=None)
    args = parser.parse_args()
    if args.rescore:
        try:
            report = rescore(args.rescore)
        except (RuntimeError, OSError, ValueError, KeyError, TypeError, IndexError, csv.Error) as exc:
            parser.error(str(exc))
        print(json.dumps(report, indent=2, allow_nan=False))
        return int(any(r["status"] not in ("pass","miss") or (args.strict and r["status"] != "pass")
                       for scene in report["scenes"].values() for r in scene["runs"]))
    if sys.platform != "win32" or args.warmup < 2 or args.frames < 1 or args.timeout < 1:
        parser.error("Requires Windows, two warmup frames and positive frame and timeout values")
    if args.ticks is not None:
        if args.ticks<=0 or args.ticks%180 or args.warmup<60:
            parser.error("Use a positive multiple of 180 ticks and at least 60 warmup steps")
        args.protect_foreground = True
    if args.counts and (min(args.counts) < 1 or len(args.counts) != len(set(args.counts))):
        parser.error("Counts must be distinct positive integers")
    required = 2 if args.scene in ("dense","both") else 1
    if (max(args.counts) if args.counts else args.max_count) < required:
        parser.error("Include at least one valid count per scene (dense requires at least two)")
    if not Path(os.path.abspath(args.build)).is_relative_to(HERE.parents[2]):
        parser.error("Use a build directory inside the engine checkout")
    build = args.build.resolve(strict=True)
    if not build.is_relative_to(HERE.parents[2]):
        parser.error("Use a build directory inside the engine checkout")
    root = build / "benchmarks" / f"capacity-{args.backend}-{datetime.now():%Y%m%d-%H%M%S-%f}"
    root.mkdir(parents=True)
    print("Evidence:",root,flush=True)
    report = dict(settings={**vars(args),"build":str(build)}, quantiles=["p50","p95","p99","max"],
                  capacity="Highest observed pass only. Null means no verified lower bound. No extrapolation.",
                  scenes={})
    failed = False
    for scene in (("spread","dense") if args.scene == "both" else (args.scene,)):
        first = 2 if scene == "dense" else 1
        summary = report["scenes"][scene] = dict(highest_observed_pass=None, runs=[])
        if scene == "groups":
            summary.update(unit="one animated cape, skirt and studio curtain", highest_verified_cloths=None)

        def probe(n):
            nonlocal failed
            folder = root / f"{scene}-{n}"
            folder.mkdir()
            print(f"{scene} x{n}",flush=True)
            pieces = n*3 if scene=="groups" else n
            attempts = args.ticks//3 if args.ticks else math.ceil(args.frames/5)
            if pieces > attempts:
                result = dict(count=n, scene=scene, status="inconclusive",
                              issues=[f"Only {attempts} shared blade attempts for {pieces} cloths. Increase the window."])
            else:
                try:
                    project = stage_rung(build,folder,args,scene,n)
                    launch(build,project,folder,args)
                    result = collect(folder,args,scene,n)
                except subprocess.TimeoutExpired as exc:
                    result = dict(count=n,scene=scene,status="timeout",issues=[timeout_detail(folder,exc.timeout)])
                except (OSError,RuntimeError,ValueError,KeyError,IndexError,TypeError,csv.Error) as exc:
                    result = dict(count=n,scene=scene,status="error",issues=[str(exc)])
            write_json(folder / "summary.json",result)
            status = result["status"]
            record = add_rung(summary, result, folder)
            failed |= status not in ("pass","miss") or (args.strict and status != "pass")
            write_json(root / "summary.json",report)
            print(record,flush=True)
            return status

        if args.counts:
            for n in args.counts:
                if n >= first:
                    probe(n)
        else:
            ladder(first,args.max_count,probe)
        print(scene,"highest observed pass:",summary["highest_observed_pass"],"(no extrapolation)",flush=True)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
