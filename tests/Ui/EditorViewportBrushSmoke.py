"""Check viewport terrain brush capture, one-frame taps and scene history in a private Editor."""
import argparse
from hashlib import sha256
import json
import math
from pathlib import Path
import struct

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPanelInputSmoke import at, button, lookup, ui_node
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import project_copy, stage


TERRAIN = "terrain_editor"
BRUSH = widget("viewport.terrain.brush")
SAVE = "terrain.save.asset"


def exercise(send, project, out, evidence):
    assets = project / "assets"
    source = assets / "levels/3DTest/entities/900000000000000010.entity"
    raw = source.read_text(encoding="utf-8-sig")
    name = "Landscape (3D Terrain)"
    check(name in raw and 'TerrainAsset: "terrains/default.wterrain"' in raw, source)
    asset = assets / "terrains/default.wterrain"
    original = asset.read_bytes()
    magic, version, width, height, cell, scale = struct.unpack_from("<4sIIIff", original)
    count = width * height
    check(magic == b"RETW" and version == 1 and width > 2 and height > 2 and cell > 0 and scale > 0
          and len(original) >= 24 + 9 * count, asset)

    # TerrainData v1 ends in float heights, packed RGBA weights and one hole byte per sample.
    def heights(blob):
        return struct.unpack_from(f"<{count}f", blob, len(blob) - 9 * count)

    base = heights(original)
    cx, cz = width // 2, height // 2
    center = cz * width + cx
    check(not original[-count + center] and max(base) > min(base), "Expected solid, non-flat 3DTest terrain")

    def scene(command, **args):
        value = send(command, **args)
        return json.loads(value) if isinstance(value, str) else value

    send("scene.open", path=assets / "scenes/3DTest.wlevel")
    entities = wait("3DTest terrain", lambda: [e for e in scene("scene.list") if e["name"] == name], 30)
    check(len(entities) == 1, entities)
    handle = entities[0]["handle"]
    send("scene.select", handle=handle)
    entity = scene("scene.get", handle=handle)
    check(entity["rotation"] == [0, 0, 0] and entity["scale"] == [1, 1, 1], entity)
    ox, oy, oz = entity["location"]
    target = (ox + cx * cell, oy + base[center] * scale, oz + cz * cell)
    distance = 2 * max(width - 1, height - 1) * cell
    send("viewport.set_2d_mode", enabled=0)
    send("viewport.set_gizmo_op", op="none")
    send("viewport.set_tool_mode", mode="landscape")
    send("viewport.set_camera", target_x=target[0], target_y=target[1], target_z=target[2],
         dist=distance, yaw=180, pitch=89)
    evidence.update(entity=entity, target=target, distance=distance, grid=[width, height, cell, scale])

    def advance():
        goal = ui_node(send, "view", "viewport.surface")["frame"] + 3

        def fresh():
            node = lookup(send, "view", "viewport.surface")
            return node if node and node["frame"] >= goal else None
        return wait("presented viewport frames", fresh, 15)

    def sculpt():
        send("terrain.set_tab", tab="sculpt")
        mode = ui_node(send, TERRAIN, "terrain.sculpt.mode.0")
        surface = advance()
        check(mode["window"] == surface["window"] == "main", (mode, surface))
        x, y, w, h = surface["rect"]
        check(w > h > 0, surface)
        # With the editor's 60-degree vertical field of view, this side ray
        # passes beyond the grid even at the highest elevation of the fixture.
        nearest = distance - (max(base) - base[center]) * scale / math.sin(math.radians(89))
        check(.8 * w / h * math.tan(math.radians(30)) * nearest > width * cell / 2, surface)
        return at(mode), ("main", round(x + .9 * w), round(y + h / 2)), ("main", round(x + w / 2), round(y + h / 2))

    def save(label):
        send("terrain.set_tab", tab="settings")
        node = ui_node(send, TERRAIN, SAVE)
        stamp = asset.stat().st_mtime_ns
        send("ui.invoke", window="main", panel=TERRAIN, kind=node["kind"], id=node["id"])
        wait("terrain asset saved in the isolated project", lambda: asset.stat().st_mtime_ns != stamp, 15)
        advance()
        data = asset.read_bytes()
        check(data[:24] == original[:24] and len(data) >= 24 + 9 * count, (label, len(data)))
        raster = data[-9 * count:]
        (out / (label + ".wterrain")).write_bytes(data)
        evidence["samples"][label] = {"rasterSHA256": sha256(raster).hexdigest(),
                                      "height": heights(data)[center] * scale}
        check(raster[-5 * count:] == original[-5 * count:], (label, "Weights or holes changed"))
        return raster

    def ops():
        return send("ops.tail", count=100).splitlines()

    def edges(previous, target, generation=None):
        rows = [line.split() for line in ops() if line not in previous]
        # Release outside a control is attributed to the captured generation.
        # The release target can be a completely different widget.
        return [(r[1], r[2]) for r in rows if len(r) >= 4 and r[2].startswith("input/")
                and (r[3] == str(target) or (r[2] == "input/cancel" and r[3] == str(generation)
                                           and r[4:] in (["release-outside"], ["release-different-target"])))]

    def history(key, expected):
        previous = set(ops())
        node = ui_node(send, TERRAIN, SAVE)
        send("ui.key", window="main", panel=TERRAIN, kind=node["kind"], id=node["id"], key=key, ctrl=1)
        advance()
        changes = [line for line in ops() if line not in previous and " undo/" in line]
        evidence["history"].append(changes)
        check(len(changes) == 1 and f"undo/{expected} Terrain Sculpt" in changes[0], changes)

    baseline = save("loaded")
    check(baseline == original[-9 * count:], "Editor did not load the fixture raster")
    outside, miss, hit = sculpt()
    evidence.update(outside=outside, miss=miss, hit=hit)
    radius = float(ui_node(send, TERRAIN, "terrain.sculpt.radius")["value"])
    strength = float(ui_node(send, TERRAIN, "terrain.sculpt.strength")["value"])
    check(0 < radius < min(cx, cz) * cell and 0 < strength <= 1, (radius, strength))
    evidence.update(radius=radius, strength=strength)
    for start, owner in ((outside, widget("terrain.sculpt.mode.0")), (miss, BRUSH)):
        generation = ui_node(send, TERRAIN, "terrain.sculpt.mode.0")["generation"] if start == outside else None
        previous = set(ops())
        button(send, "press", start)
        try:
            advance()
            button(send, "move", hit)
            advance()
        finally:
            button(send, "release", hit)
        advance()
        trace = edges(previous, owner, generation)
        evidence["slides"].append(trace)
        check([event for _, event in trace] == ["input/press", "input/cancel" if start == outside else "input/release"],
              (start, trace))
        if start == outside:
            check(not edges(previous, BRUSH), "Viewport stole the terrain panel press")
    check(save("slide-in") == baseline, "Sliding onto terrain started a stroke without a valid press")

    # Individual AI commands cross frames. Post a native down/up burst to the
    # staged Editor's HWND only, then move off the terrain before the next draw.
    post = private_keyboard(send.pid)
    for attempt in range(3):
        _, miss, hit = sculpt()
        previous = set(ops())
        for message, flags, (_, x, y) in ((0x200, 0, hit), (0x201, 1, hit), (0x202, 0, hit), (0x200, 0, miss)):
            post(message, flags, x | (y << 16))
        advance()
        trace = edges(previous, BRUSH)
        evidence["taps"].append(trace)
        check([event for _, event in trace] == ["input/press", "input/release"], trace)
        raised = save(f"stroke-{attempt}")
        if trace[0][0] == trace[1][0]:
            break
        # The OS may have pumped messages between the two posts. Undo this
        # genuine stroke and prove the baseline is restored before retrying.
        history("Z", "undo")
        check(save(f"retry-{attempt}") == baseline, "Split-frame stroke not reverted")
    else:
        raise AssertionError("No same-frame press/release observed")

    delta = [(b - a) * scale for a, b in zip(base, heights(raised))]
    changed = [i for i, d in enumerate(delta) if d != 0]
    check(changed and all(math.isfinite(d) and d >= 0 for d in delta), "No valid raise stroke")
    furthest = max(math.hypot(i % width - cx, i // width - cz) * cell for i in changed)
    # The viewport applies strength * 2 metres per nominal frame, scaled by dt * 60.
    dab = strength * 2 * .016 * 60
    evidence.update(changedSamples=len(changed), maxDistance=furthest, centerRise=delta[center], oneDab=dab)
    check(.8 * dab <= delta[center] <= max(delta) <= dab + 1e-4, evidence["samples"])
    check(cell <= furthest <= radius + cell, ("Unexpected footprint", furthest, radius))
    history("Z", "undo")
    check(save("undo") == baseline, "One undo must restore every terrain sample")
    history("Y", "redo")
    check(save("redo") == raised, "Redo must restore the exact sculpted terrain")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    layout = out / "brush.initial.json"
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "row", "ratio": .70, "children": [
            {"type": "tabs", "panels": ["view"], "active": 0},
            {"type": "tabs", "panels": [TERRAIN], "active": 0}]}}), encoding="utf-8")
    evidence = {"samples": {}, "slides": [], "taps": [], "history": []}
    try:
        with editor(exe, project, out, "brush", restore_layout=layout) as send:
            try:
                exercise(send, project, out, evidence)
            except Exception:
                evidence["failureOps"] = send("ops.tail", count=100)
                evidence["failureTree"] = send("ui.tree")
                raise
    finally:
        (out / "brush.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: 3DTest terrain rejected both slide-ins, raised one footprint and round-tripped undo/redo")


if __name__ == "__main__":
    main()
