"""Crash-recover a real level material override, then save and independently reload it.

python -B tests/Ui/MaterialSlotRecoverySmoke.py --build build/x64-Debug --out build/slot-recovery
"""
import argparse
from contextlib import contextmanager
from pathlib import Path
import shutil
import struct

from AssetPreviewSmoke import loaded, write
from ContentBrowserMenuSmoke import check, editor, wait
from EditorDraftAudioSmoke import pointer
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import click, lookup, target, ui_node
from EditorRecoverySmoke import capture, click as modal_click, visible
from GameUiSmoke import project_copy
from MaterialSlotSmoke import (COMBO, LEVEL, MODEL, PATHS, PROPERTIES, SLOTS, UUID, choose, component,
                               digest, engine_file, expect_local, inspect_slots, level_bindings, near,
                               open_local, override, quick_controls, record, scalar, select_weapon)


def read_copy(path):
    # The editor replaces a completed .wedraft atomically. Read only its envelope
    # and payload here. The recovery UI and the independent reload decode the data.
    data = path.read_bytes()
    header = struct.Struct("<8Q")
    magic, panel, key, label, date, body, revision, _ = header.unpack_from(data)
    check(magic == 0x0144464557 and header.size + panel + key + label + date + body == len(data), path)
    start = header.size
    check(data[start:start + panel] == b"level-material-slots"
          and data[start + panel:start + panel + key].decode() == f"scenes/{LEVEL}.wlevel", path)
    return dict(path=str(path), revision=revision, payload=data[-body:].decode())


def recovered_weapon(send):
    # Start on the harness's normal ScriptingShowcase. Recover must open the
    # owning level itself. Calling scene.open here would discard the recovered edit.
    def ready():
        state = loaded(send("state.dump"))
        return Path(state["scene"]).name == LEVEL + ".wlevel" and state["dirty"]

    wait("recovery opened the owning level with unapplied changes", ready, 60)
    rows = [row for row in loaded(send("scene.list")) if row["name"] == "Energy Blade Prop"]
    check(len(rows) == 1, rows)
    handle = rows[0]["handle"]
    send("scene.select", handle=handle)
    send("ui.open", panel=PROPERTIES)
    section = ui_node(send, PROPERTIES, "properties.section.MeshRendererComponent")
    if section["value"] == "closed":
        send("ui.invoke", **target(section))
    ui_node(send, PROPERTIES, COMBO)
    return handle


def exercise(exe, project, out, result):
    assets = project / "assets"
    level = assets / "scenes" / (LEVEL + ".wlevel")
    folder = assets / "levels" / LEVEL / "entities"
    entity = folder / (UUID + ".entity")
    inherited = float(scalar(engine_file(PATHS["Plasma"]), "Roughness"))
    original = {p: digest(p) for p in [level, *folder.glob("*.entity")]}
    shared = {p: digest(p) for p in [engine_file(MODEL), *map(engine_file, PATHS.values()),
                                     *assets.rglob("*.wmat")]}
    bindings = level_bindings(folder)
    check(SLOTS not in entity.read_text(encoding="utf-8"), "expected an unmodified weapon")
    result.update(sources={str(p): h for p, h in shared.items()}, level=str(level), before=digest(entity))
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .68, "children": [
        {"type": "tabs", "panels": ["view"], "active": 0},
        {"type": "tabs", "panels": [PROPERTIES], "active": 0}]}})

    @contextmanager
    def session(phase, interrupt=False):
        # Use one project and layout namespace across restarts. The existing
        # harness checks the project and executable paths before interrupting its child.
        try:
            with editor(exe, project, out, "recovery", restore_layout=layout, language="en",
                        height=1200, interrupt_for_recovery=interrupt) as send:
                result[phase] = {"pid": send.pid}
                yield send
        finally:
            if (out / "recovery.log").is_file():
                shutil.copyfile(out / "recovery.log", out / (phase + ".log"))
        for path, checksum in shared.items():
            check(digest(path) == checksum, ("shared material or model changed", phase, path))

    def copies():
        return list(out.glob("recovery.layout.json.workspaces/recovery/*/session-*/*.wedraft"))

    def snapshot(pid, roughness):
        files = copies()
        if len(files) != 1 or not files[0].parent.name.startswith(f"session-{pid}-"):
            return
        copy = read_copy(files[0])
        text = copy["payload"]
        if all(s in text for s in ("WorldEngineLevelSlots1", UUID, MODEL, PATHS["Plasma"], "Roughness", roughness)):
            return copy

    def unchanged():
        for path, checksum in original.items():
            check(digest(path) == checksum, ("recovery changed the level before explicit save", path))

    with session("interrupt", interrupt=True) as send:
        handle, renderer = select_weapon(send, assets)
        choose(send, "Plasma")
        field = quick_controls(send)["roughness"]
        check(near(field["value"], inherited), field)
        pointer(send, field, fraction=.75, drag=-80)
        value = inherited - 80 * .005
        wait("unsaved Plasma roughness", lambda: near(quick_controls(send)["roughness"]["value"], value))
        local = result["interrupt"]["record"] = override(send, handle, value)
        check(loaded(send("state.dump"))["dirty"], "the source level was not marked dirty")
        panel = open_local(send)
        expect_local(send, panel, value, "override")
        click(send, ui_node(send, panel, "material.level.start"))
        result["interrupt"]["preview"] = ui_node(send, panel, "material.level.image")
        roughness = local["Fields"]["Roughness"]
        draft = wait("one durable level draft", lambda: snapshot(send.pid, roughness), 20)
        result["interrupt"]["draft"] = draft
        unchanged()
    check(copies() == [Path(draft["path"])], "abnormal exit lost or duplicated the recovery copy")
    unchanged()

    with session("restore") as send:
        wait("recovery offer", lambda: visible(send, "draft.restore"), 20)
        check(visible(send, "draft.item.0") and not visible(send, "draft.item.1"), "expected one offer for the level")
        check(Path(loaded(send("state.dump"))["scene"]).name == "ScriptingShowcase.wlevel", "unexpected startup scene")
        modal_click(send, "draft.compare.0")
        comparison = wait("saved and recovered versions", lambda: visible(send, "draft.comparison"))
        disk, changes = comparison["value"].split("\n", 1)
        check(UUID in disk and "[]" in disk and UUID in changes and PATHS["Plasma"] in changes
              and "Roughness" in changes and roughness in changes, comparison)
        result["restore"]["comparison"] = comparison
        capture(send, out, "recovery-comparison")
        unchanged()
        modal_click(send, "draft.restore")
        handle = recovered_weapon(send)
        check(not visible(send, "draft.restore") and not visible(send, "material.level.image"),
              "stale recovery prompt or transient preview")
        current = result["restore"]["record"] = record(send, handle)
        check(current == local and component(send, handle, "MeshRendererComponent") == renderer, current)
        replacement = wait("new session took ownership of the draft", lambda: snapshot(send.pid, roughness), 20)
        check(not Path(draft["path"]).exists() and replacement["payload"] == draft["payload"], replacement)
        result["restore"]["draft"] = replacement
        result["restore"]["slots"] = inspect_slots(send, value)
        panel = open_local(send)
        check(not lookup(send, panel, "material.level.image") and ui_node(send, panel, "material.level.start"),
              "temporary in-scene preview was recovered")
        expect_local(send, panel, value, "override")
        click(send, ui_node(send, panel, "material.local.undo"))
        result["restore"]["undo"] = expect_local(send, panel, inherited, "inherited")
        try:
            component(send, handle, SLOTS)
        except AssertionError as error:
            command, reply = error.args[0]
            check(command == "scene.get" and reply["error"] == f"entity does not have component '{SLOTS}'", reply)
        else:
            raise AssertionError("one undo did not remove the recovered override")
        wait("undo retires the redundant draft", lambda: not copies(), 15)
        click(send, ui_node(send, panel, "material.local.redo"))
        result["restore"]["redo"] = expect_local(send, panel, value, "override")
        check(record(send, handle) == local, "redo did not restore the entire slot")
        wait("redo journals the edit again", lambda: snapshot(send.pid, roughness), 20)
        unchanged()
        click(send, ui_node(send, panel, "material.local.save"))
        wait("explicit save", lambda: SLOTS in entity.read_text(encoding="utf-8")
             and not loaded(send("state.dump"))["dirty"], 30)
        wait("save retires the recovery copy", lambda: not copies(), 15)
        result["restore"]["saved"] = entity.read_text(encoding="utf-8")
        check(PATHS["Plasma"] in result["restore"]["saved"] and level_bindings(folder) == bindings, "saved binding")
        result["restore"]["history"] = send("ops.tail", count=40)

    saved = digest(entity)
    with session("reload") as send:
        handle, reloaded = select_weapon(send, assets)
        check(not visible(send, "draft.restore") and not copies() and not loaded(send("state.dump"))["dirty"],
              "the saved level still offers a recovery copy")
        cold = result["reload"]["record"] = record(send, handle)
        check(cold == local and renderer == reloaded and saved == digest(entity), (cold, reloaded))
        result["reload"]["slots"] = inspect_slots(send, value)
        result["reload"]["field"] = expect_local(send, open_local(send), value, "override")
    check(not copies(), "stale recovery copy after clean shutdown")
    result["ok"] = True


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    evidence = {}
    try:
        exercise(stage(args.build.resolve(), output, args.config), project_copy(output), output, evidence)
    finally:
        write(output / "recovery.json", evidence)
    print("PASS: interrupted level slot, recovery comparison, undo, redo, explicit save and cold reload")
