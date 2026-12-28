"""Drag the real showcase switch on both designer canvases and reload the saved project."""
import argparse
import json
import math
from pathlib import Path
import re

from ContentBrowserMenuSmoke import check, editor, wait, widget
from GameUiSmoke import project_copy, stage


PATHS = ("ui/showcase_actions.wui", "ui/showcase_actions.ui.luau")
OFFSET = re.compile(r"(?m)^\s*Offset:\s*(\[[^\n\]]+\])")


def controls(send, path):
    # The two files intentionally share both the logical button alias and its
    # canvas widget ID. Only use nodes from the frame showing this exact file.
    nodes = [n for n in send("ui.tree") if n["panel"] == "ui_designer" and n["visible"]]
    if not any(n["id"] == widget("ui_designer.status") and n["path"] == path
               and n["value"].startswith(Path(path).name + "  ") for n in nodes):
        return []
    return nodes


def canvas(send, path):
    return next((n for n in controls(send, path) if n["kind"] == "canvas-node" and
                 n["path"] == "showcase_activate" and n["enabled"] and n["interactive"]), None)


def press(send, path, action):
    key = widget("ui_designer." + action)
    node = wait(action, lambda: next((n for n in controls(send, path) if n["id"] == key and
                                     n["enabled"] and n["interactive"]), None))
    send("ui.invoke", window=node["window"], panel=node["panel"], kind=node["kind"], id=node["id"])


def center(rect):
    x, y, w, h = rect
    return x + w / 2, y + h / 2


def outside(point, rect):
    x, y, w, h = rect
    return not (x <= point[0] < x + w and y <= point[1] < y + h)


def same_rect(a, b):
    return all(math.isclose(x, y, abs_tol=.1) for x, y in zip(a, b))


def open_page(send, path):
    send("asset.open", path=path)
    return wait("showcase canvas " + path, lambda: canvas(send, path), 20)


def drag(send, path, node):
    start = center(node["rect"])
    check(not outside(start, node["hitRect"]), node)
    width, height = node["rect"][2:]
    # Work in actual client coordinates, keeping clear of corner/edge handles.
    end = start[0] - 1.25 * width, start[1] + 2 * height

    def mouse(event, fraction):
        x, y = (round(a + (b - a) * fraction) for a, b in zip(start, end))
        send("ui.mouse." + event, window=node["window"], button="left", x=x, y=y)

    mouse("press", 0)
    try:
        for fraction in (.25, .5, .75, 1):
            mouse("move", fraction)
    finally:
        mouse("release", 1)
    return wait("button left its original center", lambda: (
        n if (n := canvas(send, path)) and outside(start, n["rect"]) and
        outside(center(n["rect"]), node["rect"]) and not outside(end, n["hitRect"]) else None))


def move(send, project, path):
    file = project / "assets" / path
    original_bytes = file.read_bytes()
    initial = open_page(send, path)

    def snapshot():
        return send("ui.authoring.snapshot", path=path)

    before = snapshot()
    check(not before["dirty"] and not before["conflicts"] and len(before["nodes"]) == 1 and
          before["nodes"][0]["id"] == "showcase_activate" and "ShowcaseActivateSwitch" in before["layout"], before)
    moved = drag(send, path, initial)
    after = wait("drag committed to shared draft", lambda: d if (d := snapshot())["dirty"] else None)
    check(after["canUndo"] and not after["conflicts"] and after["documentKey"] == before["documentKey"], after)
    check(OFFSET.sub("", before["layout"]) == OFFSET.sub("", after["layout"]),
          "Moving the button changed a field other than its anchor offset")
    old_offset, new_offset = (json.loads(OFFSET.search(doc["layout"])[1]) for doc in (before, after))
    check(new_offset[0] < old_offset[0] and new_offset[1] > old_offset[1], (old_offset, new_offset))
    check(same_rect(initial["rect"][2:], moved["rect"][2:]), "Resized instead of moving")
    check(file.read_bytes() == original_bytes, "Drag implicitly saved the layout")

    def restored(expected, dirty, geometry):
        doc = snapshot()
        current = canvas(send, path)
        return (doc if current and doc["layout"] == expected["layout"] and doc["dirty"] == dirty and
                not doc["conflicts"] and same_rect(current["rect"], geometry["rect"]) else None)

    press(send, path, "undo")
    undo = wait("one undo restores original document and canvas", lambda: restored(before, False, initial))
    check(undo["canRedo"], undo)
    press(send, path, "redo")
    redo = wait("one redo restores moved document and canvas", lambda: restored(after, True, moved))
    check(file.read_bytes() == original_bytes, "History navigation wrote the source")
    press(send, path, "save")
    saved = wait("explicit save", lambda: restored(after, False, moved) if file.read_bytes() != original_bytes else None)
    if path.endswith(".luau"):
        comments = [line for line in original_bytes.splitlines() if line.lstrip().startswith(b"--")]
        check(comments and all(line in file.read_bytes() for line in comments), "Lost an authored Luau comment")
    print("Saved", file, "offset", old_offset, "->", new_offset, flush=True)
    return {"original": initial, "moved": moved, "originalOffset": old_offset, "savedOffset": new_offset,
            "revisions": [d["revision"] for d in (before, after, undo, redo, saved)], "layout": saved["layout"]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    evidence = {}
    try:
        with editor(exe, project, out, "designer") as send:
            try:
                for path in PATHS:
                    evidence[path] = move(send, project, path)
            except Exception:
                evidence["failureTree"] = send("ui.tree")
                evidence["failureOps"] = send("ops.tail", count=80)
                raise
        with editor(exe, project, out, "reload") as send:
            for path in PATHS:
                restored = open_page(send, path)
                doc = send("ui.authoring.snapshot", path=path)
                prior = evidence[path]
                prior["reloaded"] = restored
                check(not doc["dirty"] and not doc["conflicts"] and doc["layout"] == prior["layout"], path)
                check(same_rect(restored["rect"], prior["moved"]["rect"]) and
                      outside(center(prior["original"]["rect"]), restored["hitRect"]), restored)
    finally:
        (out / "move.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: both showcase buttons moved, one-step undo/redo, explicit save and independent reload")


if __name__ == "__main__":
    main()
