"""Check viewport terrain brush capture, one-frame taps and scene history in a private Editor."""
import argparse
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import struct
import stat
import time

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPanelInputSmoke import at, button, click, lookup, ui_node
from EditorSceneInputSmoke import private_keyboard
from EditorRecoverySmoke import visible
from EditorLocalizationSmoke import stage
from GameUiSmoke import project_copy


TERRAIN = "terrain_editor"
BRUSH = widget("viewport.terrain.brush")
SAVE = "terrain.save.asset"


def blocked_asset_close(send, panel, asset, evidence):
    """Saving the level cannot clear a separately edited binary asset."""
    before = asset.read_bytes()
    mode = asset.stat().st_mode
    send("scene.save")
    check(asset.read_bytes() == before, "Level save unexpectedly wrote an independent asset")
    try:
        asset.chmod(stat.S_IREAD)
        try:
            send("ui.close", panel=panel)
        except AssertionError as error:
            check("waiting for confirmation" in str(error), error)
        prompt = wait("unsaved asset", lambda: visible(send, "draft.save"))
        click(send, prompt)
        check(visible(send, "draft.cancel") and asset.read_bytes() == before,
              "Failed close save lost edits or changed a read-only asset")
        evidence["blockedClose"] = dict(asset=asset.name, sha256=sha256(before).hexdigest(), prompt=prompt["label"])
        click(send, visible(send, "draft.cancel"))
        wait("keep editing", lambda: not visible(send, "draft.cancel"))
    finally:
        asset.chmod(mode)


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

    def save(label, *, paint=False):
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
        check(raster[-count:] == original[-count:], (label, "Terrain holes changed"))
        if not paint:
            check(raster[-5 * count:] == original[-5 * count:], (label, "Weights changed"))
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

    def history(key, expected, command="Terrain Sculpt"):
        previous = set(ops())
        node = ui_node(send, TERRAIN, SAVE)
        send("ui.key", window="main", panel=TERRAIN, kind=node["kind"], id=node["id"], key=key, ctrl=1)
        advance()
        changes = [line for line in ops() if line not in previous and " undo/" in line]
        evidence["history"].append(changes)
        check(len(changes) == 1 and f"undo/{expected} {command}" in changes[0], changes)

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

    send("terrain.set_tab", tab="paint")
    slots = [ui_node(send, TERRAIN, f"terrain.paint.layer.{i}") for i in range(4)]
    for key in ("terrain.layer.add", "terrain.layer.remove", "terrain.paint.layer.4"):
        check(lookup(send, TERRAIN, key) is None, ("Illegal terrain channel action", key))
    click(send, slots[3])
    advance()
    # Sand already matches the default in the English fixture. Change a real material
    # parameter first, and confirm that the reset restores it without touching weights.
    roughness = ui_node(send, TERRAIN, "terrain.layer.roughness")
    default_roughness = float(roughness["value"])
    point = at(roughness)
    drag = (point[0], point[1] - 6, point[2])
    button(send, "press", point)
    try:
        button(send, "move", drag)
        advance()
    finally:
        button(send, "release", drag)
    advance()
    check(float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"]) < default_roughness, roughness)
    changed_roughness = float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"])
    blocked_asset_close(send, TERRAIN, asset, evidence)
    check(float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"]) == changed_roughness,
          "Failed close lost the edited fourth slot")
    check(save("slot-changed") == raised, "Editing roughness affected the raster")
    send("terrain.set_tab", tab="paint")
    advance()
    # The reset action carries a session-specific slot ID. Match its visible localized label.
    reset = [node for node in send("ui.tree") if node["panel"] == TERRAIN and node["visible"]
             and ("Reset slot" in node.get("label", "") or "重置当前槽" in node.get("label", ""))]
    check(len(reset) == 1, reset)
    click(send, reset[0])
    advance()
    check(float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"]) == default_roughness, "Slot did not reset")
    check(save("slot-reset") == raised, "Material replacement must not change any raster sample")
    header = (out / "slot-reset.wterrain").read_bytes()[:-9 * count]
    check(header != (out / "slot-changed.wterrain").read_bytes()[:-9 * count], "Fourth slot did not reset")
    send("terrain.set_tab", tab="paint")
    advance()
    button(send, "press", hit)
    button(send, "release", hit)
    advance()
    painted = save("paint", paint=True)
    check(heights(painted) == heights(raised), "Material brush changed heights")
    alpha = 4 * count + 4 * center + 3
    check(painted[alpha] > raised[alpha], "Fourth slot did not paint alpha")
    history("Z", "undo", "Terrain Paint")
    check(save("paint-undo") == raised, "Undo must restore exact original weights")
    history("Y", "redo", "Terrain Paint")
    check(save("paint-redo", paint=True) == painted, "Redo must restore exact painted weights")
    check((out / "paint-redo.wterrain").read_bytes()[:-9 * count] == header, "Layer changed on paint redo")


def reload_painted_terrain(send, project, out, evidence):
    # The first isolated host has exited. Verify the saved material and alpha
    # channel using another Editor, independently of the old terrain cache.
    path = project / "assets/terrains/default.wterrain"
    expected = (out / "paint-redo.wterrain").read_bytes()
    send("scene.open", path=project / "assets/scenes/3DTest.wlevel")
    send("viewport.set_tool_mode", mode="landscape")
    send("ui.activate", panel=TERRAIN)
    send("terrain.set_tab", tab="paint")
    click(send, ui_node(send, TERRAIN, "terrain.paint.layer.3"))
    rough = float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"])
    check(math.isclose(rough, .9, abs_tol=.001), ("Fourth slot lost its default", rough))
    send("terrain.set_tab", tab="settings")
    node = ui_node(send, TERRAIN, SAVE)
    stamp = path.stat().st_mtime_ns
    send("ui.invoke", window="main", panel=TERRAIN, kind=node["kind"], id=node["id"])
    wait("second editor wrote terrain", lambda: path.stat().st_mtime_ns != stamp, 15)
    actual = path.read_bytes()
    check(actual == expected, "Second Editor changed the material header or raster")
    evidence["terrainReload"] = dict(pid=send.pid, roughness=rough, sha256=sha256(actual).hexdigest())


def terrain_recovery(exe, project, out, layout, evidence):
    """Interrupt only the private host, then restore, cancel close, save, and reload."""
    asset = project / "assets/terrains/default.wterrain"
    before = asset.read_bytes()
    copies = lambda: list(out.glob("terrain-recover.layout.json.workspaces/recovery/*/session-*/*.wedraft"))
    run = evidence["terrainRecovery"] = dict(before=sha256(before).hexdigest(), pids=[])

    def open_slot(send):
        run["pids"].append(send.pid)
        send("scene.open", path=project / "assets/scenes/3DTest.wlevel")
        send("viewport.set_tool_mode", mode="landscape")
        send("ui.activate", panel=TERRAIN)
        send("terrain.set_tab", tab="paint")
        click(send, ui_node(send, TERRAIN, "terrain.paint.layer.3"))
        return ui_node(send, TERRAIN, "terrain.layer.roughness")

    def value(send):
        return float(ui_node(send, TERRAIN, "terrain.layer.roughness")["value"])

    with editor(exe, project, out, "terrain-recover", restore_layout=layout, interrupt_for_recovery=True) as send:
        control = open_slot(send)
        start = at(control)
        end = (start[0], start[1] - 6, start[2])
        button(send, "press", start)
        button(send, "move", end)
        button(send, "release", end)
        changed = value(send)
        check(changed < float(control["value"]), (control, changed))
        wait("durable terrain copy", lambda: len(copies()) == 1, 15)
        copy = copies()[0].read_bytes()
        check(b"terrains/default.wterrain" in copy and before in copy and asset.read_bytes() == before,
              "Missing original terrain in recovery copy or editing wrote the source")
        run.update(original=float(control["value"]), edited=changed, recoveryBytes=len(copy))
    check(len(copies()) == 1, "Interrupted host lost its terrain recovery file")
    (out / "terrain-interrupted.log").write_bytes((out / "terrain-recover.log").read_bytes())
    with editor(exe, project, out, "terrain-recover", restore_layout=layout) as send:
        restore = wait("recover terrain", lambda: visible(send, "draft.restore"), 15)
        click(send, restore)
        wait("recovered draft", lambda: not visible(send, "draft.restore"), 15)
        run["restored"] = float(open_slot(send)["value"])
        check(run["restored"] == changed and asset.read_bytes() == before and len(copies()) == 1, run)
        try:
            send("ui.close", panel=TERRAIN)
        except AssertionError as error:
            check("waiting for confirmation" in str(error), error)
        click(send, wait("restored terrain remains dirty", lambda: visible(send, "draft.cancel")))
        check(value(send) == changed and asset.read_bytes() == before, "Cancel lost or published the draft")
        send("terrain.set_tab", tab="settings")
        click(send, ui_node(send, TERRAIN, SAVE))
        wait("explicit terrain save", lambda: asset.read_bytes() != before)
        wait("retire recovered copy", lambda: not copies(), 15)
    after = asset.read_bytes()
    # WTER v1 ends its fourth material with roughness, metal and two tiling floats.
    width, height = struct.unpack_from("<II", before, 8)
    offset = len(before) - 9 * width * height - 16
    check(before[:offset] == after[:offset] and before[offset + 4:] == after[offset + 4:]
          and math.isclose(struct.unpack_from("<f", after, offset)[0], changed, abs_tol=.001),
          "Saving the recovered roughness changed another terrain field")
    with editor(exe, project, out, "terrain-check", restore_layout=layout) as send:
        run["reloaded"] = float(open_slot(send)["value"])
        check(run["reloaded"] == changed and asset.read_bytes() == after, run)
    run["after"] = sha256(after).hexdigest()
    print("PASS: interrupted terrain recovery, cancel, explicit save and independent reload", run, flush=True)


def collider_history(send, project, evidence):
    """Drag the right edge in the authored 2D level, including release over the handle."""
    assets = project / "assets"
    document = assets / "scenes/2DTest.wlevel"
    source = assets / "levels/2DTest/entities/210000000000000006.entity"
    name = "OneWay Platform"
    check(name in source.read_text(encoding="utf-8-sig"), source)
    initial = source.read_bytes()

    def read(cmd, **kwargs):
        value = send(cmd, **kwargs)
        return json.loads(value) if isinstance(value, str) else value

    def advance():
        frame = ui_node(send, "view", "viewport.surface")["frame"] + 3
        return wait("presented collider gizmo", lambda: (node if
                    (node := lookup(send, "view", "viewport.surface")) and node["frame"] >= frame else None), 15)

    def open_level():
        send("scene.open", path=document)
        actors = wait(name, lambda: [e for e in read("scene.list") if e["name"] == name], 30)
        check(len(actors) == 1, actors)
        send("scene.select", handle=actors[0]["handle"])
        return actors[0]["handle"]

    def geometry():
        return read("scene.get", handle=handle, component="BoxCollider2DComponent")

    handle = open_level()
    before = geometry()
    box = before["component"]["fields"]
    check(before["rotation"] == [0, 0, 0] and box["Offset"] == [0, 0] and not read("state.dump")["dirty"], before)
    world_width = box["Size"][0] * abs(before["scale"][0])
    distance = world_width * 4
    # The select command can bring Hierarchy to the front of the viewport tab group.
    send("viewport.set_tool_mode", mode="select")
    send("ui.activate", panel="view")
    send("viewport.set_2d_mode", enabled=1)
    send("viewport.set_gizmo_op", op="none")
    send("viewport.set_edit_collider", enabled=1)
    tx, ty, tz = before["location"]
    send("viewport.set_camera", target_x=tx, target_y=ty, target_z=tz, dist=distance, yaw=180, pitch=0)
    surface = advance()
    check(read("viewport.get_2d_mode")["editCollider"], "Collider handles disabled")
    x, y, w, h = surface["rect"]
    metres_per_pixel = 2 * distance * math.tan(math.radians(30)) / h
    start = ("main", round(x + w / 2 + world_width / (2 * metres_per_pixel)), round(y + h / 2))
    delta = round(world_width / (4 * metres_per_pixel))
    end = ("main", start[1] + delta, start[2])
    button(send, "press", start)
    try:
        advance()
        button(send, "move", end)
        advance()
    finally:
        button(send, "release", end)
    advance()
    after = geometry()
    changed = after["component"]["fields"]
    expected = box["Size"][0] + 2 * delta * metres_per_pixel / abs(before["scale"][0])
    check(math.isclose(changed["Size"][0], expected, abs_tol=.001) and changed["Size"][1] == box["Size"][1],
          (before, after, expected))
    check({**box, "Size": changed["Size"]} == changed, (box, changed))
    check({**before, "component": after["component"]} == after and read("state.dump")["dirty"], after)
    evidence["collider"] = dict(before=before, after=after, start=start, end=end, expected=expected)
    for key, target in (("Z", before), ("Y", after)):
        advance()
        toolbar = ui_node(send, "view", "viewport.mode.dropdown_btn")
        send("ui.key", window="main", panel="view", kind=toolbar["kind"], id=toolbar["id"], key=key, ctrl=1)
        advance()
        check(geometry() == target, (key, target, geometry()))
    send("scene.save")
    wait("saved OneWay Platform entity", lambda: source.read_bytes() != initial, 15)
    check(not read("state.dump")["dirty"], "Collider remained dirty after save")
    send("scene.open", path=assets / "scenes/ScriptingShowcase.wlevel")
    wait("unloaded 2DTest", lambda: any(e["name"] == "ArenaFloor" for e in read("scene.list")), 30)
    handle = open_level()
    restored = geometry()
    check(restored == {**after, "handle": handle}, (restored, after))
    evidence["collider"]["reloaded"] = restored


def stale_navigation(send, project, evidence):
    """Switch documents while a real 3DTest worker is still owned by a hidden panel."""
    panel = "navmesh"
    scenes = project / "assets/scenes"
    source, target = (scenes / (name + ".wnavmesh") for name in ("3DTest", "NavMeshShowcase"))

    def snapshot(path):
        return dict(modified=path.stat().st_mtime_ns, sha256=sha256(path.read_bytes()).hexdigest())

    def read(cmd):
        result = send(cmd)
        return json.loads(result) if isinstance(result, str) else result

    def open_scene(path, actor):
        send("scene.open", path=path.with_suffix(".wlevel"))
        wait("loaded " + path.stem, lambda: any(e["name"] == actor for e in read("scene.list")), 30)

    send("ui.activate", panel=panel)
    auto = ui_node(send, panel, "navmesh.bake.auto_dynamic")
    if auto["value"] == "true":
        click(send, auto)
    check(ui_node(send, panel, "navmesh.bake.auto_dynamic")["value"] == "false", "Auto bake still on")
    open_scene(target, "Valley Barricade")
    expected = read("navmesh.stats")
    files = {p.name: snapshot(p) for p in (source, target)}
    check(expected["baked"] and expected["polygons"] > 0, expected)
    open_scene(source, "Landscape (3D Terrain)")
    before = read("navmesh.stats")
    check(before != expected, "Two distinct real navigation fixtures required")
    # The finest supported resolution keeps the worker alive across the tab change.
    voxel = ui_node(send, panel, "navmesh.bake.voxel_size")
    start = at(voxel)
    end = (start[0], start[1] - 32, start[2])
    button(send, "press", start)
    try:
        button(send, "move", end)
    finally:
        button(send, "release", end)
    value = float(ui_node(send, panel, "navmesh.bake.voxel_size")["value"])
    check(value <= .21, ("Expected finest bake grid", value))
    # The full UI tree can take longer to transfer than this 30–40 ms worker.
    # Use the button's actual release frame and the start notification as proof
    # of dispatch, then switch before the completion is processed in OnRender.
    dispatches = []
    for attempt in range(4):
        bake = ui_node(send, panel, "navmesh.btn.bake_scene")
        previous = set(send("ops.tail", count=16).splitlines())
        files[source.name] = snapshot(source)
        send("ui.invoke", **{key: bake[key] for key in ("window", "panel", "kind", "id")})
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            events = [e for e in send("ops.tail", count=16).splitlines() if e not in previous
                      and f"input/release {bake['id']} " in e]
            if events:
                break
        else:
            raise AssertionError("Bake command never received a release")
        send("ui.activate", panel=TERRAIN)
        wait("navigation panel hidden", lambda: not lookup(send, panel, "navmesh.bake.auto_dynamic"), 15)
        dispatches.append(events[0])
        if snapshot(source) == files[source.name]:
            break
        # Already saved on the original document before the tab change. This
        # timing cannot test stale delivery, so start another real bake on A.
        send("ui.activate", panel=panel)
    else:
        raise AssertionError(("No in-flight bake at tab change", dispatches))
    start_log = (project.parent / "collider.log").read_bytes()
    check(start_log.count(b"[notice] 3DTest.wlevel") >= len(dispatches), ("Missing start notices", dispatches))
    open_scene(target, "Valley Barricade")
    send("ui.activate", panel=panel)
    ready = wait("stale navigation worker reclaimed", lambda: lookup(send, panel, "navmesh.btn.bake_scene"), 120)
    actual = read("navmesh.stats")
    observed = {p.name: snapshot(p) for p in (source, target)}
    evidence["navigation"] = dict(source=before, expected=expected, actual=actual, dispatches=dispatches,
                                  reclaimed=ready["frame"], files=observed)
    check(observed == files, ("A delayed worker wrote a level file or finished before the switch", files, observed))
    check(actual == expected, ("A delayed worker replaced the active navigation mesh", expected, actual))

    # Block replacement in this isolated project's own destination. Failure must
    # be announced and must not publish a cleared in-memory navigation mesh.
    log = project.parent / "collider.log"
    notice_start = log.stat().st_size
    original_mode = target.stat().st_mode
    try:
        target.chmod(stat.S_IREAD)
        click(send, ui_node(send, panel, "navmesh.btn.clear"))

        def failed():
            text = log.read_bytes()[notice_start:].decode("utf-8", errors="replace")
            return next((line for line in text.splitlines() if "[notice]" in line and target.name in line
                         and ("写入失败" in line or "Write failed" in line)), None)
        notice = wait("explicit navigation save failure", failed, 15)
        check(read("navmesh.stats") == expected and snapshot(target) == files[target.name],
              "Failed save changed the active mesh or on-disk asset")
        check(not list(target.parent.glob(target.name + ".tmp-*")), "Failed nav save leaked a staging file")
        evidence["navigation"]["writeFailure"] = notice
        try:
            send("navmesh.bake_scene")
        except AssertionError as failure:
            check("Cannot write" in str(failure) and target.name in str(failure), failure)
            evidence["navigation"]["commandFailure"] = str(failure)
        else:
            raise AssertionError("Navigation command reported success for a read-only target")
        check(read("navmesh.stats") == expected and snapshot(target) == files[target.name],
              "Failed navigation command published an unsaved result")
    finally:
        target.chmod(original_mode)


def selection_filters(send, project, evidence):
    """Pair actual GPU ID readbacks with the final viewport selection for each click."""
    def read(cmd, **args):
        result = send(cmd, **args)
        return json.loads(result) if isinstance(result, str) else result

    send("scene.open", path=project / "assets/scenes/AnimationShowcase.wlevel")
    name = "Mannequin Character"
    actors = wait(name, lambda: [a for a in read("scene.list") if a["name"] == name], 30)
    check(len(actors) == 1, actors)
    handle = actors[0]["handle"]
    actor = read("scene.get", handle=handle, component="CharacterControllerComponent")
    foot = actor["location"]
    hand = read("scene.get", name="Right Hand IK Target")["location"]
    camera = read("scene.get", name="Showcase Camera")
    send("viewport.set_tool_mode", mode="select")
    send("viewport.set_2d_mode", enabled=0)
    send("viewport.set_edit_collider", enabled=0)
    send("viewport.set_gizmo_op", op="none")
    send("ui.activate", panel="view")
    trace = evidence["selection"] = []
    log = project.parent / "collider.log"

    def filter_option(key):
        if not lookup(send, "view", "viewport.filter.preset_all"):
            click(send, ui_node(send, "view", "viewport.filter_dropdown"))
        return ui_node(send, "view", "viewport.filter." + key)

    def actor_lock():
        return wait("actor lock", lambda: next((node for node in send("ui.tree")
            if node["panel"] == "view" and node["visible"] and int(node["id"]) ==
            widget("viewport.filter.layer_items") + 1), None), 10)

    def dismiss():
        toolbar = ui_node(send, "view", "viewport.filter_dropdown")
        send("ui.key", key="Escape", **{k: toolbar[k] for k in ("window", "panel", "kind", "id")})
        wait("filter closed", lambda: not lookup(send, "view", "viewport.filter.preset_all"))

    def pick(elevation, allowed, label):
        send("scene.select", handle=camera["handle"])
        send("ui.activate", panel="view")
        distance = abs(foot[2] - camera["location"][2])
        send("viewport.set_camera", target_x=foot[0], target_y=elevation, target_z=foot[2],
             dist=distance, yaw=180, pitch=0)
        frame = ui_node(send, "view", "viewport.surface")["frame"]
        wait("refresh selection buffer", lambda: ui_node(send, "view", "viewport.surface")["frame"] > frame + 3)
        x, y, w, h = ui_node(send, "view", "viewport.surface")["rect"]
        point = ("main", round(x + w / 2), round(y + h / 2))
        offset = log.stat().st_size
        button(send, "press", point)
        button(send, "release", point)
        selected = [a for a in read("scene.list") if a["selected"]]

        def click_trace():
            with log.open("rb") as reader:
                reader.seek(offset)
                text = reader.read().decode("utf-8", errors="replace")
            result = re.findall(r"\[ui\] viewport click .*? -> handle=(\d+) valid=(\d+)", text)
            if not result:
                return
            ids = re.findall(r"\[pick\] readback \d+x\d+ at\((\d+),(\d+)\) id=(-?\d+)", text)
            primary = re.findall(r"\[ui\] pick viewport=.*? -> id=(-?\d+)", text)
            check(len(result) == len(ids) == len(primary) == 1 and primary[0] == ids[0][2], text)
            final, valid = map(int, result[0])
            return dict(texel=list(map(int, ids[0][:2])), gpu=int(primary[0]), final=final if valid else None)

        picked = wait("native pick trace for " + label, click_trace)
        trace.append(dict(label=label, targetY=elevation, selected=selected, **picked))
        check([a["handle"] for a in selected] == ([] if picked["final"] is None else [picked["final"]]), trace[-1])
        check(any(a["handle"] == handle for a in selected) == allowed, trace[-1])
        return picked

    click(send, filter_option("preset_actors"))
    dismiss()
    pick(hand[1], True, "actor-only")
    send("scene.set", handle=handle, property="Tag", value="UI_Background_Lamp")
    check(pick(hand[1], True, "renamed")["gpu"] == handle, "Expected the rendered mannequin's torso ID")
    step = actor["component"]["fields"]["StepOffset"]
    actor_file = project / "assets/levels/AnimationShowcase/entities/910000000000000001.entity"
    authored = actor_file.read_text(encoding="utf-8-sig")
    check(name in authored and "NavMeshAreaModifierComponent" not in authored, actor_file)
    # The only other post-ID path is a navigation area, which this actor does not own.
    lower = pick(foot[1] + step, True, "renamed lower ray")
    check(lower["gpu"] == -1 and lower["final"] == handle, ("Expected a genuine octree hit", lower))
    filter_option("preset_all")
    click(send, actor_lock())
    check(actor_lock()["value"] == "true", "Actor lock did not engage")
    click(send, filter_option("preset_all"))
    check(actor_lock()["value"] == "true", "Select all changed the actor lock")
    dismiss()
    check(pick(hand[1], False, "locked primary")["gpu"] == handle, "Lock changed the primary sample")
    blocked = pick(foot[1] + step, False, "locked lower ray")
    check(blocked["gpu"] == -1 and blocked["texel"] == lower["texel"], blocked)
    click(send, filter_option("preset_reset"))
    check(actor_lock()["value"] == "false", "Reset did not unlock")
    dismiss()
    pick(hand[1], True, "reset restored selection")
    check(pick(foot[1] + step, True, "reset restored fallback") == lower, "Fallback did not return on reset")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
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
        second = json.loads(layout.read_text(encoding="utf-8"))
        second["root"]["children"][1]["panels"].append("navmesh")
        layout = out / "collider.initial.json"
        layout.write_text(json.dumps(second), encoding="utf-8")
        with editor(exe, project, out, "collider", restore_layout=layout, trace_ui=True) as send:
            reload_painted_terrain(send, project, out, evidence)
            collider_history(send, project, evidence)
            stale_navigation(send, project, evidence)
            selection_filters(send, project, evidence)
        terrain_recovery(exe, project, out, out / "brush.initial.json", evidence)
    finally:
        (out / "brush.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: 3DTest terrain rejected both slide-ins, raised one footprint and round-tripped sculpt and fourth-slot paint history, 2DTest collider undo/redo and reload, stale navigation rejection, and renamed actor filtering")


if __name__ == "__main__":
    main()
