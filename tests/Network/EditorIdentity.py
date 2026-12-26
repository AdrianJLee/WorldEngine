"""Exercise Network Identity through WUI against the real 3DTest level."""

import argparse
import json
import math
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import Editor, ROOT, require, save_json, wait_for, widget_id


COMPONENT = "NetworkIdentityComponent"
PREFIX = "properties." + COMPONENT + "."
TAG = "Network identity round trip"
DEFAULTS = {"Owner": 0, "Team": 0, "Region": 0, "Radius": 0, "RateHz": 20, "SyncTransform": True,
            "OwnerOnly": False, "Dormant": False, "Enabled": True}


def selected(editor):
    return json.loads(editor.command("scene.get", component=COMPONENT))


def fields(editor):
    return selected(editor)["component"]["fields"]


def history(editor, operation):
    editor.click("menu.edit")
    editor.click("menu.edit." + operation)


def check_fields(editor, expected):
    actual = fields(editor)
    require(actual.keys() == expected.keys(), actual)
    for key, wanted in expected.items():
        value = actual[key]
        require(math.isclose(value, wanted, abs_tol=1e-5), (key, value, wanted))
        display = str(wanted).lower()
        if key == "Radius":
            display = f"{wanted:.3f} m"
        elif key == "RateHz":
            display += " Hz"
        node = editor.node(PREFIX + key, lambda n: n["value"] == display)
        require(node["interactive"] and node["enabled"] and node["tooltip"], node)


def open_editor(args, project, output, name):
    # Leave the full-height Inspector and the viewport visible together at 720p.
    tabs = lambda *ids: {"type": "tabs", "panels": ids, "active": 0}
    layout = {"version": 2, "root": {"type": "split", "direction": "row", "ratio": 0.28,
              "children": [tabs("hierarchy", "properties"), tabs("view")]}, "floating": [], "float_memory": []}
    save_json(project / "local" / f"{name}-layout.json", layout)
    return Editor(args, project, output, name)


def create(editor):
    editor.command("ui.activate", panel="hierarchy")

    def visible_row():
        rows = [n for n in editor.tree().values() if n["panel"] == "hierarchy" and
                n["kind"] == "list-row" and n["interactive"] and n["visible"]]
        return min(rows, key=lambda n: n["rect"][1]) if rows else None

    row = wait_for("hierarchy with loaded scene entities", visible_row)
    editor.command("ui.invoke", id=row["id"], button=1)
    editor.click("hierarchy.cat.game")
    editor.click("hierarchy.sub.network")
    wait_for("new selected entity", lambda: any(e["name"] == "Network Entity" and e["selected"]
             for e in json.loads(editor.command("scene.list"))))
    editor.command("ui.activate", panel="properties")
    editor.node(PREFIX + "Enabled")
    check_fields(editor, DEFAULTS)
    history(editor, "undo")
    wait_for("undo creation", lambda: not any(e["name"] == "Network Entity"
             for e in json.loads(editor.command("scene.list"))))
    history(editor, "redo")
    wait_for("redo creation", lambda: any(e["name"] == "Network Entity"
             for e in json.loads(editor.command("scene.list"))))
    editor.command("scene.select", name="Network Entity")
    editor.command("scene.set", property="Tag", value=TAG)
    check_fields(editor, DEFAULTS)


def check_picker(editor):
    editor.click("properties.section.remove." + COMPONENT)
    editor.click("prop.remove.confirm")
    absent = lambda: widget_id(PREFIX + "Enabled") not in editor.tree()
    wait_for("component removal", absent)
    history(editor, "undo")
    editor.node(PREFIX + "Enabled")
    check_fields(editor, DEFAULTS)
    history(editor, "redo")
    wait_for("redo removal", absent)
    editor.click("prop.add")
    search = editor.node("prop.add.search")
    editor.command("ui.type", id=search["id"], text=COMPONENT)
    editor.node("prop.add.search", lambda n: n["value"] == COMPONENT)
    editor.click("prop.add." + COMPONENT)
    # Single-click selects a picker row. The footer commits the selected component.
    editor.node("prop.add.confirm", lambda n: n["enabled"])
    editor.click("prop.add.confirm")
    editor.node(PREFIX + "Enabled")
    check_fields(editor, DEFAULTS)
    history(editor, "undo")
    wait_for("undo component addition", absent)
    history(editor, "redo")
    editor.node(PREFIX + "Enabled")
    check_fields(editor, DEFAULTS)


def configure(editor, radius):
    expected = DEFAULTS.copy()
    for key, value in (("Owner", 3), ("Team", 2), ("Region", 7), ("RateHz", 30)):
        suffix = " Hz" if key == "RateHz" else ""
        editor.number(PREFIX + key, value, final=str(value) + suffix)
        expected[key] = value
        check_fields(editor, expected)
    editor.number(PREFIX + "RateHz", 121, final="120 Hz")
    require(fields(editor)["RateHz"] == 120, "Snapshot frequency was not clamped")
    editor.click(PREFIX + "RateHz.reset")
    editor.node(PREFIX + "RateHz", lambda n: n["value"] == "20 Hz")
    require(fields(editor)["RateHz"] == 20, "Reset did not reach component storage")
    history(editor, "undo")
    editor.node(PREFIX + "RateHz", lambda n: n["value"] == "120 Hz")
    require(fields(editor)["RateHz"] == 120, "Undo did not restore the previous value")
    history(editor, "redo")
    editor.node(PREFIX + "RateHz", lambda n: n["value"] == "20 Hz")
    editor.command("scene.set", component=COMPONENT, property="RateHz", value="30")
    check_fields(editor, expected)
    for key in ("Enabled", "SyncTransform", "OwnerOnly", "Dormant"):
        for value in (not DEFAULTS[key], DEFAULTS[key]):
            editor.click(PREFIX + key)
            editor.node(PREFIX + key, lambda n: n["value"] == str(value).lower())
            expected[key] = value
            check_fields(editor, expected)
    editor.number(PREFIX + "Radius", radius, final=f"{radius:.3f} m", kind="drag-float")
    expected["Radius"] = radius
    check_fields(editor, expected)
    return expected


def geometry(editor, cube, radius):
    # Use the actual green cube as a blocker. With yaw 180 the camera looks
    # along -Z through its centre. The two samples lie on opposite sides.
    x, y, z = cube["location"]
    size = abs(cube["scale"][2])
    scale = [-size * 0.5, size, size * 0.75]
    editor.command("viewport.set_camera", target_x=x, target_y=y, target_z=z, yaw=180, pitch=0, dist=size * 6)
    editor.command("viewport.set_gizmo_op", op="none")
    badge = "viewport.network.identity"

    def move(side):
        editor.command("scene.set", property="Location", value=f"{x},{y},{z + side * 2 * size}")

    move(1)
    editor.node(badge, lambda n: n["value"].endswith(f"{radius:.2f} m"))
    editor.command("scene.set", property="Scale", value=",".join(map(str, scale)))
    world_radius = radius * max(map(abs, scale))
    editor.node(badge, lambda n: n["value"].endswith(f"{world_radius:.2f} m"))
    editor.capture("scaled")
    move(-1)
    wait_for("cube occluding the network marker", lambda: widget_id(badge) not in editor.tree())
    editor.capture("occluded")
    move(1)
    editor.node(badge, lambda n: n["value"].endswith(f"{world_radius:.2f} m"))


def saved_entity(project):
    entries = project / "assets/levels/3DTest/entities"
    matches = []
    for path in entries.glob("*.entity"):
        document = path.read_text(encoding="utf-8")
        if TAG in document:
            matches.append((path, document))
    require(len(matches) == 1, f"Expected one persisted network entity under {entries}")
    path, document = matches[0]
    uuid = re.search(r"(?m)^\s*m_UUID:\s*(\d+)\s*$", document)
    require(uuid and int(uuid[1]) and uuid[1] == path.stem, path)
    require("World::NetworkIdentityComponent:" in document, document)
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", required=True, type=Path)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--renderer", choices=["opengl", "vulkan"], default="opengl")
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--language", choices=["en", "zh-CN"], default="en")
    parser.add_argument("--size", default="1280x720")
    parser.add_argument("--scale", type=float, default=1.0)
    args = parser.parse_args()
    args.editor = args.editor.resolve(strict=True)
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    artifacts = args.artifacts or build
    artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="editor-identity-", dir=artifacts)).resolve()
    print(f"Network identity artifacts: {output}", flush=True)
    with tempfile.TemporaryDirectory(prefix="identity ", dir=build) as temp:
        project = Path(temp) / "projects/default"
        (project / "local").mkdir(parents=True)
        shutil.copytree(args.project / "assets", project / "assets")
        content = (args.project / "project.we.yaml").read_text(encoding="utf-8")
        for key, value in (("renderer", args.renderer), ("start_scene", "scenes/3DTest.wlevel")):
            content, count = re.subn(f"(?m)^{key}:.*$", f"{key}: {value}", content)
            require(count == 1, f"Expected a top-level {key} in project.we.yaml")
        (project / "project.we.yaml").write_text(content, encoding="utf-8")

        editor = open_editor(args, project, output, "author")
        try:
            editor.connect()
            cube = json.loads(editor.command("scene.get", name="Mesh:Cube Green"))
            radius = round(min(map(abs, cube["scale"])) / 4, 3)
            require(radius > 0, "Fixture requires a nondegenerate mesh")
            create(editor)
            check_picker(editor)
            expected = configure(editor, radius)
            geometry(editor, cube, radius)
            before = selected(editor)
            save_json(editor.folder / "memory.json", before)
            editor.command("scene.save")
            path = saved_entity(project)
            shutil.copyfile(path, editor.folder / path.name)
            editor.quit()
        finally:
            editor.close()

        editor = open_editor(args, project, output, "reload")
        try:
            editor.connect()
            editor.command("scene.select", name=TAG)
            editor.command("ui.activate", panel="properties")
            editor.node(PREFIX + "Enabled")
            check_fields(editor, expected)
            after = selected(editor)
            for key in ("component", "location", "rotation", "scale"):
                require(before[key] == after[key], (key, before[key], after[key]))
            save_json(editor.folder / "memory.json", after)
            editor.capture("reload")
            editor.command("scene.save")
            require(saved_entity(project) == path, "Entity UUID changed after independent reload")
            editor.quit()
        finally:
            editor.close()
    print("PASS: creation, component picker, field bindings, undo/redo, occlusion, scale and persistence")


if __name__ == "__main__":
    main()
