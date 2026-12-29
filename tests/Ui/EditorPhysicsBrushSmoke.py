"""Exercise the physics brush on the real ArenaFloor and reload the resulting level."""
import argparse
import json
import math
import struct
from pathlib import Path

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPanelInputSmoke import at, button, click, lookup, ui_node
from EditorSceneInputSmoke import private_keyboard
from EditorLocalizationSmoke import stage
from GameUiSmoke import project_copy


def grid(project):
    data = (project / "assets/terrains/default.wterrain").read_bytes()
    magic, version, w, h, cell, scale = struct.unpack_from("<4sIIIff", data)
    check(magic == b"RETW" and version == 1 and cell > 0 and scale > 0, "Unknown terrain")
    count = w * h
    samples = struct.unpack_from(f"<{count}f", data, len(data) - 9 * count)

    def sample(x, z):
        gx, gz = x / cell, z / cell
        check(0 <= gx < w - 1 and 0 <= gz < h - 1, (x, z))
        index = int(gz) * w + int(gx)
        check(not data[-count + index], ("Instance in terrain hole", x, z))
        tx, tz = gx % 1, gz % 1
        a = samples[index] * (1 - tx) + samples[index + 1] * tx
        b = samples[index + w] * (1 - tx) + samples[index + w + 1] * tx
        weights = data[-5 * count + 4 * index: -5 * count + 4 * index + 4]
        return (a * (1 - tz) + b * tz) * scale, weights

    cx, cz = (w // 2) * cell, (h // 2) * cell
    return sample, (cx, sample(cx, cz)[0], cz), cell, (max(w, h) - 1) * cell, max(samples) * scale


class Brush:
    """Shared pointer and evidence helpers for the two viewport brush probes."""
    def __init__(self, send, key, evidence):
        self.send = send
        self.key = widget(key)
        self.evidence = evidence
        evidence.update(pid=send.pid, gestures=[])

    def scene(self, command, **args):
        result = self.send("scene." + command, **args)
        return json.loads(result) if isinstance(result, str) else result

    def entity(self, name):
        found = wait(name, lambda: [e for e in self.scene("list") if e["name"] == name], 30)
        check(len(found) == 1, found)
        return found[0]["handle"]

    def advance(self):
        goal = ui_node(self.send, "view", "viewport.surface")["frame"] + 3

        def fresh():
            node = lookup(self.send, "view", "viewport.surface")
            return node if node and node["frame"] >= goal else None
        return wait("presented viewport frames", fresh, 15)

    def camera(self, target, distance, pitch):
        self.send("viewport.set_2d_mode", enabled=0)
        self.send("viewport.set_gizmo_op", op="none")
        self.send("viewport.set_camera", target_x=target[0], target_y=target[1], target_z=target[2],
                  dist=distance, yaw=180, pitch=pitch)
        surface = self.advance()
        x, y, w, h = surface["rect"]
        check(surface["window"] == "main" and w > h > 0, surface)
        self.evidence.setdefault("cameras", []).append(
            dict(target=target, distance=distance, pitch=pitch, surface=surface))
        self.hit = ("main", round(x + w / 2), round(y + h / 2))
        return x, y, w, h

    def ops(self):
        return self.send("ops.tail", count=100).splitlines()

    def trace(self, before):
        self.advance()
        rows = [line.split() for line in self.ops() if line not in before]
        events = [r for r in rows if len(r) >= 4 and r[2].startswith("input/")]
        self.evidence["gestures"].append(events)
        return events

    def slide_in(self, outside, miss):
        # The first press belongs to another panel. The second belongs to
        # the viewport but its original ray misses all paintable surfaces.
        for start in (at(outside), miss):
            before = set(self.ops())
            button(self.send, "press", start)
            try:
                self.advance()
                button(self.send, "move", self.hit)
                self.advance()
            finally:
                button(self.send, "release", self.hit)
            events = self.trace(before)
            brush = [r[2] for r in events if r[3] == str(self.key)]
            if start == miss:
                check(brush == ["input/press", "input/release"], events)
            else:
                check(not brush and any(r[2:4] == ["input/press", str(outside["id"])] for r in events), events)
                check(any(r[2:5] == ["input/cancel", str(outside["generation"]), "release-different-target"]
                          for r in events), events)

    def inactive_click(self):
        before = set(self.ops())
        button(self.send, "press", self.hit)
        button(self.send, "release", self.hit)
        events = self.trace(before)
        check(not any(r[2] == "input/press" and r[3] == str(self.key) for r in events), events)

    def tap(self, after):
        # Address only the privately staged GLFW window. A final move off
        # the surface makes use of the end-of-frame cursor detectable.
        post = private_keyboard(self.send.pid)
        before = set(self.ops())
        for message, flags, (_, x, y) in ((0x200, 0, self.hit), (0x201, 1, self.hit),
                                         (0x202, 0, self.hit), (0x200, 0, after)):
            post(message, flags, x | (y << 16))
        events = [r for r in self.trace(before) if r[3] == str(self.key)]
        check([r[2] for r in events] == ["input/press", "input/release"], events)
        return events[0][1] == events[1][1]


def run_brush(description, name, panel, exercise, reload, *, extra=None):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    layout = out / "initial.json"
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "row", "ratio": .70, "children": [
            {"type": "tabs", "panels": ["view"], "active": 0},
            {"type": "tabs", "panels": [panel], "active": 0}]}}), encoding="utf-8")
    evidence = {}
    try:
        phases = [("paint", panel, exercise), ("reload", panel, reload)]
        if extra:
            phases.append(extra)
        for phase, current_panel, action in phases:
            if current_panel != panel:
                config = json.loads(layout.read_text(encoding="utf-8"))
                config["root"]["children"][1]["panels"] = [current_panel]
                layout = out / (phase + ".initial.json")
                layout.write_text(json.dumps(config), encoding="utf-8")
            run = evidence[phase] = {}
            with editor(exe, project, out, name + "-" + phase, restore_layout=layout) as send:
                try:
                    action(Brush(send, "viewport." + name + ".brush", run), project, out, evidence)
                except Exception:
                    run["failureOps"] = send("ops.tail", count=100)
                    run["failureTree"] = send("ui.tree")
                    raise
    finally:
        (out / (name + ".json")).write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")


PANEL = "physicspainter"


def inspect(brush, handle):
    body = brush.scene("get", handle=handle, component="WhiteboxComponent")
    geometry = body["component"]["fields"]
    collider = brush.scene("get", handle=handle, component="BoxCollider3DComponent")["component"]["fields"]
    # Default rock preset. Compare the physical box with the actual mesh dimensions.
    check(geometry["Shape"] == 4 and geometry["GenerateCollision"] == 1, geometry)
    check(all(d > 0 and math.isclose(d, 2 * h, abs_tol=1e-5)
              for d, h in zip(geometry["Dimensions"], collider["HalfExtents"])), (geometry, collider))
    source = brush.scene("get", handle=handle, component="PhysicsPaintSourceComponent")["component"]["fields"]
    batch = int(source["Batch"])
    check(0 < batch < 2**64, source)
    return dict(location=body["location"], scale=body["scale"], geometry=geometry, collider=collider, batch=batch)


def exercise(brush, project, out, evidence):
    send = brush.send
    floor = brush.scene("get", handle=brush.entity("ArenaFloor"), component="BoxCollider3DComponent")
    check(floor["rotation"] == [0, 0, 0], floor)
    box = floor["component"]["fields"]
    half = [a * b for a, b in zip(floor["scale"], box["HalfExtents"])]
    fx, fy, fz = [a + b for a, b in zip(floor["location"], box["Offset"])]
    target = [fx - half[0] / 2, fy + half[1], fz + half[2] / 2]
    check(abs(target[1]) < .001, floor)
    baseline = {e["handle"]: e["name"] for e in brush.scene("list")}
    check(not any(name.startswith("Painted_") for name in baseline.values()), baseline)
    click(send, ui_node(send, "view", "viewport.mode.dropdown_btn"))
    click(send, ui_node(send, "view", "viewport.mode.painter"))
    # A shallow view puts the upper test ray above the ground-plane horizon.
    pitch = 12
    x, y, w, h = brush.camera(target, max(half), pitch)
    miss = ("main", round(x + w / 2), round(y + h * .18))
    check(math.atan(.64 * math.tan(math.radians(30))) > math.radians(pitch), miss)
    toggle = ui_node(send, PANEL, "painter.toggle_btn")
    values = {key: float(ui_node(send, PANEL, "painter." + key)["value"])
              for key in ("brush_radius", "brush_density", "scale_min", "scale_max")}
    brush.evidence.update(floor=floor, controls=values)
    radius, density = values["brush_radius"], int(values["brush_density"])
    check(0 < radius < min(half[0], half[2]) / 2 and density > 0, values)
    brush.slide_in(toggle, miss)
    click(send, toggle)
    brush.advance()
    brush.inactive_click()
    check({e["handle"]: e["name"] for e in brush.scene("list")} == baseline, "Unexpected object before tap")
    click(send, ui_node(send, PANEL, "painter.toggle_btn"))
    brush.advance()
    for _ in range(3):
        same_frame = brush.tap(miss)
        entities = {e["handle"]: e["name"] for e in brush.scene("list")}
        if same_frame:
            break
        # A split native batch is a real stroke. Clear only this private
        # session's painted objects before making another attempt.
        click(send, ui_node(send, PANEL, "painter.clear_btn"))
        brush.advance()
        check({e["handle"]: e["name"] for e in brush.scene("list")} == baseline, "Retry cleanup failed")
    else:
        raise AssertionError("No same-frame physics brush tap observed")
    added = {k: v for k, v in entities.items() if k not in baseline}
    check(baseline.items() <= entities.items() and len(added) == len(set(added.values())) == density, added)
    # Names must play no role in cleanup. Give the ground a legacy-looking name and
    # remove the prefix from a genuine painted entity before invoking the batch action.
    first = next(iter(added))
    ground = brush.entity("ArenaFloor")
    send("scene.set", handle=ground, property="Tag", value="Painted_ManualFloor")
    send("scene.set", handle=first, property="Tag", value="RenamedRock")
    added[first] = "RenamedRock"
    brush.advance()
    painted = brush.evidence["objects"] = {}
    for handle, name in added.items():
        record = painted[name] = inspect(brush, handle)
        px, py, pz = record["location"]
        sx, sy, sz = record["scale"]
        bottom = py - record["collider"]["HalfExtents"][1] * sy
        check(abs(bottom - target[1]) < .01 and math.hypot(px - target[0], pz - target[2]) <= radius + .1, record)
        check(values["scale_min"] <= sx <= values["scale_max"] and sx == sy == sz, record)
    check(len({tuple(v["location"]) for v in painted.values()}) == density, painted)
    check(len({v["batch"] for v in painted.values()}) == 1, "One tap must create one batch")
    click(send, ui_node(send, PANEL, "painter.clear_btn"))
    brush.advance()
    remaining = {e["handle"]: e["name"] for e in brush.scene("list")}
    check(remaining == {**baseline, ground: "Painted_ManualFloor"}, ("Wrong batch removed", remaining))
    undo = ui_node(send, PANEL, "painter.toggle_btn")
    send("ui.key", window="main", panel=PANEL, kind=undo["kind"], id=undo["id"], key="Z", ctrl=1)
    brush.advance()
    for name, record in painted.items():
        restored = inspect(brush, brush.entity(name))
        check(record["batch"] == restored["batch"] and record["geometry"] == restored["geometry"]
              and record["collider"] == restored["collider"], (record, restored))
        check(math.dist(record["location"], restored["location"]) < .001, restored)
    send("scene.set", handle=ground, property="Tag", value="ArenaFloor")
    send("scene.save")
    root = project / "assets/levels/ScriptingShowcase/entities"
    files = {}
    for path in root.glob("*.entity"):
        lines = [line.strip() for line in path.read_text(encoding="utf-8-sig").splitlines()]
        name = next((line[5:].strip('"') for line in lines if line.startswith("Tag: ")), None)
        if name not in painted:
            continue
        check(name not in files and 0 < int(path.stem) < 2**64 and
              "World::UUIDComponent:" in lines and f"m_UUID: {path.stem}" in lines and
              "World::WhiteboxComponent:" in lines and "World::BoxCollider3DComponent:" in lines and
              "World::PhysicsPaintSourceComponent:" in lines and f"Batch: {painted[name]['batch']}" in lines, path)
        files[name] = path.name
    check(files.keys() == painted.keys(), files)
    brush.evidence["files"] = files


def check_slope(brush, project):
    """Resolve each painted OBB's bottom from its quaternion, independently of the editor raycast."""
    send = brush.send
    send("scene.open", path=project / "assets/scenes/3DTest.wlevel")
    terrain = brush.scene("get", handle=brush.entity("Landscape (3D Terrain)"))
    check(terrain["rotation"] == [0, 0, 0] and terrain["scale"] == [1, 1, 1], terrain)
    ox, oy, oz = terrain["location"]
    sample, _, cell, extent, _ = grid(project)
    radius = float(ui_node(send, PANEL, "painter.brush_radius")["value"])
    density = int(float(ui_node(send, PANEL, "painter.brush_density")["value"]))

    def normal(x, z):
        d = cell / 2
        dx = (sample(x - d, z)[0] - sample(x + d, z)[0]) / cell
        dz = (sample(x, z - d)[0] - sample(x, z + d)[0]) / cell
        length = math.hypot(dx, 1, dz)
        return dx / length, 1 / length, dz / length

    # Pick a real sloping area clear of the central primitive group. Stay below
    # the authored slope limit across the entire brush, including its edges.
    margin = math.ceil(radius / cell) + 2
    floor = brush.scene("get", handle=brush.entity("Mesh:Plane Floor"))
    candidates = []
    for i in range(margin, int(extent / cell) - margin, 2):
        for j in range(margin, int(extent / cell) - margin, 2):
            x, z = i * cell, j * cell
            if math.hypot(x + ox, z + oz) <= math.hypot(*floor["scale"][::2]) + radius:
                continue
            n = normal(x, z)
            if not (.84 < n[1] < .98):
                continue
            edges = [normal(x + dx, z + dz)[1] for dx, dz in
                     ((radius, 0), (-radius, 0), (0, radius), (0, -radius))]
            if min(edges) > .8:
                candidates.append((max(edges), x, z))
    check(candidates, "A real walkable slope is required")
    _, lx, lz = min(candidates)
    center = (lx + ox, sample(lx, lz)[0] + oy, lz + oz)
    baseline = {v["handle"] for v in brush.scene("list")}
    click(send, ui_node(send, "view", "viewport.mode.dropdown_btn"))
    click(send, ui_node(send, "view", "viewport.mode.painter"))
    x, y, w, h = brush.camera(center, radius * 4, 89)
    miss = ("main", round(x + w * .85), round(y + h / 2))
    strokes = brush.evidence["slope"] = []
    for _ in range(2):
        brush.tap(miss)
        added = [v["handle"] for v in brush.scene("list") if v["handle"] not in baseline]
        check(len(added) == density, ("Unexpected number on walkable slope", center, added))
        records = []
        for handle in added:
            body = inspect(brush, handle)
            xf = brush.scene("get", handle=handle, component="TransformComponent")["component"]["fields"]
            qw, qx, qy, qz = xf["Rotation"]
            up = (2 * (qx * qy - qw * qz), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz + qw * qx))
            half = body["collider"]["HalfExtents"][1] * xf["Scale"][1]
            px, py, pz = [pos - half * axis for pos, axis in zip(xf["Location"], up)]
            height = sample(px - ox, pz - oz)[0] + oy
            dot = sum(a * b for a, b in zip(up, normal(px - ox, pz - oz)))
            check(abs(py - height) < .01 and dot > .999 and
                  math.hypot(px - center[0], pz - center[2]) <= radius + .1, (body, up, py, height, dot))
            records.append(dict(handle=handle, batch=body["batch"], base=[px, py, pz],
                                heightError=abs(py - height), normalDot=dot))
        check(len({r["batch"] for r in records}) == 1, records)
        check(max(r["base"][1] for r in records) - min(r["base"][1] for r in records) > .01, records)
        strokes.append(records)
        baseline.update(added)
    check(strokes[0][0]["batch"] != strokes[1][0]["batch"], "Separate strokes reused a batch")
    click(send, ui_node(send, PANEL, "painter.clear_btn"))
    brush.advance()
    check({v["handle"] for v in brush.scene("list")} == baseline - {r["handle"] for r in strokes[1]},
          "Clearing the selected stroke damaged a different batch")


def reload(brush, project, out, evidence):
    expected = evidence["paint"]["objects"]
    actual = brush.evidence["objects"] = {}
    for name, before in expected.items():
        now = actual[name] = inspect(brush, brush.entity(name))
        check(now["geometry"] == before["geometry"] and now["collider"] == before["collider"]
              and now["batch"] == before["batch"], now)
        for key in ("location", "scale"):
            check(math.dist(now[key], before[key]) < 1e-4, (name, key, before, now))
    check_slope(brush, project)


if __name__ == "__main__":
    run_brush(__doc__, "physics", PANEL, exercise, reload)
    print("PASS: physics brush capture, one-tap scatter, ArenaFloor alignment, independent reload, 3DTest slope normals and batch isolation")
