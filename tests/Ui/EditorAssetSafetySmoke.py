"""Hidden editor smoke, using only a disposable copy of project-example.

python -B tests/Ui/EditorAssetSafetySmoke.py --build build/x64-Debug --out build/asset-safety
Pass --exe instead of --build to use an already staged host.
"""
import argparse
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import re
import time

from AssetPreviewSmoke import crop, pixel_changes, ppm
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPanelInputSmoke import click, lookup, rule_values, ui_node
from EditorLocalizationSmoke import stage
from GameUiSmoke import project_copy


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def click_at(send, node, button="left"):
    x, y, width, height = node["hitRect"]
    check(width > 0 and height > 0, node)
    for event in ("move", "press", "release"):
        send("ui.mouse." + event, window=node["window"], x=round(x + width / 2),
             y=round(y + height / 2), button=button)
        time.sleep(.08)


def drag_by(send, node, dx):
    x, y, w, h = node["hitRect"]
    check(w > 0 and h > 0 and node["enabled"], node)
    for action, delta in (("move", 0), ("press", 0), ("move", dx // 2), ("move", dx), ("release", dx)):
        send("ui.mouse." + action, window=node["window"], x=round(x + w / 2) + delta,
             y=round(y + h / 2), button="left")
        time.sleep(.09)


def scene_json(send, cmd, **args):
    value = send(cmd, **args)
    return json.loads(value) if isinstance(value, str) else value


def hierarchy(send, root, out):
    send("scene.open", path=root / "scenes/LevelAuthoringShowcase.wlevel")

    def rows():
        return [n for n in send("ui.tree") if n["visible"] and n["panel"] == "hierarchy"]

    def toggle(state):
        return next((n for n in rows() if n["kind"] == "tree-toggle" and "Highway Spline" in n["label"]
                     and n["value"] == state), None)

    def knots():
        return [n for n in rows() if n["kind"] == "list-row" and "Spline Knot" in n["label"]]

    before = wait("expanded highway", lambda: toggle("expanded"), 15)
    original = [(n["value"], n["label"], n["rect"]) for n in knots()]
    check(len(original) == 4, original)
    click_at(send, before)
    wait("hidden subtree", lambda: toggle("collapsed") and not knots())
    write(out / "collapsed.json", rows())
    search = ui_node(send, "hierarchy", "hierarchy.search")
    target = {k: search[k] for k in ("panel", "window", "kind", "id")}
    send("ui.type", **target, text="Spline Knot 2")
    wait("only matched knot", lambda: [n["label"].strip() for n in knots()] == ["Spline Knot 2"])
    check(any("Highway Spline" in n["label"] and n["kind"] == "list-row" for n in rows()),
          "Missing parent of matched child")
    write(out / "filtered.json", rows())
    send("ui.key", **target, key="A", ctrl=1)
    time.sleep(.12)
    send("ui.key", **target, key="Backspace")
    wait("collapse restored after search", lambda: toggle("collapsed") and not knots())
    click_at(send, toggle("collapsed"))
    wait("restored subtree", lambda: toggle("expanded") and len(knots()) == 4)
    check(original == [(n["value"], n["label"], n["rect"]) for n in knots()], knots())
    # Finish on the first knot so the following sibling drag keeps its original selection.
    children = knots()
    inspected = []
    send("ui.activate", panel="properties")
    for row in children[1:] + children[:1]:
        click_at(send, row)
        selected = scene_json(send, "scene.get")
        check(selected["name"] == row["label"].strip() and str(selected["handle"]) == row["value"],
              ("Knot selection was lost", row, selected))
        section = ui_node(send, "properties", "properties.section.TransformComponent")
        if section["value"] == "closed":
            click_at(send, section)
        expected = [round(value, 2) for value in selected["location"]]

        def location():
            field = lookup(send, "properties", "properties.TransformComponent.Location")
            if field and [float(v) for v in field["value"].split(",")] == expected:
                return field

        displayed = wait("inspector location for " + selected["name"] + " " + str(expected), location)
        inspected.append(dict(row=row, selected=selected, inspector=displayed))
    check(len({item["inspector"]["value"] for item in inspected}) == 4, inspected)
    write(out / "knot-inspector.json", inspected)
    print("PASS: hierarchy selection updated all four inspector locations",
          [(item["selected"]["name"], item["inspector"]["value"]) for item in inspected])
    send("ui.activate", panel="view")
    write(out / "expanded.json", rows())

    def order():
        return [n["label"] for n in knots()]

    def history(key, result):
        undo = ui_node(send, "view", "viewport.filter_dropdown")
        send("ui.key", window="main", panel="view", kind=undo["kind"], id=undo["id"], key=key, ctrl=1)
        wait("hierarchy Ctrl+" + key, lambda: order() == result)

    initial = order()
    moved = initial[1:3] + initial[:1] + initial[3:]
    x, y, w, h = knots()[0]["hitRect"]
    start = round(x + w / 2), round(y + h / 2)
    end = start[0], round(knots()[2]["hitRect"][1] + h * .9)
    for event, pos in (("move", start), ("press", start), ("move", (start[0] + 12, start[1])),
                       ("move", end), ("release", end)):
        send("ui.mouse." + event, window="main", x=pos[0], y=pos[1], button="left")
        time.sleep(.10)
    wait("move first knot after third", lambda: order() == moved)
    write(out / "reordered.json", rows())
    history("Z", initial)
    history("Y", moved)
    history("Z", initial)
    print("PASS: hierarchy restored folded search, selected knot and undo/redo sibling order", initial, moved)


def map_fields(path):
    text = path.read_text(encoding="utf-8")
    return {key: json.loads(re.search(r"(?m)^" + key + r":\s*(.+)$", text)[1])
            for key in ("Width", "Height", "CellSize", "Tiles", "CollisionMask")}


def map_fixtures(root):
    original = root / "textures/characters/dungeon_room.wtilemap"
    fields = map_fields(original)
    width, height = fields["Width"], fields["Height"]
    check((width, height) == (12, 8), fields)
    for tag, nx, ny in (("wide", 11, 1), ("tall", 1, 17)):
        target = original.with_name("safety-" + tag + ".wtilemap")
        text = original.read_text(encoding="utf-8")
        values = {"Width": width * nx, "Height": height * ny, "CellSize": [0.00390625, 0.03125]}
        for key in ("Tiles", "CollisionMask"):
            data = fields[key]
            check(len(data) == width * height, key)
            values[key] = [x for _ in range(ny) for i in range(0, len(data), width)
                           for x in data[i:i + width] * nx]
        for key, value in values.items():
            text = re.sub(r"(?m)^" + key + r":.*$", key + ": " + json.dumps(value), text)
        target.write_text(text, encoding="utf-8")
        if nx == 11:
            edge = [y * 132 + x for y in range(height) for x in range(128, 132)]
            check(sum(values["Tiles"][i] != 0 for i in edge) == 32, edge)
            check(sum(values["CollisionMask"][i] for i in edge) == 14, edge)
        yield target, values


def open_panel(send, root, path, prefix):
    key = path.relative_to(root).as_posix()
    panel = prefix + ":" + key
    send("ui.activate", panel=panel)
    return panel


def maps(send, root, fixtures, out, again=False):
    for path, expected in fixtures:
        panel = open_panel(send, root, path, "tilemap")
        save = ui_node(send, panel, "tilemap.btn.save")
        check(save["enabled"], save)
        if not again:
            old = path.read_bytes()
            click(send, save)
            wait("map was saved", lambda: path.is_file() and path.read_bytes() != old, 15)
        check(map_fields(path) == expected, path)
        write(out / (path.stem + "-saved.json"), map_fields(path))
        check([int(ui_node(send, panel, "tilemap.field.grid_" + axis)["value"]) for axis in ("w", "h")] ==
              [expected["Width"], expected["Height"]], "Editor failed to reload map size")
        if again:
            original = path.read_bytes()
            click_at(send, ui_node(send, panel, "tilemap.btn.instantiate"))
            placed = scene_json(send, "scene.get", component="TilemapComponent", property="CellSize")
            check(placed["name"] == "dungeon_room" and path.read_bytes() == original, placed)
            cell = placed["component"]["value"]
            check(len(cell) == 2 and all(abs(a - b) < 1e-7 for a, b in zip(cell, expected["CellSize"])), placed)
    if not again:
        path = fixtures[0][0]
        panel = open_panel(send, root, path, "tilemap")
        drag_by(send, ui_node(send, panel, "tilemap.field.grid_w"), -4)
        check(int(ui_node(send, panel, "tilemap.field.grid_w")["value"]) == 128, "Expected four-column crop")
        loss = ui_node(send, panel, "tilemap.resize.loss")["value"]
        check(re.findall(r"\d+", loss) == ["32", "14"], loss)
        click(send, ui_node(send, panel, "tilemap.resize.cancel"))
        wait("resize cancelled", lambda: not lookup(send, panel, "tilemap.resize.confirm"))
        click(send, ui_node(send, panel, "tilemap.btn.save"))
        time.sleep(.2)
        check(map_fields(path) == fixtures[0][1], "Cancelled crop modified the original")
        external = path.read_bytes() + b"\n# external edit\n"
        path.write_bytes(external)
        click(send, ui_node(send, panel, "tilemap.btn.save"))
        time.sleep(.2)
        check(path.read_bytes() == external, "Save overwrote an external change")
    print("PASS: map round trip", "independent reader" if again else "crop counts, cancel and conflict")


def oversized_map(send, root):
    path = root / "textures/characters/dungeon_room.wtilemap"
    fields = map_fields(path)
    repeats = (512 * 512) // len(fields["Tiles"]) + 1
    text = path.read_text(encoding="utf-8")
    values = {"Height": fields["Height"] * repeats}
    for key in ("Tiles", "CollisionMask"):
        values[key] = fields[key] * repeats
    for key, value in values.items():
        text = re.sub(r"(?m)^" + key + r":.*$", key + ": " + json.dumps(value), text)
    oversized = path.with_name("safety-oversized.wtilemap")
    oversized.write_text(text, encoding="utf-8")
    original = oversized.read_bytes()
    panel = open_panel(send, root, oversized, "tilemap")
    save = ui_node(send, panel, "tilemap.btn.save")
    check(not save["enabled"] and "262144" in ui_node(send, panel, "tilemap.load.error")["value"], save)
    click_at(send, save)
    click_at(send, ui_node(send, panel, "tilemap.copy"))
    copy = path.with_name("safety-oversized_copy_1.wtilemap")
    wait("oversized copy", lambda: copy.exists() and copy.read_bytes() == original)
    check(oversized.read_bytes() == original, "An over-budget asset was modified")
    print("PASS: over-budget map read-only and byte-identical copy", len(values["Tiles"]))


def rules(send, root, path, good, out, again=False):
    copy = path.with_name(path.stem + "_copy_1.wruletile")
    if again:
        defaults = open_panel(send, root, copy, "ruletile")
        check(ui_node(send, defaults, "ruletile.save")["enabled"], "Default copy failed to reload")
        check(rule_values(copy) == [[0] * 8], rule_values(copy))
    panel = open_panel(send, root, path, "ruletile")
    save = ui_node(send, panel, "ruletile.save")
    if not again:
        original = path.read_bytes()
        check(not save["enabled"], save)
        diagnostic = ui_node(send, panel, "ruletile.load.error")["value"]
        check("line" in diagnostic and "column" in diagnostic and path.name in diagnostic, diagnostic)
        click_at(send, save)
        click_at(send, ui_node(send, panel, "ruletile.copy"))
        wait("default rules saved separately", lambda: copy.is_file() and rule_values(copy) == [[0] * 8])
        check(path.read_bytes() == original, "A malformed file was overwritten")
        send("ui.activate", panel=panel)
        path.write_bytes(good.read_bytes())
        click(send, ui_node(send, panel, "ruletile.retry"))
        wait("rule retry", lambda: (n := lookup(send, panel, "ruletile.save")) and n["enabled"])
    first = [int(ui_node(send, panel, "ruletile.rule.0.neighbor." + str(i))["value"]) for i in range(8)]
    check(first == rule_values(good)[0], first)
    if not again:
        click(send, ui_node(send, panel, "ruletile.save"))
        time.sleep(.2)
    check(rule_values(path) == rule_values(good), "Rule ordering or neighbors changed")

    def sandbox(label):
        send("ui.mouse.move", window="main", x=4, y=4, button="left")
        time.sleep(.1)
        suffix = "reload" if again else "retry"
        file = out / "host" / f"sandbox-{suffix}-{label}.ppm"
        send("capture.screen", path=file.as_posix())
        frame = wait("rule sandbox image " + label, lambda: ppm(file), 12)
        return [crop(frame, ui_node(send, panel, f"ruletile.sandbox.{i}")["rect"], margin=3)
                for i in (0, 27)]

    empty, middle = sandbox("initial")
    click_at(send, ui_node(send, panel, "ruletile.sandbox.0"))
    isolated, middle1 = sandbox("isolated")
    click_at(send, ui_node(send, panel, "ruletile.sandbox.1"))
    adjacent, middle2 = sandbox("adjacent")
    # In the dungeon fixture an isolated tile resolves to 16, while adding
    # its right-hand neighbor resolves the original tile to the default 1.
    changes = [pixel_changes(empty, isolated), pixel_changes(isolated, adjacent)]
    check(min(changes) > 0 and middle == middle1 == middle2, ("rule sandbox render", changes))
    print("PASS: isolated and adjacent rule render changed only local cells", changes)
    print("PASS: rules", "independent reader" if again else "protected malformed source and retry")


def atlas(send, root, target):
    duplicate = target.with_name("safety-duplicate.watlas")
    original = duplicate.read_bytes()
    panel = open_panel(send, root, duplicate, "atlas")
    for key in ("atlas.btn.save", "atlas.btn.instantiate", "atlas.btn.make_anim"):
        action = ui_node(send, panel, key)
        check(not action["enabled"], ("duplicate slice action must be disabled", action))
        click_at(send, action)
    check(duplicate.read_bytes() == original, "Duplicate slice file was rewritten")
    flagged = [n["label"] for n in send("ui.tree") if n["visible"] and n["panel"] == panel
               and n["label"].startswith("! #")]
    check(len(flagged) == 2, ("both duplicate rows must stay reachable", flagged))
    panel = open_panel(send, root, target, "atlas")
    click(send, ui_node(send, panel, "atlas.btn.del"))
    click(send, ui_node(send, panel, "atlas.btn.add"))
    click(send, ui_node(send, panel, "atlas.btn.save"))

    def names():
        return re.findall(r"(?m)^\s*-\s*Name:\s*(\S+)", target.read_text(encoding="utf-8"))

    wait("new unique atlas slice", lambda: names() == ["sprite_1", "sprite_0"])
    check(len(set(names())) == 2, names())
    rects = [json.loads(v) for v in re.findall(r"Rect:\s*(\[[^\]]+\])", target.read_text(encoding="utf-8"))]
    check(rects == [[64, 0, 64, 64], [0, 0, 32, 32]], rects)
    for name in ("sprite_0", "sprite_1"):
        if name == "sprite_1":
            row = next(n for n in send("ui.tree") if n["visible"] and n["panel"] == panel
                       and n["label"].startswith("sprite_1 ["))
            click_at(send, row)
        click_at(send, ui_node(send, panel, "atlas.btn.instantiate"))
        placed = scene_json(send, "scene.get", component="SpriteComponent", property="SubTextureName")
        check(placed["name"] == name and placed["component"]["value"] == name, placed)
    print("PASS: marked both conflicts, preserved sprite_1, assigned sprite_0 and placed each distinct region")


def animation(send, root, source):
    original = source.read_bytes()
    panel = open_panel(send, root, source, "anim")
    def duration():
        return float(ui_node(send, panel, "anim.field.dur")["value"])

    initial = duration()
    check(initial == .125, initial)
    drag_by(send, ui_node(send, panel, "anim.field.dur"), 12)
    changed = wait("duration edit", lambda: duration() if duration() > initial else None)
    click(send, ui_node(send, panel, "anim.btn.import_all"))
    summary = ui_node(send, panel, "anim.import.summary")["value"]
    check(re.findall(r"\d+", summary)[::2] == ["4", "2"], summary)
    click(send, ui_node(send, panel, "anim.import.cancel"))
    wait("cancelled replacement", lambda: lookup(send, panel, "anim.btn.import_all"))
    check(source.read_bytes() == original and duration() == changed, "Cancelled import lost a duration or wrote the clip")
    click(send, ui_node(send, panel, "anim.btn.import_all"))
    click(send, ui_node(send, panel, "anim.import.replace"))
    click(send, ui_node(send, panel, "anim.btn.instantiate"))
    click(send, ui_node(send, panel, "anim.version.cancel"))
    check(source.read_bytes() == original, "Cancelled placement wrote the clip")
    click(send, ui_node(send, panel, "anim.btn.undo"))
    wait("whole import undone", lambda: duration() == changed and ui_node(send, panel, "anim.btn.redo")["enabled"])
    check("*" in ui_node(send, panel, "anim.btn.save")["label"], "Undo lost the pre-import edit")
    before = len(scene_json(send, "scene.list"))
    click(send, ui_node(send, panel, "anim.btn.instantiate"))
    click(send, ui_node(send, panel, "anim.version.saved"))
    wait("saved animation placed once", lambda: len(scene_json(send, "scene.list")) == before + 1)
    check(source.read_bytes() == original and duration() == changed, "Saved-version placement wrote or discarded the draft")
    click(send, ui_node(send, panel, "anim.btn.save"))
    wait("explicit clip save", lambda: source.read_bytes() != original)
    text = source.read_text(encoding="utf-8").replace('"', '')
    check(re.findall(r"EventTag:\s*(\S+)", text) == ["step_left", "step_right"], text)
    check(re.findall(r"SubTexture:\s*(\S+)", text) == ["hero_idle", "hero_walk", "hero_idle", "hero_jump"], text)
    durations = [float(v) for v in re.findall(r"Duration:\s*(\S+)", text)]
    check(len(durations) == 4 and abs(durations[0] - changed) < .00001 and durations[1:] == [.125] * 3, text)
    print("PASS: import cancel + undo, both footstep events, saved-version placement and explicit save", durations)
    return changed


@contextmanager
def hold_directory(path):
    """Block the content-directory rename, after the entry move has succeeded."""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    create = kernel.CreateFileW
    create.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    create.restype = wintypes.HANDLE
    release = kernel.CloseHandle
    release.argtypes = [wintypes.HANDLE]
    # FILE_LIST_DIRECTORY with FILE_SHARE_READ | FILE_SHARE_WRITE denies
    # DELETE. An attributes-only handle doesn't participate in this check.
    invalid = wintypes.HANDLE(-1).value
    handle = create(str(path), 1, 3, None, 3, 0x02000000, None)
    check(handle != invalid, ("directory lock", ctypes.get_last_error()))
    try:
        probe = create(str(path), 0x10000, 7, None, 3, 0x02000000, None)
        error = ctypes.get_last_error()
        if probe != invalid:
            release(probe)
        check(probe == invalid and error == 32, ("expected ERROR_SHARING_VIOLATION", error))
        yield
    finally:
        release(handle)


def level_pair(send, root):
    level = "2DTest"
    entry = root / "scenes" / (level + ".wlevel")
    content = root / "levels" / level

    def image(base=root):
        return {p.relative_to(base).as_posix(): p.read_bytes()
                for p in (base / entry.relative_to(root), *(base / content.relative_to(root)).rglob("*"))
                if p.is_file()}

    original = image()
    check(len(original) > 1, ("paired level fixture", level))
    send("ui.activate", panel="levels")

    def act(id_):
        click_at(send, ui_node(send, "levels", "level.delete." + id_))

    act(level)
    act("cancel")
    wait("cancel level deletion", lambda: not lookup(send, "levels", "level.delete.cancel"))
    check(image() == original, "Cancellation changed one or both parts of the level")
    recovery = root.parent / ".worldengine/level-recovery"
    prior = set(recovery.glob(level + "-*"))
    with hold_directory(content):
        act(level)
        act("move")
        wait("rollback after locked directory", lambda: not lookup(send, "levels", "level.delete.cancel"))
        check(image() == original, "Partial level remained after a failed second move")
        attempts = set(recovery.glob(level + "-*")) - prior
        check(len(attempts) == 1 and not image(next(iter(attempts))), ("rollback path", attempts))
    act(level)
    act("move")
    wait("both parts moved to recovery", lambda: not entry.exists() and not content.exists())
    moved = set(recovery.glob(level + "-*")) - prior - attempts
    check(len(moved) == 1 and image(next(iter(moved))) == original, ("recovered payload", moved))
    act("restore")
    wait("pair restored", lambda: image() == original)
    print("PASS: level cancel, confirmed sharing violation, rollback and byte-identical recovery", len(original))


def layers(send, root):
    scene = root / "scenes/LevelAuthoringShowcase.wlevel"
    send("scene.open", path=scene)
    send("ui.activate", panel="data_layers")
    args = dict(name="Spline Knot 3", component="LevelEntityComponent", property="DataLayerMask")

    def state():
        value = send("scene.get", **args)
        return json.loads(value) if isinstance(value, str) else value

    item = state()
    send("scene.select", handle=item["handle"])
    check(item["component"]["value"] == 1, item)

    def action(bit):
        return ui_node(send, "data_layers", "level.layer.assign." + str(bit))

    def mask(value):
        wait("actual C++ layer mask " + str(value), lambda: state()["component"]["value"] == value)

    for bit, value in ((2, 3), (4, 7), (2, 5)):
        click_at(send, action(bit))
        mask(value)
    send("scene.set", **args, value=7)
    wait("membership read back from C++", lambda: action(2)["label"] in ("Remove", "移出"))
    click_at(send, action(2))
    mask(5)
    send("scene.save")
    send("scene.open", path=root / "scenes/2DTest.wlevel")
    send("scene.open", path=scene)
    mask(5)
    print("PASS: data layer UI to C++ 1→3→7→5, C++ to UI Remove, save and reopen mask 5")


def browser_level_guard(send, root, out, probe):
    panel = "content_browser"
    send("ui.activate", panel=panel)
    entry = root / "scenes/2DTest.wlevel"
    level = root / "levels/2DTest"
    source = {p: p.read_bytes() for p in (entry, *level.rglob("*.entity"))}
    ordinary = probe / "Disposable.wprefab"
    original = ordinary.read_bytes()
    check(len(source) > 1, "Expected a paired level")

    def node(key):
        return ui_node(send, panel, "browser." + key)

    def remove(key, first=None):
        item = node("slice." + key)
        if first:
            click_at(send, node("slice." + first))
            send("ui.invoke", panel=panel, id=item["id"], kind=item["kind"], ctrl=1)
        else:
            click_at(send, item)
        wait("selection " + key, lambda: node("selection")["value"] == key)
        x, y, w, h = item["hitRect"]
        send("ui.mouse.move", window="main", x=round(x + w / 2), y=round(y + h / 2), button="left")
        send("ui.key", panel=panel, id=item["id"], key="Delete")

    def ops():
        return [line for line in send("ops.tail", count=200).splitlines() if "browser/delete-blocked" in line]

    def blocked(before):
        event = wait("level deletion refused", lambda: rows[-1] if len(rows := ops()) > before else None)
        check("Levels panel" in event and not lookup(send, panel, "browser.delete.yes"), event)
        check(ordinary.read_bytes() == original and all(p.read_bytes() == data for p, data in source.items()), event)

    for key, other in (("levels", probe.name), ("scenes", None)):
        before = len(ops())
        remove(key, other)
        blocked(before)
    click_at(send, node("tree.levels"))
    remove("levels/2DTest")
    blocked(2)
    click_at(send, node("crumb.0"))
    # Expanding levels/ scrolls scenes/ out of the tree. Its root grid tile
    # remains visible and receives a normal double-click.
    x, y, w, h = node("slice.scenes")["hitRect"]
    for event in ("move", "press", "release", "press", "release"):
        send("ui.mouse." + event, window="main", button="left", x=round(x + w / 2), y=round(y + h / 2))
        time.sleep(.05)
    remove("scenes/2DTest.wlevel")
    blocked(3)
    click_at(send, node("crumb.0"))
    # Insert an entry between review and confirmation. The second preflight
    # must reject the entire operation while keeping ordinary files intact.
    remove(probe.name)
    yes = node("delete.yes")
    late = probe / "Late.WLEVEL"
    late.write_bytes(source[entry])
    click_at(send, yes)
    blocked(4)
    check(late.read_bytes() == source[entry], "Late level entry was deleted")
    click_at(send, node("tree." + probe.name))
    remove(probe.name + "/" + ordinary.name)
    click_at(send, node("delete.yes"))
    wait("ordinary file deleted", lambda: not ordinary.exists())
    check(late.read_bytes() == source[entry], "Ordinary delete affected another file")
    write(out / "level-delete-guard.json", dict(pid=send.pid, blocked=ops(), pairFiles=len(source)))
    print("PASS: blocked mixed selection, level folders, entry and late conflict, allowed ordinary deletion")


def browser_filter(send, root, out):
    panel = "content_browser"
    original = (root / "input.weinput").read_bytes()
    send("ui.activate", panel=panel)

    def node(key):
        return ui_node(send, panel, "browser." + key)

    click_at(send, node("slice.input.weinput"))
    wait("root input selected", lambda: node("selection")["value"] == "input.weinput")
    click_at(send, node("filter.type"))
    click_at(send, node("filter.type.prefab"))
    wait("hidden selection cleared", lambda: not node("selection")["value"])
    send("ui.key", panel=panel, id=widget("browser.filter.type"), key="Escape")
    wait("filter closed", lambda: not lookup(send, panel, "browser.filter.type.prefab"))
    prefab = node("slice.prefabs/ExampleCube.wprefab")
    x, y, w, h = prefab["hitRect"]
    send("ui.mouse.move", window="main", x=round(x + w / 2), y=round(y + h / 2), button="left")
    send("ui.key", panel=panel, id=prefab["id"], key="Delete")
    time.sleep(.3)
    check(not lookup(send, panel, "browser.delete.yes"), "Delete acted on a hidden selection")
    send("ui.invoke", panel=panel, id=prefab["id"], kind="asset-slice", ctrl="1")
    wait("single visible selection", lambda: node("selection")["value"] == "prefabs/ExampleCube.wprefab")
    click_at(send, prefab, "right")
    click_at(send, node("item.star"))
    store = wait("isolated favorites file", lambda: next((out / "scene-safety.layout.json.workspaces")
                                                        .rglob("asset-favorites.json"), None))
    entries = json.loads(store.read_text(encoding="utf-8-sig"))["entries"]
    check([e["key"] for e in entries] == ["prefabs/ExampleCube.wprefab"], entries)
    send("ui.mouse.move", window="main", x=round(x + w / 2), y=round(y + h / 2), button="left")
    send("ui.key", panel=panel, id=prefab["id"], key="Delete")
    cancel = node("delete.no")
    rows = [n["value"] for n in send("ui.tree") if n["visible"] and n["panel"] == panel
            and n["kind"] == "text" and n["value"].endswith((".wprefab", ".weinput"))]
    check(rows and set(rows) == {"prefabs/ExampleCube.wprefab"}, rows)
    click_at(send, cancel)
    check((root / "input.weinput").read_bytes() == original, "Input mapping changed")
    check((root / "prefabs/ExampleCube.wprefab").is_file(), "Cancelled delete removed prefab")
    print("PASS: browser hidden selection and visible-only favorite and delete preview")


def component_picker(send):
    panel = "properties"
    names = ["Spline Knot 3", "Spline Knot 2", "Spline Knot 1"]
    for index, name in enumerate(names):
        entity = scene_json(send, "scene.get", name=name)
        send("scene.select", handle=entity["handle"])
        send("ui.activate", panel=panel)
        click_at(send, ui_node(send, panel, "prop.add"))

        def node(key):
            return ui_node(send, panel, "prop.add." + key)

        def key(value, **flags):
            send("ui.key", window="main", panel=panel, id=node("search")["id"], key=value, **flags)
            time.sleep(.12)

        placeholder = node("search")["value"]

        def query(text):
            click_at(send, node("search"))
            if node("search")["value"] != placeholder:
                key("A", ctrl=1)
                key("Backspace")
                wait("empty component query", lambda: node("search")["value"] == placeholder)
            send("ui.type", window="main", panel=panel, id=node("search")["id"], text=text)
            wait("component search " + text, lambda: node("search")["value"] == text)

        for needle in ("", "Light", "NoSuchLayerClass"):
            if needle:
                query(needle)
            check(not node("confirm")["enabled"], ("unexpected implicit target", needle))
            key("Enter")
            check(lookup(send, panel, "prop.add.search") is not None,
                  ("Enter dismissed a component picker with no target", needle))
            if needle == "Light":
                matches = [n for n in send("ui.tree") if n["visible"] and n["panel"] == panel
                           and n["kind"] == "menu-item" and n["value"]]
                check(len(matches) > 1, matches)
                click_at(send, matches[1])
                wait("second match selected", lambda: node("confirm")["enabled"])
        query("Selection Layer")
        row = wait("selection-layer option", lambda: next((n for n in send("ui.tree")
                   if n["panel"] == panel and n["visible"] and n["kind"] == "menu-item"
                   and "Selection Layer" in n["label"]), None))
        if index == 0:
            key("Down")
            wait("keyboard selection", lambda: node("confirm")["enabled"])
            key("Enter")
        else:
            click_at(send, row)
            wait("mouse selection", lambda: node("confirm")["enabled"])
            if index == 1:
                click_at(send, node("confirm"))
            else:
                send("ui.key", window="main", panel=panel, id=row["id"], kind=row["kind"], key="Enter")
        wait("component picker closed", lambda: not lookup(send, panel, "prop.add.search"))
        result = scene_json(send, "scene.get", name=name, component="SelectionLayerComponent", property="Layer")
        check(result["component"]["value"] == 0, result)
    print("PASS: component picker no-target, invalidated second match, keyboard and recent mouse + Add/Enter")


def export_prefab(send, root, out):
    key = "prefabs/ExampleCube.wprefab"
    path = root / key
    original = path.read_bytes()
    panel = "prefab:" + key
    source = "Catmull-Rom Procedural Highway Spline"
    send("asset.open_prefab", path=key)
    send("ui.activate", panel=panel)

    def scale():
        field = ui_node(send, panel, "prefab.field.TransformComponent.Scale")
        return [float(v) for v in field["value"].split(",")]

    check(scale() == [1, 1, 1], scale())
    send("asset.prefab_set_field", path=key, component="Transform", field="Scale", axis="x", value=2)
    wait("prefab draft scale", lambda: scale() == [2, 1, 1])

    def placement(choice):
        send("ui.activate", panel="content_browser")
        row = ui_node(send, "content_browser", "browser.slice." + key)
        click_at(send, row, "right")
        click_at(send, ui_node(send, "content_browser", "browser.item.instantiate"))
        action = wait("prefab version choice", lambda: next((n for n in send("ui.tree") if n["visible"]
                      and n["id"] == widget("prefab.place." + choice)), None))
        click_at(send, action)

    before = len(scene_json(send, "scene.list"))
    placement("cancel")
    check(len(scene_json(send, "scene.list")) == before and path.read_bytes() == original,
          "Cancelling browser placement mutated the scene or prefab")
    placement("saved")
    wait("disk-only browser placement", lambda: len(scene_json(send, "scene.list")) == before + 1)
    placed = scene_json(send, "scene.get")
    check(placed["name"] == "Example Cube" and placed["scale"] == [1, 1, 1], placed)
    send("ui.activate", panel=panel)
    check(scale() == [2, 1, 1] and path.read_bytes() == original, "Browser placement replaced the draft")
    print("PASS: browser prefab cancel and saved placement retained the changed draft")

    def modal(part):
        return ui_node(send, "hierarchy", "prefab.create." + part)

    def attempt(expected):
        send("scene.select", name=source)
        send("ui.activate", panel="hierarchy")
        row = wait("spline root in hierarchy", lambda: next((n for n in send("ui.tree") if n["visible"]
                   and n["panel"] == "hierarchy" and n["kind"] == "list-row" and source in n["label"]), None))
        click_at(send, row, "right")
        click_at(send, ui_node(send, "hierarchy", "hierarchy.exportprefab"))
        field = modal("name")
        check(field["value"] == source, field)
        target = {k: field[k] for k in ("id", "window", "panel", "kind")}
        send("ui.key", **target, key="A", ctrl=1)
        time.sleep(.12)
        send("ui.key", **target, key="Backspace")
        wait("clear prefab name", lambda: modal("name")["value"] != source)
        send("ui.type", **target, text=path.stem)
        wait("target existing prefab", lambda: modal("preview")["value"] == key)
        send("ui.key", **target, key="Enter")
        time.sleep(.2)
        check(path.read_bytes() == expected and lookup(send, "hierarchy", "prefab.create.ok"),
              "Enter overwrote existing prefab or dismissed confirmation")

    attempt(original)
    check(not modal("ok")["enabled"] and "draft" in modal("warning")["value"].lower(), modal("warning"))
    write(out / "prefab-protected.json", [n for n in send("ui.tree") if n["panel"] == "hierarchy"])
    click_at(send, modal("cancel"))
    send("ui.activate", panel=panel)
    check(scale() == [2, 1, 1] and path.read_bytes() == original, "Cancellation lost the prefab draft")
    click_at(send, ui_node(send, panel, "prefab.save"))
    wait("save draft before overwriting", lambda: path.read_bytes() != original)
    saved = path.read_bytes()
    check(b"Scale: [2, 1, 1]" in saved, saved)
    attempt(saved)
    check(modal("ok")["enabled"] and modal("ok")["label"] == "Overwrite", modal("ok"))
    click_at(send, modal("ok"))
    wait("explicit overwrite", lambda: path.read_bytes() != saved)
    text = path.read_text(encoding="utf-8-sig")
    check("FormatVersion:" in text and len(set(re.findall(r"m_UUID: (\d+)", text))) == 5, text)
    check(re.findall(r"Parent: (\d+)", text) == ["4294967295", "0", "0", "0", "0"], text)
    check(source in text and "Example Cube" not in text, text)
    print("PASS: Enter and cancel preserved prefab draft, explicit save and overwrite published five entities")


def reload_prefab(send, out):
    key = "prefabs/ExampleCube.wprefab"
    before = {e["handle"] for e in scene_json(send, "scene.list")}
    send("asset.instance_prefab", path=key)
    added = [e for e in scene_json(send, "scene.list") if e["handle"] not in before]
    write(out / "prefab-independent-instance.json", added)
    root_name = "Catmull-Rom Procedural Highway Spline"
    check(len(added) == 5 and {e["name"] for e in added} == {root_name, *(f"Spline Knot {i}" for i in range(4))},
          added)
    check(scene_json(send, "scene.get")["name"] == root_name, added)
    print("PASS: independent placement reloaded spline root and four knots")


def short_layer_panel(send, root, out):
    send("scene.open", path=root / "scenes/LevelAuthoringShowcase.wlevel")
    send("scene.select", name="Spline Knot 3")
    header = ui_node(send, "properties", "properties.section.LevelEntityComponent")
    if header["value"] == "closed":
        click_at(send, header)

    def box(bit):
        return ui_node(send, "properties", "panel.properties.level_layers." + str(bit))

    def layer(key):
        return ui_node(send, "data_layers", "level.layer." + key)

    check([box(bit)["value"] for bit in (1, 2, 4, 8)] == ["true", "false", "true", "false"],
          "Reloaded inspector did not display mask 5")
    footer = layer("add.name")["rect"]
    first = layer("name.1")["hitRect"]
    check(footer[1] - first[1] < 4 * 56, "Panel height did not require scrolling")
    send("ui.wheel", window="main", x=round(first[0] + 18), y=round(first[1] + 8), delta=-12)
    last = layer("assign.8")
    check(last["hitRect"][3] == 24 and last["label"] == "Join", last)
    check(layer("delete.8")["label"] == "Delete" and layer("add")["label"] == "Create",
          "English data layer controls were not localized")
    check(footer == layer("add.name")["rect"], "Scrolling displaced the fixed new-layer controls")
    write(out / "short-panel.json", [n for n in send("ui.tree") if n["panel"] in ("data_layers", "properties")])

    count_rect = layer("count.8")["rect"]

    def count_pixels(name, expected):
        count = layer("count.8")
        check(int(count["value"]) == expected and not count["interactive"], count)
        frame_path = out / "host" / f"data-count-{name}.ppm"
        send("capture.screen", path=frame_path.as_posix())
        image = wait("layer count capture", lambda: ppm(frame_path), 12)
        # The measured width changes with the digits. Sample the same pixels
        # for all states, excluding the neighboring checkbox and its padding.
        return crop(image, count_rect, margin=4)

    def mask():
        item = scene_json(send, "scene.get", name="Spline Knot 3", component="LevelEntityComponent",
                          property="DataLayerMask")
        return item["component"]["value"]

    before = count_pixels("before", 0)
    click_at(send, last)
    wait("last bit enabled in inspector", lambda: mask() == 13 and box(8)["value"] == "true")
    after = count_pixels("after", 1)
    check(pixel_changes(before, after) > 0, "Layer count did not change")
    click_at(send, box(8))
    wait("last bit disabled by inspector", lambda: mask() == 5 and layer("assign.8")["label"] == "Join")
    check(before == count_pixels("restored", 0), "Layer count did not return to the baseline")
    print("PASS: short panel reached last layer, fixed footer, count pixels and inspector round trip 5→13→5")


def main():
    parser = argparse.ArgumentParser()
    host = parser.add_mutually_exclusive_group(required=True)
    host.add_argument("--build", type=Path)
    host.add_argument("--exe", type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--scene-safety", action="store_true",
                        help="Also check rollback, layers, browser selection, component picking and prefab export")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = args.exe.resolve() if args.exe else stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    root = project / "assets"
    fixtures = list(map_fixtures(root))
    folder = root / "textures/characters"
    good = folder / "dungeon_autotile.wruletile"
    target = folder / "safety-broken.wruletile"
    contents = good.read_text(encoding="utf-8")
    target.write_text(contents[:contents.index("Neighbors: [") + 14], encoding="utf-8")
    slices = (folder / "dungeon_atlas.watlas").read_text(encoding="utf-8")
    sample = folder / "safety-atlas.watlas"
    sample.write_text(slices[:slices.index("  - Name: slice_2")].replace("slice_", "sprite_"), encoding="utf-8")
    sample.with_name("safety-duplicate.watlas").write_bytes(sample.read_bytes().replace(b"sprite_0", b"sprite_1"))
    layout = out / "seed.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .65, "children": [
        {"type": "tabs", "panels": ["view", "properties"], "active": 0},
        {"type": "tabs", "panels": ["hierarchy"], "active": 0}]}})
    with editor(exe, project, out, "assets", restore_layout=layout, language="zh-CN") as send:
        hierarchy(send, root, out)
        maps(send, root, fixtures, out)
        rules(send, root, target, good, out)
        atlas(send, root, sample)
        changed = animation(send, root, folder / "hero_walk.wanim")
    with editor(exe, project, out, "reload", language="en-US") as send:
        maps(send, root, fixtures, out, again=True)
        rules(send, root, target, good, out, again=True)
        panel = open_panel(send, root, folder / "hero_walk.wanim", "anim")
        check(float(ui_node(send, panel, "anim.field.dur")["value"]) == changed, "Duration changed across reload")
        panel = open_panel(send, root, sample, "atlas")
        check(ui_node(send, panel, "atlas.field.name")["value"] == "sprite_1", "Saved atlas order did not reload")
        for name, rect in (("sprite_1", [64, 0, 64, 64]), ("sprite_0", [0, 0, 32, 32])):
            row = next(n for n in send("ui.tree") if n["visible"] and n["panel"] == panel
                       and n["label"].startswith(name + " ["))
            click_at(send, row)
            check([float(ui_node(send, panel, "atlas.field." + k)["value"]) for k in "xywh"] == rect,
                  ("reloaded region", name, rect))
        oversized_map(send, root)
    for label in ("assets", "reload"):
        log = (out / (label + ".log")).read_text(encoding="utf-8", errors="replace")
        check("UI buffer capacity exceeded" not in log, ("WUI clipped asset editor geometry", label))
    if args.scene_safety:
        with editor(exe, project, out, "scene-safety", language="en-US") as send:
            level_pair(send, root)
            layers(send, root)
            browser_filter(send, root, out)
            component_picker(send)
            export_prefab(send, root, out)
        small = out / "short.json"
        write(small, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .65, "children": [
            {"type": "split", "direction": "column", "ratio": .74, "children": [
                {"type": "tabs", "panels": ["view"], "active": 0},
                {"type": "tabs", "panels": ["data_layers"], "active": 0}]},
            {"type": "tabs", "panels": ["properties"], "active": 0}]}})
        with editor(exe, project, out, "prefab-reload", restore_layout=small, language="en-US") as send:
            short_layer_panel(send, root, out)
            reload_prefab(send, out)
        probe = root / "00DeleteProbe"
        probe.mkdir()
        (probe / "Disposable.wprefab").write_bytes((root / "prefabs/ExampleCube.wprefab").read_bytes())
        browser = out / "browser.json"
        write(browser, {"version": 2, "root": {"type": "tabs", "panels": ["content_browser", "view"], "active": 0}})
        with editor(exe, project, out, "level-delete-guard", restore_layout=browser, language="en-US") as send:
            browser_level_guard(send, root, out, probe)
        print("PASS: recoverable level delete, forced rollback, data-layer binding and browser filter")
    print("PASS: hierarchy, map cells and collision, rule recovery, atlas names, frame/event undo, independent reload")


if __name__ == "__main__":
    main()
