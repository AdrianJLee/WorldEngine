"""Exercise theme authoring, package installation and both layout formats in native Editor.

python -B tests/Ui/UiThemeEditorSmoke.py --build build/x64-Debug --out build/theme-editor-smoke
"""
import argparse
import ctypes
from ctypes import wintypes
import hashlib
import json
import math
from pathlib import Path
import re
import shutil
import uuid

from AssetPreviewSmoke import crop, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, project_copy, wait, widget
from EditorLocalizationSmoke import stage
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import ROOT


THEME = "ui/themes/native-smoke.wuitheme"
SOURCE = "engine/ui/themes/Ember.wuitheme"
PACKAGE = "engine/ui/themes/Ember.wuipackage"
LAYOUT = "ui/showcase_actions.wui"
LUA = "ui/showcase_actions.ui.luau"
ENGINE = ROOT / "Engine/content"
DESIGNER = "ui_designer"


def scalar(path, key):
    match = re.search(r"(?m)^" + re.escape(key) + r":[ \t]*(.+)$", path.read_text(encoding="utf-8-sig"))
    check(match, ("missing field", path, key))
    return match[1].strip().strip("\"'")


def sha(path):
    data = path.read_bytes()
    if path.suffix != ".wtex":
        data = data.replace(b"\r\n", b"\n")
    return hashlib.sha256(data).hexdigest()


def prepare(assets):
    # Retain the shipped palette and metrics. Omit its nine-slice overrides so
    # the rounded corners painted in the live sample come from the Radius field.
    plain = (ENGINE / "ui/themes/Plain.wuitheme").read_text(encoding="utf-8-sig")
    check("\nControls:" in plain, "missing Plain controls")
    source = plain.split("\nControls:", 1)[0] + "\nControls: {}\n"
    source = re.sub(r"(?m)^Id: .*", "Id: " + uuid.uuid4().hex, source)
    source = re.sub(r"(?m)^Name: .*", "Name: NativeSmoke", source)
    target = assets / THEME
    target.parent.mkdir(parents=True, exist_ok=True)
    with target.open("x", encoding="utf-8") as stream:
        stream.write(source)


class Native:
    def __init__(self, send, out):
        self.send = send
        self.out = out
        self.panel = ""

    def nodes(self):
        return [n for n in self.send("ui.tree") if n["visible"] and n["window"] == "main"]

    def lookup(self, key, tree=None):
        return next((n for n in (tree if tree is not None else self.nodes()) if int(n["id"]) == key), None)

    def find(self, suffix, tree=None):
        return self.lookup(widget(self.panel + "." + suffix), tree)

    def need(self, suffix, enabled=None):
        def read():
            n = self.find(suffix)
            return n if n and (enabled is None or n["enabled"] == enabled) else None
        return wait(self.panel + "." + suffix, read, 18)

    def click(self, node, at=None):
        check(node and node["enabled"] and node["interactive"], ("inactive", node))
        x, y, w, h = node["hitRect"]
        check(w > 0 and h > 0, node)
        px, py = at if at else (x + w / 2, y + h / 2)
        check(x <= px < x + w and y <= py < y + h, ("outside the presented target", node, at))
        for event in ("press", "release"):
            self.send("ui.mouse." + event, window=node["window"], button="left", x=round(px), y=round(py))

    def press(self, suffix):
        self.click(self.need(suffix, True))

    def open(self, logical):
        self.panel = "ui_theme:" + logical
        self.send("asset.open", path=logical)
        self.need("status")
        self.need("preview")

    def section(self, index, count):
        header = wait("theme section selector", lambda: self.find("tabs") or self.find("section"), 15)
        if header["kind"] == "segmented":
            x, y, w, h = header["hitRect"]
            self.click(header, (x + (index + .5) * w / count, y + h / 2))
        else:
            check(header["kind"] == "combo", header)
            self.click(header)

            def choices():
                rows = [n for n in self.nodes() if n["kind"] == "combo-option" and n["panel"] == self.panel]
                return sorted(rows, key=lambda n: n["hitRect"][1]) if len(rows) == count else None
            self.click(wait("all section choices", choices)[index])

    def capture(self, name, hover=None):
        x, y, w, h = hover["hitRect"] if hover else (8, 100, 0, 0)
        self.send("ui.mouse.move", window="main", x=round(x + w/2), y=round(y + h/2), button="left")
        self.nodes()
        tree = self.nodes()
        path = self.out / "host" / (name + ".ppm")
        self.send("capture.screen", path=path.as_posix())
        image = wait("complete frame " + name, lambda: ppm(path), 20)
        write(self.out / (name + ".json"), {"pid": self.send.pid, "nodes": tree, "size": image[:2]})
        return image, tree

    def sample(self, name):
        image, tree = self.capture(name)
        controls = {n["path"]: n for n in tree if n["panel"] == self.panel and n["page"] == "themePreview"}
        for key in ("normal", "hover", "pressed", "focus", "disabled", "toggle", "field"):
            n = controls.get(key)
            check(n and not n["interactive"] and not n["enabled"], ("read-only sample", key, controls))
        return crop(image, controls["normal"]["rect"], 0)

    def resize_width(self, width):
        """Change only the hidden child window's width, preserving desktop activation and position."""
        user = ctypes.WinDLL("user32", use_last_error=True)
        candidates = []

        def private_window(handle):
            owner = wintypes.DWORD()
            user.GetWindowThreadProcessId(handle, ctypes.byref(owner))
            name = ctypes.create_unicode_buffer(64)
            return (owner.value == self.send.pid and not user.IsWindowVisible(handle)
                    and user.GetClassNameW(handle, name, len(name)) and name.value.startswith("GLFW"))

        @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
        def collect(handle, _):
            hwnd = wintypes.HWND(handle)
            area = wintypes.RECT()
            if private_window(hwnd) and user.GetClientRect(hwnd, ctypes.byref(area)) and area.right and area.bottom:
                candidates.append((area.right * area.bottom, handle))
            return True

        check(user.EnumWindows(collect, 0) and candidates, ("Missing private Editor window", self.send.pid))
        window = wintypes.HWND(max(candidates)[1])
        client, outer = wintypes.RECT(), wintypes.RECT()
        check(private_window(window) and user.GetClientRect(window, ctypes.byref(client))
              and user.GetWindowRect(window, ctypes.byref(outer)), self.send.pid)
        check(width != client.right, ("Width unchanged", width))
        flags = 0x0002 | 0x0004 | 0x0010 | 0x0200 | 0x4000  # no move, z-order, activation or owner change, async
        check(user.SetWindowPos(window, None, 0, 0, outer.right - outer.left + width - client.right,
                               outer.bottom - outer.top, flags), ("SetWindowPos", ctypes.get_last_error()))
        wait("resized private Editor client", lambda: json.loads(self.send("state.dump"))["window"]
             == [width, client.bottom], 15)
        check(private_window(window), "Resized window is no longer a private hidden host")

    def radius(self, expected):
        def read():
            tree = self.nodes()
            field, row = self.find(".Radius", tree), self.find(".Radius.row", tree)
            if field and row and field["kind"] == "slider" and float(row["value"]) == expected:
                if field["value"].removesuffix("px").strip() == str(expected):
                    return field
        return wait("radius, property row and slider = " + str(expected), read, 12)

    def set_radius(self, old, fraction):
        node = self.radius(old)
        x, y, width, height = node["hitRect"]
        # The design-space track excludes the numeric edit box and the 6-unit gap.
        track = width - max(40, min(56, width * .45)) - 6
        px = round(x + track * fraction)
        expected = math.floor(64 * (px - x) / track + .5)
        check(track > 10 and expected != old, (node, old, expected))
        self.click(node, (px, y + height / 2))
        self.radius(expected)
        self.need("save", True)
        return expected

    def close_dirty(self, decision):
        tab = wait("attached theme tab", lambda: self.lookup(widget("shell.attach." + self.panel)))
        x, y, w, h = tab["hitRect"]
        # AttachTag draws a 13-unit close glyph inset 5 units from the right.
        self.click(tab, (x + w - 11.5, y + h / 2))
        for key in ("save", "discard", "cancel"):
            wait("close confirmation " + key, lambda: self.lookup(widget("modal.theme." + key)))
        self.capture("close-" + decision)
        self.click(self.lookup(widget("modal.theme." + decision)))
        wait("close confirmation resolved", lambda: not self.lookup(widget("modal.theme.cancel")))
        if decision != "cancel":
            wait("closed theme tab", lambda: not self.lookup(widget("shell.attach." + self.panel)))

    def select_page(self, logical):
        picker = self.need("preview", True)
        self.click(picker)
        search_id = int(picker["id"]) ^ widget("asset.search")
        search = wait("preview search", lambda: self.lookup(search_id))
        self.send("ui.type", id=search["id"], panel=self.panel, kind=search["kind"], window="main", text=logical)
        choice_id = int(picker["id"]) ^ widget("choice:" + logical)
        # The item exists in the unfiltered list as well. Only use coordinates
        # published with the typed query, after the filtered rows have settled.
        def filtered():
            tree = self.nodes()
            query = self.lookup(search_id, tree)
            rows = [n for n in tree if n["kind"] == "asset-option"]
            if query and query["value"] == logical and len(rows) == 1:
                return self.lookup(choice_id, rows)
        item = wait("indexed page " + logical, filtered, 40)
        check(item["value"] == logical, item)
        self.click(item)

        def rendered():
            tree = self.nodes()
            current = self.find("preview", tree)
            if not current or current["value"] != logical:
                return None
            return next((n for n in tree if n["panel"] == self.panel and n["page"] == logical and
                         n["path"] == "showcase_activate" and not n["interactive"]), None)
        wait("read-only preview of " + logical, rendered, 20)

    def designer(self, logical):
        def ready():
            tree = self.nodes()
            status = self.lookup(widget("ui_designer.status"), tree)
            if not status or status["path"] != logical:
                return None
            return next((n for n in tree if n["panel"] == DESIGNER and n["kind"] == "canvas-node"
                         and n["path"] == "showcase_activate"), None)
        wait("designer loaded " + logical, ready, 30)


def check_reset_tail(field, reset):
    for key in ("rect", "hitRect"):
        x, y, w, h = field[key]
        rx, ry, rw, rh = reset[key]
        check(0 < rx - (x + w) <= 2 and abs(y + h/2 - ry - rh/2) < 1
              and rw >= 20 and rh >= 20, ("detached or overlapping reset", key, field, reset))


def author(ui, assets, evidence):
    path = assets / THEME
    original = path.read_bytes()
    original_id = scalar(path, "Id")
    initial = int(scalar(path, "Radius"))
    evidence["initialRadius"] = initial
    ui.open(THEME)
    ui.need("save", False)
    # The legacy project file explicitly lists its swatches. Merely having a
    # value in YAML must not count as an edit or enable the reset action.
    field = ui.need("Palette.Button", True)
    saved_color = field["value"]
    check(not ui.find("Palette.Button.reset"), "unmodified palette has a reset")
    ui.capture("palette-pristine")
    ui.click(field)
    area = wait("theme color editor", lambda: next((n for n in ui.nodes() if n["kind"] == "color-area"), None))
    ui.click(area)
    ui.need("save", True)
    ui.send("ui.key", window="main", panel=ui.panel, id=field["id"], key="Escape")
    wait("color popup closed", lambda: not any(n["kind"] == "color-area" for n in ui.nodes()))
    changed_color = ui.need("Palette.Button")["value"]
    reset = ui.need("Palette.Button.reset", True)
    check(changed_color != saved_color and saved_color[:7].lower() in reset["tooltip"].lower(), reset)
    check(changed_color[:7].lower() in reset["tooltip"].lower(), reset)
    check(ui.need("Palette.Button")["rect"] == field["rect"], "editing shifted the color field")
    check_reset_tail(field, reset)
    ui.capture("palette-edited")
    ui.capture("palette-restore-hover", reset)
    ui.click(reset)
    ui.need("save", False)
    check(ui.need("Palette.Button")["value"] == saved_color and not ui.find("Palette.Button.reset"),
          "reset must restore the authored color")
    check(ui.need("Palette.Button")["rect"] == field["rect"], "palette editor moved after reset")
    check(path.read_bytes() == original, "reset wrote the theme before Save")
    evidence["colors"] = [saved_color, changed_color, ui.need("Palette.Button")["value"]]
    ui.section(1, 4)
    ui.radius(initial)
    before = ui.sample("project-before")
    radius = ui.set_radius(initial, .04)
    changed = ui.sample("project-edited")
    delta = pixel_changes(before, changed)
    check(delta > 0, "radius changed without repainting the sample button")
    ui.press("undo")
    ui.radius(initial)
    ui.need("save", False)
    restored = pixel_changes(before, ui.sample("project-undone"))
    check(restored < delta, ("undo did not restore the preview", restored, delta))
    ui.press("redo")
    ui.radius(radius)
    ui.close_dirty("cancel")
    ui.need("save", True)
    ui.radius(radius)
    # Keep the same unsaved theme and page alive through a real narrow/wide resize.
    page = assets / LAYOUT
    page_bytes = page.read_bytes()
    ui.select_page(LAYOUT)
    initial_width = json.loads(ui.send("state.dump"))["window"][0]
    widths = []
    for name, width in (("wide", initial_width), ("narrow", 1280), ("restored", initial_width)):
        if widths:
            ui.resize_width(width)
        check_reset_tail(ui.radius(radius), ui.need(".Radius.reset", True))
        ui.need("save", True)
        image, tree = ui.capture("draft-page-" + name)
        button = next(n for n in tree if n["panel"] == ui.panel and n["page"] == LAYOUT
                      and n["path"] == "showcase_activate")
        x, y, w, h = button["rect"]
        check(image[0] == width and not button["interactive"] and not button["enabled"] and
              0 <= x < x+w <= width and 0 <= y < y+h <= image[1], (width, image[:2], button))
        check(page.read_bytes() == page_bytes and not ui.send("ui.authoring.snapshot", path=LAYOUT)["dirty"],
              "Resizing the theme preview changed the underlying page")
        widths.append(dict(size=image[:2], button=button["rect"], radius=radius, pid=ui.send.pid))
    check(widths[0]["button"] == widths[2]["button"] and widths[1]["button"][2] < widths[0]["button"][2],
          ("Preview did not resize with the window", widths))
    evidence["draftPreview"] = widths
    check(path.read_bytes() == original, "editing, preview or cancel wrote to disk")
    ui.press("save")
    ui.need("save", False)
    check(page.read_bytes() == page_bytes, "Saving a theme also saved the preview page")
    check(int(scalar(path, "Radius")) == radius and scalar(path, "Id") == original_id, "incorrect theme save")
    saved = path.read_bytes()
    ui.set_radius(radius, .33)
    ui.close_dirty("discard")
    check(path.read_bytes() == saved, "discard replaced the saved theme")
    evidence.update(radius=radius, themeId=original_id, changedPixels=delta, undoPixels=restored, savedHash=sha(path))


def layouts(ui, assets, evidence):
    originals = {name: (assets / name).read_bytes() for name in (LAYOUT, LUA)}
    ui.open(THEME)
    ui.select_page(LUA)
    ui.capture("luau-preview")
    ui.select_page(LAYOUT)
    ui.capture("wui-preview")
    before = ui.send("ui.authoring.snapshot", path=LAYOUT)
    check(not before["dirty"], before)
    ui.press("apply")
    ui.designer(LAYOUT)
    draft = ui.send("ui.authoring.snapshot", path=LAYOUT)
    check(draft["dirty"] and THEME in draft["layout"] and draft["canUndo"], draft)
    check((assets / LAYOUT).read_bytes() == originals[LAYOUT], "Applying a theme wrote the page draft")
    ui.capture("applied-draft")
    ui.click(wait("designer Undo", lambda: ui.lookup(widget("ui_designer.undo"))))

    def undone():
        current = ui.send("ui.authoring.snapshot", path=LAYOUT)
        return not current["dirty"] and current["layout"] == before["layout"]
    wait("undo page theme in one step", undone, 15)
    for name, label in ((LUA, "luau-designer"), (LAYOUT, "wui-designer")):
        ui.send("asset.open", path=name)
        ui.designer(name)
        ui.capture(label)
    check(all((assets / name).read_bytes() == data for name, data in originals.items()), "preview or apply saved a page")
    evidence["pageApplication"] = dict(path=LAYOUT, theme=THEME, draftDirty=draft["dirty"], oneStepUndo=True,
                                       unchanged={name: hashlib.sha256(data).hexdigest() for name, data in originals.items()})


def read_only(ui, logical):
    ui.open(logical)
    ui.need("locate", True)
    row = ui.need("Palette.Panel.row", False)
    check(row["value"] and not row["interactive"] and not ui.find("save") and not ui.find("Palette.Panel"),
          ("editable or missing read-only swatch", logical, row))


def package(ui, assets, evidence):
    manifest = ENGINE / PACKAGE.removeprefix("engine/")
    digest = sha(manifest)
    version = scalar(manifest, "Version")
    logical = f"ui/theme-packs/Ember/{version}-{digest[:16]}/Ember.wuitheme"
    installed = assets / logical
    check(not installed.exists(), ("test requires a clean install", installed))
    read_only(ui, SOURCE)
    ui.sample("engine-read-only")
    ui.open(PACKAGE)
    check(not ui.find("save") and ui.need("source")["tooltip"] == SOURCE, "wrong package source")
    check(ui.need("locateInstalled", False)["tooltip"] == logical, "wrong installation target")
    ui.capture("package-details")
    ui.press("install")
    ui.need("locateInstalled", True)
    lock = installed.parent / "theme.lock.yaml"
    check(scalar(lock, "Source") == PACKAGE and scalar(lock, "Theme") == logical and scalar(lock, "Digest") == digest,
          ("invalid installation lock", lock))
    files = {n: installed.with_suffix(n) for n in (".wuitheme", ".watlas", ".wtex")}
    lock_text = lock.read_text(encoding="utf-8-sig")
    hashes = {}
    for file in files.values():
        key = file.relative_to(assets).as_posix()
        hashes[key] = sha(file)
        check(key + ": " + hashes[key] in lock_text, ("dependency differs from lock", key))
    ui.capture("package-installed")
    ui.section(4, 5)
    target = ui.need("copyPath")["value"]
    check(target == "ui/themes/Ember-copy.wuitheme" and not (assets / target).exists(), target)
    ui.press("copy")
    ui.panel = "ui_theme:" + target
    ui.need("save", False)
    ui.need("Palette.Panel", True)
    copy = assets / target
    identity = scalar(copy, "Id")
    check(re.fullmatch(r"[0-9a-fA-F]{32}", identity) and identity not in
          (scalar(installed, "Id"), scalar(ENGINE / SOURCE.removeprefix("engine/"), "Id")), identity)
    art = copy.parent / ("theme-assets-" + identity)
    atlas, = art.glob("*.watlas")
    texture, = art.glob("*.wtex")
    check(atlas.relative_to(assets).as_posix() in copy.read_text(encoding="utf-8-sig")
          and scalar(atlas, "TexturePath") == texture.relative_to(assets).as_posix() and texture.stat().st_size > 0,
          ("copy did not relocate its artwork", copy))
    ui.sample("editable-copy")
    read_only(ui, logical)
    ui.capture("installed-read-only")
    evidence.update(installed=logical, lockHash=sha(lock), dependencies=hashes,
                    copy=target, copyId=identity, copyHash=sha(copy))


def custom_package(ui, assets, evidence):
    # Repackage the independent project theme and its relocated, real artwork.
    source = "ui/studio/Studio.wuipackage"
    manifest = assets / source
    manifest.parent.mkdir(parents=True)
    theme = assets / evidence["copy"]
    art = theme.parent / ("theme-assets-" + evidence["copyId"])
    dependencies = [theme, *sorted(art.glob("*.watlas")), *sorted(art.glob("*.wtex"))]
    check(len(dependencies) == 3, dependencies)
    files = {p.relative_to(assets).as_posix(): sha(p) for p in dependencies}
    manifest.write_text("FormatVersion: 1\nName: Studio\nVersion: 2.1.0\nSource: " + source
                        + "\nTheme: " + evidence["copy"] + "\nFiles:\n"
                        + "".join(f"  {key}: {digest}\n" for key, digest in files.items()), encoding="utf-8")
    digest = sha(manifest)
    logical = f"ui/theme-packs/Studio/2.1.0-{digest[:16]}/Studio.wuitheme"
    installed = assets / logical
    ui.open(source)
    check(ui.need("source")["tooltip"] == evidence["copy"] and
          ui.need("locateInstalled", False)["tooltip"] == logical and not installed.exists(), source)
    ui.capture("custom-details")
    ui.press("install")
    ui.need("locateInstalled", True)
    lock = installed.parent / "theme.lock.yaml"
    check(scalar(lock, "Source") == source and scalar(lock, "Theme") == logical
          and scalar(lock, "Digest") == digest and installed.is_file(), lock)
    check(all(sha(assets / key) == expected for key, expected in files.items()), "source asset changed")
    read_only(ui, logical)
    ui.sample("custom-installed")
    evidence.update(custom=logical, customLock=sha(lock), manifest=source)


def browser_open(ui, assets, evidence):
    """Verify the physical browser entry point, independently of asset.open."""
    def click(key, double=False):
        node = wait(key, lambda: ui.lookup(widget(key)), 12)
        ui.click(node)
        if double:
            ui.click(node)

    paths = (LAYOUT, LUA, THEME, evidence["manifest"])
    originals = {p: (assets / p).read_bytes() for p in paths}
    evidence["doubleClick"] = []
    click("browser.slice.ui", True)
    for logical in paths:
        if evidence["doubleClick"]:
            click("shell.attach.main")
        if logical == evidence["manifest"]:
            click("browser.crumb.1")
        folder = logical.rsplit("/", 1)[0]
        if folder != "ui":
            click("browser.slice." + folder, True)
        click("browser.slice." + logical, True)
        if logical in (LAYOUT, LUA):
            ui.designer(logical)
        else:
            ui.panel = "ui_theme:" + logical
            ui.need("preview")
            if logical == THEME:
                ui.need("save", False)
            else:
                ui.need("locateInstalled", True)
        evidence["doubleClick"].append(logical)
    check(all((assets / p).read_bytes() == data for p, data in originals.items()), "opening rewrote files")


def reload_editor(ui, assets, evidence):
    read_only(ui, evidence["custom"])
    check(sha((assets / evidence["custom"]).parent / "theme.lock.yaml") == evidence["customLock"],
          "custom lock changed on reload")
    ui.open(THEME)
    ui.need("save", False)
    ui.section(1, 4)
    ui.radius(evidence["radius"])
    numeric = ui.need(".Radius")
    saved = numeric["rect"]
    # The reset action must clear this field's incomplete text, including
    # suspended drafts. Otherwise the underlying radius changes behind "-".
    x, y, w, h = numeric["hitRect"]
    ui.click(numeric, (x + w - 32, y + h/2))
    wait("edit radius", lambda: ui.need(".Radius")["kind"] == "text-field")
    # ui.type also clicks the slider centre. Type into the already focused value box only.
    private_keyboard(ui.send.pid)(0x0102, ord("-"), 1)  # WM_CHAR
    wait("incomplete radius", lambda: ui.need(".Radius")["value"].startswith("-"))
    ui.capture("radius-incomplete")
    ui.press(".Radius.reset")
    ui.radius(evidence["initialRadius"])
    check(not ui.find(".Radius.reset"), "original radius still has a reset")
    ui.press("undo")
    check(ui.radius(evidence["radius"])["rect"] == saved, "reset shifted the value column")
    ui.need("save", False)
    ui.sample("project-reloaded")
    check(sha(assets / THEME) == evidence["savedHash"], "loading rewrote the project theme")
    ui.open(evidence["copy"])
    ui.need("save", False)
    ui.need("Palette.Panel", True)
    ui.sample("copy-reloaded")
    check(sha(assets / evidence["copy"]) == evidence["copyHash"], "copy changed on independent load")
    read_only(ui, evidence["installed"])
    ui.open(PACKAGE)
    ui.need("locateInstalled", True)
    ui.press("install")
    wait("verify existing installation", lambda: evidence["installed"] in ui.need("status")["value"], 30)
    lock = (assets / evidence["installed"]).parent / "theme.lock.yaml"
    check(sha(lock) == evidence["lockHash"] and all(sha(assets / key) == value
          for key, value in evidence["dependencies"].items()), "verification changed installed files")
    ui.capture("package-reverified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    game = project / f"build/x64-{args.config}/bin/{args.config}/Game/{args.config}/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    assets = project / "assets"
    prepare(assets)
    sources = [ENGINE / "ui/themes" / ("Ember." + ext) for ext in ("wuitheme", "wuipackage", "watlas", "wtex")]
    originals = {p: p.read_bytes() for p in sources}
    evidence = {"project": str(project), "editor": str(exe)}
    try:
        with editor(exe, project, out, "author") as send:
            evidence["authorPid"] = send.pid
            ui = Native(send, out)
            author(ui, assets, evidence)
            layouts(ui, assets, evidence)
            package(ui, assets, evidence)
            custom_package(ui, assets, evidence)
        with editor(exe, project, out, "reload") as send:
            evidence["reloadPid"] = send.pid
            reload_editor(Native(send, out), assets, evidence)
        with editor(exe, project, out, "browser") as send:
            evidence["browserPid"] = send.pid
            browser_open(Native(send, out), assets, evidence)
        check(all(p.read_bytes() == data for p, data in originals.items()), "engine content changed")
        evidence["passed"] = True
    finally:
        write(out / "result.json", evidence)
    print("PASS: native theme editing, live preview, close confirmation, save, reload, layouts, install and copy")


if __name__ == "__main__":
    main()
