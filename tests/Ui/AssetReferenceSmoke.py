"""Exercise the designer's actual atlas picker, preview, history and saved document.

python -B tests/Ui/AssetReferenceSmoke.py --build build/x64-Debug --out build/asset-reference-smoke
"""
import argparse
import json
from pathlib import Path
import re
import shutil

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


PANEL = "ui_designer"
DOCUMENT = "ui/showcase_actions.wui"
BUTTON = "showcase_activate"
ATLAS = "textures/characters/dungeon_atlas.watlas"


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def atlas_info(path):
    text = path.read_text(encoding="utf-8-sig")
    dimensions = [int(re.search(r"(?m)^" + key + r":\s*(\d+)", text)[1]) for key in ("Width", "Height")]
    parts = re.findall(r'(?m)^\s*-\s*Name:\s*["\x27]?(\w+)["\x27]?\s*\n\s*Rect:\s*\[([^\]]+)\]', text)
    check(len(parts) > 6, "Need a sprite outside the old six-item shortcut list")
    name, rectangle = parts[-1]
    return name, dimensions, [int(v) for v in rectangle.split(",")]


def props(layout):
    # Inspect the selected node only. A match elsewhere in the document is not a binding.
    node = re.split(r"(?m)^\s*-\s*Id:", layout.split("Id: " + BUTTON, 1)[1], maxsplit=1)[0]
    return dict(re.findall(r'(?m)^\s*(skin|sprite|texture|atlas):\s*["\x27]?([^"\x27\s]+)', node))


def exercise(send, project, out, saved=None):
    asset = project / "assets" / DOCUMENT
    original = asset.read_bytes()
    sprite, (width, height), (sx, sy, sw, sh) = atlas_info(project / "assets" / ATLAS)
    choice = ATLAS + "#" + sprite
    expected = {"skin": ATLAS, "sprite": sprite}

    def snapshot():
        return send("ui.authoring.snapshot", path=DOCUMENT)

    def nodes():
        return [n for n in send("ui.tree") if n["panel"] == PANEL and n["visible"]]

    def node(key, tree=None):
        return next((n for n in (tree if tree is not None else nodes()) if n["id"] == key), None)

    def use(n, command="ui.invoke", **kwargs):
        check(n and n["interactive"] and n["enabled"], ("inactive target", n))
        send(command, id=n["id"], kind=n["kind"], panel=PANEL, window=n["window"], **kwargs)

    def required(key, description):
        return wait(description, lambda: node(key), 15)

    def press(key, description):
        use(wait(description, lambda: (n if (n := node(key)) and n["enabled"] else None), 12))

    def capture(name):
        target = out / "host" / (name + ".ppm")
        if window == "main":
            send("capture.screen", path=target.as_posix())
        else:
            send("capture.float", panel=PANEL, path=target.as_posix())
        wait(name, lambda: target.exists() and target.stat().st_size > 1024, 15)
        write_json(out / (name + ".json"), {"tree": nodes(), "document": snapshot()})
        print("Captured", name, flush=True)

    send("asset.open", path=DOCUMENT)
    canvas = wait("real showcase button", lambda: next((n for n in nodes()
                  if n["kind"] == "canvas-node" and n["path"] == BUTTON), None), 30)
    window = canvas["window"]
    if canvas["states"] != "selected":
        use(canvas)
    wait("selected button", lambda: any(n["kind"] == "canvas-node" and n["path"] == BUTTON
         and n["states"] == "selected" for n in nodes()))
    before = snapshot()
    check(before["primary"] and not before["dirty"] and not before["conflicts"], before)
    stem = "ui_designer.artwork." + before["documentKey"] + "\n" + before["primary"]
    field, row = widget(stem), widget(stem + ".row")
    if not node(field):
        button = node(widget("ui_designer.jump.properties"))
        if button:
            use(button)
        else:
            press(widget("ui_designer.jump"), "property section picker")
            use(wait("properties section", lambda: next((n for n in nodes() if n["kind"] == "combo-option"
                     and n["label"] in ("属性", "Properties")), None)))
    current = required(field, "artwork reference")
    check(current["kind"] == "asset-reference", current)
    initial = (current["value"], required(row, "artwork row")["value"])

    def part(tag):
        return field ^ widget(tag)

    def bound(values):
        tree = nodes()
        reference, parent = node(field, tree), node(row, tree)
        return reference and parent and (reference["value"], parent["value"]) == values

    def unchanged():
        current_doc = snapshot()
        for key in ("layout", "revision", "dirty", "canUndo", "canRedo", "primary"):
            check(current_doc[key] == before[key], ("preview or cancel changed " + key, current_doc))
        check(asset.read_bytes() == original, "preview wrote to disk")

    if saved is not None:
        check(before["layout"] == saved and props(before["layout"]) == expected, "independent reload changed layout")
        wait("reloaded field and sprite row", lambda: bound((ATLAS, choice)))
        capture("reloaded")
        return

    check(not props(before["layout"]), "expected an unbound template button")
    capture("initial")
    press(field, "open asset field")
    required(part("asset.search"), "asset search")
    if required(part("list"), "list mode")["value"] != "on":
        press(part("list"), "switch to list")
    wait("active list", lambda: (n := node(part("list"))) and n["value"] == "on")
    first = wait("indexed list items", lambda: next((n for n in nodes() if n["kind"] == "asset-option"), None), 30)
    capture("list")
    press(part("grid"), "thumbnail mode")
    wait("active thumbnails", lambda: (n := node(part("grid"))) and n["value"] == "on")

    def search():
        use(required(part("asset.search"), "search input"), "ui.type", text=sprite)
        wait("entered sprite name", lambda: (n := node(part("asset.search"))) and n["value"] == sprite)
        result = wait("matching atlas sprite", lambda: next((n for n in nodes() if n["kind"] == "asset-option"
                      and n["value"] == choice and n["label"] == sprite), None), 30)
        check(result["rect"][3] > first["rect"][3], ("grid did not enlarge assets", result))
        return result

    candidate = search()
    capture("grid-search")
    # The secondary action has its own input target. Exercise real right-button routing.
    x, y, w, h = candidate["rect"]
    for event in ("press", "release"):
        send("ui.mouse." + event, window=window, x=round(x + w / 2), y=round(y + h / 2), button="right")
    required(part("inspect"), "candidate context menu")
    capture("candidate-menu")
    press(part("inspect"), "preview candidate")
    inspection = part("inspection")
    info, detail = inspection ^ widget("image.info"), inspection ^ widget("image.sprite")
    summary = required(info, "decoded source image")["label"]
    part_info = required(detail, "selected sprite bounds")["label"]
    check(f"{width} × {height} px" in summary and sprite in part_info
          and f"({sx}, {sy})  {sw} × {sh} px" in part_info, (summary, part_info))

    def zoom():
        n = node(info)
        match = n and re.search(r"(\d+(?:\.\d+)?)%", n["label"])
        return float(match[1]) if match else 0

    start_zoom = wait("initial zoom", zoom)
    press(inspection ^ widget("image.plus"), "zoom in")
    wait("preview zoom doubles", lambda: abs(zoom() - 2 * start_zoom) < .21)
    capture("zoom")
    unchanged()
    press(part("back"), "return to results")
    wait("restore search", lambda: (n := node(part("asset.search"))) and n["value"] == sprite)
    press(part("cancel"), "cancel picker")
    wait("picker closed", lambda: not node(part("asset.search")) and bound(initial))
    unchanged()
    capture("cancelled")

    press(field, "reopen asset field")
    candidate = search()
    use(candidate)
    wait("one draft edit", lambda: (doc := snapshot())["dirty"] and doc["canUndo"] and props(doc["layout"]) == expected)
    wait("both artwork values", lambda: bound((ATLAS, choice)))
    changed = snapshot()["layout"]
    capture("chosen")
    press(widget("ui_designer.undo"), "undo artwork")
    wait("one undo restores both values", lambda: (doc := snapshot())["layout"] == before["layout"]
         and not doc["dirty"] and doc["canRedo"] and bound(initial))
    capture("undone")
    press(widget("ui_designer.redo"), "redo artwork")
    wait("redo restores both values", lambda: snapshot()["layout"] == changed and bound((ATLAS, choice)))
    check(asset.read_bytes() == original, "selection or history implicitly saved the draft")
    capture("redone")
    press(widget("ui_designer.save"), "save document")
    wait("explicit save", lambda: not snapshot()["dirty"] and asset.exists() and asset.read_bytes() != original)
    check(props(asset.read_text(encoding="utf-8-sig")) == expected, "saved skin and sprite differ from the UI")
    capture("saved")
    return changed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--width", type=int, default=1920)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    game = project / "build/x64-Debug/bin/Debug/Game/Debug/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    with editor(exe, project, out, "picker", width=args.width) as send:
        saved = exercise(send, project, out)
    with editor(exe, project, out, "reload", width=args.width) as send:
        exercise(send, project, out, saved)
    print("PASS: atlas grid, search, candidate preview, cancel, one-step undo/redo, save and independent reload")


if __name__ == "__main__":
    main()
