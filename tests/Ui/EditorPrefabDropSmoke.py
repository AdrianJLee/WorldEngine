"""Drag an actual project prefab tile to a hierarchy row in an isolated Editor."""
import argparse
from pathlib import Path
import time

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorAssetSafetySmoke import click_at, scene_json, write
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import lookup, ui_node
from EditorSceneConflictSmoke import history_key, prefab_scale
from GameUiSmoke import project_copy


PREFAB = "prefabs/ExampleCube.wprefab"
BROWSER = "content_browser"
PARENT = "Switch_Alpha"


def point(node):
    x, y, w, h = node["hitRect"]
    check(node["window"] == "main" and node["enabled"] and w > 2 and h > 2, node)
    return round(x + w / 2), round(y + h / 2)


def exercise(send, project, out, shadow):
    source = project / "assets" / PREFAB
    original, decoy = source.read_bytes(), shadow.read_bytes()
    parent = scene_json(send, "scene.get", name=PARENT)
    fixture = project / "assets/levels/ScriptingShowcase/entities/995000000000000005.entity"
    check(("Tag: " + PARENT) in fixture.read_text(encoding="utf-8-sig") and parent["name"] == PARENT, parent)
    evidence = dict(pid=send.pid, parent=parent, gestures=[], placements=[])

    def rows():
        return [n for n in send("ui.tree") if n["visible"] and n["kind"] == "list-row"
                and n["panel"] == "hierarchy"]

    def parent_row():
        return next((n for n in rows() if n["value"] == str(parent["handle"]) and PARENT in n["label"]), None)

    def entities():
        return {item["handle"]: item["name"] for item in scene_json(send, "scene.list")}

    def modal(choice):
        return next((n for n in send("ui.tree") if n["visible"] and n["id"] == widget("prefab.place." + choice)), None)

    def op_lines():
        return send("ops.tail", count=120).splitlines()

    def drag(label, leave=False):
        send("ui.activate", panel=BROWSER)
        send("ui.activate", panel="hierarchy")
        if not lookup(send, BROWSER, "browser.slice." + PREFAB):
            click_at(send, ui_node(send, BROWSER, "browser.tree.prefabs"))
        start = point(ui_node(send, BROWSER, "browser.slice." + PREFAB))
        target = point(wait("parent row for " + label, parent_row))
        end = point(ui_node(send, BROWSER, "browser.search")) if leave else target
        prior = set(op_lines())

        def edge(action):
            return next((line for line in op_lines() if line not in prior and
                         "drag/" + action + " file:" + PREFAB in line), None)

        def mouse(action, pos):
            send("ui.mouse." + action, window="main", button="left", x=pos[0], y=pos[1])
            time.sleep(.1)

        mouse("move", start)
        mouse("press", start)
        try:
            wait("prefab tile captured", lambda: edge("press"))
            mouse("move", (start[0] + 14, start[1]))
            wait("active prefab drag", lambda: edge("active"))
            mouse("move", target)
            check(edge("release") is None, "Unexpected release before leaving the row")
            if leave:
                mouse("move", end)
        finally:
            mouse("release", end)
        release = wait("prefab release", lambda: edge("release"))
        check(("no-target" if leave else "armed") in release, release)
        if not leave:
            wait("hierarchy accepted file", lambda: edge("accept"))
        evidence["gestures"].append(dict(label=label, start=start, row=target, release=end,
                                         ops=[line for line in op_lines() if line not in prior]))
        write(out / "prefab-drop.json", evidence)

    def unchanged(before, label):
        time.sleep(.3)
        check(before == entities() and not modal("cancel"), ("unexpected placement", label, entities()))
        check(source.read_bytes() == original and shadow.read_bytes() == decoy, label)

    def one_child(before, x, label):
        wait(label + " one new scene entity", lambda: len(entities()) == len(before) + 1)
        time.sleep(.2)
        current = entities()
        added = set(current) - set(before)
        check(len(added) == 1 and before.items() <= current.items(), (label, before, current))
        child = added.pop()
        info = scene_json(send, "scene.get", handle=child, component="HierarchyComponent", property="Parent")
        check(info["name"] == "Example Cube" and info["scale"] == [x, 1, 1], (label, info))
        check(int(info["component"]["value"]) == parent["handle"], ("wrong parent", parent, info))
        visible = wait("placed child visible", lambda: next((n for n in rows()
                       if n["value"] == str(child) and "Example Cube" in n["label"]), None))
        check(visible["rect"][1] > parent_row()["rect"][1], (label, visible, parent_row()))
        check(shadow.read_bytes() == decoy, "Working-directory decoy was overwritten")
        evidence["placements"].append(dict(label=label, entity=info, row=visible))
        write(out / "prefab-drop.json", evidence)
        print("PASS", label, "child", child, "parent", parent["handle"], "scale", info["scale"], flush=True)

    def round_trip(before, scale, label):
        one_child(before, scale, label)
        send("ui.activate", panel="view")
        history_key(send, "Z")
        wait(label + " undo", lambda: entities() == before)
        history_key(send, "Y")
        one_child(before, scale, label + " redo")

    baseline = entities()
    check("Example Cube" not in baseline.values(), baseline)
    drag("leave", leave=True)
    unchanged(baseline, "released outside hierarchy")
    print("PASS: crossed a live parent row and released over browser search without placement", flush=True)
    drag("clean")
    round_trip(baseline, 1, "clean")
    send("asset.open_prefab", path=PREFAB)
    send("ui.activate", panel="prefab:" + PREFAB)
    prefab_scale(send, 1)
    send("asset.prefab_set_field", path=PREFAB, component="Transform", field="Scale", axis="x", value=2)
    prefab_scale(send, 2)
    for choice in ("cancel", "saved", "save"):
        before = entities()
        drag(choice)
        button = wait("explicit prefab version " + choice, lambda: modal(choice))
        check(entities() == before and source.read_bytes() == original, ("premature write", choice))
        check(all(modal(key) for key in ("cancel", "saved", "save")), "Missing placement options")
        write(out / ("choice-" + choice + ".json"), send("ui.tree"))
        click_at(send, button)
        wait("placement choice closed", lambda: not modal("cancel"))
        if choice == "cancel":
            unchanged(before, choice)
        else:
            round_trip(before, 1 if choice == "saved" else 2, choice)
        if choice != "save":
            check(source.read_bytes() == original, "Using the saved version overwrote the draft")
        else:
            check(b"Scale: [2, 1, 1]" in source.read_bytes() and source.read_bytes() != original, source)
        send("ui.activate", panel="prefab:" + PREFAB)
        prefab_scale(send, 2)
    check(shadow.read_bytes() == decoy, "Bad CWD file modified")
    print("PASS: cancel / use saved / save and place, correct parent and history, CWD decoy unchanged", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    shadow = exe.parent / PREFAB
    shadow.parent.mkdir()
    shadow.write_bytes(b"FormatVersion: [invalid working directory copy\n")
    layout = out / "seed.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .68, "children": [
        {"type": "split", "direction": "column", "ratio": .36, "children": [
            {"type": "tabs", "panels": ["view"], "active": 0},
            {"type": "tabs", "panels": [BROWSER], "active": 0}]},
        {"type": "tabs", "panels": ["hierarchy"], "active": 0}]}})
    with editor(exe, project, out, "drop", restore_layout=layout, language="en-US") as send:
        exercise(send, project, out, shadow)
    with editor(exe, project, out, "reload", language="en-US") as send:
        send("asset.open_prefab", path=PREFAB)
        send("ui.activate", panel="prefab:" + PREFAB)
        prefab_scale(send, 2)
        print("PASS: independent editor reloaded the saved project prefab", send.pid)


if __name__ == "__main__":
    main()
