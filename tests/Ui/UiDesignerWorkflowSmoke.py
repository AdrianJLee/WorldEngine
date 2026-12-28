"""Test real canvas selection, common properties, effects, keyframes and template creation."""
import argparse
import json
from pathlib import Path
import re
import uuid

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


def exercise(send, project, out):
    root = project / "assets"
    panel = "ui_designer"

    def nodes():
        return [n for n in send("ui.tree") if n["visible"] and n["panel"] == panel]

    def find(key):
        return next((n for n in nodes() if n["id"] == widget("ui_designer." + key) and n["enabled"]), None)

    def use(n, command="ui.invoke", **args):
        send(command, window=n["window"], panel=panel, kind=n["kind"], id=n["id"], **args)

    def press(key):
        use(wait(key, lambda: find(key)))

    def capture(label):
        target = out / "host" / (label + ".ppm")
        send("capture.screen", path=target.as_posix())
        wait(label, lambda: target.exists() and target.stat().st_size > 1024)
        (out / (label + ".json")).write_text(json.dumps(nodes(), ensure_ascii=False, indent=2), encoding="utf-8")

    def snapshot(path):
        return send("ui.authoring.snapshot", path=path)

    def canvas(alias):
        return next((n for n in nodes() if n["kind"] == "canvas-node" and n["path"] == alias), None)

    def selected(alias):
        node = canvas(alias)
        return node and node["states"] == "selected"

    hud = "ui/hud.wui"
    send("asset.open", path=hud)
    wait("real HUD canvas", lambda: canvas("enemy_value"), 20)
    before = snapshot(hud)
    capture("hud")
    use(wait("title", lambda: canvas("hint")))
    wait("single selection", lambda: selected("hint"))
    use(wait("health label", lambda: canvas("enemy_value")), ctrl="1")
    wait("two selected HUD labels", lambda: selected("hint") and selected("enemy_value"))
    capture("selection")
    field = wait("mixed font size", lambda: next((n for n in nodes() if n["kind"] == "text-field"
                 and n["label"] == "fontSize" and n["value"] in ("多个值", "Multiple values")), None))
    use(field, "ui.type", text="18")
    wait("new draft", lambda: any(n["id"] == field["id"] and n["value"] == "18" for n in nodes()))
    use(field, "ui.key", key="Enter")

    def shared_size():
        current = snapshot(hud)
        if not current["dirty"]:
            return False
        for alias in ("hint", "enemy_value"):
            part = re.split(r"\n\s*- Id:", current["layout"].split("Id: " + alias, 1)[1], maxsplit=1)[0]
            if not re.search(r'fontSize:\s*["\x27]?18\b', part):
                return False
        return True

    wait("both labels use 18", shared_size)
    press("undo")
    wait("single undo restores each label", lambda: snapshot(hud)["layout"] == before["layout"])
    check(not snapshot(hud)["dirty"], "undo did not return to clean HUD")
    print("PASS: canvas Ctrl selection, 16 and 15 to 18, one-step undo", flush=True)

    path = "ui/showcase_actions.wui"
    send("asset.open", path=path)
    wait("action button", lambda: canvas("showcase_activate"))
    original = (root / path).read_bytes()
    # Two documents intentionally share the same alias and anchor. The second
    # depends on a temporarily unavailable component. Its old hit target must
    # disappear until the source becomes available again.
    source = original.decode("utf-8-sig")
    definition = source.replace("    Props:\n", "    Props:\n      componentDefinition: 1\n", 1)
    definition_key = uuid.uuid4().hex
    definition = re.sub(r"(?m)^DocumentKey: .*", "DocumentKey: " + definition_key, definition)
    component = "ui/workflow_source.wui"
    dependent = "ui/workflow_instance.wui"
    root_key = re.search(r"NodeKey: (\w+)", definition)[1]
    instance = re.sub(r"(?m)^DocumentKey: .*", "DocumentKey: " + uuid.uuid4().hex, source)
    instance = instance.replace(root_key, uuid.uuid4().hex)
    instance = (instance.split("    Props:", 1)[0] +
                f"    Props:\n      componentSource: {component}\n      componentKey: {definition_key}\n"
                f"      componentRoot: {root_key}\n    Anchor:" + source.split("    Anchor:", 1)[1])
    (root / dependent).write_text(instance, encoding="utf-8")
    old = canvas("showcase_activate")
    send("asset.open", path=dependent)
    error_id = widget("ui_designer.canvas.error")
    wait("missing source diagnostic", lambda: any(n["id"] == error_id and not n["interactive"] for n in nodes()))
    check(not canvas("showcase_activate"), "previous file still has a hit target")
    baseline = snapshot(dependent)
    x, y, w, h = old["rect"]
    for event, offset in (("press", 0), ("move", -90), ("release", -90)):
        send("ui.mouse." + event, button="left", window=old["window"], x=round(x + w / 2 + offset), y=round(y + h / 2))
    capture("unavailable-source")
    check(not snapshot(dependent)["dirty"] and baseline["layout"] == snapshot(dependent)["layout"], dependent)
    (root / component).write_text(definition, encoding="utf-8")
    wait("recovered source preview", lambda: canvas("showcase_activate"), 12)
    check(not any(n["id"] == error_id for n in nodes()), "stale diagnostic after repair")
    check(not snapshot(dependent)["dirty"] and (root / path).read_bytes() == original, "cross-document write")
    send("asset.open", path=path)
    wait("original document", lambda: any(n["id"] == widget("ui_designer.status")
                                          and n["path"] == path and n["value"].startswith(Path(path).name + "  ")
                                          for n in nodes()))
    print("PASS: stale canvas blocked and component preview recovered", flush=True)
    mark = wait("keyframe diamond", lambda: next((n for n in nodes() if n["kind"] == "button"
                 and "fontSize =" in n["tooltip"]), None))
    use(mark)
    wait("font keyframe in shared draft", lambda: re.search(r"timeline\.[^\n]*\.fontSize", snapshot(path)["layout"]))
    capture("timeline")
    if find("jump.effects"):
        press("jump.effects")
    else:
        press("jump")
        use(wait("effects section in compact navigation", lambda: next((n for n in nodes()
                 if n["kind"] == "combo-option" and n["label"] in ("效果", "Effects")), None)))
    doc = snapshot(path)["layout"]
    owner = "ui.effects.editor." + re.search(r"DocumentKey: (\w+)", doc)[1] + "\n/" + re.search(r"NodeKey: (\w+)", doc)[1] + "/"

    def effect(key):
        return next((n for n in nodes() if n["id"] == widget(owner + key) and n["interactive"]), None)

    use(wait("effects section", lambda: effect("group")))
    use(wait("add material effect", lambda: effect("add")))
    wait("effect in real document", lambda: "uiFx.order" in snapshot(path)["layout"])
    capture("effects")
    check((root / path).read_bytes() == original, "UI editor implicitly saved a draft")
    press("undo")
    wait("effect removed, timeline preserved", lambda: snapshot(path)["layout"] == doc)
    press("redo")
    wait("effect restored", lambda: "uiFx.order" in snapshot(path)["layout"])
    press("save")
    wait("save authored effects", lambda: not snapshot(path)["dirty"] and (root / path).read_bytes() != original)
    saved = {path: snapshot(path)["layout"]}
    print("PASS: property keyframe, effect, history, explicit save", flush=True)

    existing = {p.name: p.read_bytes() for p in (root / "ui").iterdir() if p.is_file()}
    press("new")
    wait("explicit choice", lambda: find("new.menu.luau"))
    capture("templates")
    press("new.cancel")
    wait("cancel", lambda: not find("new.menu.luau"))
    check(existing == {p.name: p.read_bytes() for p in (root / "ui").iterdir() if p.is_file()}, "cancel wrote files")
    for key, suffix in (("new.menu.luau", ".ui.luau"), ("new.hud.wui", ".wui")):
        paths = set((root / "ui").iterdir())
        press("new")
        press(key)
        def committed():
            new = set((root / "ui").iterdir()) - paths
            # The atomic writer creates a sibling temporary file before the
            # final rename. Wait for publication and require full cleanup.
            return new if any(p.name.endswith(suffix) for p in new) and not any(
                p.name.endswith(".tmp") for p in new) else None

        created = wait("one committed layout", committed)
        pages = [p for p in created if p.name.endswith((".wui", ".ui.luau"))]
        check(len(pages) == 1 and pages[0].name.endswith(suffix), created)
        logical = pages[0].relative_to(root).as_posix()
        state = snapshot(logical)
        check(not state["dirty"] and state["documentKey"] and state["layout"], logical)
        saved[logical] = state["layout"]
    for name, data in existing.items():
        check((root / "ui" / name).read_bytes() == data, "create overwrote " + name)
    return saved


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    with editor(exe, project, out, "workflow") as send:
        try:
            saved = exercise(send, project, out)
        except Exception:
            (out / "failure.json").write_text(json.dumps(send("ui.tree"), ensure_ascii=False), encoding="utf-8")
            raise
    with editor(exe, project, out, "reload") as send:
        for path, layout in saved.items():
            state = send("ui.authoring.snapshot", path=path)
            check(not state["dirty"] and state["layout"] == layout, path)
    print("PASS: two new layouts, no overwrite, independent reload")


if __name__ == "__main__":
    main()
