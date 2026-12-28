"""Verify browser and Inspector favorites in two hidden native Editor processes.

python -B tests/Ui/AssetFavoritesSmoke.py --build build/x64-Debug --out build/favorites-smoke
"""
import argparse
import json
import math
from pathlib import Path
import re
import shutil
from statistics import median
import time

from AssetPreviewSmoke import CASES, crop, loaded, ppm, write
from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


LEVEL, UUID, COMPONENT, PROP, ORIGINAL = CASES["material"]
FOLDER = str(Path(ORIGINAL).parent)
RENAMED = FOLDER + "/favorite_gold_mirror.wmat"
SECOND = FOLDER + "/pbr_chrome_rough.wmat"
REPLACEMENT = FOLDER + "/pbr_ceramic_white.wmat"
GROUP = "Showcase metals"
FIELD = widget(f"World::{COMPONENT}/{len(PROP)}/{PROP}")
BAR = "browser.favorites."
MARK = "browser.favorite-mark."
ENTRY = BAR + "entry."
MENU = BAR + "menu."
LABEL = "favorites"


def part(name):
    return FIELD ^ widget(name)


def center(rect):
    x, y, w, h = rect
    return round(x + w / 2), round(y + h / 2)


def check_star(image, rect):
    # This smoke runs at UI scale 1. Preserve the subpixel center of grid cells.
    x, y, w, h = rect
    radius = w / 2
    samples = []
    for j, row in enumerate(crop(image, rect, margin=0)):
        for i in range(0, len(row), 3):
            dx, dy = round(x) + i // 3 + .5 - x - w / 2, round(y) + j + .5 - y - h / 2
            samples.append((math.hypot(dx, dy), math.atan2(dx, -dy), row[i:i+3]))

    # Measure contrast against the local background, including on a selected row.
    corners = [rgb for r, _, rgb in samples if r > radius]
    background = [median(channel) for channel in zip(*corners)]
    contrast = median(math.dist(rgb, background) for r, _, rgb in samples if r < radius / 3)
    check(contrast > 24, ("favorite star has no visible center", rect, contrast))

    # Only the five tips should extend well beyond the core. Count whole sectors
    # instead of matching individual edge pixels or the exact color of the theme.
    sectors = [0] * 10
    for r, angle, rgb in samples:
        if .55 * radius <= r <= radius and math.dist(rgb, background) > contrast / 2:
            sectors[round(angle * 5 / math.pi) % 10] += 1
    tips, gaps = sectors[::2], sectors[1::2]
    check(min(tips) > 0 and sum(tips) >= max(9, 2 * sum(gaps) + 4),
          ("expected five star tips with recessed gaps", rect, sectors))


class Session:
    def __init__(self, send, project, out):
        self.send = send
        self.assets = project / "assets"
        self.out = out
        self.workspace = out / (LABEL + ".layout.json.workspaces")
        self.source = self.assets / "levels" / LEVEL / "entities" / (UUID + ".entity")
        self.original = self.source.read_bytes()
        self.handle = None

    def tree(self):
        return [n for n in self.send("ui.tree") if n["window"] == "main" and n["visible"]]

    def find(self, key, **attrs):
        identity = widget(key) if isinstance(key, str) else key
        return next((n for n in self.tree() if int(n["id"]) == identity and
                     all(n.get(k) == v for k, v in attrs.items())), None)

    def need(self, key, **attrs):
        return wait(f"{key} {attrs}", lambda: self.find(key, **attrs), 20)

    def absent(self, key):
        wait(f"{key} dismissed", lambda: not self.find(key), 10)

    def point(self, key):
        n = self.need(key, enabled=True, interactive=True)
        x, y, w, h = n["hitRect"]
        check(w > 1 and h > 1, ("clipped target", key, n))
        return center(n["hitRect"])

    def mouse(self, event, point, button="left"):
        self.send("ui.mouse." + event, window="main", button=button, x=point[0], y=point[1])
        time.sleep(.06)

    def click(self, key, button="left"):
        self.click_at(self.point(key), button)

    def click_at(self, point, button="left"):
        for event in ("move", "press", "release"):
            self.mouse(event, point, button)

    def mark(self, key, view="grid"):
        badge = self.need(MARK + view + "." + key, kind="badge", value=key, states="favorite", interactive=False)
        self.absent("browser.star." + view + "." + key)
        x, y, w, h = badge["rect"]
        check(w == h == 12, ("favorite star size", badge))
        owner = ("browser.tree." if view == "tree" else "browser.slice.") + key
        left, top, width, height = self.need(owner)["rect"]
        if view == "tree":
            # Tree item labels stop before the gutter. Root rows span the sidebar.
            left, _, width, _ = self.need("browser.root.content")["rect"]
        check(0 <= left + width - x - w <= 8, ("star at trailing edge", view, badge))
        if view == "grid":
            check(0 <= y - top <= 8, ("star in upper right corner", badge))
        else:
            check(abs(y + h / 2 - top - height / 2) <= 1, ("star centered on row", view, badge))
        return badge["rect"]

    def drag(self, source, destination, after=False):
        start = self.point(source)
        node = self.need(destination, enabled=True, interactive=True)
        x, y, w, h = node["hitRect"]
        target = (round(x + w / 2), round(y + h * (.75 if after else .25)))
        self.mouse("move", start)
        self.mouse("press", start)
        try:
            self.mouse("move", (start[0] + 12, start[1]))
            self.mouse("move", target)
        finally:
            self.mouse("release", target)

    def target(self, key):
        n = self.need(key, kind="text-field", enabled=True)
        return {attr: n[attr] for attr in ("id", "panel", "window", "kind")}

    def text(self, key, value, replace=False):
        target = self.target(key)
        if replace:
            before = self.need(key, focused=True)["value"]
            self.send("ui.key", **target, key="A", ctrl=1)
            self.need(key, focused=True)
            self.send("ui.key", **target, key="Backspace")
            # The empty buffer can expose a placeholder or a validation message.
            wait(f"clear {key}", lambda: (n := self.find(key, focused=True)) and n["value"] != before)
        self.send("ui.type", **target, text=value)
        self.need(key, value=value, focused=True)

    def store(self):
        paths = list(self.workspace.rglob("asset-favorites.json"))
        check(len(paths) == 1, ("expected one isolated favorites store", paths))
        doc = json.loads(paths[0].read_text(encoding="utf-8-sig"))
        check(doc["version"] == 1, doc)
        return doc

    def entries(self, expected):
        doc = self.store()
        rows = {e["key"]: (e["group"], e["folder"]) for e in doc["entries"]}
        check(len(rows) == len(doc["entries"]) and rows == expected, (expected, doc))
        return doc

    def capture(self, label, *stars):
        path = self.out / "host" / (label + ".ppm")
        self.send("capture.screen", path=path.as_posix())
        image = wait(label + " complete capture", lambda: ppm(path), 15)
        write(self.out / (label + ".json"), dict(pid=self.send.pid, tree=self.tree(), store=self.store(),
              component=self.component() if self.handle is not None else None, pixels=image[:2]))
        for rect in stars:
            check_star(image, rect)
        print("Captured", label, flush=True)

    def component(self):
        return loaded(self.send("scene.get", handle=self.handle, component=COMPONENT, property=PROP))["component"]

    def inspect(self):
        raw = self.original.decode("utf-8-sig")
        tag = re.search(r"(?m)^    Tag: (.+)$", raw)[1].strip().strip('"')
        check(UUID in raw and "World::" + COMPONENT + ":" in raw, self.source)
        entities = wait("real material owner", lambda: [e for e in loaded(self.send("scene.list"))
                        if e["name"] == tag], 35)
        check(len(entities) == 1, entities)
        self.handle = entities[0]["handle"]
        self.send("scene.select", handle=self.handle)
        self.send("ui.open", panel="properties")
        wait("Inspector entity selection", lambda: any(e["handle"] == self.handle and e["selected"]
             for e in loaded(self.send("scene.list"))), 15)
        section = "properties.section." + COMPONENT
        if self.need(section)["value"] == "closed":
            self.click(section)
        before = self.component()
        check(before["field"] == PROP and before["value"] not in (ORIGINAL, RENAMED, SECOND), before)
        self.need(FIELD, kind="asset-reference", value=before["value"])
        return before

    def unchanged(self, before):
        check(self.component() == before, ("favorite changed material binding", self.component(), before))
        self.need(FIELD, kind="asset-reference", value=before["value"])
        check(self.source.read_bytes() == self.original, ("favorite modified the scene", self.source))
        check(any(e["handle"] == self.handle and e["selected"] for e in loaded(self.send("scene.list"))),
              "favorite changed entity selection")

    def browser(self):
        self.need(BAR + "toggle", value="collapsed 0")
        self.click("browser.slice.ai")
        self.need("browser.selection", value="ai")
        # The tree and tile share a favorite. Neither badge can own a click.
        for view in ("tree", "grid"):
            self.absent("browser.star." + view + "." + FOLDER)
            self.absent(MARK + view + "." + FOLDER)
        self.click("browser.tree." + FOLDER, "right")
        self.click("browser.tree.menu.favorite")
        self.mark(FOLDER, "tree")
        point = center(self.mark(FOLDER))
        self.need("browser.selection", value="ai")
        self.entries({FOLDER: ("", True)})
        self.click_at(point)
        self.need("browser.selection", value=FOLDER)
        self.entries({FOLDER: ("", True)})
        self.click("browser.slice." + FOLDER, "right")
        self.click("browser.item.unstar")
        self.absent(MARK + "grid." + FOLDER)
        self.absent(MARK + "tree." + FOLDER)
        self.entries({})
        self.click("browser.slice." + FOLDER, "right")
        self.click("browser.item.star")
        self.capture("grid-mark", self.mark(FOLDER), self.mark(FOLDER, "tree"))
        self.click("browser.more")
        self.click("browser.toolbar.menu.2")
        self.capture("list-mark", self.mark(FOLDER, "list"))
        self.click("browser.slice.ai")
        self.need("browser.selection", value="ai")
        self.click_at(center(self.mark(FOLDER, "list")))
        self.need("browser.selection", value=FOLDER)
        self.entries({FOLDER: ("", True)})
        self.click("browser.more")
        self.click("browser.toolbar.menu.2")
        self.mark(FOLDER)
        self.click_at(center(self.mark(FOLDER, "tree")))
        self.need("browser.crumb.1", label=FOLDER, value="current")
        self.need("browser.slice." + ORIGINAL)
        self.absent(MARK + "grid." + ORIGINAL)
        self.click("browser.slice." + ORIGINAL, "right")
        self.click("browser.item.star")
        self.mark(ORIGINAL)
        self.need("browser.selection", value=ORIGINAL)
        self.need(BAR + "toggle", value="collapsed 2")
        self.click(BAR + "toggle")
        self.need(ENTRY + ORIGINAL, value=ORIGINAL)
        self.need(ENTRY + FOLDER, value=FOLDER)

        self.click(BAR + "new")
        self.text(BAR + "draft", GROUP)
        self.click(BAR + "apply")
        self.absent(BAR + "draft")
        groups = self.store()["groups"]
        check(len(groups) == 1 and groups[0]["name"] == GROUP and groups[0]["id"], groups)
        group = groups[0]["id"]
        self.need(BAR + "group." + group, value=group)
        self.click(ENTRY + ORIGINAL, "right")
        self.click(MENU + "move")
        self.click(MENU + "move." + group)
        self.absent(MENU + "move." + group)
        doc = self.entries({FOLDER: ("", True), ORIGINAL: (group, False)})
        identity = next(row["assetId"] for row in doc["entries"] if row["key"] == ORIGINAL)
        # Reorder the two favorites without moving their underlying assets.
        self.drag(ENTRY + FOLDER, ENTRY + ORIGINAL)
        def order():
            return [e["key"] for e in self.store()["entries"] if e["group"] == group]
        wait("drop folder before material", lambda: order() == [FOLDER, ORIGINAL])
        self.drag(ENTRY + FOLDER, ENTRY + ORIGINAL, after=True)
        wait("drop folder after material", lambda: order() == [ORIGINAL, FOLDER])
        self.capture("reordered")
        self.drag(ENTRY + FOLDER, BAR + "group.")
        wait("return folder to ungrouped", lambda: order() == [ORIGINAL])
        self.entries({FOLDER: ("", True), ORIGINAL: (group, False)})
        check((self.assets / ORIGINAL).is_file(), "favorite sorting moved the material")
        self.click(BAR + "group." + group)
        self.absent(ENTRY + ORIGINAL)
        self.need(ENTRY + FOLDER)
        self.click(BAR + "group." + group)
        self.need(ENTRY + ORIGINAL)
        self.click("browser.crumb.0")
        self.need("browser.slice." + FOLDER)
        self.click(ENTRY + ORIGINAL, "right")
        self.click(MENU + "locate")
        self.need("browser.selection", value=ORIGINAL)
        self.need("browser.crumb.1", label=FOLDER, value="current")
        self.mark(ORIGINAL)
        self.capture("located")

        path, moved = self.assets / ORIGINAL, self.assets / RENAMED
        initial = path.read_bytes()
        check(not moved.exists(), moved)
        self.click("browser.slice." + ORIGINAL, "right")
        self.click("browser.item.rename")
        self.need("browser.rename", value=path.stem, focused=True)
        self.text("browser.rename", moved.stem, replace=True)
        self.send("ui.key", **self.target("browser.rename"), key="Enter")
        wait("material renamed on disk", lambda: moved.is_file() and not path.exists(), 15)
        check(moved.read_bytes() == initial, "rename rewrote material contents")
        self.need(ENTRY + RENAMED, value=RENAMED)
        self.absent(ENTRY + ORIGINAL)
        self.mark(RENAMED)
        self.need("browser.selection", value=RENAMED)
        doc = self.entries({FOLDER: ("", True), RENAMED: (group, False)})
        check(any(e.get("assetId") == identity and e["key"] == RENAMED for e in doc["entries"]), doc)
        self.capture("renamed")
        return group

    def picker(self, group):
        before = self.inspect()
        self.click(FIELD)
        self.need(part("asset.search"))
        self.click(part("favorites"))
        self.need(part("favorites"), value="on")
        folder, material = part("choice:" + FOLDER), part("choice:" + RENAMED)
        self.need(folder, kind="asset-folder", value=FOLDER)
        self.need(material, kind="asset-option", value=RENAMED)
        self.need(part("star:" + RENAMED), value="on")
        self.click(part("groups"))
        self.click(part("filter:group:" + group))
        self.need(material, value=RENAMED)
        self.absent(folder)
        self.capture("inspector-group")
        self.click(part("groups"))
        self.click(part("filter:ungrouped"))
        self.need(folder, value=FOLDER)
        self.absent(material)
        self.click(part("star:" + FOLDER))
        self.absent(folder)
        self.need(part("groups"))
        self.need(BAR + "toggle", value="expanded 1")
        self.absent(ENTRY + FOLDER)
        self.entries({RENAMED: (group, False)})
        self.unchanged(before)

        self.click(part("favorites"))
        self.need(part("favorites"), value="off")
        self.text(part("asset.search"), Path(SECOND).stem)
        self.need(part("choice:" + SECOND), value=SECOND)
        self.need(part("star:" + SECOND), value="off")
        self.click(part("star:" + SECOND))
        self.need(part("star:" + SECOND), value="on")
        self.need(ENTRY + SECOND, value=SECOND)
        self.mark(SECOND)
        self.entries({RENAMED: (group, False), SECOND: ("", False)})
        self.click(part("cancel"))
        self.absent(part("asset.search"))
        self.unchanged(before)
        self.capture("inspector-to-browser")

    def reload(self, group, saved):
        self.need(BAR + "toggle", value="expanded 2")
        self.need(BAR + "group." + group, value=group)
        self.need(ENTRY + RENAMED, value=RENAMED)
        self.need(ENTRY + SECOND, value=SECOND)
        self.absent(ENTRY + ORIGINAL)
        check(self.store() == saved, "restart changed favorite metadata or order")
        self.capture("reopened")

        file = self.assets / RENAMED
        held = self.out / file.name
        check(file.is_file() and not held.exists(), (file, held))
        file.rename(held)
        try:
            wait("detected missing material", lambda: (n := self.find(ENTRY + RENAMED)) and "missing" in n["states"], 15)
            self.click(ENTRY + RENAMED, "right")
            self.need(MENU + "open", enabled=False)
            self.need(MENU + "locate", enabled=False)
            self.need(MENU + "relink", enabled=True)
            self.capture("missing")
            self.click(MENU + "relink")
            self.text(BAR + "draft", REPLACEMENT, replace=True)
            self.click(BAR + "apply")
            self.absent(BAR + "draft")
            self.absent(ENTRY + RENAMED)
            row = self.need(ENTRY + REPLACEMENT, value=REPLACEMENT)
            check("missing" not in row["states"], row)
            self.entries({REPLACEMENT: (group, False), SECOND: ("", False)})
            self.click(ENTRY + REPLACEMENT, "right")
            self.click(MENU + "locate")
            self.need("browser.selection", value=REPLACEMENT)
            self.mark(REPLACEMENT)
            self.capture("relinked")
        finally:
            if held.exists() and not file.exists():
                held.rename(file)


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
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .62, "children": [
        {"type": "tabs", "panels": ["content_browser", "view"], "active": 0},
        {"type": "tabs", "panels": ["properties"], "active": 0}]}})
    with editor(exe, project, out, LABEL, width=args.width, restore_layout=layout) as send:
        session = Session(send, project, out)
        group = session.browser()
        session.picker(group)
        saved = session.store()
    # Reuse the same layout path so the second process loads the first process's store.
    # Preserve both process logs separately without touching the workspace files.
    shutil.copy2(out / (LABEL + ".log"), out / "first.log")
    with editor(exe, project, out, LABEL, width=args.width, restore_layout=layout) as send:
        Session(send, project, out).reload(group, saved)
    print("PASS: favorite input ownership, groups, locate, rename, Inspector binding, reload, missing and relink")


if __name__ == "__main__":
    main()
