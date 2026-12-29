"""Verify that a foliage tap adds only terrain-bound instances to the active layer."""
from collections import Counter
from hashlib import sha256
import math
import struct

from ContentBrowserMenuSmoke import check, wait, widget
from EditorPanelInputSmoke import button, click, ui_node
from EditorPhysicsBrushSmoke import grid, run_brush
from EditorViewportBrushSmoke import blocked_asset_close


PANEL = "foliage_editor"
LAYER = "Alpine Valley Terrain & PCG Hub"
ASSET = "assets/foliage/default.wfoliage"


def instances(data):
    """Read the v2/v3 foliage palette and chunk records independently of the editor cache."""
    offset = 0

    def read(fmt):
        nonlocal offset
        values = struct.unpack_from("<" + fmt, data, offset)
        offset += struct.calcsize("<" + fmt)
        return values

    magic, version, types = read("4sII")
    check(magic == b"ILOF" and version in (2, 3) and 0 < types <= len(data) // 50, (magic, version, types))
    palette = []
    for _ in range(types):
        # Name, mesh path + ID, material path + ID.
        for field in range(3):
            size, = read("I")
            offset += size + (8 if field else 0)
        values = read("11fBBI")
        if version == 3:
            read("ffB")
        palette.append(dict(density=values[0], low=values[1], high=values[2], active=values[-2], mask=values[-1]))
    records = Counter()
    chunks, = read("I")
    for _ in range(chunks):
        count = read("ii6fI")[-1]
        for _ in range(count):
            records[read("80s")[0]] += 1  # mat4 transform and vec4 parameters
    check(offset == len(data), ("Incomplete foliage asset", offset, len(data)))
    return palette, records


def tab(brush, index):
    key = f"{widget('foliage.tool.tabs')}.tab.{index}"
    click(brush.send, ui_node(brush.send, PANEL, key))
    brush.advance()
    check(ui_node(brush.send, PANEL, key)["value"] == "true", key)


def layer(brush, project, level="PCGLivingAIShowcase"):
    send = brush.send
    send("scene.open", path=project / "assets/scenes" / (level + ".wlevel"))
    handle = brush.entity(LAYER if level == "PCGLivingAIShowcase" else "Landscape (3D Terrain)")
    send("scene.select", handle=handle)
    entity = brush.scene("get", handle=handle)
    check(entity["rotation"] == [0, 0, 0] and entity["scale"] == [1, 1, 1], entity)
    send("viewport.set_tool_mode", mode="foliage")
    sample, local, cell, extent, highest = grid(project)
    target = tuple(a + b for a, b in zip(entity["location"], local))
    x, y, w, h = brush.camera(target, 2 * extent, 89)
    brush.evidence["cameras"][-1].update(level=level, origin=entity["location"])
    nearest = 2 * extent - (highest - local[1]) / math.sin(math.radians(89))
    check(.8 * w / h * math.tan(math.radians(30)) * nearest > extent / 2 + cell, "Expected side-ray miss")
    miss = ("main", round(x + .9 * w), round(y + h / 2))
    return handle, sample, target, cell, miss


def check_count(brush, handle, records):
    count = sum(records.values())

    def actual():
        return brush.scene("get", handle=handle, component="FoliageComponent",
                           property="InstanceCount")["component"]["value"]

    wait(f"FoliageComponent.InstanceCount == {count}", lambda: actual() == count, 15)
    brush.evidence.setdefault("counts", []).append(count)


def erase(brush, handle, path, miss, expected):
    tab(brush, 1)
    ui_node(brush.send, PANEL, "foliage.erase.target_all")
    stamp = path.stat().st_mtime_ns
    brush.tap(miss)
    wait("erased foliage saved", lambda: path.stat().st_mtime_ns != stamp, 15)
    brush.advance()
    _, entries = instances(path.read_bytes())
    check(entries == expected, ("Erase changed unrelated instances", sum(entries.values()), sum(expected.values())))
    check_count(brush, handle, entries)


def exercise(brush, project, out, evidence):
    source = project / "assets/levels/PCGLivingAIShowcase/entities/983000000000000002.entity"
    text = source.read_text(encoding="utf-8-sig")
    check(LAYER in text and 'FoliageAsset: "foliage/default.wfoliage"' in text
          and 'TerrainAsset: "terrains/default.wterrain"' in text, source)
    path = project / ASSET
    original = path.read_bytes()
    (out / "original.wfoliage").write_bytes(original)
    palette, initial = instances(original)
    check(initial, "Expected pre-existing hand-painted instances")
    handle, sample, target, cell, miss = layer(brush, project)
    send = brush.send
    check_count(brush, handle, initial)
    species = lambda: ui_node(send, PANEL, "foliage.type.chk.0")
    active = species()["value"]
    click(send, species())
    changed = wait("edit first species", lambda: v if (v := species()["value"]) != active else None)
    blocked_asset_close(send, PANEL, path, brush.evidence)
    check(species()["value"] == changed, "Failed close lost species settings")
    click(send, species())
    wait("restore original palette", lambda: species()["value"] == active)
    # Collapse the inline species inspector to expose the brush controls.
    click(send, ui_node(send, PANEL, "foliage.type.fold.0"))
    brush.advance()
    radius = float(ui_node(send, PANEL, "foliage.brush.radius")["value"])
    density = float(ui_node(send, PANEL, "foliage.brush.density")["value"])
    brush.evidence.update(radius=radius, density=density, originalSHA256=sha256(original).hexdigest())
    check(radius > cell and density > 0, (radius, density))
    for record in initial:
        x, _, z = struct.unpack_from("<3f", record, 48)
        check(math.hypot(x - target[0], z - target[2]) > radius + cell, "Brush footprint already occupied")
    stamp = path.stat().st_mtime_ns
    brush.slide_in(ui_node(send, PANEL, "foliage.btn.select_all"), miss)
    tab(brush, 3)
    ui_node(send, PANEL, "foliage.comp.max_cull")
    brush.inactive_click()
    check(path.stat().st_mtime_ns == stamp and path.read_bytes() == original, "Unintended foliage write")
    check_count(brush, handle, initial)
    tab(brush, 0)
    for _ in range(3):
        stamp = path.stat().st_mtime_ns
        same_frame = brush.tap(miss)
        wait("painted foliage auto-save", lambda: path.stat().st_mtime_ns != stamp, 15)
        brush.advance()
        if same_frame:
            break
        erase(brush, handle, path, miss, initial)
        tab(brush, 0)
    else:
        raise AssertionError("No same-frame foliage brush tap observed")
    painted = path.read_bytes()
    (out / "painted.wfoliage").write_bytes(painted)
    new_palette, entries = instances(painted)
    added = entries - initial
    check(new_palette == palette and added and not (initial - entries), "Unexpected palette or instance replacement")
    check_count(brush, handle, entries)
    brush.evidence["paintedSHA256"] = sha256(painted).hexdigest()
    additions = brush.evidence["added"] = []
    for record in added.elements():
        transform = struct.unpack("<20f", record)
        x, y, z = transform[12:15]
        _, origin, scale, species = transform[16:]
        check(all(map(math.isfinite, transform)) and origin < .5 and species.is_integer()
              and 0 <= species < len(palette), transform)
        item = palette[int(species)]
        check(item["active"] and item["low"] <= scale <= item["high"], (item, scale))
        check(math.hypot(x - target[0], z - target[2]) <= radius + cell, (target, x, z, radius))
        local = [a - b for a, b in zip((x, y, z), brush.evidence["cameras"][-1]["origin"])]
        height, weights = sample(local[0], local[2])
        check(abs(local[1] - height) < .01, (local, height))
        check(sum(v for i, v in enumerate(weights) if item["mask"] & (1 << i)) >= .25 * 255, (item, weights))
        additions.append(dict(position=[x, y, z], terrainHeight=height, species=species, scale=scale))


def erase_scaled(brush, project, path, handle, initial, miss):
    sample, _, cell, extent, _ = grid(project)
    radius = float(ui_node(brush.send, PANEL, "foliage.erase.radius")["value"])
    check(radius > cell, radius)
    remaining = initial.copy()
    origin = brush.scene("get", handle=handle)["location"]
    for scale in (.5, 2.):
        brush.send("scene.set", handle=handle, property="Scale", value=f"{scale},1,1")
        brush.advance()
        check(brush.scene("get", handle=handle)["scale"] == [scale, 1, 1], scale)
        positions = {r: struct.unpack_from("<20f", r) for r in remaining}
        for point in positions.values():
            x, _, z = point[12:15]
            lx, lz = (x - origin[0]) / scale, z - origin[2]
            if not (radius < lx < extent - radius and radius < lz < extent - radius):
                continue
            distances = {r: math.hypot(x - p[12], z - p[14]) for r, p in positions.items()}
            # Avoid ambiguous edge pixels and require the same species on both sides.
            if min(abs(d - radius) for d in distances.values()) < .3:
                continue
            if not any(radius < d < radius + 3 * cell and positions[r][19] == point[19]
                       for r, d in distances.items()):
                continue
            break
        else:
            raise AssertionError(("No suitable real foliage neighborhood", scale))
        y = sample(lx, lz)[0] + origin[1]
        brush.camera((x, y, z), 4 * radius, 89)
        expected = Counter({r: count for r, count in remaining.items() if distances[r] > radius})
        check(expected and expected != remaining, "Scaled erase must affect an occupied neighborhood")
        stamp = path.stat().st_mtime_ns
        brush.tap(miss)
        wait("scaled erase saved", lambda: path.stat().st_mtime_ns != stamp, 15)
        brush.advance()
        _, actual = instances(path.read_bytes())
        check(actual == expected, ("World-space boundary mismatch", scale, sum(actual.values()), sum(expected.values())))
        check_count(brush, handle, actual)
        brush.evidence.setdefault("scaledErase", []).append(dict(scale=scale, radius=radius, center=[x, y, z],
            removed=sum((remaining - expected).values()), outside=sum(expected.values())))
        remaining = actual
    brush.send("scene.set", handle=handle, property="Scale", value="1,1,1")
    brush.advance()
    return remaining


def reload(brush, project, out, evidence):
    path = project / ASSET
    _, painted = instances((out / "painted.wfoliage").read_bytes())
    _, initial = instances((out / "original.wfoliage").read_bytes())
    handle, _, _, _, miss = layer(brush, project)
    check_count(brush, handle, painted)
    erase(brush, handle, path, miss, initial)
    stamp = path.stat().st_mtime_ns
    # A second erase hits empty ground. It must not rewrite the asset.
    brush.tap(miss)
    check(path.stat().st_mtime_ns == stamp, "Empty erase saved an unchanged asset")
    initial = erase_scaled(brush, project, path, handle, initial, miss)
    (out / "erased.wfoliage").write_bytes(path.read_bytes())
    stamp = path.stat().st_mtime_ns
    tab(brush, 0)
    # This second level shares the terrain but has no foliage layer. A stale
    # panel palette must never become its editable layer.
    layer(brush, project, "3DTest")
    ui_node(brush.send, PANEL, "foliage.btn.create_layer")
    brush.inactive_click()
    check(path.stat().st_mtime_ns == stamp and instances(path.read_bytes())[1] == initial,
          "Unbound brush wrote to the previous scene's foliage")


def separate_layer(brush, project, out, evidence):
    """Create and bake a separate PCG asset, then load its persisted entity binding."""
    send = brush.send
    panel = "pcg_editor"
    original = project / ASSET
    protected = original.read_bytes()
    document = project / "assets/scenes/PCGLivingAIShowcase.wlevel"
    graph = project / "assets/pcg/alpine_valley.wpcggraph"
    source = graph.read_bytes()
    broken = source[:source.index(b"Layers:")] + b"Layers: ["
    try:
        graph.write_bytes(broken)
        send("scene.open", path=document)
        loaded = brush.entity(LAYER)
        expected = (out / "erased.wfoliage").read_bytes()
        check(protected == expected, "Scaled erase changed between editor processes")
        # InstanceCount is a view of the loaded layer. Bind the reopened
        # asset in the foliage editor before reading that component field.
        send("scene.select", handle=loaded)
        send("ui.activate", panel=PANEL)
        check_count(brush, loaded, instances(expected)[1])
        evidence["eraseReload"] = dict(pid=send.pid, file=sha256(expected).hexdigest(),
                                       instances=sum(instances(expected)[1].values()))
        send("ui.close", panel=PANEL)
        send("ui.activate", panel="view")
        send("ui.activate", panel=panel)
        brush.advance()
        save = wait("protect unreadable graph", lambda: n if not (
            n := ui_node(send, panel, "pcg.btn.save_asset"))["enabled"] else None)
        x, y, w, h = save["hitRect"]
        pos = (save["window"], round(x + w / 2), round(y + h / 2))
        button(send, "press", pos)
        button(send, "release", pos)
        check(graph.read_bytes() == broken, "Saving defaults replaced a damaged graph")
    finally:
        graph.write_bytes(source)
    click(send, ui_node(send, panel, "pcg.btn.load_asset"))
    wait("repaired graph loaded", lambda: ui_node(send, panel, "pcg.btn.save_asset")["enabled"])
    brush.evidence["protectedGraph"] = dict(path=graph.name, recovered=sha256(source).hexdigest())
    click(send, ui_node(send, panel, f"{widget('pcg.tabs')}.tab.1"))
    brush.advance()
    prior = set(original.parent.glob("*.wfoliage"))
    click(send, ui_node(send, panel, "pcg.target.create"))
    brush.advance()
    created = set(original.parent.glob("*.wfoliage")) - prior
    check(len(created) == 1, created)
    path, = created
    identifier = path.stem.removeprefix("pcg_")
    check(identifier.isdecimal() and int(identifier) != 0 and not instances(path.read_bytes())[1], path)
    holder = [e for e in brush.scene("list") if e["name"].endswith(identifier)]
    check(len(holder) == 1, holder)
    layer_name = holder[0]["name"]
    click(send, ui_node(send, panel, "pcg.btn.generate_cloud"))
    brush.advance()
    for n in range(2):
        stamp = path.stat().st_mtime_ns
        click(send, ui_node(send, panel, "pcg.btn.bake_foliage"))
        wait("saved standalone PCG layer", lambda: path.stat().st_mtime_ns != stamp, 20)
        brush.advance()
        palette, records = instances(path.read_bytes())
        check(original.read_bytes() == protected, "PCG modified the original scene foliage")
        check(records and all(struct.unpack_from("<f", record, 68)[0] >= .5 for record in records), path)
        check_count(brush, holder[0]["handle"], records)
        if n == 0:
            first = records
        else:
            check(records == first, "Replacing the same preview changed transforms or duplicated instances")
    send("scene.save")
    entity = project / f"assets/levels/PCGLivingAIShowcase/entities/{identifier}.entity"
    check(entity.is_file() and path.name in entity.read_text(encoding="utf-8-sig"), entity)
    send("scene.open", path=project / "assets/scenes/ScriptingShowcase.wlevel")
    brush.entity("ArenaFloor")
    send("scene.open", path=document)
    check_count(brush, brush.entity(layer_name), records)
    check(original.read_bytes() == protected, "Reload modified the original scene foliage")
    brush.evidence.update(path=path.name, uuid=identifier, count=sum(records.values()), types=len(palette),
                          savedSHA256=sha256(path.read_bytes()).hexdigest())


if __name__ == "__main__":
    run_brush(__doc__, "foliage", PANEL, exercise, reload, extra=("pcg", "pcg_editor", separate_layer))
    print("PASS: foliage ownership, terrain alignment, paint, independent reload, scaled erase, scene isolation, separate PCG layer and idempotent bake")
