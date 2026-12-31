"""Material inspector layout, field binding and edit isolation in an independent example project.

python -B tests/Ui/MaterialFieldSmoke.py --build build/x64-Debug --out build/field-smoke
"""
import argparse
import math
from pathlib import Path
import re
import time

from AssetPreviewSmoke import loaded, ppm, write
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorSceneInputSmoke import private_keyboard
from EditorPanelInputSmoke import (CHROME, MORE_MENU, SLIDER, at, button, click, lookup, material_menu,
                                   material_tab, target, ui_node, visible_material_items)
from GameUiSmoke import project_copy


SHOWCASE = "materials/examples/ShowcaseMaterial.wmat"
CHROME_PANEL = "material:" + CHROME


def chrome(send):
    return loaded(send("material.get", source="draft", path=CHROME))


def press_release(send, pos):
    button(send, "press", pos)
    button(send, "release", pos)


def inspect_layout_hysteresis(send, panel, fixed_height):
    keys = ("material.narrow.tabs", "material.inspector.tabs", "material.splitter", "material.save")
    samples = []

    def resize(width, height, expected):
        send("ui.resize", panel=panel, width=width, height=height)
        first = ui_node(send, panel, "material.save")["frame"]

        def updated():
            nodes = visible_material_items(send, panel, keys)
            if "material.save" in nodes and nodes["material.save"]["frame"] >= first + 3:
                return nodes

        nodes = wait("resized floating studio", updated)
        single = "material.narrow.tabs" in nodes
        check(single != ("material.inspector.tabs" in nodes), ("Conflicting layout tabs", nodes))
        layout = "single" if single else "columns" if "material.splitter" in nodes else "stacked"
        samples.append((width, height, nodes["material.save"]["frame"], layout))
        check(layout == expected, ("Layout toggled inside the recovery band", expected, samples))

    # The 1x layout leaves 660 logical pixels after four 8 px margins, and
    # needs 236 + 8 + 220 available pixels for the preview and inspector stack.
    resize(690, 840, "stacked")
    resize(694, 840, "stacked")
    resize(710, 840, "columns")
    edge = round(fixed_height + 236 + 8 + 220)
    resize(640, edge + 18, "stacked")
    for i in range(30):
        resize(640, edge + (2 if i % 2 else -2), "single")
    resize(640, edge + 18, "stacked")
    resize(760, 470, "columns")
    return samples


def inspect_splitter(send, out):
    panel = CHROME_PANEL
    evidence = {}
    keys = ("material.splitter", "material.search", "material.validation.toggle", SLIDER, "material.roughness")

    def measure(name, expected, floating=False):
        def ready():
            nodes = visible_material_items(send, panel, keys)
            if len(nodes) != len(keys):
                return None
            split = nodes["material.splitter"]
            if (split["window"] != "main") == floating and float(split["value"]) == expected:
                return nodes
        nodes = wait(name, ready, 15)
        # Measure actual toolbar bounds too, independently of the splitter's reported value.
        left = nodes["material.search"]["rect"][0]
        x, _, width, _ = nodes["material.validation.toggle"]["rect"]
        check(abs(x + width - left - expected) <= 1, (name, nodes))
        metallic, roughness = nodes[SLIDER]["rect"], nodes["material.roughness"]["rect"]
        x, y, w, h = metallic
        rx, ry, rw, rh = roughness
        check(left <= x == rx and w == rw and w > 0 and x + w <= left + expected
              and h == rh == 24 and ry - y == 32, (name, metallic, roughness))
        evidence[name] = nodes
        return nodes["material.splitter"]

    def drag(split, dx):
        window, x, y = at(split)
        button(send, "press", (window, x, y))
        button(send, "move", (window, x + dx, y))
        button(send, "release", (window, x + dx, y))

    drag(measure("attached", 416), -180)
    drag(measure("maximum", 480), 220)
    measure("minimum", 320)
    send("ui.detach", panel=panel)
    measure("floating", 352, True)
    # Remove the open combo's anchor by resizing the native host. Its previous
    # popup must not remain in the input stack and swallow the next click.
    send("ui.resize", panel=panel, width=920, height=930)
    blend = ui_node(send, panel, "material.blend")
    click(send, blend)
    option = f"{blend['id']}.option.2"
    evidence["open before resize"] = ui_node(send, panel, option)
    send("ui.resize", panel=panel, width=760, height=470)
    wait("blend popup unmounted", lambda: not lookup(send, panel, "material.blend")
         and not lookup(send, panel, option) and lookup(send, panel, "material.base"))
    image = ui_node(send, panel, "material.preview")
    check(image["rect"][2] == image["rect"][3] and image["rect"][2] >= 288, ("760x470 preview", image))
    evidence["760x470"] = image
    frame = out / "host" / "studio-760x470.ppm"
    send("capture.float", panel=panel, path=frame.as_posix())
    wait("760x470 studio capture", lambda: ppm(frame), 20)
    color = ui_node(send, panel, "material.base")
    click(send, color)
    picker = ui_node(send, panel, f"{color['id']}.sv.0")
    evidence["first click after resize"] = picker
    send("ui.key", **target(picker), key="Escape")
    wait("floating picker dismissed", lambda: not lookup(send, panel, f"{color['id']}.sv.0"))
    drag(measure("floating restored", 352, True), 16)
    resized = measure("floating resized", 336, True)
    evidence["layout edges"] = inspect_layout_hysteresis(send, panel, 470 - resized["rect"][3])
    measure("floating width after layout changes", 336, True)
    send("ui.attach", panel=panel)
    split = measure("attached restored", 320)
    click(send, split)
    click(send, split)
    measure("double-click reset", 416)
    check(not chrome(send)["dirty"], "Resizing or moving the inspector edited the material")
    write(out / "splitter.json", evidence)


def search(send, panel, text):
    entry = ui_node(send, panel, "material.search")
    click(send, entry)
    send("ui.key", **target(entry), key="A", ctrl=1)
    time.sleep(.10)
    if text:
        # ui.type clicks again, collapsing the selection we just established.
        post = private_keyboard(send.pid)
        for char in text:
            post(0x0102, ord(char), 1)
        wait("typed " + text, lambda: ui_node(send, panel, "material.search")["value"] == text)
    else:
        send("ui.key", **target(entry), key="Backspace")
    time.sleep(.12)


def inspect_fields(send, project, out, language, expected=None):
    panel = "material:" + SHOWCASE
    get = lambda key: ui_node(send, panel, key)
    find = lambda key: lookup(send, panel, key)
    send("asset.open_material", path=SHOWCASE)
    search(send, panel, "uvScale")
    check(get("material.fields.matches")["value"] == "1", "Public UV field was not the sole match")
    uv = get("material.param.uvScale.value")
    check(uv["tooltip"].splitlines()[0] == uv["label"] and ": =" not in uv["tooltip"], uv)
    check(not find("material.fields.empty") and not find(SLIDER), "Public and built-in filters diverged")
    if language == "zh-CN":
        check(uv["label"] == "UV 缩放", uv)
        search(send, panel, "缩放")
        check(get("material.param.uvScale.value")["value"] == uv["value"], uv)
    search(send, panel, "no_such_material_field_195")
    check(get("material.fields.matches")["value"] == "0" and get("material.fields.empty"),
          "An empty search retained unrelated rows")
    search(send, panel, "patternAmount")
    slider = get("material.shader.params.patternAmount")
    before = float(get("material.param.patternAmount.value")["value"])
    if expected is not None:
        check(math.isclose(before, expected, abs_tol=.0011), ("independent reload", before, expected))
        check(get("material.param.patternAmount.source")["value"] == "override", "Lost saved override")
        return before
    source = project / "assets" / SHOWCASE
    original = source.read_bytes()
    press_release(send, at(slider, .16))
    changed = wait("public parameter changed", lambda:
                   (n if abs((n := float(get("material.param.patternAmount.value")["value"])) - before) > .01 else None))
    check(slider["rect"] == get("material.shader.params.patternAmount")["rect"], "Override moved its slider")
    check(source.read_bytes() == original, "Editing the draft published the asset")
    click(send, get("material.fields.revert.shader"))
    click(send, get("material.fields.menu.confirm"))
    wait("reverted all public parameters", lambda: get("material.param.patternAmount.source")["value"] == "shader-default")
    search(send, panel, "uvScale")
    check(get("material.param.uvScale.source")["value"] == "shader-default", "Group reset skipped a filtered row")
    click(send, get("material.undo"))
    wait("group undo", lambda: get("material.param.uvScale.source")["value"] == "override")
    search(send, panel, "patternAmount")
    check(math.isclose(float(get("material.param.patternAmount.value")["value"]), changed, abs_tol=.0011),
          "One undo failed to restore all public overrides")
    click(send, get("material.save"))
    wait("parameter on disk", lambda: re.search(rb"(?m)^\s*patternAmount:\s*[-+\d.]", source.read_bytes()))
    check(re.search(rb"(?m)^AssetId:\s*(\S+)", source.read_bytes())[1] ==
          re.search(rb"(?m)^AssetId:\s*(\S+)", original)[1], "Field edit replaced the asset identity")
    write(out / "public-fields.json", dict(uv=uv, before=before, changed=changed))
    return changed


def inspect_render_options(send, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    find = lambda key: lookup(send, panel, key)
    header = "material.section.blend"
    checkbox = "material.doublesided"
    scroll = "material.fields.scroll"
    viewport = get(scroll)
    x, y, w, h = viewport["rect"]
    send("ui.wheel", window=viewport["window"], x=round(x + w/2), y=round(y + h/2), delta=-24)
    wait("scrolled to render options", lambda: get(scroll)["value"] != viewport["value"] and find("material.blend"))
    initial = chrome(send)["doubleSided"]
    section = get(header)
    check(section["value"].startswith("expanded"), section)
    press_release(send, at(section, .05))
    wait("collapsed render options", lambda: get(header)["value"].startswith("collapsed") and not find("material.blend"))
    folded, toggle = get(header), get(checkbox)
    sx, sy, sw, sh = folded["rect"]
    tx, ty, tw, th = toggle["rect"]
    check(sx + sw <= tx and abs(sy + sh/2 - ty - th/2) <= 1 and tw > th
          and toggle["kind"] == "checkbox" and toggle["label"], (folded, toggle))
    check(chrome(send)["doubleSided"] == initial, "Folding the section changed its checkbox")
    # Exercise both the caption and the check mark while the group's contents are hidden.
    for fraction, expected in ((.75, not initial), (.12, initial)):
        press_release(send, at(get(checkbox), fraction))
        wait("collapsed two-sided checkbox", lambda: chrome(send)["doubleSided"] == expected
             and get(checkbox)["value"] == str(expected).lower())
        check(get(header)["value"].startswith("collapsed") and not find("material.blend"),
              "Toggling the header checkbox expanded the section")
    saved = get(scroll)["value"]
    check(re.fullmatch(r"scroll=[1-9]\d*/\d+", saved), ("expected nonzero scroll", saved))
    search(send, panel, "alpha_cutoff")
    blend = get("material.blend")
    cutoff = get("material.alpha_cutoff")
    check(blend["enabled"] and blend["interactive"] and blend["rect"][1] < cutoff["rect"][1]
          and not cutoff["enabled"] and get("material.alpha_cutoff.inactive")["value"], (blend, cutoff))
    click(send, blend)
    click(send, get(f"{blend['id']}.option.2"))  # Masked
    wait("masked material enables cutoff", lambda: chrome(send)["blendMode"] == 2
         and get("material.alpha_cutoff")["enabled"] and not find("material.alpha_cutoff.inactive"))
    masked = get("material.blend")
    check(masked["rect"] == blend["rect"] and masked["value"] != blend["value"] and masked["enabled"],
          ("Enabling the cutoff moved or failed to update its parent", blend, masked))
    click(send, get("material.undo"))
    wait("restore opaque mode", lambda: chrome(send)["blendMode"] == 0 and not get("material.alpha_cutoff")["enabled"]
         and get("material.blend")["value"] == blend["value"] and get("material.blend")["enabled"])
    click(send, get("material.search.clear"))
    wait("restore scrolled and folded group", lambda: not find("material.search.clear")
         and get(scroll)["value"] == saved and get(header)["value"].startswith("collapsed"))
    check(not find("material.blend") and get(header)["rect"] == folded["rect"]
          and get(checkbox)["rect"] == toggle["rect"], "Clearing search moved or reopened the group")
    write(out / "render-options.json", dict(scroll=saved, folded=folded, toggle=toggle, blend=blend,
                                            masked=masked, cutoff=cutoff))


def inspect_texture_attachment(send, project, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    before = chrome(send)
    source = project / "assets/materials/cloth/picnic_check.wmat"
    texture = re.search(r'(?m)^AlbedoTexture:\s*"([^"]+)"', source.read_text(encoding="utf-8-sig"))[1]
    check(not before["albedo"] and (project / "assets" / texture).is_file(), (texture, before))
    field, color = get("material.albedo"), get("material.base")
    for control in (color, get(SLIDER), get("material.roughness")):
        lines = control["tooltip"].splitlines()
        check(len(lines) > 1 and lines[0] == control["label"] and lines[1] != lines[0],
              ("Duplicate or missing localized field name", control))
    check("(none)" not in field["tooltip"] and "选择基础色贴图" in field["tooltip"], field)
    x, y, w, h = field["hitRect"]
    bx, by, bw, bh = color["hitRect"]
    check(w == h == bh == 24 and y == by and x >= bx + bw and field["kind"] == "asset-reference",
          ("inline albedo picker", field, color))

    def picker(part):
        key = int(field["id"]) ^ widget(part)
        return wait(part, lambda: next((n for n in send("ui.tree") if n["panel"] == panel and n["visible"]
                                        and n["window"] == field["window"] and int(n["id"]) == key), None), 15)

    click(send, field)
    click(send, picker("cancel"))
    check(not chrome(send)["dirty"] and not get("material.undo")["enabled"], "Cancel created an edit")
    click(send, get("material.albedo"))
    send("ui.type", **target(picker("asset.search")), text=Path(texture).stem)
    choice = picker("choice:" + texture)
    check(not chrome(send)["albedo"] and choice["value"] == texture, "Search changed the draft")
    click(send, choice)
    wait("assigned albedo", lambda: chrome(send)["albedo"] == texture and get("material.albedo")["value"] == texture)
    attached = get("material.albedo")
    check(attached["rect"][1] >= by + bh and attached["rect"][2] > 72 and attached["id"] == field["id"]
          and chrome(send)["baseColor"] == before["baseColor"], ("bound albedo child", attached))
    click(send, get("material.undo"))
    wait("undo restores inline picker", lambda: get("material.albedo")["rect"] == field["rect"]
         and not chrome(send)["albedo"] and not chrome(send)["dirty"])
    write(out / "albedo.json", dict(inline=field, bound=attached, texture=texture))


def inspect_coat(send, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    search(send, panel, "clearcoat_roughness")
    coat, rough = "material.clearcoat", "material.clearcoat_roughness"
    parent = get(coat)
    check(float(parent["value"]) == 0 and not get(rough)["enabled"] and get(rough + ".inactive")["value"],
          "The disabled clear coat field must explain how to activate it")
    press_release(send, at(parent, .22))
    wait("active coat roughness", lambda: get(rough)["enabled"])
    initial = get(rough)
    check(initial["tooltip"].startswith(initial["label"] + "\n") and "0.0096" in initial["tooltip"], initial)
    press_release(send, at(initial, .38))
    changed = wait("changed coat roughness", lambda: (n if (n := get(rough))["value"] != initial["value"] else None))
    click(send, get("material.prop.clearcoat.reset"))
    wait("disabled coat keeps its child", lambda: not get(rough)["enabled"] and get(coat)["rect"] == parent["rect"])
    click(send, get("material.undo"))
    wait("re-enabled coat keeps roughness", lambda: get(rough)["enabled"] and get(rough)["value"] == changed["value"])
    click(send, get("material.undo"))
    wait("undo clear coat roughness", lambda: get(rough)["value"] == initial["value"])
    click(send, get("material.undo"))
    wait("undo clear coat", lambda: not get(rough)["enabled"] and not chrome(send)["dirty"])
    click(send, get("material.search.clear"))
    write(out / "coat.json", dict(parent=parent, before=initial, after=changed))


def inspect_scroll_edges(send, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    find = lambda key: lookup(send, panel, key)
    scroll = "material.fields.scroll"
    viewport = get(scroll)
    x, y, _, h = viewport["rect"]
    wheel_x, wheel_y = round(x + 16), round(y + h / 2)

    def wheel(delta):
        send("ui.wheel", window=viewport["window"], x=wheel_x, y=wheel_y, delta=delta)
        # ui.wheel queues input. Measure from the first tree *after* dispatch:
        # serializing the preceding tree can itself take several frames. The
        # shortened scroll range is published on the next layout after scrolling.
        frame = get(scroll)["frame"]
        return wait("wheel consumed", lambda: (n if (n := get(scroll))["frame"] >= frame + 4 else None))

    def bottom():
        pos = wheel(-24)
        check(re.fullmatch(r"scroll=([1-9]\d*)/\1", pos["value"]), ("not at list end", pos))
        return pos

    check(not find("material.search.clear") and not chrome(send)["dirty"], "Expected unfiltered, clean chrome")
    color = get("material.base")
    click(send, color)
    picker_key = f"{color['id']}.sv.0"
    picker = get(picker_key)
    check(picker["kind"] == "color-area" and wheel_x < picker["rect"][0] - 16, (picker, wheel_x))
    blocked = wheel(-24)
    check(blocked["value"] == viewport["value"] and get("material.base")["rect"] == color["rect"]
          and get(picker_key)["rect"] == picker["rect"], "Wheel outside the picker displaced its owning row")
    send("ui.key", **target(picker), key="Escape")
    wait("color picker dismissed", lambda: not find(picker_key))
    resumed = bottom()
    check(resumed["value"] != blocked["value"] and not find("material.base") and not chrome(send)["dirty"],
          "Escape did not release the scroll area cleanly")

    coat, rough = "material.clearcoat", "material.clearcoat_roughness"
    check(not find(rough) and float(get(coat)["value"]) == 0, "Expected uncoated chrome")
    press_release(send, at(get(coat), .22))
    wait("unfiltered clear coat roughness", lambda: find(rough) and get(rough)["enabled"])
    bottom()
    coated = get(coat)
    click(send, get("material.prop.clearcoat.reset"))
    wait("unfiltered clear coat removed", lambda: float(get(coat)["value"]) == 0 and not find(rough))
    uncoated = get(coat)
    check(coated["rect"] == uncoated["rect"], ("Clear coat moved at the list end", coated, uncoated))
    click(send, get("material.undo"))
    wait("restore clear coat roughness", lambda: find(rough) and get(rough)["enabled"])
    click(send, get("material.undo"))
    wait("undo clear coat at list end", lambda: not find(rough) and not chrome(send)["dirty"])
    wheel(24)
    check(bottom()["value"] == resumed["value"], "Clear coat left extra space after scrolling")

    # Revealing the cutoff increases the list height. Scroll to the new end before hiding it.
    blend, cutoff = "material.blend", "material.alpha_cutoff"
    opaque = get(blend)
    check("Opaque" not in opaque["tooltip"] and "不透明" in opaque["tooltip"], opaque)
    check(chrome(send)["blendMode"] == 0 and not find(cutoff), "Expected opaque material without cutoff")
    click(send, opaque)
    click(send, get(f"{opaque['id']}.option.2"))
    wait("unfiltered masked cutoff", lambda: chrome(send)["blendMode"] == 2 and get(cutoff)["enabled"])
    check(get(blend)["rect"] == opaque["rect"], "Opening the cutoff moved the blend control")
    end = bottom()
    masked, child = get(blend), get(cutoff)
    check("Masked" not in masked["tooltip"] and "镂空裁切" in masked["tooltip"], masked)
    check(child["rect"][1] > masked["rect"][1], (masked, child))
    click(send, masked)
    click(send, get(f"{masked['id']}.option.0"))
    wait("unfiltered cutoff removed", lambda: chrome(send)["blendMode"] == 0 and not find(cutoff))
    restored = get(blend)
    check(restored["rect"] == masked["rect"] and restored["value"] == opaque["value"],
          ("Closing the cutoff at the list end moved the blend control", masked, restored))
    click(send, get("material.undo"))
    wait("undo opaque", lambda: chrome(send)["blendMode"] == 2 and get(cutoff)["enabled"])
    click(send, get("material.undo"))
    wait("undo masked", lambda: chrome(send)["blendMode"] == 0 and not chrome(send)["dirty"] and not find(cutoff))
    top, base = wheel(24), get("material.base")
    check(top["value"] == viewport["value"] and base["rect"] == color["rect"],
          ("Scrolling back left extra space in the list", viewport, top, color, base))
    write(out / "scroll-edges.json", dict(picker=picker, blocked=blocked, resumed=resumed, end=end,
                                         coated=coated, uncoated=uncoated, masked=masked, cutoff=child,
                                         restored=restored, initial=viewport, top=top))


def inspect_wrinkle_parent(send, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    search(send, panel, "wrinkle_normal")
    parent, child = "material.subsurface", "material.wrinkle_normal_tex"
    weight, texture = get(parent), get(child)
    check(get("material.fields.matches")["value"] == "1" and weight["enabled"] and weight["interactive"]
          and float(weight["value"]) == 0 and weight["rect"][1] < texture["rect"][1]
          and not texture["enabled"] and get(child + ".inactive")["value"], (weight, texture))
    press_release(send, at(weight, .22))
    wait("subsurface enables wrinkle normal", lambda: float(get(parent)["value"]) > 0 and get(child)["enabled"]
         and not lookup(send, panel, child + ".inactive"))
    enabled = get(child)
    check(enabled["kind"] == "asset-reference" and enabled["interactive"] and get(parent)["rect"] == weight["rect"],
          (weight, enabled))
    click(send, get("material.undo"))
    wait("undo subsurface", lambda: float(get(parent)["value"]) == 0 and not get(child)["enabled"]
         and not chrome(send)["dirty"])
    click(send, get("material.search.clear"))
    wait("wrinkle search cleared", lambda: not lookup(send, panel, "material.search.clear") and lookup(send, panel, SLIDER))
    write(out / "wrinkle-parent.json", dict(weight=weight, inactive=texture, enabled=enabled))


def type_number(send, panel, text, key=SLIDER):
    def field():
        return ui_node(send, panel, key)

    # Click the numeric value at the right of the track.
    node = field()
    window, right, y = at(node, 1)
    press_release(send, (window, right - round(node["rect"][3]), y))
    edit = wait("numeric input", lambda: (n if (n := field())["kind"] == "text-field" else None))
    send("ui.key", **target(edit), key="A", ctrl=1)
    time.sleep(.1)
    post = private_keyboard(send.pid)
    for char in text:
        post(0x0102, ord(char), 1)
    return wait("numeric text " + text, lambda: (n if (n := field())["value"].rstrip("° ") == text else None))


def inspect_builtin(send, project, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    material = lambda: chrome(send)

    send("asset.open_material", path=CHROME)
    original = (project / "assets" / CHROME).read_bytes()
    inspect_splitter(send, out)
    inspect_texture_attachment(send, project, out)
    inspect_coat(send, out)
    inspect_scroll_edges(send, out)
    inspect_wrinkle_parent(send, out)
    metallic, roughness = get(SLIDER), get("material.roughness")
    search(send, panel, "doublesided")
    toggle = get("material.doublesided")
    check(toggle["label"] and toggle["kind"] == "checkbox", toggle)
    initial = material()["doubleSided"]
    for expected in (not initial, initial):
        click(send, get("material.doublesided"))
        wait("two-sided checkbox", lambda: material()["doubleSided"] == expected
             and get("material.doublesided")["value"] == str(expected).lower())
    click(send, get("material.search.clear"))
    # An empty WUI text field exposes the localized placeholder as its value.
    wait("clear search", lambda: not lookup(send, panel, "material.search.clear")
         and get("material.search")["focused"] and lookup(send, panel, SLIDER))
    check(get(SLIDER)["rect"] == metallic["rect"] and get("material.roughness")["rect"] == roughness["rect"],
          "Clearing search did not restore the aligned controls")
    inspect_render_options(send, out)
    search(send, panel, "format")
    check(int(get("material.format")["value"]) == int(re.search(rb"(?m)^FormatVersion:\s*(\d+)", original)[1]),
          "Format version must be read from the file")
    search(send, panel, "asset_id")
    check(int(get("material.asset_id")["value"], 16) == int(re.search(rb"(?m)^AssetId:\s*(\S+)", original)[1], 16),
          "Asset identity and version differ")
    search(send, panel, "metallic")
    value = material()["metallic"]
    edit = type_number(send, panel, "-")
    get("material.fields.pending")
    check(material()["metallic"] == value, "Unfinished number leaked into material")
    image = get("material.preview")["rect"]
    material_tab(send, panel, 1)
    check(not lookup(send, panel, SLIDER) and not lookup(send, panel, "material.search")
          and get("material.preview")["rect"] == image and material()["metallic"] == value,
          "Inspector switch committed the number or moved the preview")
    material_tab(send, panel, 0)
    edit = get(SLIDER)
    check(edit["kind"] == "text-field" and edit["value"] == "-" and get("material.fields.pending")
          and get("material.search")["value"] == "metallic", ("Lost unfinished material input", edit))
    if not edit["focused"]:
        press_release(send, at(edit, .92))
        edit = wait("resumed numeric entry", lambda: (n if (n := get(SLIDER))["focused"] else None))
    send("ui.key", **target(edit), key="Escape")
    wait("draft dismissed", lambda: not lookup(send, panel, "material.fields.pending"))
    check(material()["metallic"] == value, "Escape changed authored value")
    edit = type_number(send, panel, "0.375")
    check(material()["metallic"] == value, "Numeric text changed the draft before Enter")
    send("ui.key", **target(edit), key="Enter")
    wait("committed numeric input", lambda: get(SLIDER)["kind"] == "slider"
         and float(get(SLIDER)["value"]) == .375 and material()["metallic"] == .375)
    committed = dict(field=get(SLIDER), memory=material()["metallic"])
    click(send, get("material.undo"))
    wait("one undo restores numeric input", lambda: material()["metallic"] == value
         and math.isclose(float(get(SLIDER)["value"]), value, abs_tol=.0011))
    updated = round(value * .75, 3)
    send("material.set", source="draft", path=CHROME, metallic=updated)
    wait("memory to UI", lambda: math.isclose(material()["metallic"], updated, abs_tol=.0011)
         and math.isclose(float(get(SLIDER)["value"]), updated, abs_tol=.0011))
    reverse = dict(field=get(SLIDER), memory=material()["metallic"])
    click(send, get("material.prop.metallic.reset"))
    wait("UI to memory", lambda: material()["metallic"] == 0 and float(get(SLIDER)["value"]) == 0)
    write(out / "numeric.json", dict(before=value, input=edit, committed=committed, reverse=reverse,
                                     reset=dict(field=get(SLIDER), memory=material()["metallic"])))
    # Exercise more diagnostics than the old three-row footer could display.
    send("material.set", source="draft", path=CHROME, albedo="textures/missing-albedo.wtex",
         normal="textures/missing-normal.wtex", baseColor="1.3,1.2,1.1,1")
    wait("all issues", lambda: "missing-normal.wtex" in get("material.validation")["value"])
    click(send, get("material.validation.toggle"))
    scroll = get("material.validation.scroll")
    desired = "material.validation.4"
    if not lookup(send, panel, desired):
        x, y, w, h = scroll["rect"]
        send("ui.wheel", window=scroll["window"], x=round(x + w/2), y=round(y + h/2), delta=-12)
    last = get(desired)
    click(send, last)
    wait("issue opens field", lambda: not lookup(send, panel, "material.validation.scroll")
         and lookup(send, panel, "material.normal") is not None)
    check((project / "assets" / CHROME).read_bytes() == original, "Validation changed the source asset")
    write(out / "validation.json", last)
    material_menu(send, panel, MORE_MENU, "material.revert")
    click(send, wait("discard validation draft", lambda: next((n for n in send("ui.tree")
                     if n["visible"] and int(n["id"]) == widget("material.reload.ok")), None)))
    wait("unmodified chrome", lambda: not material()["dirty"])


def inspect_narrow(send, out):
    panel = CHROME_PANEL
    get = lambda key: ui_node(send, panel, key)
    find = lambda key: lookup(send, panel, key)
    send("asset.open_material", path=CHROME)
    inspector = get("material.inspector.tabs")
    top = get("material.preview")
    check(not find("material.narrow.tabs") and not find("material.splitter")
          and top["rect"][1] + top["rect"][3] <= inspector["rect"][1], ("Expected stacked views", top, inspector))
    search(send, panel, "metallic")
    before = chrome(send)["metallic"]
    press_release(send, at(get(SLIDER), .16))
    wait("narrow slider changed draft", lambda: abs(chrome(send)["metallic"] - before) > .01)
    changed = chrome(send)["metallic"]
    material_tab(send, panel, 1)
    check(not find("material.search") and get("material.preview")["rect"] == top["rect"],
          "Stacked inspector toggled the subject or moved it")
    material_tab(send, panel, 0)
    check(get("material.search")["value"] == "metallic" and chrome(send)["metallic"] == changed,
          "Stacked inspector lost its filter or draft")
    send("ui.detach", panel=panel)
    wait("floating chrome", lambda: get("material.search")["window"] != "main", 20)
    send("ui.resize", panel=panel, width=640, height=420)
    tabs = get("material.narrow.tabs")
    check(tabs["rect"][2] < 660 and not find("material.splitter") and not find("material.preview")
          and not find("material.inspector.tabs"), tabs)

    def switch(index):
        material_tab(send, panel, index, "material.narrow.tabs")

    def distance():
        return float(re.search(r"\bdist=([\d.]+)", get("material.preview.camera")["value"])[1])

    switch(1)
    image = wait("narrow preview ready", lambda: (n if (n := find("material.preview")) and n["enabled"] else None), 20)
    check(not find("material.search") and not find(SLIDER), "Inactive parameters still accept input")
    initial_distance = distance()
    window, x, y = at(image)
    send("ui.wheel", window=window, x=x, y=y, delta=3)
    wait("narrow preview zoom", lambda: distance() < initial_distance)
    zoom = distance()
    switch(0)
    check(not find("material.preview") and get("material.search")["value"] == "metallic"
          and math.isclose(float(get(SLIDER)["value"]), changed, abs_tol=.0011)
          and chrome(send)["metallic"] == changed, "Narrow tab switch lost the filter or draft")
    switch(1)
    wait("narrow preview camera restored", lambda: distance() == zoom)
    # In a short window, tuning uses the entire preview page. A menu trial
    # must reveal the image temporarily and then return to that same page.
    send("ui.resize", panel=panel, width=460, height=340)
    click(send, get("material.preview.settings"))
    light = get("material.preview.light.intensity")
    check(not find("material.preview"), "Expected full-page tuning in the short window")
    click(send, get("material.preview.lighting"))
    single = get("material.preview.lighting.single")
    button(send, "move", at(single))
    wait("short window trial image", lambda: find("material.preview") and
         "light=1 " in get("material.preview.camera")["value"] and distance() == zoom)
    send("ui.key", **target(single), key="Escape")
    wait("short window tuning restored", lambda: not find("material.preview")
         and get("material.preview.light.intensity")["value"] == light["value"])
    click(send, get("material.preview.settings"))
    check("light=0 " in get("material.preview.camera")["value"] and distance() == zoom,
          "Cancelled trial persisted in the short window")
    switch(0)
    send("ui.resize", panel=panel, width=640, height=840)
    wait("stacked preview after resize", lambda: find("material.inspector.tabs") and find("material.preview")
         and not find("material.narrow.tabs") and distance() == zoom)
    send("ui.attach", panel=panel)
    wait("reattached narrow document", lambda: get("material.search")["window"] == "main"
         and get("material.search")["value"] == "metallic" and distance() == zoom, 20)
    click(send, get("material.undo"))
    wait("narrow undo", lambda: chrome(send)["metallic"] == before
         and math.isclose(float(get(SLIDER)["value"]), before, abs_tol=.0011))
    write(out / "narrow.json", dict(tabs=tabs, stacked=top, inspector=inspector,
                                    before=before, changed=changed, distance=initial_distance, zoom=zoom))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--config", default="Debug")
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    host = stage(args.build.resolve(), output, args.config)
    example = project_copy(output)
    with editor(host, example, output, "material-fields", language="zh-CN", width=1280, height=720) as send:
        try:
            saved = inspect_fields(send, example, output, "zh-CN")
            inspect_builtin(send, example, output)
        finally:
            write(output / "field-tree.json", send("ui.tree"))
    with editor(host, example, output, "material-fields-reload", language="en", width=640, height=840) as send:
        inspect_fields(send, example, output, "en", saved)
        inspect_narrow(send, output)
    print("PASS: material layout, narrow tabs, field search, validation, edit isolation, group undo and independent reload")
