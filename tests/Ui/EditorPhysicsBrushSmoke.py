"""Exercise the physics brush on the real ArenaFloor and reload the resulting level."""
import argparse
import json
import math
from pathlib import Path

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPanelInputSmoke import at, button, click, lookup, ui_node
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import project_copy, stage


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
                check(any(r[2:5] == ["input/cancel", str(outside["generation"]), "release-outside-or-rebound"]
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


def run_brush(description, name, panel, exercise, reload):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    layout = out / "initial.json"
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "row", "ratio": .70, "children": [
            {"type": "tabs", "panels": ["view"], "active": 0},
            {"type": "tabs", "panels": [panel], "active": 0}]}}), encoding="utf-8")
    evidence = {}
    try:
        for phase, action in (("paint", exercise), ("reload", reload)):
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
    return dict(location=body["location"], scale=body["scale"], geometry=geometry, collider=collider)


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
    painted = brush.evidence["objects"] = {}
    for handle, name in added.items():
        record = painted[name] = inspect(brush, handle)
        px, py, pz = record["location"]
        check(abs(py - target[1]) < .01 and math.hypot(px - target[0], pz - target[2]) <= radius + .1, record)
        sx, sy, sz = record["scale"]
        check(values["scale_min"] <= sx <= values["scale_max"] and sx == sy == sz, record)
    check(len({tuple(v["location"]) for v in painted.values()}) == density, painted)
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
              "World::WhiteboxComponent:" in lines and "World::BoxCollider3DComponent:" in lines, path)
        files[name] = path.name
    check(files.keys() == painted.keys(), files)
    brush.evidence["files"] = files


def reload(brush, project, out, evidence):
    expected = evidence["paint"]["objects"]
    actual = brush.evidence["objects"] = {}
    for name, before in expected.items():
        now = actual[name] = inspect(brush, brush.entity(name))
        check(now["geometry"] == before["geometry"] and now["collider"] == before["collider"], now)
        for key in ("location", "scale"):
            check(math.dist(now[key], before[key]) < 1e-4, (name, key, before, now))


if __name__ == "__main__":
    run_brush(__doc__, "physics", PANEL, exercise, reload)
    print("PASS: physics brush capture, one-tap scatter, ArenaFloor alignment, colliders and independent reload")
