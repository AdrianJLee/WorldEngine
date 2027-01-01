"""Exercise the Ember sprite field, tab-specific commands and native workspace menu."""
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

    def floating_tab():
        return wait("detached theme tab", lambda: next((n for n in tree() if n["window"] != "main"
                    and n["kind"] == "tab" and n["id"] == widget("float.tab." + panel)), None))

    def menu(owner):
        return [n for n in tree() if n["window"] == window and n["panel"] == owner and n["kind"] == "menu-item"]

    def key(node, name):
        send("ui.key", key=name, **{k: node[k] for k in ("window", "panel", "kind", "id")})

    def focused(item):
        return wait("menu focus " + item, lambda: next((n for n in menu(window)
                    if n["id"] == widget("workspace." + item) and n["focused"]), None))

    tab = floating_tab()
    window = tab["window"]
    click(tab, "right")
    after = need(tab["id"], window)["frame"]
    wait("right release presented", lambda: (n := find(tab["id"], window)) and n["frame"] >= after + 3)
    unexpected = [n for n in tree() if n["window"] == window and n["kind"] == "menu-item"]
    check(not unexpected, ("ordinary tab opened a redundant menu", unexpected))
    caption = need(widget("float.window.move"), window)
    click(caption, "right")
    tools = need(widget("workspace.list.tools"), window)
    actions = menu(window)
    expected = {widget("workspace." + k) for k in ("list.tools", "new-window", "list.merge", "restore", "exit")}
    check({a["id"] for a in actions} == expected and len(actions) == len(expected), actions)
    key(tools, "Down")
    key(focused("list.tools"), "Enter")
    back = need(widget("workspace.back"), window)
    choices = menu(window)
    check({a["id"] for a in choices} == {back["id"]} | {widget("workspace.tool." + tool)
          for tool in ("view", "content_browser", "properties", "hierarchy", "workspace_log")}, choices)
    key(focused("tool.view"), "Left")
    click(focused("list.tools"))
    key(focused("tool.view"), "Down")
    key(focused("tool.content_browser"), "Enter")
    browser = wait("new browser in this window", lambda: next((n["panel"] for n in tree()
                   if n["window"] == window and n["panel"].startswith("content_browser#")
                   and n["kind"] == "text-field"), None))

    def browser_targets():
        browser_tab = need(widget("tab." + browser), window)
        click(browser_tab, "right")
        target = need(widget("workspace.list.target"), window)
        specific = menu(browser)
        check([n["id"] for n in specific] == [target["id"]], specific)
        click(target)
        return need(widget("workspace.target.top:main"), window)

    target = browser_targets()
    check(target["value"] == "unchecked", target)
    click(target)
    wait("browser menu closed", lambda: not menu(browser))
    selected = browser_targets()
    check(selected["value"] == "checked", selected)
    key(selected, "Escape")
    wait("Escape closed destinations", lambda: not menu(browser))
    write_json(out / "floating-menu.json", dict(tab=tab, caption=caption, actions=actions, tools=choices,
                                                 browser=browser, target=target, selected=selected))
    send("ui.attach", panel=panel)
    wait("theme attached independently of browser", lambda: state(send, panel) == "attached")
    send("ui.detach", panel=panel)
    detached = floating_tab()
    close = need(detached["id"] ^ widget("dock.tab.close"), detached["window"])
    check(close["kind"] == "tab-close", close)
    click(close)
    wait("tab close button closed only the theme", lambda: state(send, panel) == "hidden")
    check(any(n["panel"] == browser and n["window"] == window for n in tree()), browser)
    print("PASS: window commands, per-browser destination and independent theme close", flush=True)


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
