"""Drive the native Window menu and standalone picker over an in-window float.

python -B tests/Ui/AssetPickerCategorySmoke.py --build build/x64-Debug --out build/picker-smoke
"""
import argparse
import json
from pathlib import Path

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


DOC = "ui/showcase_actions.wui"
LUAU = "ui/showcase_actions.ui.luau"
SEARCH = widget("modal.asset_picker.search")
TYPE = widget("modal.asset_picker.type")
CLEAR = widget("modal.asset_picker.clear")
MODE = widget("modal.asset_picker.mode")
# BrowserAssetFilterBit in EditorAssetTypes.h. Never derive IDs from translated captions.
BITS = {"all": 0, "level": 1, "model": 2, "material": 4, "texture": 8,
        "prefab": 32, "ui": 512, "script": 1024}
TABS = {name: widget("modal.asset_picker.tab") ^ bit for name, bit in BITS.items()}
SUFFIXES = {
    "level": (".wlevel",), "material": (".wmat",), "prefab": (".wprefab",),
    "model": (".wmodel", ".gltf", ".glb", ".fbx", ".obj"),
    "texture": (".wtex", ".png", ".jpg", ".jpeg", ".tga", ".bmp"),
    "ui": (".wui", ".ui.luau", ".wuitheme", ".wuipackage", ".ttf", ".otf"),
    "script": (".lua", ".luau"),
}


def item(path):
    return widget("modal.asset_picker.item") ^ widget(path)


def confirm(path):
    return widget("modal.asset_picker.confirm") ^ item(path)


def center(node):
    x, y, w, h = node["hitRect"]
    check(w > 0 and h > 0 and node["enabled"] and node["interactive"], ("unusable target", node))
    return round(x + w * .5), round(y + h * .5)


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def exercise(send, project, out, evidence):
    def tree():
        return [n for n in send("ui.tree") if n["visible"] and n["window"] == "main"]

    def find(nodes, key):
        target = widget(key) if isinstance(key, str) else key
        hits = [n for n in nodes if int(n["id"]) == target]
        check(len(hits) <= 1, ("ambiguous picker target", key, hits))
        return hits[0] if hits else None

    def need(key):
        return wait("visible target " + str(key), lambda: find(tree(), key), 15)

    def layout():
        data = send("ui.layout.get")
        return json.loads(data) if isinstance(data, str) else data

    def mouse(edge, point, button="left"):
        send("ui.mouse." + edge, window="main", x=point[0], y=point[1], button=button)

    def click(target, button="left"):
        node = target if isinstance(target, dict) else need(target)
        point = center(node)
        evidence["clicks"].append(dict(frame=node["frame"], id=node["id"], label=node["label"],
                                       point=point, generation=node["generation"], button=button))
        # No retries, sleeps or UI reads between these native input edges.
        for edge in ("move", "press", "release"):
            mouse(edge, point, button)

    def capture(name):
        path = out / "host" / (name + ".ppm")
        send("capture.screen", path=path.as_posix())
        wait("screen " + name, lambda: path.is_file() and path.stat().st_size > 1024, 15)
        write(out / (name + ".tree.json"), tree())

    def dock_tabs():
        for panel, previous in [("hierarchy", "view"), ("view", "hierarchy"),
                                ("memory", "content_browser"), ("content_browser", "memory")] * 2:
            click("tab." + panel)

            def active():
                nodes = tree()
                here, there = find(nodes, "tab." + panel), find(nodes, "tab." + previous)
                if not here or not there or here["value"] != "true" or there["value"] != "false":
                    return False
                if panel in ("view", "hierarchy"):
                    return bool(find(nodes, "viewport.surface")) == (panel == "view")
                return bool(find(nodes, "browser.more")) == (panel == "content_browser")

            wait("activated dock tab " + panel, active, 12)
            group = next(c for c in layout()["root"]["children"] if panel in c["panels"])
            check(group["panels"][group["active"]] == panel, ("wrong active document", group))
            evidence["dock"].append(panel)

    def menu(names):
        return next((n for n in tree() if n["kind"] == "menu-item" and n["label"] in names), None)

    def open_picker():
        click("menu.window")
        tools = ("Settings & Tools", "配置、插件与工具")
        entry = ("Asset Picker…", "资产选择器…")
        for _ in range(2):
            click("menu.window.workspace")
            wait("workspace submenu", lambda: find(tree(), "workspace.scene") and not menu(entry))
            click(wait("Settings & Tools", lambda: menu(tools)))
            leaf = wait("asset picker submenu", lambda: menu(entry) if not find(tree(), "workspace.scene") else None)
        click(leaf)
        wait("picker owns text input", lambda: (node := find(tree(), SEARCH)) and node["focused"], 15)
        check(not find(tree(), "menu.window.workspace"), "Window menu survived modal activation")
        wait("indexed assets", lambda: options(tree()), 25)

    def options(nodes):
        return [n for n in nodes if n["kind"] == "asset-option"]

    def expect(name, empty=False):
        def selected():
            nodes = tree()
            tab, combo = find(nodes, TABS[name]), find(nodes, TYPE)
            active = [n for n in nodes if int(n["id"]) in TABS.values() and n["value"] == "on"]
            if not tab or not combo or active != [tab] or combo["value"] != tab["label"]:
                return False
            rows = options(nodes)
            if bool(rows) == empty:
                return False
            return tab, [n["value"] for n in rows]

        tab, results = wait("category, type and results for " + name, selected, 15)
        if name != "all":
            for path in results:
                value = path.lower().split("#", 1)[0]
                check(value.endswith(SUFFIXES[name]) and not (name == "script" and value.endswith(".ui.luau")),
                      ("result in wrong category", name, path))
        evidence["categories"].append(dict(frame=tab["frame"], name=name, label=tab["label"], results=results))
        print("Category", name, len(results), results[:2], flush=True)
        return results

    def query(text):
        field = need(SEARCH)
        send("ui.type", **{k: field[k] for k in ("window", "panel", "kind", "id")}, text=text)
        wait("query " + text, lambda: (n := find(tree(), SEARCH)) and n["value"] == text and n["focused"])

    def choose(path):
        click(item(path))
        wait("selected " + path, lambda: (n := find(tree(), item(path))) and n["states"] == "selected"
             and (button := find(tree(), confirm(path))) and button["enabled"])

    wait("private dock layout", lambda: find(tree(), "tab.hierarchy") and find(tree(), "browser.more"), 30)
    dock_tabs()
    # Restoring a dockable panel folds it back into its tab group. Tear it
    # off through the same native mouse path a user takes, outside drop zones.
    origin = center(need("tab.properties"))
    mouse("move", origin)
    mouse("press", origin)
    try:
        mouse("move", (400, 16))
        wait("properties tab torn off", lambda: any(w["panel"] == "properties"
             for w in layout().get("floating", [])))
    finally:
        mouse("release", (400, 16))
    open_picker()
    expect("all")
    floating = next((w for w in layout().get("floating", []) if w["panel"] == "properties"), None)
    check(floating, "Missing the in-window float needed to reproduce modal hover blocking")
    fx, fy, fw, fh = floating["rect"]
    evidence["float"] = floating
    for key in TABS.values():
        x, y = center(need(key))
        check(fx <= x < fx + fw and fy <= y < fy + fh, ("category not over float", key, x, y, floating))

    # Moving off a press never selects either category. Check a new presented frame.
    start, end = center(need(TABS["ui"])), center(need(TABS["script"]))
    mouse("move", start)
    mouse("press", start)
    mouse("move", end)
    mouse("release", end)
    frame = need(SEARCH)["frame"]
    wait("post-cancellation frame", lambda: (n := find(tree(), SEARCH)) and int(n["frame"]) > int(frame))
    expect("all")

    for _ in range(2):
        for name in ("material", "ui", "script", "texture", "model", "level", "prefab", "all"):
            click(TABS[name])
            expect(name)
    capture("picker-categories")

    # The pop-up shares the same filter as the quick tabs and must dismiss on selection.
    material = need(TABS["material"])["label"]
    click(TYPE)
    option = wait("Material combo option", lambda: next((n for n in tree()
                  if n["kind"] == "combo-option" and n["label"] == material), None))
    click(option)
    expect("material")
    check(not any(n["kind"] == "combo-option" for n in tree()), "Type menu remained open")
    click(TABS["ui"])
    query("showcase_actions")
    wait("both layout formats", lambda: {DOC, LUAU}.issubset({n["value"] for n in options(tree())}), 15)
    choose(DOC)
    click(TABS["script"])
    expect("script", empty=True)
    check(not need(confirm(""))["enabled"], "Hidden layout can still be opened from Scripts")
    click(TABS["ui"])
    check({DOC, LUAU}.issubset(expect("ui")), "Search was lost when switching categories")
    before = need(item(DOC))["hitRect"][3]
    click(MODE)
    wait("grid/list geometry", lambda: (n := find(tree(), item(DOC))) and abs(n["hitRect"][3] - before) > 20)
    click(item(DOC), "right")
    star = item(DOC) ^ widget("star")
    wait("context menu", lambda: find(tree(), star) and find(tree(), item(DOC) ^ widget("preview")))
    capture("picker-context")
    click(star)
    favorite = item(DOC) ^ widget("asset.favorite")
    wait("favorite applied", lambda: (n := find(tree(), favorite)) and n["value"] == "on" and not find(tree(), star))
    click("modal.asset_picker.favorites")
    wait("only the starred layout", lambda: [n["value"] for n in options(tree())] == [DOC])
    click("modal.asset_picker.favorites")
    wait("ordinary results restored", lambda: find(tree(), item(LUAU)))
    click(favorite)
    wait("favorite removed", lambda: (n := find(tree(), favorite)) and n["value"] == "off")

    # Move a real file only inside the isolated copy. Confirm must reject its old
    # identity even if the background scan has not yet published the replacement.
    choose(DOC)
    asset = project / "assets" / DOC
    moved = asset.with_name("showcase_actions_renamed.wui")
    replacement = moved.relative_to(project / "assets").as_posix()
    check(asset.is_file() and not moved.exists(), (asset, moved))
    original = asset.read_bytes()
    point = center(need(confirm(DOC)))
    mouse("move", point)
    mouse("press", point)
    try:
        held = wait("Confirm captured the original selection", lambda:
                    (n if (n := find(tree(), confirm(DOC))) and n["focused"] and n["enabled"] else None))
        evidence["heldConfirm"] = held
        asset.rename(moved)
    finally:
        mouse("release", point)
    wait("rejected old confirmation", lambda: (n := find(tree(), confirm(""))) and not n["enabled"], 15)
    wait("refreshed index", lambda: find(tree(), item(replacement)) and not find(tree(), item(DOC)), 30)
    results = expect("ui")
    check(LUAU in results and replacement in results and DOC not in results, ("stale search", results))
    check(not need(confirm(""))["enabled"] and all(n["states"] != "selected" for n in options(tree())),
          "A new result inherited the previous selection")
    check(moved.read_bytes() == original and need(SEARCH)["value"] == "showcase_actions", "Draft or query lost")
    capture("picker-refreshed")
    click(CLEAR)
    wait("cleared search", lambda: (n := find(tree(), CLEAR)) and not n["enabled"])
    query("showcase_actions.ui.luau")
    wait("exact declarative layout", lambda: [n["value"] for n in options(tree())] == [LUAU])
    choose(LUAU)
    click(confirm(LUAU))
    wait("UI designer opened by the fresh selection", lambda: not find(tree(), SEARCH) and any(
        n["panel"] == "ui_designer" and n["kind"] == "canvas-node" and n["path"] == "showcase_activate"
        for n in tree()), 20)
    doc = send("ui.authoring.snapshot", path=LUAU)
    check(doc["path"] == LUAU and doc["nodes"] and not doc["dirty"], doc)
    evidence["opened"] = doc["path"]
    evidence["refreshed"] = replacement
    capture("picker-opened")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    project = project_copy(out)
    exe = stage(args.build.resolve(), out, "Editor")
    initial = out / "overlap.layout.json"
    write(initial, {"version": 2, "root": {"type": "split", "direction": "column", "ratio": .52, "children": [
        {"type": "tabs", "panels": ["view", "hierarchy", "properties"], "active": 0},
        {"type": "tabs", "panels": ["content_browser", "memory"], "active": 0}]}})
    evidence = {"project": str(project), "dock": [], "categories": [], "clicks": []}
    try:
        with editor(exe, project, out, "picker", restore_layout=initial) as send:
            evidence["pid"] = send.pid
            exercise(send, project, out, evidence)
            evidence["operations"] = send("ops.tail", count=512).splitlines()
    finally:
        write(out / "picker-results.json", evidence)
    print("PASS: dock tabs, Window submenus, modal over float, category results, search and stale confirmation")


if __name__ == "__main__":
    main()
