"""Exercise material, shader, texture, rule-tile and cloth targets in a disposable native Editor.

python -B tests/Ui/EditorPanelInputSmoke.py --build build/x64-Debug --out build/panel-smoke
"""
import argparse
import hashlib
import struct
import uuid
import json
import math
import os
import re
from pathlib import Path
import time

from ContentBrowserMenuSmoke import check, editor, native_mouse, wait, widget
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import project_copy
from EditorLocalizationSmoke import stage


CHROME = "materials/pbr_chrome_rough.wmat"
GOLD = "materials/pbr_gold_mirror.wmat"
SECTION = "material.section.base"
SLIDER = "material.metallic"
SAVE_MENU = "material.save.menu"
MORE_MENU = "material.actions"
TARGET_MENU = "material.target"
SAVE_ITEMS = ("material.copy", "material.saveas")
MORE_ITEMS = ("material.revert", "material.template", "material.reveal", "material.navigation")
TARGET_ITEMS = ("material.assign", "material.save_apply", "material.assign.undo", "material.extract")
PARENT_ACTIONS = ("material.parent.open", "material.parent.preview")


def exercise(send, project, out, alternate=False):
    observations = []

    def material(path, source="draft"):
        value = send("material.get", path=path, source=source)
        return json.loads(value) if isinstance(value, str) else value

    def find(path, key):
        matches = [n for n in send("ui.tree") if n["panel"] == "material:" + path
                   and int(n["id"]) == widget(key) and n["visible"]]
        check(len(matches) <= 1, (path, key, matches))
        return matches[0] if matches else None

    def node(path, key):
        return wait(path + " " + key, lambda: find(path, key), 15)

    def point(n, fraction=.5):
        x, y, w, h = n["rect"]
        check(n["enabled"] and n["interactive"] and w > 1 and h > 1, n)
        return n["window"], round(x + w * fraction), round(y + h / 2)

    def mouse(event, pos, button="left"):
        window, x, y = pos
        send("ui.mouse." + event, window=window, button=button, x=x, y=y)
        time.sleep(.09)

    def open_panel(path):
        send("asset.open_material", path=path)
        header = node(path, SECTION)
        observations.append({"opened": path, "header": header})
        return point(header)

    def read(path):
        return float(node(path, SLIDER)["value"])

    def require_value(path, expected):
        wait(path + " UI value " + str(expected), lambda: math.isclose(read(path), expected, abs_tol=.0051))
        actual = material(path)
        check(math.isclose(actual["metallic"], expected, abs_tol=.0011), (path, actual, expected))
        observations.append({"path": path, "memory": actual, "ui": read(path)})

    try:
        header = open_panel(CHROME)
        chrome = material(CHROME)["metallic"]
        gold = material(GOLD, "library")["metallic"]
        check(chrome > 0 and gold > 0 and chrome != gold, (chrome, gold))
        require_value(CHROME, chrome)
        slider = point(node(CHROME, SLIDER), .2)

        # Release over another child must not collapse the group or edit the slider.
        mouse("press", header)
        require_value(CHROME, chrome)
        mouse("move", slider)
        mouse("release", slider)
        require_value(CHROME, chrome)
        mouse("press", header)
        mouse("release", header)
        wait("base group collapsed", lambda: find(CHROME, SLIDER) is None)
        header = point(node(CHROME, SECTION))
        mouse("press", header)
        mouse("release", header)
        require_value(CHROME, chrome)

        # The two documents intentionally expose identical widget IDs.
        mouse("press", point(node(CHROME, SECTION)))
        other_header = open_panel(GOLD)
        mouse("release", other_header)
        require_value(GOLD, gold)
        open_panel(CHROME)
        require_value(CHROME, chrome)

        # A right press only presents a menu. A changed target must invalidate
        # that menu before its release can act on the new document revision.
        slider = point(node(CHROME, SLIDER), .2)
        mouse("press", slider, "right")
        node(CHROME, "material.fields.menu.revert")
        require_value(CHROME, chrome)
        interim = round(chrome * .75, 3)
        send("material.set", path=CHROME, source="draft", metallic=interim)
        wait("stale row menu dismissed", lambda: find(CHROME, "material.fields.menu.revert") is None)
        mouse("release", slider, "right")
        require_value(CHROME, interim)
        mouse("press", slider, "right")
        mouse("release", slider, "right")
        require_value(CHROME, interim)
        click(send, node(CHROME, "material.fields.menu.revert"))
        require_value(CHROME, 0)
        send("material.set", path=CHROME, source="draft", metallic=chrome)
        require_value(CHROME, chrome)

        # Drag the numeric bar and compare its accessibility readout with
        # the isolated document. Runtime users must still see the saved version.
        mouse("press", slider)
        mouse("move", point(node(CHROME, SLIDER), .34))
        mouse("release", point(node(CHROME, SLIDER), .34))
        changed = wait("metallic change", lambda: (v if 0 < (v := material(CHROME)["metallic"]) < chrome else None))
        require_value(CHROME, changed)
        check(material(GOLD)["metallic"] == gold, "Chrome edit changed Gold")
        check(material(CHROME, "library")["metallic"] == chrome, "Draft leaked to the scene cache")
        open_panel(GOLD)
        open_panel(CHROME)
        require_value(CHROME, changed)
        check(material(CHROME)["dirty"], "Reopening the draft cleared unsaved edits")
        click(send, node(CHROME, "material.undo"))
        require_value(CHROME, chrome)
        click(send, node(CHROME, "material.redo"))
        require_value(CHROME, changed)
        chrome_file = project / "assets" / CHROME
        good = chrome_file.read_bytes()
        panel = "material:" + CHROME
        selection = send("scene.list")
        entities = json.loads(selection) if isinstance(selection, str) else selection
        check(entities and not any(e["selected"] for e in entities), "Expected no selected actor")
        hidden = (TARGET_MENU, *TARGET_ITEMS, *PARENT_ACTIONS, *SAVE_ITEMS, *MORE_ITEMS)
        check(not visible_material_items(send, panel, hidden), "Unexpected commands on the root material toolbar")
        draft = material(CHROME)
        layout = material_toolbar(send, panel)
        choices = material_menu(send, panel, SAVE_MENU)
        check(material_toolbar(send, panel) == layout and material(CHROME) == draft
              and chrome_file.read_bytes() == good, "Escape committed a command or moved a field")
        observations.append({"toolbar": layout, "saveChoices": choices})

        def save_as_action(key):
            return wait(key, lambda: next((n for n in send("ui.tree") if n["visible"]
                        and int(n["id"]) == widget("material.saveas." + key)), None))

        material_menu(send, panel, SAVE_MENU, "material.copy")
        destination = (project / "assets" / save_as_action("preview")["value"]).resolve()
        check(destination.is_relative_to(project / "assets") and not destination.exists(), destination)
        check(not save_as_action("parent")["value"], "Copy command opened the variant dialog")
        click(send, save_as_action("cancel"))
        wait("copy dialog closed", lambda: not any(n["visible"] and int(n["id"]) == widget("material.saveas.cancel")
                                                   for n in send("ui.tree")))
        check(not destination.exists() and chrome_file.read_bytes() == good and material(CHROME) == draft
              and material(CHROME, "library")["metallic"] == chrome and material_toolbar(send, panel) == layout,
              "Cancel created an asset, published the draft or moved the toolbar")

        # An unreadable revision must not replace the isolated draft or the last good scene material.
        def reload_action(key):
            return wait(key, lambda: next((n for n in send("ui.tree") if n["visible"]
                        and int(n["id"]) == widget("material.reload." + key)), None))
        material_menu(send, panel, MORE_MENU, "material.revert")
        click(send, reload_action("cancel"))
        require_value(CHROME, changed)
        check(material(CHROME) == draft and chrome_file.read_bytes() == good and material_toolbar(send, panel) == layout,
              "Cancel reloaded the material or shifted the layout")
        try:
            chrome_file.write_bytes(b"FormatVersion: broken\n")
            material_menu(send, panel, MORE_MENU, "material.revert")
            click(send, reload_action("ok"))
            require_value(CHROME, changed)
            check(material(CHROME)["dirty"], "Failed reload discarded the draft")
            check(material(CHROME, "library")["metallic"] == chrome, "Failed reload damaged the scene cache")
        finally:
            chrome_file.write_bytes(good)
        material_menu(send, panel, MORE_MENU, "material.revert")
        click(send, reload_action("ok"))
        require_value(CHROME, chrome)
        check(not material(CHROME)["dirty"], "Revert did not reload the saved version")
        check(material_toolbar(send, panel) == layout, "Dirty-to-clean transition displaced the controls")

        # Check that the preview keeps capture outside its image, then
        # releases it without activating the section under the pointer.
        image = node(CHROME, "material.preview")
        before = node(CHROME, "material.preview.camera")["value"]
        mouse("press", point(image))
        mouse("move", point(image, .65))
        wait("camera orbit", lambda: node(CHROME, "material.preview.camera")["value"] != before)
        inside = node(CHROME, "material.preview.camera")["value"]
        mouse("move", header)
        wait("orbit outside image", lambda: node(CHROME, "material.preview.camera")["value"] != inside)
        mouse("release", header)
        after = node(CHROME, "material.preview.camera")["value"]
        mouse("move", point(image))
        check(node(CHROME, "material.preview.camera")["value"] == after, "Preview capture stuck after release")
        observations.append({"camera": [before, inside, after]})
        require_value(CHROME, chrome)

        # Create a real child from the edited template asset, then isolate its
        # preview edits from both the parent and the previously published child.
        material_menu(send, panel, SAVE_MENU, "material.saveas")
        child = save_as_action("preview")["value"]
        child_file = project / "assets" / child
        check(not child_file.exists(), "Expected an unused variant name in the example copy")
        check(save_as_action("parent")["value"] == CHROME, "Variant command opened the copy dialog")
        click(send, save_as_action("ok"))
        wait("material child on disk", child_file.is_file)
        before_child = child_file.read_bytes()
        check(CHROME.encode() in before_child and b"Parent:" in before_child, "Child lost its parent")
        if alternate:
            open_panel(child)
        require_value(child, chrome)
        child_value = round((chrome + changed) * .5, 3)
        send("material.set", path=child, source="draft", metallic=child_value)
        require_value(child, child_value)
        # An override restores the parent's authored value, not the type's zero.
        reset_key = "material.prop.metallic.reset"
        field, reset = node(child, SLIDER), node(child, reset_key)
        group = node(child, SECTION)["rect"]
        x, y, w, h = field["hitRect"]
        rx, ry, rw, rh = reset["hitRect"]
        check(0 < rx - x - w <= 2 and abs(y + h/2 - ry - rh/2) <= 1, (field, reset))
        mouse("press", point(reset))
        require_value(child, child_value)
        mouse("release", point(field))
        require_value(child, child_value)
        click(send, reset)
        require_value(child, chrome)
        check(not find(child, reset_key) and node(child, SLIDER)["rect"] == field["rect"],
              "inherited field kept a reset target or shifted its slider")
        click(send, node(child, "material.undo"))
        require_value(child, child_value)
        # The status strip reserves the same space before and after a history operation.
        restored_field = node(child, SLIDER)["rect"]
        restored_reset = node(child, reset_key)["rect"]
        check(node(child, SECTION)["rect"] == group and restored_reset == reset["rect"] and restored_field == field["rect"],
              ("undo displaced the reset", field, reset, restored_field, restored_reset))
        observations.append({"reset": reset["rect"], "field": field["rect"], "undoReset": restored_reset,
                             "undoField": restored_field, "inherited": chrome, "overridden": child_value})
        open_panel(GOLD)
        require_value(GOLD, gold)
        open_panel(child)
        require_value(child, child_value)
        check(material(child, "library")["metallic"] == chrome and child_file.read_bytes() == before_child,
              "Switching published the child draft")
        check(material(CHROME, "library")["metallic"] == chrome and chrome_file.read_bytes() == good,
              "Editing a child changed the parent")
        click(send, node(child, "material.save"))
        wait("published child", lambda: not material(child)["dirty"]
             and math.isclose(material(child, "library")["metallic"], child_value, abs_tol=.0011))
        saved_child = child_file.read_bytes()
        identity = lambda data: re.search(rb"(?m)^AssetId:\s*(\S+)", data)[1]
        check(identity(saved_child) == identity(before_child) != identity(good) and CHROME.encode() in saved_child,
              "Save replaced a material identity or lost the parent link")
        (out / "material-child.json").write_text(json.dumps(
            dict(child=child, parent=CHROME, parent_value=chrome, value=child_value)), encoding="utf-8")
    finally:
        (out / "panel-input.json").write_text(json.dumps(observations, ensure_ascii=False, indent=2), encoding="utf-8")
        (out / "panel-tree.json").write_text(json.dumps(send("ui.tree"), ensure_ascii=False, indent=2), encoding="utf-8")


RULE = "textures/characters/dungeon_autotile.wruletile"
FLAG = "cloth/flag.wcloth"


def button(send, event, pos, name="left"):
    window, x, y = pos
    send("ui.mouse." + event, window=window, button=name, x=x, y=y)
    time.sleep(.09)


def at(node, x=.5, y=.5):
    px, py, w, h = node["rect"]
    check(node["enabled"] and node["interactive"] and w > 1 and h > 1, node)
    return node["window"], round(px + w * x), round(py + h * y)


def click(send, node):
    pos = at(node)
    button(send, "press", pos)
    button(send, "release", pos)


def lookup(send, panel, key):
    matches = [n for n in send("ui.tree") if n["panel"] == panel
               and int(n["id"]) == widget(key) and n["visible"]]
    check(len(matches) <= 1, (panel, key, matches))
    return matches[0] if matches else None


def ui_node(send, panel, key):
    return wait(panel + " " + key, lambda: lookup(send, panel, key), 15)


def target(node):
    return {k: node[k] for k in ("window", "panel", "kind", "id")}


def visible_material_items(send, panel, keys):
    names = {widget(key): key for key in keys}
    items = {}
    for node in send("ui.tree"):
        key = names.get(int(node["id"]))
        if key and node["visible"] and node["panel"] == panel:
            check(key not in items, ("duplicate material command", panel, key))
            items[key] = node
    return items


def material_tab(send, panel, index, bar="material.inspector.tabs"):
    tabs = ui_node(send, panel, bar)
    key = f"{tabs['id']}.tab.{index}"
    tab = ui_node(send, panel, key)
    check(tab["kind"] == "tab" and tab["label"] and tab["window"] == tabs["window"]
          and tab["enabled"] and tab["interactive"] and min(tab["hitRect"][2:]) > 0, (bar, tab))
    click(send, tab)
    return wait("selected " + key, lambda: (n if (n := lookup(send, panel, key)) and n["value"] == "true" else None))


def material_toolbar(send, panel):
    prefix = "material.local." if panel.startswith("material-local:") else "material."
    actions = (prefix + "save", SAVE_MENU, prefix + "undo", prefix + "redo", MORE_MENU)
    keys = (*actions, "material.search", SLIDER)
    nodes = visible_material_items(send, panel, keys)
    check(len(nodes) == len(keys), ("missing toolbar or field", panel, nodes.keys()))
    for key in actions:
        node = nodes[key]
        check(node["kind"] == "button" and node["label"].strip() and node["tooltip"].strip(),
              ("icon command has no accessible name or hint", key, node))
    rects = {key: node["rect"] for key, node in nodes.items()}
    x, y, w, h = rects[prefix + "save"]
    for left, right in zip(actions, actions[1:]):
        lx, ly, lw, lh = rects[left]
        rx, ry, rw, rh = rects[right]
        check(lx + lw <= rx and abs(ly + lh / 2 - ry - rh / 2) <= 1 and min(lw, rw, lh, rh) > 0,
              ("toolbar controls overlap or wrap", left, right, rects))
    mx, my, mw, mh = rects[SAVE_MENU]
    check(0 <= mx - x - w <= 8 and abs(my + mh / 2 - y - h / 2) <= 1 and mw > 0,
          ("save dropdown is not adjacent to Save", rects))
    redo_x, _, redo_w, _ = rects[prefix + "redo"]
    check(0 <= rects[MORE_MENU][0] - redo_x - redo_w <= 8, ("More must follow Redo", rects))
    return rects


def material_menu(send, panel, trigger, command=None):
    """Open a material toolbar popup by pointer. Escape dismisses it if no command is requested."""
    local = panel.startswith("material-local:")
    expected = {SAVE_MENU: ("material.local.extract",) if local else SAVE_ITEMS,
                MORE_MENU: ("material.local.shared", "material.navigation") if local else MORE_ITEMS,
                TARGET_MENU: TARGET_ITEMS}[trigger]
    check(not visible_material_items(send, panel, expected), ("commands visible before opening", panel, trigger))
    anchor = ui_node(send, panel, trigger)
    layout = material_toolbar(send, panel) if trigger == SAVE_MENU else None
    click(send, anchor)

    def opened():
        items = visible_material_items(send, panel, expected)
        return items if len(items) == len(expected) else None

    items = wait(f"{panel} {trigger} commands {expected}", opened, 12)
    for item in items.values():
        check(item["kind"] == "menu-item" and item["window"] == anchor["window"], (anchor, item))
    if layout is not None:
        check(material_toolbar(send, panel) == layout, "The save menu pushed down the material fields")
    rows = sorted((n["hitRect"] for n in items.values()), key=lambda rect: rect[1])
    if trigger == MORE_MENU:
        x, y, w, h = anchor["hitRect"]
        check(abs(rows[0][0] - x) <= 8 and rows[0][1] >= y + h - 1,
              ("More menu detached from its command", anchor, rows))
    check(all(row[1] + row[3] <= following[1] + .01 for row, following in zip(rows, rows[1:])),
          ("overlapping menu commands", trigger, rows))
    if command is None:
        send("ui.key", **target(items[expected[0]]), key="Escape")
    else:
        click(send, items[command])
    wait("closed " + trigger, lambda: not visible_material_items(send, panel, expected))
    return items


def exercise_shader_drag_cancel(send, project, out):
    path = "shaders/examples/ShowcaseMaterial.slang"
    source = project / "assets" / path
    original = source.read_bytes()
    panel = "material:" + path
    send("asset.open_material", path=path)
    send("ui.attach", panel=panel)
    get = lambda name: ui_node(send, panel, "material.shader." + name)
    field = get("params.roughness")
    check(field["window"] == "main" and get("dirty")["value"] == "clean", field)

    def drag():
        button(send, "press", at(field, .25))
        button(send, "move", at(field, .51))
        moved = wait("live annotation preview", lambda: n if
                     (n := get("params.roughness"))["value"] != field["value"] else None)
        check(get("dirty")["value"] == "clean", "Drag rewrote Slang before release")
        return moved

    first = drag()
    # Send WM_KILLFOCUS only to this test's private GLFW window. The eventual
    # mouse-up must not commit an edit whose capture was already lost.
    private_keyboard(send.pid)(0x0008, 0, 0)
    wait("cancelled Slang drag", lambda: get("params.roughness")["value"] == field["value"])
    button(send, "release", at(field, .51))
    check(get("dirty")["value"] == "clean" and source.read_bytes() == original,
          "Losing capture committed the annotation")
    second = drag()
    button(send, "release", at(field, .51))
    wait("released annotation committed", lambda: get("dirty")["value"] == "dirty")
    check(get("params.roughness")["value"] == second["value"], "Normal release lost the live value")
    click(send, get("revert"))
    wait("original annotation restored", lambda: get("dirty")["value"] == "clean"
         and get("params.roughness")["value"] == field["value"])
    check(source.read_bytes() == original, "Changing a preview annotation wrote the source file")
    (out / "shader-drag.json").write_text(json.dumps(
        dict(original=field, cancelled=first, released=second), indent=2), encoding="utf-8")


def exercise_shader(send, project, out):
    path = "shaders/lib/pattern.slang"
    panel = "material:" + path
    shader = project / "assets" / path
    original = shader.read_bytes()
    copy = shader.with_name(shader.stem + "_draft.slang")
    marker = "/*editor_draft_marker*/"
    get = lambda name: ui_node(send, panel, "material.shader." + name)
    send("asset.open_material", path=path)
    check(get("dirty")["value"] == "clean", path)
    settings = ui_node(send, panel, "material.preview.settings")
    code_rect = get("code")["rect"]
    click(send, settings)
    intensity = ui_node(send, panel, "material.preview.light.intensity")
    check(not visible_material_items(send, panel, ("material.preview.source", "material.preview.compare",
          "material.level.start", "material.inspector.tabs")) and get("code")["rect"] == code_rect,
          "Slang preview exposed a material-only action or moved the code editor")
    pos = at(intensity, .32)
    button(send, "press", pos)
    button(send, "release", pos)
    light = wait("inline Slang preview light", lambda: (n if (n := ui_node(
        send, panel, "material.preview.light.intensity"))["value"] != intensity["value"] else None))
    click(send, ui_node(send, panel, "material.preview.settings"))
    wait("inline Slang inspector closed", lambda: not lookup(send, panel, "material.preview.light.intensity"))
    wait("Slang light reached the image", lambda: math.isclose(float(light["value"]), float(re.search(
        r"intensity=([\d.]+)", ui_node(send, panel, "material.preview.camera")["value"])[1]), abs_tol=.006))
    check(get("dirty")["value"] == "clean" and shader.read_bytes() == original, "Preview light edited Slang")
    send("ui.type", **target(get("code")), text=marker)
    wait("shader changed", lambda: get("dirty")["value"] == "dirty")
    # Simulate an external edit of the disposable project immediately before Ctrl+S.
    # The save check must not rely on the periodic timestamp poll.
    shortcut = target(get("code"))
    # Preserve size and timestamp so a periodic metadata poll cannot mask a broken save check.
    stamp = shader.stat()
    external = original.replace(b"====", b"----", 1)
    check(external != original, "Expected a comment header in the library source")
    shader.write_bytes(external)
    os.utime(shader, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
    send("ui.key", **shortcut, key="S", ctrl=1)
    wait("shader conflict", lambda: lookup(send, panel, "material.shader.save_copy"))
    check(shader.read_bytes() == external and get("dirty")["value"] == "dirty", "Shortcut overwrote external changes")
    click(send, get("save"))
    check(shader.read_bytes() == external and get("dirty")["value"] == "dirty", "Button overwrote external changes")
    click(send, get("save_copy"))
    wait("saved shader copy", copy.is_file)
    draft = copy.read_bytes()
    check(marker.encode() in draft and draft.replace(marker.encode(), b"", 1) == original, "Lost shader draft")
    check(shader.read_bytes() == external, "Saving a copy changed the external revision")
    click(send, get("revert"))
    wait("shader reloaded", lambda: get("dirty")["value"] == "clean")
    check(shader.read_bytes() == external, "Revert modified the file")
    send("ui.type", **target(get("code")), text=marker)
    wait("second shader draft", lambda: get("dirty")["value"] == "dirty")
    shader.write_bytes(original)
    wait("external shader change noticed", lambda: lookup(send, panel, "material.shader.overwrite"))
    click(send, get("overwrite"))
    wait("explicit shader overwrite", lambda: get("dirty")["value"] == "clean")
    check(shader.read_bytes().replace(marker.encode(), b"", 1) == external,
          "Explicit overwrite did not publish the reloaded draft")
    (out / "shader-conflict.json").write_text(json.dumps({
        "source": path, "copy": copy.name, "original": len(original),
        "external": len(external), "draft": len(draft)}), encoding="utf-8")


def exercise_diagnostics(send, project, out):
    """Compile real user-source errors and prove the chosen diagnostic moves the actual caret."""
    path = "shaders/material_shader.slang"
    panel = "material:" + path
    source = project / "assets" / path
    text = source.read_text(encoding="utf-8")
    body = "    Surface surface = MakeDefaultSurface();"
    check(text.count(body) == 1, "Expected the project's material Evaluate body")
    probes = ["    float diagValue%d = MissingSurfaceValue%d;" % (i, i) for i in range(16)]
    broken = text.replace(body, body + "\n" + "\n".join(probes))
    source.write_bytes(broken.encode())
    send("asset.open_material", path=path)
    get = lambda name: ui_node(send, panel, "material.shader." + name)
    wait("Slang diagnostic pages", lambda: lookup(send, panel, "material.shader.diagnostic.expand"), 45)
    first = get("diagnostic.expand")["label"]
    click(send, get("diagnostic.expand"))
    expanded = wait("expanded diagnostics", lambda: (label if (label := get("diagnostic.expand")["label"]) != first else None))
    pages = [expanded]
    while get("diagnostic.next")["enabled"]:
        click(send, get("diagnostic.next"))
        next_page = wait("next diagnostic page", lambda: (label if (label := get("diagnostic.expand")["label"]) != pages[-1] else None))
        check(next_page not in pages, pages)
        pages.append(next_page)
    # The last user diagnostic names the unresolved identifier. Backspace must
    # remove the space before that exact identifier, not the previous newline.
    token = "MissingSurfaceValue15"
    diag = get("diagnostic.15")
    check(diag["interactive"] and token in diag["value"] and "surface_user.slang" in diag["value"], diag)
    index = broken.index(token)
    row = broken.count("\n", 0, index) + 1
    column = index - broken.rfind("\n", 0, index)
    check(re.search(rf"(?<!\d){row}[^\d]*:{column}(?!\d)", diag["value"]), diag)
    click(send, diag)
    wait("diagnostic caret position", lambda: f"{row}:{column}" in get("status")["value"])
    send("ui.key", **target(get("code")), key="Backspace")
    wait("keystroke at diagnostic", lambda: get("dirty")["value"] == "dirty")
    click(send, get("save"))
    expected = broken[:index-1] + broken[index:]
    wait("saved diagnostic caret edit", lambda: source.read_bytes() == expected.encode())
    (out / "slang-diagnostics.json").write_text(json.dumps(
        dict(line=row, column=column, first=first, pages=pages, last=diag["value"]), ensure_ascii=False, indent=2),
        encoding="utf-8")


def exercise_texture(send, project, out, reload=False):
    panel = "texture_settings"
    first, second = "textures/quadrants.wtex", "textures/flat_normal.wtex"
    a, b = (project / "assets" / p for p in (first, second))
    artifact = a.with_suffix(".wtexc")
    report = out / "texture-session.json"
    get = lambda name: ui_node(send, panel, "texture." + name)
    digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()

    def open_asset(path):
        send("asset.open", path=path)
        wait("texture preview " + path, lambda: (n := lookup(send, panel, "texture.preview.image"))
             and ("source=" + path) in n["value"], 20)

    def check_artifact(payload):
        data = artifact.read_bytes()
        magic, version, header, fmt, flags, width, height = struct.unpack_from("<4sIIHHHH", data)
        check(magic == b"WLTX" and version == 1 and header < len(data) and not (flags & 1),
              ("Expected a non-sRGB WLTX artifact", data[:24]))
        check((width, height) == struct.unpack_from(">II", payload, 16), ("Image dimensions changed", width, height))

    open_asset(first)
    if reload:
        expected = json.loads(report.read_text(encoding="utf-8"))
        check(get("field.srgb")["value"] == expected["srgb"], "sRGB did not survive reload")
        check(digest(a) == expected["saved"] and digest(b) == expected["other"], "Reload changed one of the textures")
        check_artifact(a.read_bytes().split(b"---payload\n", 1)[1])
        return

    original = a.read_bytes()
    metadata, payload = original.split(b"---payload\n", 1)
    original_id = re.search(rb"(?m)^assetid: (.+)$", metadata)[1]
    other = digest(b)
    initial = get("field.srgb")["value"]
    click(send, get("field.srgb"))

    def options():
        choices = sorted((n for n in send("ui.tree") if n["visible"] and n["kind"] == "combo-option"
                          and n["panel"] == panel), key=lambda n: n["hitRect"][1])
        return choices if len(choices) == 3 else None

    choices = wait("texture sRGB choices", options)
    check(choices[0]["value"] == "true", ("Expected automatic sRGB", choices))
    off = choices[2]["label"]
    click(send, choices[2])
    wait("sRGB disabled", lambda: get("field.srgb")["value"] == off)
    click(send, get("preview.one_to_one"))
    zoom = wait("1:1 texture zoom", lambda: (v if "fit=0" in (v := get("preview.zoom")["value"]) else None))
    open_asset(second)
    open_asset(first)
    check(get("field.srgb")["value"] == off and get("preview.zoom")["value"] == zoom, "Texture session changed")
    check(a.read_bytes() == original and digest(b) == other, "Switching wrote a texture")
    click(send, get("undo"))
    wait("undo texture change", lambda: get("field.srgb")["value"] == initial)
    click(send, get("redo"))
    wait("redo texture change", lambda: get("field.srgb")["value"] == off)
    click(send, get("apply"))
    wait("applied and baked texture", lambda: artifact.is_file() and a.read_bytes() != original
         and get("status.badge")["value"] == "fresh", 20)
    saved, embedded = a.read_bytes().split(b"---payload\n", 1)
    check(original_id == re.search(rb"(?m)^assetid: (.+)$", saved)[1] and embedded == payload, "Changed texture identity or image")
    check(b"srgb: false" in saved and digest(b) == other, "Saved unexpected texture settings")
    check_artifact(payload)

    # An existing .png with a valid signature and truncated IHDR must fail before either file is replaced.
    source = out / "replacement.png"
    candidate = b.read_bytes().split(b"---payload\n", 1)[1]
    source.write_bytes(candidate[:20])
    before = digest(a), digest(artifact)
    field = "field.source/" + first
    entry = target(get(field))
    send("ui.type", **entry, text=source.as_posix())
    wait("replacement source entered", lambda: get(field)["value"] == source.as_posix())
    send("ui.key", **entry, key="Enter")
    click(send, get("apply"))
    rejection = wait("candidate failed image decoding", lambda:
                     (v if "decode failed" in (v := get("status.badge")["tooltip"]) else None))
    check((digest(a), digest(artifact)) == before and get(field)["value"] == source.as_posix(),
          "Rejected image replaced the embedded source, its artifact or the editable source field")
    source.write_bytes(candidate)
    click(send, get("apply"))
    wait("repaired image published", lambda: a.read_bytes().endswith(candidate) and
         get("status.badge")["value"] == "fresh" and digest(artifact) != before[1], 20)
    check_artifact(candidate)
    check(original_id == re.search(rb"(?m)^assetid: (.+)$", a.read_bytes())[1] and digest(b) == other,
          "Retry changed texture identity or sibling")
    report.write_text(json.dumps(dict(srgb=off, zoom=zoom, saved=digest(a), other=other, rejection=rejection,
        protected_asset=before[0], protected_artifact=before[1], replacement=digest(source)), indent=2), encoding="utf-8")


MODEL = "models/cloth/copper_load.wmodel"
SKELETON = "models/cloth/copper_load.wskeleton"
CLIP = "animation/walk.wclip"
GRAPH = "animation/locomotion.wanimgraph"
OTHER_GRAPH = "animation/other.wanimgraph"
APPLIED_SNAPSHOT = "animation/use_saved_snapshot.wanimgraph"


def prepare_motion(project):
    root = project / "assets"
    engine = Path(__file__).resolve().parents[2] / "Engine/content"
    (root / CLIP).parent.mkdir(exist_ok=True)
    # Use the actual mannequin's bone names, transforms and inverse bind matrices.
    # The adjacent, unskinned copper model intentionally shares none of its joints.
    skeleton = bytearray((engine / "models/characters/mannequin.wskeleton").read_bytes())
    bones, sockets, path_len = struct.unpack_from("<III", skeleton, 16)
    check(bones > 1 and not sockets, (bones, sockets))
    root_bone = 28 + path_len
    root_name_len = struct.unpack_from("<I", skeleton, root_bone)[0]
    root_transform = root_bone + 4 + root_name_len + 4
    socket_name = b"RootSocket"
    struct.pack_into("<I", skeleton, 20, 1)
    skeleton += struct.pack("<I", len(socket_name)) + socket_name + struct.pack("<i", 0) + skeleton[root_transform:root_transform + 40]
    (root / SKELETON).write_bytes(skeleton)
    source = bytearray((engine / "animation/mannequin_walk.wclip").read_bytes())
    if not struct.unpack_from("<Q", source, 8)[0]:
        struct.pack_into("<Q", source, 8, uuid.uuid4().int & 0xffffffffffffffff)
    old_len = struct.unpack_from("<I", source, 28)[0]
    clip = source[:28] + struct.pack("<I", len(SKELETON)) + SKELETON.encode() + source[32 + old_len:]
    check(b"NTFY" not in clip, "Source clip already has markers")
    (root / CLIP).write_bytes(clip)
    graph = (engine / "animation/mannequin_locomotion.wanimgraph").read_bytes()
    # Hold the preview at the template's measured walking sample, on the forward axis.
    speed = re.search(rb"sample: ([0-9.]+) 0 engine/animation/mannequin_walk\.wclip", graph)[1]
    graph = graph.replace(b"parameter: Speed float 0 ", b"parameter: Speed float " + speed + b" ")
    (root / GRAPH).write_bytes(graph)
    (root / OTHER_GRAPH).write_bytes(graph.replace(b"Mannequin Locomotion", b"Second Locomotion"))
    return {key: (root / key).read_bytes() for key in (MODEL, SKELETON, CLIP, GRAPH, OTHER_GRAPH)}


def exercise_motion(send, project, out, initial, reload=False, alternate=False):
    root = project / "assets"
    model = "model:" + MODEL
    skel = "model:" + SKELETON
    clip = "model:" + CLIP
    graph = "animgraph"

    def open_model(path):
        panel = "model:" + path
        send("asset.open", path=path)
        state = wait(path, lambda: (n if (n := lookup(send, panel, "model.document"))
                     and n["value"].startswith("loaded;") else None), 20)
        if path in (SKELETON, CLIP):
            check("preview=" + MODEL in state["value"] and re.search(r"unmatched=[1-9]", state["value"]), state)
        return state["value"]

    def open_graph(path):
        send("asset.open_animgraph", path=path)
        wait(path, lambda: (n := lookup(send, graph, "animgraph.document")) and n["label"] == path, 15)

    def visible_in_scroll(panel, key, anchor, delta=-3):
        window, x, y = at(ui_node(send, panel, anchor))
        for _ in range(24):
            n = lookup(send, panel, key)
            if n and n["hitRect"][3] >= n["rect"][3] * .75:
                return n
            send("ui.wheel", window=window, x=x, y=y+96, delta=delta)
            time.sleep(.12)
        raise RuntimeError(f"Could not scroll to {panel} {key}")

    def walk_point():
        return next((n for n in send("ui.tree") if n["panel"] == graph and n["kind"] == "blend-sample"
                     and n["label"].endswith("/mannequin_walk.wclip") and n["visible"] and n["hitRect"][3] > 5), None)

    def blend_weight(point):
        tooltip = point["tooltip"]
        weight = float(re.search(r"(\d+(?:\.\d+)?)%", tooltip)[1]) / 100
        speed = float(re.search(r"Speed ([\d.]+) m/s", tooltip)[1])
        return speed, weight

    def select_locomotion():
        if alternate:
            state = wait("Locomotion graph node", lambda: next((n for n in send("ui.tree")
                         if n["panel"] == graph and n["kind"] == "state-node" and n["visible"]
                         and n["label"].startswith("Locomotion")), None))
            for phase in ("move", "press", "release"):
                button(send, phase, at(state, .85, .32))
        else:
            click(send, ui_node(send, graph, "animgraph.state.row.Locomotion"))
        wait("Locomotion selected", lambda: "selected=Locomotion" in ui_node(send, graph, "animgraph.states.list")["value"])
        for _ in range(18):
            sample = walk_point()
            if sample:
                return sample
            canvas = ui_node(send, graph, "animgraph.state_graph.canvas")
            x, y, w, h = canvas["hitRect"]
            # Scroll the card below the state canvas. Wheel over the canvas changes graph zoom.
            send("ui.wheel", window=canvas["window"], x=round(x+w/2), y=round(y+h+36), delta=-3)
            time.sleep(.13)
        raise RuntimeError("Walking sample not visible")

    report = out / "motion.json"
    if reload:
        expected = json.loads(report.read_text(encoding="utf-8"))
        check("hulls=1" in open_model(MODEL), "Saved hull did not reload")
        open_model(SKELETON)
        check("markers=1" in open_model(CLIP), "Saved marker did not reload")
        open_graph(APPLIED_SNAPSHOT)
        saved = select_locomotion()
        check(saved["value"] == expected["original"] and list(blend_weight(saved)) == expected["original_blend"],
              "Use-saved did not retain the original sample and same-speed mix")
        open_graph(GRAPH)
        restored = select_locomotion()
        check(restored["value"] == expected["changed"], "Saved blend point did not reload")
        check(list(blend_weight(restored)) == expected["moved_blend"], "Reload changed the same-speed mix")
        check((root / SKELETON).read_bytes() == initial[SKELETON], "Skeleton changed after reload")
        return

    open_model(MODEL)
    physics = at(ui_node(send, model, "model.domain.segmented"), .84)
    for phase in ("move", "press", "release"):
        button(send, phase, physics)
    click(send, ui_node(send, model, "model.col.type_2"))
    click(send, visible_in_scroll(model, "model.col.act_generate", "model.domain.segmented"))
    wait("generated one hull", lambda: "hulls=1" in ui_node(send, model, "model.document")["value"])
    # Change the hull budget without changing the identity, byte count or write timestamp.
    model_path = root / MODEL
    stamp = model_path.stat()
    prefix, original_collision = initial[MODEL].rsplit(b"COLL", 1)
    original_limit = struct.unpack_from("<I", original_collision, 9)[0]
    revised_limit = original_limit // 2
    check(revised_limit >= 8, "Expected room for the copper model's eight hull corners")
    external = prefix + b"COLL" + original_collision[:9] + struct.pack("<I", revised_limit) + original_collision[13:]
    check(len(external) == len(initial[MODEL]) and external != initial[MODEL], "Invalid same-size external edit")
    try:
        model_path.write_bytes(external)
        os.utime(model_path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        check(model_path.stat().st_mtime_ns == stamp.st_mtime_ns, "Model timestamp not restored")
        click(send, visible_in_scroll(model, "model.col.act_save", "model.domain.segmented"))
        rejected = wait("same-stamp model conflict", lambda:
                        (n if "changed on disk" in (n := ui_node(send, model, "model.document"))["tooltip"] else None))
        check(";dirty;" in rejected["value"] and "hulls=1" in rejected["value"] and model_path.read_bytes() == external,
              "Conflicting model save overwrote the hull budget or lost the collision draft")
        (out / "model-conflict.json").write_text(json.dumps(dict(status=rejected, bytes=len(external),
            stamp=stamp.st_mtime_ns, external=hashlib.sha256(external).hexdigest()), indent=2), encoding="utf-8")
    finally:
        model_path.write_bytes(initial[MODEL])
        os.utime(model_path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
    click(send, visible_in_scroll(model, "model.col.act_save", "model.domain.segmented"))
    wait("collision saved", lambda: (root / MODEL).read_bytes() != initial[MODEL])
    # All mesh buffers, metadata and material slots precede COLL in this real v7 fixture.
    model_before, prior_collision = initial[MODEL].rsplit(b"COLL", 1)
    model_after, collision = (root / MODEL).read_bytes().rsplit(b"COLL", 1)
    check(model_after == model_before, "Collision save changed geometry or material slots")
    kind, count, threshold, limit, length = struct.unpack_from("<BIfII", collision)
    check(kind == 2 and count == 1 and threshold > 0 and limit > 0, (kind, count, threshold, limit))
    check(collision[5:17+length] == prior_collision[5:17+length], "Bake changed the profile or hull settings")
    hulls, cx, cy, cz, volume, vertex_count = struct.unpack_from("<IffffI", collision, 17 + length)
    check(hulls == 1 and volume > 0 and vertex_count == 8, (hulls, volume, vertex_count))
    corners = [struct.unpack_from("<fff", collision, 41 + length + i*12) for i in range(8)]
    # Standard WMDL v7 vertices end immediately before the 32-bit index stream.
    magic, version, _, layout, _, vertices, indices = struct.unpack_from("<4s6I", model_before)
    check((magic, version, layout) == (b"WMDL", 7, 1) and min(vertices, indices) > 0, "Unexpected copper mesh")
    end = len(model_before) - indices * 4
    positions = struct.iter_unpack("<3f20x", model_before[end-vertices*32:end])
    bounds = [(min(axis), max(axis)) for axis in zip(*positions)]
    check(len(set(corners)) == 8, "Duplicate AABB corners")
    for coords, center, (low, high) in zip(zip(*corners), (cx, cy, cz), bounds):
        check(set(coords) == {low, high} and math.isclose((low+high)/2, center, abs_tol=1e-5), corners)
    check(math.isclose(volume, math.prod(high-low for low, high in bounds), rel_tol=1e-5), (volume, bounds))
    check(not (out / "host" / MODEL).exists(), "Wrote into the process working directory")

    open_model(SKELETON)
    root_bone = wait("source root", lambda: next((n for n in send("ui.tree") if n["panel"] == skel
                     and n["kind"] == "tree-item" and n["label"] == "Root" and n["visible"]), None))
    click(send, root_bone)
    previous_stamp = (root / SKELETON).stat().st_mtime_ns
    click(send, ui_node(send, skel, "model.node.save"))
    wait("skeleton save", lambda: (root / SKELETON).stat().st_mtime_ns != previous_stamp)
    check((root / SKELETON).read_bytes() == initial[SKELETON], "Skeleton, socket or inverse bind data changed")
    open_model(CLIP)
    click(send, visible_in_scroll(clip, "model.clip.add_mk", "model.domain.segmented"))
    wait("marker authored", lambda: "markers=1" in ui_node(send, clip, "model.document")["value"])
    click(send, visible_in_scroll(clip, "model.clip.save_meta", "model.domain.segmented", delta=2))
    wait("clip save", lambda: (root / CLIP).read_bytes() != initial[CLIP])
    source, notify = (root / CLIP).read_bytes().rsplit(b"NTFY", 1)
    check(source == initial[CLIP], "Metadata edit changed the source clip tracks")
    states, markers, timestamp, size = struct.unpack_from("<IIfI", notify)
    duration = struct.unpack_from("<f", source, 16)[0]
    check(states == 0 and markers == 1 and 0 <= timestamp <= duration and notify[16:16+size] == b"FootL", notify)

    open_graph(GRAPH)
    sample = select_locomotion()
    original = sample["value"]
    original_blend = blend_weight(sample)
    check(math.isclose(original_blend[1], 1, abs_tol=1e-4), ("Expected a pure walk", sample))
    window, x, y = at(sample)
    for phase, dx in (("move", 0), ("press", 0), ("move", 9), ("move", 24), ("release", 24)):
        button(send, phase, (window, x+dx, y))
    changed = wait("moved walk sample", lambda: (n["value"] if (n := walk_point()) and n["value"] != original else None))
    moved_blend = blend_weight(wait("moved sample weights", walk_point))
    check(moved_blend[0] == original_blend[0] and 0 < moved_blend[1] < original_blend[1],
          ("Same speed should now blend toward idle", moved_blend, original_blend))
    open_graph(OTHER_GRAPH)
    open_graph(GRAPH)
    check(wait("restored walk sample", walk_point)["value"] == changed, "Switching lost the walk point")
    check((root / GRAPH).read_bytes() == initial[GRAPH] and (root / OTHER_GRAPH).read_bytes() == initial[OTHER_GRAPH],
          "Switching wrote an animation graph")
    mouse = native_mouse(send)
    key = private_keyboard(send.pid)
    history = []

    def check_history(action, keyboard, previous, expected, mix):
        control = "animgraph.toolbar." + action
        item = ui_node(send, graph, control)
        window, x, y = at(item)
        check(window == "main" and walk_point()["value"] == previous, ("Unexpected history state", action))
        release = (x, y)
        if keyboard:
            label = ui_node(send, graph, "animgraph.document")
            lx, ly, lw, lh = label["hitRect"]
            check(label["window"] == window and not label["interactive"] and min(lw, lh) > 0, label)
            release = (round(lx + lw/2), round(ly + lh/2))
        prior = set(send("ops.tail", count=64).splitlines())

        def events():
            return [line for line in send("ops.tail", count=64).splitlines() if line not in prior and
                    line.endswith(f" {item['id']} {graph}")]

        # A hidden window can lose Win32 capture to another host between two TCP commands.
        # Post both native edges together. For the keyboard case, release over the document
        # label so that the press only sets focus, then use the real private window's Enter.
        mouse(0x0200, (x, y))
        mouse(0x0201, (x, y), 1)
        mouse(0x0202, release)
        if keyboard:
            wait(action + " keyboard focus", lambda: ui_node(send, graph, control)["focused"])
            check(walk_point()["value"] == previous, "Releasing outside the history button activated it")
            down = 1 | (0x1C << 16)
            key(0x0100, 0x0D, down)
            key(0x0101, 0x0D, down | 0xC0000000)
        point = wait(action + " walk point", lambda:
                     (n if (n := walk_point()) and n["value"] == expected else None))
        check(blend_weight(point) == mix, (action, "Incorrect same-speed mix", point))
        observed = events()
        check([line.split()[2] for line in observed] ==
              ["input/press", "input/key-activate" if keyboard else "input/release"], (action, observed))
        history.append(dict(action=action, input="Enter" if keyboard else "mouse", events=observed,
                            sample=point["value"], blend=blend_weight(point)))

    for keyboard in (False, True):
        check_history("undo", keyboard, changed, original, original_blend)
        check_history("redo", keyboard, original, changed, moved_blend)
    (out / "motion-history.json").write_text(json.dumps(history, indent=2), encoding="utf-8")
    # Compare the actual reflected component to the persisted graph and to the in-memory draft.
    send("scene.create_entity", name="MotionBindingProbe")

    def binding():
        observed = send("scene.get", name="MotionBindingProbe", component="AnimGraphComponent",
                        property="AnimGraphAsset")
        return (json.loads(observed) if isinstance(observed, str) else observed)["component"]["value"]

    wait("selected binding target", lambda: ui_node(send, graph, "animgraph.toolbar.save_apply")["enabled"])
    click(send, ui_node(send, graph, "animgraph.toolbar.apply"))
    check(binding() == GRAPH and (root / GRAPH).read_bytes() == initial[GRAPH]
          and ui_node(send, graph, "animgraph.document")["value"] == "dirty", "Use-saved changed the draft")
    # Keep the exact bytes referenced by the component before the later save replaces that path.
    (root / APPLIED_SNAPSHOT).write_bytes((root / binding()).read_bytes())
    open_graph(OTHER_GRAPH)
    click(send, ui_node(send, graph, "animgraph.toolbar.apply"))
    check(binding() == OTHER_GRAPH, "Saved graph was not rebound")
    open_graph(GRAPH)
    try:
        (root / GRAPH).write_bytes(initial[GRAPH] + b"\n# external graph change\n")
        click(send, ui_node(send, graph, "animgraph.toolbar.save_apply"))
        check(binding() == OTHER_GRAPH and ui_node(send, graph, "animgraph.document")["value"] == "dirty",
              "Failed graph save changed the active binding")
    finally:
        (root / GRAPH).write_bytes(initial[GRAPH])
    click(send, ui_node(send, graph, "animgraph.toolbar.save_apply"))
    wait("graph saved", lambda: (root / GRAPH).read_bytes() != initial[GRAPH]
         and ui_node(send, graph, "animgraph.document")["value"] == "clean")
    check(binding() == GRAPH, "Save and apply did not bind the saved version")
    section = (root / GRAPH).read_text(encoding="utf-8").split("state Locomotion\n", 1)[1].split("\n\n", 1)[0]
    check("sync_phase: true" in section, "Saving the walking sample discarded authored state metadata")
    report.write_text(json.dumps(dict(original=original, changed=changed, corners=corners,
        original_blend=original_blend, moved_blend=moved_blend,
        vertices=vertices, bounds=bounds, volume=volume, profile=collision[17:17+length].decode(),
        clip_bytes=len(source), markers=markers), indent=2), encoding="utf-8")


def rule_values(file):
    rows = re.findall(r"Neighbors:\s*\[([0-9, ]+)\]", file.read_text(encoding="utf-8"))
    check(rows, file)
    return [[int(n) for n in row.split(",")] for row in rows]


def exercise_rule(send, project, out, reload=False):
    panel = "ruletile:" + RULE
    source = project / "assets" / RULE
    original = rule_values(source)
    send("asset.open", path=RULE)

    def get(key):
        return ui_node(send, panel, key)

    def neighbors():
        nodes = {n["id"]: n["value"] for n in send("ui.tree") if n["panel"] == panel and n["visible"]}
        return [int(nodes[widget("ruletile.rule.0.neighbor." + str(i))]) for i in range(8)]

    first = get("ruletile.rule.0.neighbor.0")
    second = get("ruletile.rule.0.neighbor.1")
    check(neighbors() == original[0], ("initial row", original[0], neighbors()))
    if reload:
        saved = json.loads((out / "rules.json").read_text(encoding="utf-8"))
        check(saved == original and saved[0] == neighbors(), ("independent reload", saved, original))
        return

    button(send, "press", at(first))
    for _ in range(4):
        check(neighbors() == original[0], "Rule advanced before release")
        time.sleep(.04)
    button(send, "move", at(second))
    button(send, "release", at(second))
    check(neighbors() == original[0], "Drag-in must not advance a neighbor")
    button(send, "press", at(first))
    time.sleep(.26)
    check(neighbors() == original[0], "Held press advanced a neighbor")
    button(send, "release", at(first))
    expected = [row.copy() for row in original]
    expected[0][0] = (expected[0][0] + 1) % 3
    wait("single rule change", lambda: neighbors() == expected[0])
    send("ui.invoke", window=second["window"], panel=panel, kind=second["kind"], id=second["id"])
    expected[0][1] = (expected[0][1] + 1) % 3
    wait("independent neighbor", lambda: neighbors() == expected[0])
    click(send, get("ruletile.save"))
    wait("rule document write", lambda: rule_values(source) == expected)
    (out / "rules.json").write_text(json.dumps(expected), encoding="utf-8")

    cells = ["ruletile.sandbox." + str(i) for i in range(3)]
    check(all(get(key)["value"] == "0" for key in cells), "Expected empty top edge")
    for name, value in (("left", "1"), ("right", "0")):
        button(send, "press", at(get(cells[0])), name)
        for key in cells[1:]:
            button(send, "move", at(get(key)), name)
        button(send, "release", at(get(cells[-1])), name)
        wait("sandbox stroke " + name, lambda: all(get(key)["value"] == value for key in cells))
    button(send, "press", at(first))
    button(send, "move", at(get(cells[0])))
    button(send, "release", at(get(cells[0])))
    check(get(cells[0])["value"] == "0" and neighbors() == expected[0], "Stroke leaked between controls")


def exercise_cloth(send, project, out):
    panel = "cloth:" + FLAG
    lines = (project / "assets" / FLAG).read_text(encoding="utf-8").splitlines()
    index = next(i for i, line in enumerate(lines) if line.startswith("Vertices:"))
    count = int(lines[index].split()[1])
    vertices = [tuple(map(float, line.split()[3:6])) for line in lines[index+1:index+1+count]]
    send("asset.open", path=FLAG)

    def get(key):
        return ui_node(send, panel, "cloth." + key)

    def status(key):
        return dict(v.split("=", 1) for v in get(key)["value"].split() if "=" in v)

    def camera():
        state = status("preview")
        return [float(state["center" + axis]) for axis in "XYZ"]

    preview = get("preview")
    wait("live cloth frames", lambda: int(status("timeline.status")["count"]) >= 8, 30)
    before = camera()
    button(send, "press", at(preview), "middle")
    wait("captured middle pan", lambda: status("preview")["gesture"] == "pan")
    button(send, "move", at(preview, .60), "middle")
    wait("cloth camera moved", lambda: math.dist(camera(), before) > 1e-5)
    first = camera()
    button(send, "move", at(preview, .70), "middle")
    wait("cloth camera stayed captured", lambda: math.dist(camera(), first) > 1e-5)
    button(send, "release", at(preview, .70), "middle")
    wait("cloth camera released", lambda: status("preview")["gesture"] == "none")
    after = camera()
    button(send, "move", at(preview))
    check(camera() == after, "Camera continued panning")

    chart = get("timeline.scrub")
    button(send, "press", at(chart, .15))
    wait("cloth review began", lambda: status("timeline.status")["mode"] == "review")
    start = int(status("timeline.status")["index"])
    button(send, "move", at(chart, .75))
    wait("cloth recording scrubbed", lambda: int(status("timeline.status")["index"]) > start)
    button(send, "release", at(chart, .75))
    wait("cloth review released", lambda: status("timeline.status")["dragging"] == "0")
    review = status("timeline.status")
    check(abs(int(review["index"]) - .75 * (int(review["count"]) - 1)) <= 1, review)
    click(send, get("timeline.live"))
    wait("cloth returned to live", lambda: status("timeline.status")["mode"] == "live")
    click(send, get("layout2d"))
    wait("2D layout", lambda: not lookup(send, panel, "cloth.preview"))
    pattern = get("pattern")
    check(int(status("pattern")["vertices"]) == count, "Wrong rest mesh")
    button(send, "press", at(pattern, .005, .005))
    button(send, "move", at(pattern, .5, .5))
    wait("UV selection still held", lambda: status("pattern")["gesture"] == "box")
    button(send, "move", at(pattern, .995, .995))
    button(send, "release", at(pattern, .995, .995))
    wait("UV selection equals the real rest mesh", lambda: int(status("pattern")["selected"]) == count)

    # Project the actual fixture UVs with the same normalized fit as ClothPattern.
    x, y, w, h = pattern["rect"]
    u, v, pin = zip(*vertices)
    scale = .96 * min(w, h) / max(max(u) - min(u), max(v) - min(v))
    samples = [u.index(min(u)), u.index(max(u))]
    check(pin[samples[0]] != pin[samples[1]], "Flag fixture needs a pinned and an unpinned edge")

    def read_pin(i):
        px = x + w/2 + scale * (u[i] - (min(u) + max(u))/2)
        py = y + h/2 + scale * (v[i] - (min(v) + max(v))/2)
        button(send, "move", (pattern["window"], round(px), round(py)))
        wait("hover real vertex " + str(i), lambda: int(status("pattern")["hover"]) == i)
        state = status("pattern")
        check(state["channel"] == "0", state)
        return float(state["weight"])

    original = [pin[i] for i in samples]
    check([read_pin(i) for i in samples] == original, "UV weights differ from the fixture")
    ramp = lookup(send, panel, "cloth.ramp")
    if not ramp:
        window, sx, sy = at(get("weights"))
        send("ui.wheel", window=window, x=sx, y=sy+90, delta=-20)
        ramp = get("ramp")
    click(send, ramp)
    wait("gradient armed", lambda: status("pattern")["armed"] == "1")
    distance = .3 * min(w, h) / w
    button(send, "press", at(pattern, .5 - distance))
    button(send, "move", at(pattern))
    wait("UV gradient still held", lambda: status("pattern")["gesture"] == "ramp")
    button(send, "release", at(pattern, .5 + distance))
    wait("gradient committed", lambda: status("pattern")["armed"] == "0" and get("undo")["enabled"])
    painted = [read_pin(i) for i in samples]
    check(painted == [0., 1.] and painted != original, ("gradient endpoints", painted, original))
    click(send, get("undo"))
    wait("gradient undo", lambda: get("redo")["enabled"])
    restored = [read_pin(i) for i in samples]
    check(restored == original, ("weight undo", restored, original))
    (out / "cloth.json").write_text(json.dumps(dict(camera=[before, first, after], review=review,
        vertices=count, sampled=samples, weights=[original, painted, restored]), indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--model-only", action="store_true")
    parser.add_argument("--alternate-navigation", action="store_true",
                        help="Also exercise opening the new child explicitly or selecting a graph node on the canvas.")
    parser.add_argument("--diagnostics-only", action="store_true")
    parser.add_argument("--texture-shader-only", action="store_true")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), output, args.config)
    project = project_copy(output)
    if args.texture_shader_only:
        with editor(exe, project, output, "shader-texture") as control:
            exercise_shader(control, project, output)
            exercise_texture(control, project, output)
        with editor(exe, project, output, "texture-reload") as control:
            exercise_texture(control, project, output, reload=True)
        print("PASS: Slang conflicts, texture session, bake and reload")
        raise SystemExit(0)
    if args.diagnostics_only:
        with editor(exe, project, output, "slang-diagnostics", width=1920, height=1200) as control:
            exercise_diagnostics(control, project, output)
        print("PASS: real Slang diagnostic list, paging and caret line/column")
        raise SystemExit(0)
    if args.model_only:
        fixtures = prepare_motion(project)
        for reload in (False, True):
            label = "motion-reload" if reload else "motion-edit"
            with editor(exe, project, output, label, width=1920, height=1600) as control:
                try:
                    exercise_motion(control, project, output, fixtures, reload, args.alternate_navigation)
                finally:
                    (output / (label + "-tree.json")).write_text(json.dumps(control("ui.tree"),
                        ensure_ascii=False, indent=2), encoding="utf-8")
        print("PASS: model collision geometry, skeleton and clip source preservation, graph sessions and reload")
        raise SystemExit(0)
    with editor(exe, project, output, "shader-drag", width=1920, height=1200, language="en") as control:
        exercise_shader_drag_cancel(control, project, output)
    with editor(exe, project, output, "panel-input") as control:
        exercise(control, project, output, args.alternate_navigation)
        try:
            exercise_shader(control, project, output)
            exercise_texture(control, project, output)
            exercise_rule(control, project, output)
            exercise_cloth(control, project, output)
        finally:
            (output / "canvas-tree.json").write_text(json.dumps(control("ui.tree"), ensure_ascii=False, indent=2),
                                                     encoding="utf-8")
    with editor(exe, project, output, "panel-reload") as control:
        child = json.loads((output / "material-child.json").read_text(encoding="utf-8"))
        control("asset.open_material", path=child["child"])
        reloaded = ui_node(control, "material:" + child["child"], SLIDER)
        check(math.isclose(float(reloaded["value"]), child["value"], abs_tol=.0051), ("Reloaded material", reloaded))
        for path, expected in ((child["child"], child["value"]), (child["parent"], child["parent_value"])):
            data = control("material.get", path=path)
            material = json.loads(data) if isinstance(data, str) else data
            check(math.isclose(material["metallic"], expected, abs_tol=.0011), (path, material))
        exercise_texture(control, project, output, reload=True)
        exercise_rule(control, project, output, reload=True)
    print("PASS: material history, shader conflicts, texture sessions and bake, rule activation and reload, sandbox, cloth pan, timeline, box and gradient undo")
