"""Check the pixels and input of the state dropdown in main and detached windows."""
import argparse
import re
import shutil
from pathlib import Path

from AssetPreviewSmoke import crop, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


PANEL = "ui_designer"
DOC = "ui/showcase_actions.wui"
STATE = widget("ui_designer.props.state.field")
STATE_DOC = widget("ui_designer.props.state.doc")


def exercise(send, out, project, floating):
    source = project / "assets" / DOC
    original = source.read_bytes()

    def tree():
        return [n for n in send("ui.tree") if n["visible"] and
                (n["panel"] == PANEL or n["kind"] == "combo-option")]

    def find(nodes, key):
        return next((n for n in nodes if n["id"] == key), None)

    def button():
        return next((n for n in tree() if n["kind"] == "canvas-node"
                     and n["path"] == "showcase_activate"), None)

    send("asset.open", path=DOC)
    canvas = wait("showcase button", button, 30)
    if floating:
        send("ui.detach", panel=PANEL)
        canvas = wait("floating designer", lambda: (n if (n := button()) and
                      n["window"].startswith("float:") else None), 12)
    window = canvas["window"]
    check(floating or window == "main", window)
    if canvas["states"] != "selected":
        send("ui.invoke", id=canvas["id"], kind=canvas["kind"], panel=PANEL, window=window)
    wait("state field", lambda: find(tree(), STATE))
    before = send("ui.authoring.snapshot", path=DOC)

    def mouse(events, x, y):
        args = dict(window=window, x=round(x), y=round(y), button="left")
        if floating:
            args["title"] = "UI 设计器"
        for event in events:
            send("ui.mouse." + event, **args)
        for _ in range(3):
            send("ui.tree")

    def capture(label):
        path = out / "host" / (label + ".ppm")
        if floating:
            send("capture.float", panel=PANEL, path=path.as_posix())
        else:
            send("capture.screen", path=path.as_posix())
        return wait(label, lambda: ppm(path), 15), tree()

    mouse(["move"], 80, 120)
    closed, initial = capture("closed")
    x, y, w, h = find(initial, STATE)["hitRect"]
    mouse(["press", "release"], x + w - 10, y + h / 2)
    triggered, on_click = capture("triggered")
    mouse(["move"], 80, 120)
    opened, expanded = capture("open")

    def options(nodes):
        return [n for n in nodes if n["kind"] == "combo-option" and n["window"] == window]

    rows = options(expanded)
    check(len(rows) == len(options(on_click)) == 6 and all(n["interactive"] for n in rows), rows)
    evidence = {"window": window, "pid": send.pid, "rows": []}
    for row in rows:
        # The old bug emitted clickable nodes but no glyphs. Count newly bright
        # pixels inside each row, both immediately and after leaving the trigger.
        old = b"".join(crop(closed, row["rect"], 1))
        counts = []
        for frame in (triggered, opened):
            new = b"".join(crop(frame, row["rect"], 1))
            counts.append(sum(max(new[i:i+3]) > 142 and max(new[i:i+3]) - max(old[i:i+3]) > 42
                              for i in range(0, len(new), 3)))
        evidence["rows"].append(dict(label=row["label"], rect=row["rect"], newInk=counts))
        check(min(counts) >= 8, ("invisible option", row["label"], counts))

    hover = next(n for n in rows if n["label"].casefold() in ("hover", "悬停"))
    x, y, w, h = hover["hitRect"]
    mouse(["move"], x + w / 2, y + h / 2)
    highlighted, _ = capture("hover")
    evidence["highlightPixels"] = pixel_changes(crop(opened, hover["rect"]), crop(highlighted, hover["rect"]))
    check(evidence["highlightPixels"] > 0, "missing hover highlight")
    mouse(["press", "release"], x + w / 2, y + h / 2)
    _, selected = capture("selected")
    check(not options(selected) and find(selected, STATE)["value"] == hover["label"], "selection failed")
    for nodes, state in ((initial, "default"), (selected, "hover")):
        check(find(nodes, STATE_DOC)["value"] == state, state)
        colors = dict(re.findall(r'(?m)^\s*((?:bg|border|text)\.' + state + r'):\s*["\x27]?(#[0-9a-fA-F]+)',
                                 original.decode("utf-8-sig")))
        shown = {n["label"]: n["value"] for n in nodes if n["kind"] == "label" and n["label"] in colors}
        check(len(colors) == 3 and shown == colors, (state, colors, shown))
        evidence[state] = shown
    after = send("ui.authoring.snapshot", path=DOC)
    for key in ("layout", "revision", "dirty", "canUndo", "canRedo"):
        check(before[key] == after[key], "preview changed " + key)
    check(not after["dirty"] and original == source.read_bytes(), "preview modified document")
    write(out / "result.json", evidence)
    print("PASS", window, "six painted rows, hover, selection, unchanged history and file")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    for name, width, floating in (("main", 1920, False), ("narrow", 1280, False), ("float", 1920, True)):
        out = args.out.resolve() / name
        out.mkdir(parents=True, exist_ok=False)
        exe = stage(args.build.resolve(), out, "Editor")
        project = project_copy(out)
        game = project / "build/x64-Debug/bin/Debug/Game/Debug/Game.dll"
        game.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(exe.parent / "bin/Game.dll", game)
        layout = None
        if floating:
            layout = out / "initial.layout.json"
            write(layout, {"version": 2, "root": {"type": "tabs", "panels": [
                "view", "content_browser", "properties", "hierarchy"], "active": 0},
                "float_memory": [{"panel": PANEL, "rect": [60, 60, 1100, 880]}]})
        with editor(exe, project, out, name, width=width, restore_layout=layout) as send:
            exercise(send, out, project, floating)


if __name__ == "__main__":
    main()
