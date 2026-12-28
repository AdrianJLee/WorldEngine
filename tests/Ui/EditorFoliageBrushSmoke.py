"""Verify that a foliage tap adds only terrain-bound instances to the active layer."""
from collections import Counter
from hashlib import sha256
import math
import struct

from ContentBrowserMenuSmoke import check, wait, widget
from EditorPanelInputSmoke import click, ui_node
from EditorPhysicsBrushSmoke import run_brush


PANEL = "foliage_editor"
LAYER = "Alpine Valley Terrain & PCG Hub"
ASSET = "assets/foliage/default.wfoliage"


def instances(data):
    """Read the v2 foliage palette and chunk records independently of the editor cache."""
    offset = 0

    def read(fmt):
        nonlocal offset
        values = struct.unpack_from("<" + fmt, data, offset)
        offset += struct.calcsize("<" + fmt)
        return values

    magic, version, types = read("4sII")
    check(magic == b"ILOF" and version == 2 and 0 < types <= len(data) // 50, (magic, version, types))
    palette = []
    for _ in range(types):
        # Name, mesh path + ID, material path + ID.
        for field in range(3):
            size, = read("I")
            offset += size + (8 if field else 0)
        values = read("11fBBI")
        palette.append(dict(density=values[0], low=values[1], high=values[2], active=values[-2], mask=values[-1]))
    records = Counter()
    chunks, = read("I")
    for _ in range(chunks):
        count = read("ii6fI")[-1]
        for _ in range(count):
            records[read("80s")[0]] += 1  # mat4 transform and vec4 parameters
    check(offset == len(data), ("Incomplete foliage asset", offset, len(data)))
    return palette, records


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
    tab(brush, 0)
    # This second level shares the terrain but has no foliage layer. A stale
    # panel palette must never become its editable layer.
    layer(brush, project, "3DTest")
    ui_node(brush.send, PANEL, "foliage.btn.create_layer")
    brush.inactive_click()
    check(path.stat().st_mtime_ns == stamp and instances(path.read_bytes())[1] == initial,
          "Unbound brush wrote to the previous scene's foliage")


if __name__ == "__main__":
    run_brush(__doc__, "foliage", PANEL, exercise, reload)
    print("PASS: foliage ownership, terrain alignment, paint, independent reload, erase and scene isolation")
