"""Edit a real weapon slot, save, extract a variant and reload in fresh native Editors.

python -B tests/Ui/MaterialSlotSmoke.py --build build/x64-Debug --out build/slot-smoke
"""
import argparse
import hashlib
import math
from pathlib import Path
import re
import time

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import GOLD, MORE_MENU, SAVE_MENU, at, button, click, lookup, material_menu, material_tab, target, ui_node
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import project_copy


ROOT = Path(__file__).resolve().parents[2]
LEVEL = "ModelAnimationShowcase"
UUID = "983000000000000005"
MODEL = "engine/models/weapons/energy_blade.wmodel"
PARTS = ("Grip", "Metal", "Plasma")
PATHS = {part: f"engine/models/weapons/materials/energy_blade_Blade_{part}.wmat" for part in PARTS}
PROPERTIES = "properties"
COMBO = "properties.material.mesh"
SLOTS = "MaterialSlotOverridesComponent"
ROUGH = "material.roughness"
STATE = "material.prop.roughness.state"


def engine_file(path):
    return ROOT / "Engine/content" / path.removeprefix("engine/")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def saved_entity(entity, expected):
    # A level save swaps the entire entities directory. Never treat the
    # interval between renames as either a successful save or a lost entity.
    def published():
        try:
            text = entity.read_text(encoding="utf-8")
        except FileNotFoundError:
            return None
        return text if expected in text else None
    return wait("published entity containing " + expected, published, 30)


def scalar(path, key):
    match = re.search(rf"(?m)^{key}:[ \t]*(.+)$", path.read_text(encoding="utf-8-sig"))
    check(match, (path, key))
    return match[1].strip().strip('"')


def level_bindings(folder):
    # Saving a level re-emits all entity YAML. Compare model and whole-renderer
    # assignments semantically, allowing different quoting and field order.
    bindings = {}
    for path in folder.glob("*.entity"):
        text = path.read_text(encoding="utf-8-sig")
        if path.stem != UUID:
            check(SLOTS not in text, ("slot override leaked to another entity", path))
        bindings[path.stem] = {key: value.strip().strip('"') for key, value in
                               re.findall(r"(?m)^    (Mesh|MeshIndex|Material):[ \t]*(.*)$", text)}
    check(bindings[UUID]["Mesh"] == MODEL and bindings["983000000000000022"]["Material"]
          == "materials/showcase_white_marble.wmat", bindings)
    return bindings


def near(actual, expected):
    return math.isclose(float(actual), expected, abs_tol=.0011)


def component(send, handle, name):
    item = loaded(send("scene.get", handle=handle, component=name))
    check(item["handle"] == handle and item["component"]["type"] == "World::" + name, item)
    return item["component"]["fields"]


def record(send, handle):
    records = component(send, handle, SLOTS)["Records"]
    check(len(records) == 1, ("expected only the Plasma slot to have an override", records))
    item = records[0]
    check(not item["Skinned"] and item["MeshIndex"] == 0 and item["Slot"] == 2
          and item["ModelPath"] == MODEL and item["SlotPath"] == PATHS["Plasma"]
          and not item["Params"], item)
    return item


def override(send, handle, value):
    item = record(send, handle)
    check(not item["MaterialPath"] and not item["MaterialId"] and set(item["Fields"]) == {"Roughness"}
          and near(item["Fields"]["Roughness"], value), (item, value))
    return item


def select_weapon(send, assets):
    send("scene.open", path=(assets / "scenes" / (LEVEL + ".wlevel")).as_posix())
    rows = wait("Energy Blade Prop", lambda: [e for e in loaded(send("scene.list"))
                if e["name"] == "Energy Blade Prop"], 60)
    check(len(rows) == 1, rows)
    handle = rows[0]["handle"]
    send("scene.select", handle=handle)
    renderer = component(send, handle, "MeshRendererComponent")
    check(renderer["Mesh"] == MODEL and renderer["MeshIndex"] == 0 and not renderer["Material"], renderer)
    send("ui.open", panel=PROPERTIES)
    section = ui_node(send, PROPERTIES, "properties.section.MeshRendererComponent")
    if section["value"] == "closed":
        send("ui.invoke", **target(section))
    ui_node(send, PROPERTIES, COMBO)
    return handle, renderer


def choose(send, part):
    click(send, ui_node(send, PROPERTIES, COMBO))
    options = wait("weapon slot options", lambda: [n for n in send("ui.tree") if n["visible"]
                   and n["panel"] == PROPERTIES and n["kind"] == "combo-option"])
    labels = {n["label"].split(" · ")[-1]: n for n in options}
    check(len(options) == 3 and set(labels) == {Path(p).stem for p in PATHS.values()}, options)
    option = labels[Path(PATHS[part]).stem]
    click(send, option)
    wait("selected " + part, lambda: ui_node(send, PROPERTIES, COMBO)["value"] == option["label"])


def quick_controls(send):
    # The IDs include the live scene generation. Locate the two scalar rows inside
    # this slot's section, then verify their exact IDs against the opened panel.
    def find():
        nodes = [n for n in send("ui.tree") if n["visible"] and n["panel"] == PROPERTIES]
        combo = next((n for n in nodes if int(n["id"]) == widget(COMBO)), None)
        edit = next((n for n in nodes if n["kind"] == "button" and n["label"] == "Edit this part"), None)
        if not combo or not edit:
            return
        fields = sorted((n for n in nodes if n["kind"] == "drag-float"
                         and combo["rect"][1] < n["rect"][1] < edit["rect"][1]), key=lambda n: n["rect"][1])
        if len(fields) == 2:
            return dict(roughness=fields[0], metallic=fields[1], edit=edit)
    return wait("two quick material fields and local editor button", find, 15)


def inspect_slots(send, plasma):
    readings = {}
    for part in PARTS:
        choose(send, part)
        fields = quick_controls(send)
        source = engine_file(PATHS[part])
        expected = plasma if part == "Plasma" else float(scalar(source, "Roughness"))
        readings[part] = {k: float(fields[k]["value"]) for k in ("roughness", "metallic")}
        check(near(readings[part]["roughness"], expected)
              and near(readings[part]["metallic"], float(scalar(source, "Metallic"))), (part, readings, expected))
    return readings


def open_local(send):
    controls = quick_controls(send)
    click(send, controls["edit"])
    panel = wait("attached local material", lambda: next((n["panel"] for n in send("ui.tree")
                 if n["window"] == "main" and n["visible"] and n["panel"].startswith("material-local:")
                 and int(n["id"]) == widget("material.local.save")), None), 20)
    key = panel.removeprefix("material-local:")
    check(re.fullmatch(rf"\d+/{UUID}/mesh/0/2/{widget(MODEL)}", key), panel)
    for name, suffix in (("roughness", "Roughness"), ("metallic", "Metallic"), ("edit", "/edit")):
        check(int(controls[name]["id"]) == widget(key + suffix), (name, controls, key))
    return panel


def expect_local(send, panel, value, state):
    wait(f"{state} roughness {value}", lambda: ui_node(send, panel, STATE)["value"] == state
         and (n := ui_node(send, panel, ROUGH))["kind"] == "slider" and near(n["value"], value))
    return {"field": ui_node(send, panel, ROUGH), "source": ui_node(send, panel, STATE)}


def active_trial(send, panel):
    image = ui_node(send, panel, "material.level.image")
    check(image["kind"] == "image" and image["window"] == "main"
          and image["value"] == panel.removeprefix("material-local:"), image)
    stop = ui_node(send, panel, "material.level.stop")
    check(stop["enabled"] and min(stop["hitRect"][2:]) > 0, stop)
    return image


def start_trial(send, panel):
    click(send, ui_node(send, panel, "material.level.start"))
    return active_trial(send, panel)


def stopped_trial(send, panel):
    start = wait("visible trial start after binding change", lambda:
                 n if (n := lookup(send, panel, "material.level.start")) and n["enabled"] else None)
    check(not lookup(send, panel, "material.level.stop") and not lookup(send, panel, "material.level.image")
          and ui_node(send, panel, "material.preview")["window"] == start["window"], start)
    return start


def preview(send, panel, out):
    image = active_trial(send, panel)
    x, y, w, h = image["rect"]

    def capture(name):
        path = out / "host" / (name + ".ppm")
        button(send, "move", ("main", 2, 2))
        send("capture.screen", path=path.as_posix())
        return crop(wait(name, lambda: ppm(path), 30), image["rect"])

    click(send, ui_node(send, panel, "material.level.frame"))
    before = capture("level-framed")
    # The image's accessibility node is read-only. The viewport handles real pointer drags.
    start, end = [("main", round(x + w * fraction), round(y + h / 2)) for fraction in (.4, .65)]
    button(send, "press", start)
    button(send, "move", end)
    button(send, "release", end)
    changed = pixel_changes(before, capture("level-orbit"))
    check(changed > .001 * w * h, ("no visible response to orbit", changed, image))
    click(send, ui_node(send, panel, "material.level.stop"))
    return {"node": image, "changedPixels": changed, "stopped": stopped_trial(send, panel)}


def edit(send, handle, entity, out, evidence):
    original = entity.read_bytes()
    inherited = float(scalar(engine_file(PATHS["Plasma"]), "Roughness"))
    evidence["initial"] = inspect_slots(send, inherited)
    control = quick_controls(send)["roughness"]
    window, x, y = at(control, .75)
    # Two moves in one gesture, at the Inspector's 0.005 units per logical pixel.
    button(send, "press", (window, x, y))
    for dx in (-40, -80):
        button(send, "move", (window, x + dx, y))
    button(send, "release", (window, x - 80, y))
    quick = inherited - 80 * .005
    wait("quick roughness drag", lambda: near(quick_controls(send)["roughness"]["value"], quick))
    evidence["quick"] = override(send, handle, quick)
    evidence["afterQuick"] = inspect_slots(send, quick)
    panel = open_local(send)
    evidence["opened"] = expect_local(send, panel, quick, "override")
    evidence["trialBeforeEdit"] = start_trial(send, panel)
    click(send, ui_node(send, panel, "material.local.undo"))
    evidence["undo"] = expect_local(send, panel, inherited, "inherited")
    evidence["trialAfterUndo"] = active_trial(send, panel)
    try:
        component(send, handle, SLOTS)
    except AssertionError as error:
        command, reply = error.args[0]
        check(command == "scene.get" and reply["error"] == f"entity does not have component '{SLOTS}'", reply)
    else:
        raise AssertionError("undo left a slot component on the previously unmodified weapon")
    click(send, ui_node(send, panel, "material.local.redo"))
    expect_local(send, panel, quick, "override")
    check(record(send, handle) == evidence["quick"], "redo failed to restore the drag")
    evidence["trialAfterRedo"] = active_trial(send, panel)

    value = round(quick * .5, 3)
    pos = at(ui_node(send, panel, ROUGH), .95)
    button(send, "press", pos)
    button(send, "release", pos)
    field = wait("local numeric editor", lambda:
                 n if (n := ui_node(send, panel, ROUGH))["kind"] == "text-field" else None)
    send("ui.key", **target(field), key="A", ctrl=1)
    time.sleep(.1)
    # ui.type invokes the center of the entire slider, outside the numeric value.
    # Deliver WM_CHAR to the already focused field of this isolated Editor only.
    post = private_keyboard(send.pid)
    for char in str(value):
        post(0x0102, ord(char), 1)
    wait("pending number", lambda: ui_node(send, panel, ROUGH)["value"] == str(value))
    check(record(send, handle) == evidence["quick"], "pending number changed the scene before Enter")
    send("ui.key", **target(field), key="Enter")
    expect_local(send, panel, value, "override")
    local = evidence["local"] = override(send, handle, value)
    evidence["preview"] = preview(send, panel, out)
    check(record(send, handle) == local and entity.read_bytes() == original, "preview wrote the slot or level")
    # Stopping must leave the last numeric edit on top of the scene history.
    click(send, ui_node(send, panel, "material.local.undo"))
    expect_local(send, panel, quick, "override")
    check(record(send, handle) == evidence["quick"], "stop consumed or replaced the numeric undo")
    click(send, ui_node(send, panel, "material.local.redo"))
    expect_local(send, panel, value, "override")
    check(record(send, handle) == local, "redo after stop did not restore the exact patch")
    evidence["afterHistory"] = stopped_trial(send, panel)
    send("ui.open", panel=PROPERTIES)
    evidence["refreshed"] = inspect_slots(send, value)
    check(open_local(send) == panel, "reopening changed the slot identity")
    click(send, ui_node(send, panel, "material.local.save"))
    disk = saved_entity(entity, SLOTS)
    match = re.search(r'\bRoughness:\s*"?([\d.eE+-]+)', disk)
    check(match and near(match[1], value) and PATHS["Plasma"] in disk, disk)
    evidence["savedEntity"] = disk
    return value, local


def extract(send, handle, entity, assets, panel, value, local, evidence):
    def modal(key):
        return wait(key, lambda: next((n for n in send("ui.tree") if n["visible"]
                    and int(n["id"]) == widget("material.extract." + key)), None))

    digest_before = digest(entity)
    evidence["localActions"] = material_menu(send, panel, MORE_MENU)
    evidence["trialBeforeExtract"] = start_trial(send, panel)
    material_menu(send, panel, SAVE_MENU, "material.local.extract")
    name = modal("name")["value"]
    check(name == Path(PATHS["Plasma"]).stem + "_Variant", name)
    child = f"materials/{name}.wmat"
    path = assets / child
    check(not path.exists(), path)
    click(send, modal("cancel"))
    wait("dismissed extraction", lambda: not any(n["visible"] and int(n["id"]) == widget("material.extract.cancel")
                                                 for n in send("ui.tree")))
    check(not path.exists() and digest(entity) == digest_before and record(send, handle) == local,
          "Cancel created an asset or rebound the slot")
    evidence["trialAfterCancel"] = active_trial(send, panel)
    # Do not replace the object, mesh or slot. A different inherited renderer
    # material alone invalidates both the open extraction and its trial.
    material_menu(send, panel, SAVE_MENU, "material.local.extract")
    modal("ok")
    send("scene.set", handle=handle, property="Material", value=GOLD)
    wait("retired extraction on reassign", lambda: not any(n["visible"]
         and int(n["id"]) == widget("material.extract.ok") for n in send("ui.tree")))
    evidence["reassignStopped"] = stopped_trial(send, panel)
    check(component(send, handle, "MeshRendererComponent")["Material"] == GOLD
          and not path.exists() and record(send, handle) == local and digest(entity) == digest_before,
          "stale extraction wrote a file or changed the reassigned slot")
    click(send, ui_node(send, panel, SAVE_MENU))
    ui_node(send, panel, "material.local.extract")
    send("scene.set", handle=handle, property="Material", value="")
    wait("retired save menu on restore", lambda: not lookup(send, panel, "material.local.extract"))
    check(not component(send, handle, "MeshRendererComponent")["Material"] and record(send, handle) == local,
          "restoring the renderer lost the local patch")
    stopped_trial(send, panel)
    start_trial(send, panel)
    material_menu(send, panel, SAVE_MENU, "material.local.extract")
    check(modal("name")["value"] == name, "Cancel changed the extraction target")
    click(send, modal("ok"))
    wait("extracted variant", path.is_file, 20)
    expect_local(send, panel, value, "inherited")
    evidence["extractStopped"] = stopped_trial(send, panel)
    linked = evidence["linked"] = record(send, handle)
    identity = int(scalar(path, "AssetId"), 16)
    check(identity and identity != int(scalar(engine_file(PATHS["Plasma"]), "AssetId"), 16)
          and int(scalar(path, "FormatVersion")) == 4 and scalar(path, "Parent") == PATHS["Plasma"]
          and near(scalar(path, "Roughness"), value), path.read_text(encoding="utf-8"))
    check(linked == dict(local, MaterialPath=child, MaterialId=identity, Fields={}), (local, linked))
    saved = digest(path)
    start_trial(send, panel)
    click(send, ui_node(send, panel, "material.local.undo"))
    expect_local(send, panel, value, "override")
    evidence["undoStopped"] = stopped_trial(send, panel)
    check(record(send, handle) == local and digest(path) == saved, "undo lost the patch or the new asset")
    start_trial(send, panel)
    click(send, ui_node(send, panel, "material.local.redo"))
    expect_local(send, panel, value, "inherited")
    evidence["redoStopped"] = stopped_trial(send, panel)
    check(record(send, handle) == linked and digest(path) == saved, "redo changed the extracted asset or binding")
    start_trial(send, panel)
    click(send, ui_node(send, panel, "material.local.save"))
    saved_entity(entity, child)
    evidence["trialAfterSave"] = active_trial(send, panel)
    click(send, ui_node(send, panel, "material.level.stop"))
    stopped_trial(send, panel)
    check(record(send, handle) == linked and digest(path) == saved, "stop rolled back a saved binding")
    evidence["savedEntity"] = entity.read_text(encoding="utf-8")
    check("Roughness:" not in evidence["savedEntity"], "extraction retained a redundant local field")
    evidence["asset"] = path.read_text(encoding="utf-8")
    return linked, saved


def invalidate_floating_menus(send, handle, panel, entity):
    # Swap between two actual models from this level. The panel stays mounted
    # while its source slot temporarily does not exist.
    replacement = "engine/models/primitives/cube.wmodel"
    check(engine_file(replacement).is_file() and any(
        replacement in p.read_text(encoding="utf-8") for p in entity.parent.glob("*.entity")), replacement)
    initial = digest(entity)
    send("ui.detach", panel=panel)
    wait("local floating toolbar", lambda: ui_node(send, panel, SAVE_MENU)["window"] != "main")
    send("ui.activate", panel="view")
    ui_node(send, "view", "viewport.surface")

    def floating(command, **args):
        # A local panel ID contains the scene, UUID and slot hash. The native
        # window caption instead contains the actual part's material name.
        return send(command, title=Path(PATHS["Plasma"]).stem, **args)

    def switch(path):
        send("scene.set", handle=handle, component="MeshRendererComponent", property="Mesh", value=path)
        wait("renderer model " + path, lambda: component(send, handle, "MeshRendererComponent")["Mesh"] == path)

    # A small native host starts on its property page. Navigate to the
    # visible preview just as a user would before starting a trial.
    if lookup(send, panel, "material.narrow.tabs"):
        material_tab(floating, panel, 1, "material.narrow.tabs")
    for owner, command in ((MORE_MENU, "material.local.shared"), (SAVE_MENU, "material.local.extract")):
        click(floating, stopped_trial(send, panel))
        check(ui_node(send, panel, "material.level.stop")["window"] != "main", "floating trial did not start")
        click(floating, ui_node(send, panel, owner))
        ui_node(send, panel, command)
        switch(replacement)
        wait("missing slot hides toolbar", lambda: not lookup(send, panel, owner))
        check(not lookup(send, panel, command) and not lookup(send, panel, "material.level.stop"),
              ("stale action on missing slot", command))
        switch(MODEL)
        anchor = ui_node(send, panel, owner)
        stopped_trial(send, panel)
        check(not lookup(send, panel, command), ("menu reappeared after rebinding", owner))
        click(floating, anchor)
        row = ui_node(send, panel, command)
        floating("ui.key", **target(row), key="Escape")
        wait("restored toolbar dismisses " + owner, lambda: not lookup(send, panel, command))
    check(digest(entity) == initial, "Changing a preview model saved the level")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    assets = project / "assets"
    entity = assets / "levels" / LEVEL / "entities" / (UUID + ".entity")
    check(SLOTS not in entity.read_text(encoding="utf-8"), "expected a pristine weapon")
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .68, "children": [
        {"type": "tabs", "panels": ["view"], "active": 0},
        {"type": "tabs", "panels": [PROPERTIES], "active": 0}]}})
    originals = {path: digest(path) for path in [engine_file(MODEL), *map(engine_file, PATHS.values()),
                                                 *assets.rglob("*.wmat")]}
    result = {"scene": LEVEL, "uuid": UUID, "sources": {str(p): h for p, h in originals.items()},
              "bindings": level_bindings(entity.parent)}
    for phase in ("edit", "extract", "reload"):
        evidence = result[phase] = {}
        try:
            with editor(exe, project, out, phase, restore_layout=layout, language="en", height=1200) as send:
                handle, renderer = select_weapon(send, assets)
                evidence.update(pid=send.pid, handle=handle, renderer=renderer)
                if phase == "edit":
                    value, local = edit(send, handle, entity, out, evidence)
                else:
                    expected = local if phase == "extract" else linked
                    evidence["cold"] = record(send, handle)
                    check(evidence["cold"] == expected, ("cold slot mismatch", evidence["cold"], expected))
                    evidence["slots"] = inspect_slots(send, value)
                    panel = open_local(send)
                    evidence["opened"] = expect_local(send, panel, value, "override" if phase == "extract" else "inherited")
                    if phase == "extract":
                        linked, saved = extract(send, handle, entity, assets, panel, value, local, evidence)
                    else:
                        child = linked["MaterialPath"]
                        material = loaded(send("material.get", source="library", path=child))
                        parent = loaded(send("material.get", source="library", path=PATHS["Plasma"]))
                        check(material["path"] == child and not material["dirty"] and near(material["roughness"], value)
                              and digest(assets / child) == saved, material)
                        for key in ("albedo", "normal", "baseColor", "metallic", "blendMode", "shadingModel", "doubleSided"):
                            check(material[key] == parent[key], ("lost inherited field", key, material, parent))
                        evidence["material"] = material
                        invalidate_floating_menus(send, handle, panel, entity)
                        check(record(send, handle) == linked, "Model restoration changed the extracted binding")
                check(component(send, handle, "MeshRendererComponent") == renderer, "changed whole-mesh assignment")
                evidence["history"] = send("ops.tail", count=24)
            for path, original in originals.items():
                check(digest(path) == original, ("changed shared file", path))
            check(level_bindings(entity.parent) == result["bindings"], "level save changed a renderer binding")
            evidence["ok"] = True
        finally:
            write(out / "slots.json", result)
    print("PASS: single-slot edits, history, in-scene orbit, extraction and independent reloads")


if __name__ == "__main__":
    main()
