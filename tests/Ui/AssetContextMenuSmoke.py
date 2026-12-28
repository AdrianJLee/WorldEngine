"""Exercise the Ember sprite field menu and a detached title bar in a real Editor."""
import argparse
from pathlib import Path

from AssetReferenceSmoke import DOCUMENT, BUTTON, PANEL, write_json
from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget
from EditorWindowLifecycleSmoke import state

ATLAS = "engine/ui/themes/Ember.watlas"
SPRITE = ATLAS + "#button"


def exercise(send, project, out, original):
    def tree():
        return [n for n in send("ui.tree") if n["visible"]]

    def find(key, window="main"):
        return next((n for n in tree() if n["id"] == key and n["window"] == window), None)

    def need(key, window="main"):
        return wait(f"{key} in {window}", lambda: find(key, window), 12)

    def click(node, button="left"):
        x, y, w, h = node["hitRect"]
        check(w > 0 and h > 0 and node["enabled"] and node["interactive"], node)
        for action in ("move", "press", "release"):
            send("ui.mouse." + action, window=node["window"], button=button,
                 x=round(x + w / 2), y=round(y + h / 2))

    def capture(name):
        path = out / "host" / (name + ".ppm")
        send("capture.screen", path=path.as_posix())
        wait(name, lambda: path.exists() and path.stat().st_size > 1024)
        write_json(out / (name + ".json"), tree())

    send("asset.open", path=DOCUMENT)
    canvas = wait("actual button", lambda: next((n for n in tree() if n["panel"] == PANEL
                  and n["kind"] == "canvas-node" and n["path"] == BUTTON), None), 20)
    if canvas["states"] != "selected":
        click(canvas)
    snapshot = lambda: send("ui.authoring.snapshot", path=DOCUMENT)
    doc = wait("selection", lambda: (d if (d := snapshot())["primary"] else None))
    field = widget("ui_designer.artwork." + doc["documentKey"] + "\n" + doc["primary"])
    part = lambda name: field ^ widget(name)
    if not find(field):
        jump = find(widget("ui_designer.jump.properties"))
        if not jump:
            click(need(widget("ui_designer.jump")))
            jump = wait("property section", lambda: next((n for n in tree()
                        if n["kind"] == "combo-option" and n["label"] in ("属性", "Properties")), None))
        click(jump)
    check(need(field)["value"] == ATLAS, need(field))
    click(need(field), "right")
    title = need(part("menu.title"))
    check(title["label"] == "button · Ember" and ATLAS in title["value"], title)
    rows = [need(part(tag)) for tag in ("open", "inspect", "reveal", "favorite", "copy", "paste", "edit", "clear")]
    for a, b in zip(rows, rows[1:]):
        x, y, w, h = a["hitRect"]
        check(w > 0 and h > 0 and y + h <= b["hitRect"][1] + .01, (a, b))
    capture("ember")
    click(rows[3])
    wait("menu closed after starring sprite", lambda: not find(part("menu.title")))
    click(need(field))
    click(need(part("favorites")))
    sprite = wait("sprite in favorites", lambda: next((n for n in tree()
                  if n["kind"] == "asset-option" and n["value"] == SPRITE), None))
    check(sprite["label"] == "button", sprite)
    capture("sprite-favorite")
    click(need(part("cancel")))
    wait("picker closed", lambda: not find(part("asset.search")))
    check(not snapshot()["dirty"] and (project / "assets" / DOCUMENT).read_bytes() == original,
          "favorite or context action modified the layout")
    print("PASS: literal title, eight commands, sprite favorite, unchanged layout", flush=True)

    panel = "ui_theme:engine/ui/themes/Ember.wuitheme"
    send("ui.detach", panel=panel)
    wait("independent window", lambda: state(send, panel) == "floating")
    window = "float:" + panel
    tab = need(widget("float.tab." + panel), window)
    click(tab, "right")
    dock = need(widget("float.window.menu.dock"), window)
    close = need(widget("float.window.menu.close"), window)
    check(dock["panel"] == close["panel"] == panel, (dock, close))
    write_json(out / "floating-menu.json", [tab, dock, close])
    click(dock)
    wait("title menu attached the window", lambda: state(send, panel) == "attached")
    send("ui.detach", panel=panel)
    click(need(widget("float.tab." + panel), window), "right")
    click(need(widget("float.window.menu.close"), window))
    wait("title menu closed the window", lambda: state(send, panel) == "hidden")
    print("PASS: detached tab menu, attach, detach and close", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--scale", type=float, default=1.5)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    project = project_copy(out)
    exe = stage(args.build.resolve(), out, "Editor")
    asset = project / "assets" / DOCUMENT
    text = asset.read_text(encoding="utf-8-sig")
    check(text.count("    Props:") == 1, "unexpected example document schema")
    asset.write_text(text.replace("    Props:", "    Props:\n      skin: " + ATLAS + "\n      sprite: button"),
                     encoding="utf-8")
    with editor(exe, project, out, "context", ui_scale=args.scale) as send:
        exercise(send, project, out, asset.read_bytes())


if __name__ == "__main__":
    main()
