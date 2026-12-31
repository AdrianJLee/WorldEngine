"""Exercise shared material copies, inheritance, trial previews and independent reload.

python -B tests/Ui/MaterialInheritanceSmoke.py --build build/x64-Debug --out build/inheritance-smoke
"""
import argparse
import hashlib
import math
import os
from pathlib import Path
import re
import shutil
from unittest.mock import patch

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import (CHROME, PARENT_ACTIONS, SAVE_MENU, SLIDER, at, button, click,
                                   material_menu, ui_node, visible_material_items)
from GameUiSmoke import project_copy


def near(left, right):
    return math.isclose(left, right, abs_tol=.0011)


def panel(path):
    return "material:" + path


def node(send, path, key):
    return ui_node(send, panel(path), key)


def opened(send, path):
    send("asset.open_material", path=path)
    wait("active tab " + path, lambda: node(send, path, "material.path")["value"] == path, 20)


def memory(send, path, source="draft"):
    return loaded(send("material.get", path=path, source=source))


def actual(send, path, metallic, roughness, dirty):
    def read():
        data = memory(send, path)
        if (data["dirty"] == dirty and near(data["metallic"], metallic)
                and near(data["roughness"], roughness)
                and near(float(node(send, path, SLIDER)["value"]), metallic)
                and near(float(node(send, path, "material.roughness")["value"]), roughness)
                and node(send, path, "material.dirty")["value"] == str(dirty).lower()):
            return data
    return wait(f"{path}: metallic={metallic} roughness={roughness} dirty={dirty}", read, 15)


def published(send, path, metallic, roughness):
    def read():
        data = memory(send, path, "library")
        if near(data["metallic"], metallic) and near(data["roughness"], roughness) and not data["dirty"]:
            return data
    return wait("published " + path, read, 15)


def disk(assets, path):
    data = (assets / path).read_bytes()
    fields = dict(re.findall(r"(?m)^([A-Za-z0-9_]+):[ \t]*(.*)$", data.decode("utf-8-sig")))
    fields = {k: v.strip().strip('"') for k, v in fields.items()}
    check(int(fields["AssetId"], 16) and int(fields["FormatVersion"]) > 0, (path, fields))
    return dict(path=path, sha256=hashlib.sha256(data).hexdigest(), fields=fields)


def drag_metallic(send, path, fraction):
    field = node(send, path, SLIDER)
    before = memory(send, path)["metallic"]
    button(send, "press", at(field, .18))
    button(send, "move", at(field, fraction))
    button(send, "release", at(field, fraction))
    return wait("WUI metallic edit " + path, lambda:
                (v if 0 < (v := memory(send, path)["metallic"]) < 1 and abs(v - before) > .04 else None), 12)


def dialog(send, key):
    return wait(key, lambda: next((n for n in send("ui.tree")
                if n["visible"] and int(n["id"]) == widget("material.saveas." + key)), None), 15)


def create(send, assets, source, copy=False):
    before = disk(assets, source)
    material_menu(send, panel(source), SAVE_MENU, "material.copy" if copy else "material.saveas")
    name = dialog(send, "preview")["value"]
    check(dialog(send, "parent")["value"] == ("" if copy else source), ("wrong dialog mode", name))
    target = (assets / name).resolve()
    check(target.is_relative_to(assets) and not target.exists(), ("unsafe create target", target))
    click(send, dialog(send, "ok"))
    wait("new .wmat " + name, target.is_file, 15)
    check(disk(assets, source) == before, ("source was overwritten", source))
    result = disk(assets, name)
    check(result["fields"]["FormatVersion"] == "4", result)
    check(result["fields"].get("Parent") == (None if copy else source), result)
    check(result["fields"]["AssetId"] != before["fields"]["AssetId"], "New file reused its source ID")
    check(node(send, name, "material.path")["value"] == name, ("new document was not opened", name))
    return name, result


def picture(send, out, path, label):
    check(node(send, path, "material.preview")["enabled"], "No live preview")
    target = out / "host" / (label + ".ppm")
    send("capture.texture", kind="material-preview", panel=panel(path), path=target.as_posix())
    image = wait("preview " + label, lambda: ppm(target), 30)
    return crop(image, (0, 0, image[0], image[1]))


def exercise(send, assets, out, result):
    result["editPID"] = send.pid
    source = disk(assets, CHROME)
    result["initial"] = source
    opened(send, CHROME)
    original = actual(send, CHROME, float(source["fields"]["Metallic"]), float(source["fields"]["Roughness"]), False)
    a = drag_metallic(send, CHROME, .32)
    initial_rough = original["roughness"]
    actual(send, CHROME, a, initial_rough, True)
    published(send, CHROME, original["metallic"], initial_rough)
    child, child_doc = create(send, assets, CHROME)
    result["variant"] = child_doc
    sparse = {"FormatVersion", "AssetId", "Parent", "Name"}
    check(set(child_doc["fields"]) == sparse | {"Metallic"} and near(float(child_doc["fields"]["Metallic"]), a),
          ("variant must only store the user's changed field", child_doc))
    check(memory(send, CHROME)["dirty"] and disk(assets, CHROME) == source, "Variant consumed parent draft")
    actual(send, child, a, initial_rough, False)
    grand, grand_doc = create(send, assets, child)
    result["grandchild"] = grand_doc
    check(set(grand_doc["fields"]) == sparse, ("clean variant copied authored bits", grand_doc))
    actual(send, grand, a, initial_rough, False)

    # The edited root has a visibly different surface. Two uncommitted fields
    # should pass through the child only in trial mode, with its metallic pin intact.
    click(send, node(send, grand, "material.parent.open"))
    check(node(send, child, "material.path")["value"] == child, child)
    click(send, node(send, child, "material.parent.open"))
    actual(send, CHROME, a, initial_rough, True)
    tint = [1, 0, 0, 1]
    rough = round(1 - initial_rough, 3)
    root_metal = round(a / 2, 3)
    send("material.set", path=CHROME, source="draft", baseColor="1,0,0,1", metallic=root_metal, roughness=rough)
    check(actual(send, CHROME, root_metal, rough, True)["baseColor"] == tint, "Draft color missing")
    opened(send, child)
    before = actual(send, child, a, initial_rough, False)
    check(not node(send, child, "material.undo")["enabled"], "Clean child already has history")
    preview_key = "material.parent.preview"
    before_pixels = picture(send, out, child, "01-saved")
    eye = node(send, child, preview_key)
    check(eye["value"] == "off" and eye["tooltip"] and eye["label"], eye)
    click(send, node(send, child, preview_key))
    wait("preview icon selected", lambda: node(send, child, preview_key)["value"] == "on")
    trial = picture(send, out, child, "02-parent-draft")
    count = pixel_changes(before_pixels, trial)
    area = len(trial) * len(trial[0]) // 3
    check(count > .05 * area, ("parent draft did not alter the actual preview", count, area))
    check(actual(send, child, a, initial_rough, False) == before, "Trial wrote into the child draft")
    check(published(send, child, a, initial_rough)["baseColor"] == original["baseColor"], "Trial leaked into cache")
    check(not node(send, child, "material.undo")["enabled"], "Trial created an undo command")
    click(send, node(send, child, preview_key))
    wait("preview icon cleared", lambda: node(send, child, preview_key)["value"] == "off")
    restored = pixel_changes(before_pixels, picture(send, out, child, "03-restored"))
    check(restored == 0, ("Trial did not restore the saved surface", restored))
    result["preview"] = dict(pixels=area, changed=count, restoredDelta=restored, child=before)
    click(send, node(send, child, preview_key))
    independent, copy_doc = create(send, assets, child, copy=True)
    result["independent"] = copy_doc
    check(len({item["fields"]["AssetId"] for item in (source, child_doc, grand_doc, copy_doc)}) == 4,
          "The four documents must have unique asset identities")
    copy = actual(send, independent, a, initial_rough, False)
    check(copy["baseColor"] == original["baseColor"] and copy_doc["fields"]["BaseColor"] == source["fields"]["BaseColor"],
          "Trial surface contaminated the standalone copy")
    for record in (source, child_doc, grand_doc):
        check(record == disk(assets, record["path"]), ("Trial or copy changed a source file", record))

    opened(send, child)
    material_menu(send, panel(child), SAVE_MENU, "material.copy")
    check(dialog(send, "preview")["value"] == independent and not dialog(send, "ok")["enabled"]
          and dialog(send, "warning")["value"], "Duplicate copy was not blocked")
    click(send, dialog(send, "cancel"))
    check(disk(assets, independent) == copy_doc and disk(assets, child) == child_doc
          and not memory(send, child)["dirty"], "Cancel affected the copy or its source")
    b = drag_metallic(send, child, .59)
    actual(send, child, b, initial_rough, True)
    published(send, child, a, initial_rough)
    opened(send, CHROME)
    click(send, node(send, CHROME, "material.save"))
    actual(send, CHROME, root_metal, rough, False)
    root_saved = disk(assets, CHROME)
    result["savedParent"] = root_saved
    check(root_saved["fields"]["AssetId"] == source["fields"]["AssetId"] and
          near(float(root_saved["fields"]["Roughness"]), rough), ("Parent disk mismatch", root_saved))
    if int(source["fields"]["FormatVersion"]) < int(root_saved["fields"]["FormatVersion"]):
        backups = list((assets / CHROME).parent.glob(Path(CHROME).name + ".draft-*.previous"))
        check(len(backups) == 1 and hashlib.sha256(backups[0].read_bytes()).hexdigest() == source["sha256"],
              ("Migration did not protect exact source bytes", backups))
        result["migrationBackup"] = backups[0].relative_to(assets).as_posix()
    # Check before reactivating either child. Opening the tab must not be the
    # event that recomputes its inherited values.
    result["hiddenAfterParentSave"] = []
    for path, local_metal in ((child, b), (grand, a)):
        state = memory(send, path)
        check(near(state["metallic"], local_metal) and near(state["roughness"], rough)
              and state["baseColor"] == tint and state["dirty"] == (path == child), ("hidden draft", path, state))
        live = published(send, path, a, rough)
        check(live["baseColor"] == tint, ("descendant not refreshed", path))
        result["hiddenAfterParentSave"].append(dict(draft=state, library=live))
    check(disk(assets, child) == child_doc and disk(assets, grand) == grand_doc, "Parent save rewrote descendants")
    opened(send, child)
    actual(send, child, b, rough, True)
    check(not node(send, child, preview_key)["enabled"], "Consumed parent draft still available")
    click(send, node(send, child, "material.undo"))
    result["undoAfterParentSave"] = actual(send, child, a, rough, False)
    check(not node(send, child, "material.undo")["enabled"], "Rebase created child history entries")
    click(send, node(send, child, "material.redo"))
    result["redoAfterParentSave"] = actual(send, child, b, rough, True)
    click(send, node(send, child, "material.save"))
    actual(send, child, b, rough, False)
    saved_child = disk(assets, child)
    result["savedChild"] = saved_child
    check(set(saved_child["fields"]) == sparse | {"Metallic"}
          and saved_child["fields"]["AssetId"] == child_doc["fields"]["AssetId"]
          and near(float(saved_child["fields"]["Metallic"]), b), ("child publication", saved_child))
    check(disk(assets, grand) == grand_doc and disk(assets, independent) == copy_doc, "Unrelated asset rewritten")
    published(send, grand, b, rough)
    published(send, independent, a, initial_rough)
    result["expected"] = [
        [grand_doc, b, rough, tint], [saved_child, b, rough, tint],
        [root_saved, root_metal, rough, tint], [copy_doc, a, initial_rough, original["baseColor"]],
    ]


def reload_documents(send, assets, result):
    result["reloadPID"] = send.pid
    result["reloaded"] = []
    # The first read is a cold library lookup of the grandchild, without
    # visiting the parent tabs first or reusing the earlier process's cache.
    for record, metal, rough, color in result["expected"]:
        path = record["path"]
        check(disk(assets, path) == record, ("disk change on restart", path))
        saved = published(send, path, metal, rough)
        opened(send, path)
        draft = actual(send, path, metal, rough, False)
        check(saved["baseColor"] == draft["baseColor"] == color, ("cold color", path, saved, draft))
        parent = node(send, path, "material.parent")["value"]
        if "Parent" in record["fields"]:
            check(parent == record["fields"]["Parent"], ("parent link", path, parent))
            check(node(send, path, "material.parent.open")["enabled"], ("cannot open saved parent", path))
            check(not node(send, path, "material.parent.preview")["enabled"], ("trial survived restart", path))
        else:
            check(not visible_material_items(send, panel(path), PARENT_ACTIONS),
                  ("parent commands on a standalone material", path))
        result["reloaded"].append(dict(draft=draft, library=saved, parent=parent,
                                       metallicUI=node(send, path, SLIDER)["value"],
                                       roughnessUI=node(send, path, "material.roughness")["value"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--build", type=Path)
    source.add_argument("--staged-host", type=Path, help="Previously staged matching Editor, WorldRuntime and Game binaries")
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--language", default="en", choices=("en", "zh-CN"))
    parser.add_argument("--backend", default="opengl", choices=("opengl", "vulkan"))
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    if args.build:
        exe = stage(args.build.resolve(), output, args.config)
    else:
        exe = output / "host/Editor.exe"
        (exe.parent / "bin").mkdir(parents=True)
        for name in ("Editor.exe", "WorldRuntime.dll", "bin/Game.dll"):
            shutil.copy2(args.staged_host.resolve() / name, exe.parent / name)
    project = project_copy(output)
    assets = project / "assets"
    manifest = project / "project.we.yaml"
    settings, replacements = re.subn(r"(?m)^renderer:.*", "renderer: " + args.backend,
                                      manifest.read_text(encoding="utf-8"))
    check(replacements == 1, "Example manifest must specify exactly one renderer")
    manifest.write_text(settings, encoding="utf-8")
    private = output / "settings"
    private.mkdir()
    result = {"binary": str(exe), "project": str(project), "backend": args.backend, "language": args.language}
    with patch.dict(os.environ, {"APPDATA": str(private), "LOCALAPPDATA": str(private)}):
        for label, run in (("inherit-edit", exercise), ("inherit-reload", reload_documents)):
            with editor(exe, project, output, label, language=args.language, height=1440) as send:
                try:
                    if run is exercise:
                        run(send, assets, output, result)
                    else:
                        run(send, assets, result)
                finally:
                    write(output / "inheritance.json", result)
                    write(output / (label + "-tree.json"), send("ui.tree"))
            log = (output / (label + ".log")).read_text(encoding="utf-8", errors="replace")
            check("RHI backend initialized: " + args.backend in log, ("Wrong RHI", label, args.backend))
    print("PASS: sparse variants, independent copy, parent draft pixels, saved parent propagation, child undo and cold reload")
