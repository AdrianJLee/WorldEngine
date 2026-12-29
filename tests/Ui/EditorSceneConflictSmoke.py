"""Compare real scene versions and exercise the shared prefab document in a disposable template.

python -B tests/Ui/EditorSceneConflictSmoke.py --build build/x64-Release --config Release --out build/scene-conflict
"""
import argparse
import json
import os
from pathlib import Path
import re
import stat
import time

from AssetPreviewSmoke import ppm
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import project_copy


PREFAB = "prefabs/ExampleCube.wprefab"
PANEL = "prefab:" + PREFAB
SCALE = "prefab.field.TransformComponent.Scale"
ORANGE = "Mesh:Cube Orange"
BLUE = "Mesh:Cube Blue"


def data(send, cmd, **args):
    value = send(cmd, **args)
    return json.loads(value) if isinstance(value, str) else value


def find(send, key, panel=None):
    return next((n for n in send("ui.tree") if int(n["id"]) == widget(key)
                 and n["visible"] and (panel is None or n["panel"] == panel)), None)


def node(send, key, panel=None):
    return wait(key, lambda: find(send, key, panel), 20)


def click(send, key, panel=None):
    n = node(send, key, panel)
    x, y, w, h = n["hitRect"]
    check(n["enabled"] and n["interactive"] and w > 0 and h > 0, n)
    for event in ("move", "press", "release"):
        send("ui.mouse." + event, window=n["window"], x=round(x + w / 2),
             y=round(y + h / 2), button="left")
        time.sleep(.09)


def evidence(send, out, label):
    capture = out / "host" / (label + ".ppm")
    send("capture.screen", path=capture.as_posix())
    size = wait(label + " screenshot", lambda: ppm(capture), 20)[:2]
    payload = dict(pid=send.pid, size=size, tree=send("ui.tree"), scene=data(send, "scene.list"),
                   state=data(send, "state.dump"))
    (out / (label + ".json")).write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")


def scale(send, **identity):
    return data(send, "scene.get", **identity)["scale"]


def dirty(send):
    return data(send, "state.dump")["dirty"]


def set_scale(send, name, x):
    send("scene.set", name=name, property="Scale", value=f"{x},1,1")
    check(scale(send, name=name) == [x, 1, 1] and dirty(send), name)


def external_change(file, x):
    # Preserve mtime and length. The editor must inspect entity content, not just the manifest.
    before = file.stat()
    old = file.read_bytes()
    new, count = re.subn(rb"(?m)^([ \t]*Scale: \[)[0-9](, 1, 1\])",
                         lambda match: match[1] + str(x).encode() + match[2], old)
    check(count == 1 and len(old) == len(new) and old != new, file)
    file.write_bytes(new)
    os.utime(file, ns=(before.st_atime_ns, before.st_mtime_ns))
    return new


def compare(send, assets, out):
    scene = assets / "scenes/3DTest.wlevel"
    blue = assets / "levels/3DTest/entities/900000000000000005.entity"
    orange = blue.with_name("900000000000000003.entity")
    send("scene.open", path=scene)
    check(scale(send, name=BLUE) == scale(send, name=ORANGE) == [1, 1, 1], "unexpected template transforms")
    send("scene.select", name=ORANGE)
    original_entry, original_orange = scene.read_bytes(), orange.read_bytes()
    set_scale(send, ORANGE, 2)
    external_change(blue, 3)
    click(send, "scene.external.reopen")
    version = node(send, "scene.external.disk")["value"]
    details = [n["value"] for n in send("ui.tree") if n["kind"] == "text" and n["visible"]]
    for name in (ORANGE, BLUE):
        check(any(name in value and "Scale" in value for value in details), (name, details))
    evidence(send, out, "compare")
    click(send, "scene.external.overwrite")
    node(send, "scene.external.confirm")
    latest = external_change(blue, 4)
    click(send, "scene.external.confirm")
    wait("comparison refreshed", lambda: node(send, "scene.external.disk")["value"] != version)
    check(blue.read_bytes() == latest and orange.read_bytes() == original_orange, "stale overwrite was accepted")
    click(send, "scene.external.cancel")
    wait("cancel", lambda: not find(send, "scene.external.compare"))
    check(dirty(send) and scale(send, name=ORANGE) == [2, 1, 1], "cancel lost local change")
    check(scene.read_bytes() == original_entry and scale(send, name=BLUE) == [1, 1, 1], "cancel replaced scene")

    try:
        send("scene.save")
    except AssertionError as exc:
        check("save failed" in str(exc), exc)
    else:
        raise AssertionError("normal save bypassed external conflict")
    node(send, "scene.external.compare")
    click(send, "scene.external.load")
    click(send, "scene.external.confirm")
    wait("disk scene adopted", lambda: not dirty(send) and scale(send, name=BLUE) == [4, 1, 1])
    check(scale(send, name=ORANGE) == [1, 1, 1], "loaded a mixed scene")
    set_scale(send, ORANGE, 2)
    external_change(blue, 5)
    click(send, "scene.external.reopen")
    click(send, "scene.external.overwrite")
    click(send, "scene.external.confirm")
    wait("explicit overwrite committed", lambda: not dirty(send) and not find(send, "scene.external.compare"), 25)
    check(not Path(str(scene) + ".saving").exists(), "unfinished publication")
    evidence(send, out, "overwrite")


def prefab_scale(send, expected):
    def current():
        field = find(send, SCALE, PANEL)
        return field and [float(x) for x in field["value"].split(",")] == [expected, 1, 1]
    wait("prefab X scale " + str(expected), current, 15)


def instances(send):
    return [item for item in data(send, "scene.list") if item["name"] == "Example Cube"]


def history_key(send, key):
    target = node(send, "viewport.filter_dropdown", "view")
    send("ui.key", id=target["id"], kind=target["kind"], window=target["window"],
         panel=target["panel"], key=key, ctrl="1")
    time.sleep(.2)


def inspector_x(send, field, expected, value):
    send("ui.activate", panel="properties")
    section = node(send, "properties.section.TransformComponent", "properties")
    if section["value"] == "closed":
        click(send, "properties.section.TransformComponent", "properties")
    control = "properties.TransformComponent." + field
    axis = node(send, f"{widget(control)}.axis.0", "properties")
    check(float(axis["value"]) == expected, axis)
    target = {k: axis[k] for k in ("id", "panel", "kind", "window")}
    send("ui.invoke", **target)
    wait("focus on " + field, lambda: node(send, control, "properties")["focused"])
    post = private_keyboard(send.pid)
    for c in str(value):
        post(0x0102, ord(c), 1)
    time.sleep(.18)
    send("ui.key", **target, key="Enter")
    wait("inspector " + field + " reached active entity", lambda: data(send, "scene.get")[field.lower()][0] == value)


def failed_open_history(send, assets, out):
    broken = assets / "scenes/BrokenAttempt.wlevel"
    broken.write_text("Id: [broken\n", encoding="utf-8")
    before = len(instances(send))
    send("asset.instance_prefab", path=PREFAB)
    original = data(send, "scene.get")
    check(original["name"] == "Example Cube" and original["scale"] == [1, 1, 1], original)
    inspector_x(send, "Location", original["location"][0], 1)
    selected = data(send, "scene.get")
    check(selected["location"] == [1, *original["location"][1:]], selected)

    def verify_history(reason):
        check(data(send, "scene.get") == selected and dirty(send), "selection or draft lost after " + reason)
        send("ui.activate", panel="view")
        history_key(send, "Z")
        wait("undo transform after " + reason, lambda: data(send, "scene.get")["location"] == original["location"])
        history_key(send, "Y")
        wait("redo transform after " + reason, lambda: data(send, "scene.get")["location"] == selected["location"])

    click(send, "menu.file")
    click(send, "menu.file.new")
    click(send, "modal.unsaved.cancel")
    wait("cancelled new scene", lambda: not find(send, "modal.unsaved.cancel"))
    verify_history("cancelled new scene")
    send("scene.open", path=broken)
    click(send, "modal.error.ok")
    verify_history("damaged level")
    evidence(send, out, "failed-open-history")
    history_key(send, "Z")
    wait("undo transform", lambda: data(send, "scene.get")["location"] == original["location"])
    history_key(send, "Z")
    wait("undo placement", lambda: len(instances(send)) == before)
    history_key(send, "Y")
    wait("redo placement", lambda: len(instances(send)) == before + 1)
    restored = instances(send)[-1]
    check(scale(send, handle=restored["handle"]) == original["scale"], "redo changed placement")
    history_key(send, "Z")
    wait("remove restored test instance", lambda: len(instances(send)) == before)


def apply_instance(send, assets, out):
    file = assets / PREFAB
    original = file.read_bytes()
    send("asset.instance_prefab", path=PREFAB)
    instance = data(send, "scene.get")
    check(instance["scale"] == [2, 1, 1], instance)
    prop = "properties"
    inspector_x(send, "Scale", 2, 4)
    check(scale(send) == [4, 1, 1], "scale edit changed another axis")
    overrides = node(send, "properties.prefab.overrides", prop)
    check(int(overrides["value"]) > 0, overrides)

    def approve():
        click(send, "properties.prefab.apply", prop)
        path = node(send, "properties.prefab.confirm.path")["value"]
        check(Path(path).samefile(file), path)
        click(send, "prop.prefab.action.ok")
        wait("closed apply confirmation", lambda: not find(send, "prop.prefab.action.ok"))

    previous_mode = file.stat().st_mode
    try:
        file.chmod(stat.S_IREAD)
        approve()
        check(node(send, "properties.prefab.overrides", prop)["value"] == overrides["value"], "cleared overrides on failure")
        check(file.read_bytes() == original, "modified read-only prefab")
    finally:
        file.chmod(previous_mode)
    approve()
    wait("overrides cleared after successful readback", lambda: node(send, "properties.prefab.overrides", prop)["value"] == "0")
    check(file.read_bytes() != original, "apply did not write mounted asset")
    check(not (out / "host" / PREFAB).exists(), "created a prefab in the launch cwd")
    send("asset.instance_prefab", path=PREFAB)
    check(scale(send) == [4, 1, 1], "new placement did not use the applied template")
    evidence(send, out, "applied-instance")


def prefab(send, assets, out, regressions):
    file = assets / PREFAB
    old = file.read_bytes()
    send("scene.select", name=ORANGE)
    set_scale(send, ORANGE, 3)
    send("asset.open_prefab", path=PREFAB)
    send("ui.activate", panel=PANEL)
    prefab_scale(send, 1)
    send("asset.prefab_set_field", path=PREFAB, component="Transform", field="Scale", axis="x", value=2)
    prefab_scale(send, 2)
    click(send, "prefab.edit", PANEL)
    wait("full prefab editor", lambda: len(data(send, "scene.list")) == 1)
    check(scale(send, name="Example Cube") == [2, 1, 1], "full mode discarded window edits")
    node(send, "shell.prefab.back")
    try:
        wait("viewport exposed automatically", lambda: find(send, "viewport.filter_dropdown", "view"), 4)
    except RuntimeError:
        # A previous build retained the attached tab. Report this as a failure even
        # when manually switching to the main view lets later checks complete.
        regressions.append("The attached prefab tab still obscured the full editor")
        evidence(send, out, "prefab-view-obscured")
        send("ui.activate", panel="view")
    # A failed switch must preserve the live document, including the undo stack
    # recorded before entering full mode.
    broken = "prefabs/BrokenAttempt.wprefab"
    (assets / broken).write_bytes(old[:len(old) // 2] + b"\n  [broken\n")
    send("asset.edit_prefab", path=broken)
    click(send, "modal.error.ok")
    node(send, "shell.prefab.back")
    check(len(data(send, "scene.list")) == 1 and scale(send, name="Example Cube") == [2, 1, 1],
          "failed prefab switch replaced the active draft")
    check(dirty(send) and file.read_bytes() == old, "failed switch changed the saved state")
    evidence(send, out, "failed-prefab-switch")
    history_key(send, "Z")
    wait("full editor undo from compact inspector", lambda: scale(send, name="Example Cube") == [1, 1, 1])
    history_key(send, "Y")
    wait("full editor redo from compact inspector", lambda: scale(send, name="Example Cube") == [2, 1, 1])
    set_scale(send, "Example Cube", 3)
    click(send, "shell.prefab.back")
    send("ui.activate", panel=PANEL)
    wait("original selection", lambda: any(n["name"] == ORANGE and n["selected"] for n in data(send, "scene.list")))
    check(scale(send, name=ORANGE) == [3, 1, 1] and dirty(send), "lost original scene draft")
    prefab_scale(send, 3)
    send("asset.prefab_set_field", path=PREFAB, component="Transform", field="Scale", axis="x", value=2)
    prefab_scale(send, 2)
    before = len(instances(send))
    try:
        send("asset.open_prefab", path=broken)
    except AssertionError as exc:
        command, reply = exc.args[0]
        check(command == "asset.open_prefab" and not reply["ok"] and reply["error"], reply)
    else:
        raise AssertionError("damaged prefab opened in the independent window")
    check(not node(send, "prefab.place", "prefab:" + broken)["enabled"], "broken document was placeable")
    send("ui.activate", panel=PANEL)
    prefab_scale(send, 2)
    send("ui.activate", panel="view")
    click(send, "menu.file")
    click(send, "menu.file.new")
    click(send, "modal.unsaved.cancel")
    wait("cancelled new with prefab draft", lambda: not find(send, "modal.unsaved.cancel"))
    check(len(instances(send)) == before and file.read_bytes() == old, "cancel unexpectedly placed or saved a prefab")
    send("ui.activate", panel=PANEL)
    prefab_scale(send, 2)
    click(send, "prefab.undo", PANEL)
    prefab_scale(send, 3)
    click(send, "prefab.redo", PANEL)
    prefab_scale(send, 2)
    click(send, "prefab.place", PANEL)
    wait("placed saved version", lambda: len(instances(send)) == before + 1)
    check(scale(send) == [1, 1, 1] and file.read_bytes() == old, "used draft instead of saved version")
    prefab_scale(send, 2)
    evidence(send, out, "prefab-saved-version")
    original_mode = file.stat().st_mode
    try:
        file.chmod(stat.S_IREAD)
        click(send, "prefab.save_and_place", PANEL)
        wait("read-only diagnostic", lambda: "Read-only" in node(send, "prefab.status", PANEL)["value"])
        check(file.read_bytes() == old and len(instances(send)) == before + 1, "failed write placed an instance")
        prefab_scale(send, 2)
    finally:
        file.chmod(original_mode)
    click(send, "prefab.save_and_place", PANEL)
    wait("placed draft", lambda: len(instances(send)) == before + 2)
    check(scale(send) == [2, 1, 1] and file.read_bytes() != old, "draft failed to round trip")
    check(dirty(send) and not find(send, "prefab.dirty", PANEL), "scene and asset dirty states leaked")
    evidence(send, out, "prefab-draft")
    # Keep the unsaved placement scene out of the original level on disk.
    check(dirty(send), "saving only the prefab also saved the scene")


def prefab_close(exe, project, out):
    assets = project / "assets"
    source = assets / PREFAB
    old = source.read_bytes()
    broken = "prefabs/CloseFailure.wprefab"
    (assets / broken).write_bytes(old[:len(old) // 2] + b"\n  [broken\n")

    def review(send, full=False):
        if full:
            # File > Exit uses the real interactive guard even in a hidden host.
            # A dirty suspended level must be reviewed after the prefab.
            click(send, "menu.file")
            click(send, "menu.file.exit")
        else:
            try:
                send("ui.close", panel=PANEL)
            except AssertionError as exc:
                check("waiting for confirmation" in str(exc), exc)
        node(send, "draft.cancel")
        node(send, "draft.item.0")
        check(not find(send, "draft.item.1"), "the prefab appeared in the review more than once")
        # Full mode exposes the physical document path in state.dump. The
        # independent window exposes its logical key in the preview node.
        if full:
            state = data(send, "state.dump")
            check(state["dirty"] and Path(state["scene"]).samefile(source), "wrong active document during close")
        else:
            check(find(send, "prefab.dirty", PANEL) and any(
                n["panel"] == PANEL and n["visible"] and PREFAB in n["value"] for n in send("ui.tree")),
                "wrong prefab window during close")

    def compact(send, x):
        send("asset.open_prefab", path=PREFAB)
        send("ui.activate", panel=PANEL)
        prefab_scale(send, x)
        check(not find(send, "prefab.dirty", PANEL), "unexpected pending prefab after reload")

    def change(send, x):
        send("asset.prefab_set_field", path=PREFAB, component="Transform", field="Scale", axis="x", value=x)
        prefab_scale(send, x)
        node(send, "prefab.dirty", PANEL)

    def check_failure(send, full, original):
        previous_mode = source.stat().st_mode
        try:
            source.chmod(stat.S_IREAD)
            review(send, full)
            click(send, "draft.save")
            check(find(send, "draft.cancel") and find(send, "draft.item.0") and source.read_bytes() == original,
                  "read-only write dismissed the review or changed the file")
            evidence(send, out, "full-save-failure" if full else "window-save-failure")
            click(send, "draft.cancel")
            wait("cancel failed save", lambda: not find(send, "draft.cancel"))
        finally:
            source.chmod(previous_mode)

    with editor(exe, project, out, "prefab-window-close", language="en-US") as send:
        compact(send, 1)
        change(send, 2)
        review(send)
        click(send, "draft.cancel")
        wait("window close cancelled", lambda: not find(send, "draft.cancel"))
        prefab_scale(send, 2)
        check(source.read_bytes() == old and find(send, "prefab.dirty", PANEL), "cancel cleared the draft")
        try:
            send("asset.open_prefab", path=broken)
        except AssertionError as exc:
            check("asset.open_prefab" in str(exc), exc)
        else:
            raise AssertionError("invalid prefab opened successfully")
        check(not node(send, "prefab.place", "prefab:" + broken)["enabled"], "invalid prefab could be placed")
        send("ui.activate", panel=PANEL)
        prefab_scale(send, 2)
        check_failure(send, False, old)
        prefab_scale(send, 2)
        click(send, "prefab.undo", PANEL)
        prefab_scale(send, 1)
        click(send, "prefab.redo", PANEL)
        prefab_scale(send, 2)
        review(send)
        click(send, "draft.save")
        wait("window saved and closed", lambda: not find(send, "draft.cancel") and not find(send, SCALE, PANEL))
        saved = source.read_bytes()
        check(saved != old, "window close did not persist the prefab")
        compact(send, 2)
        change(send, 3)
        review(send)
        click(send, "draft.item.0")
        check(node(send, "draft.item.0")["label"] == "Discard", "per-item discard not selected")
        click(send, "draft.save")
        wait("discard closed window", lambda: not find(send, "draft.cancel") and not find(send, SCALE, PANEL))
        check(source.read_bytes() == saved, "discard rewrote the window's file")
        compact(send, 2)
        evidence(send, out, "window-discard-reload")
        print("PASS: window close cancel, invalid load, read-only failure, undo/redo, save and per-item discard", flush=True)

    with editor(exe, project, out, "prefab-full-close", language="en-US") as send:
        send("scene.open", path=assets / "scenes/3DTest.wlevel")
        send("scene.select", name=ORANGE)
        set_scale(send, ORANGE, 3)
        original = data(send, "scene.get")

        def enter(expected):
            send("asset.edit_prefab", path=PREFAB)
            node(send, "shell.prefab.back")
            check(scale(send, name="Example Cube") == [expected, 1, 1] and not dirty(send), "stale full-mode prefab")

        def intact(x):
            node(send, "shell.prefab.back")
            check(scale(send, name="Example Cube") == [x, 1, 1] and dirty(send), "lost full-mode draft")

        def keep_level(label):
            node(send, "modal.unsaved.cancel")
            check(not find(send, "draft.cancel") and not find(send, "shell.prefab.back"), "prefab close did not finish")
            click(send, "modal.unsaved.cancel")
            wait("cancel exit of original scene", lambda: not find(send, "modal.unsaved.cancel"))
            check(dirty(send) and data(send, "scene.get") == original, "original level lost its draft or selection")
            evidence(send, out, label)

        enter(2)
        set_scale(send, "Example Cube", 4)
        send("asset.edit_prefab", path=broken)
        click(send, "modal.error.ok")
        intact(4)
        review(send, True)
        click(send, "draft.cancel")
        wait("full close cancelled", lambda: not find(send, "draft.cancel"))
        intact(4)
        check(source.read_bytes() == saved, "full close cancel changed the file")
        check_failure(send, True, saved)
        intact(4)
        review(send, True)
        click(send, "draft.save")
        keep_level("full-save-restored-level")
        committed = source.read_bytes()
        check(committed != saved, "full close save did not change the asset")
        print("PASS: full-mode invalid load, exit cancel, read-only failure, save and suspended-level guard", flush=True)
        enter(4)
        set_scale(send, "Example Cube", 5)
        review(send, True)
        click(send, "draft.discard")
        check(node(send, "draft.discard")["label"] == "Confirm discard" and source.read_bytes() == committed,
              "discard did not request a second confirmation")
        click(send, "draft.discard")
        evidence(send, out, "full-discard-decision")
        keep_level("full-discard-restored-level")
        check(source.read_bytes() == committed, "full discard rewrote the asset")
        compact(send, 4)
        print("PASS: full-mode double-confirm discard preserved the saved asset and original level", flush=True)

    with editor(exe, project, out, "prefab-close-reload", language="en-US") as send:
        send("asset.instance_prefab", path=PREFAB)
        check(scale(send) == [4, 1, 1], "independent process loaded the discarded transform")
        evidence(send, out, "close-independent-reload")
        print("PASS: independent placement reloaded X=4", flush=True)


def level_guards(exe, project, out):
    import _winapi
    from AssetFavoritesSmoke import BAR, ENTRY, LABEL, MENU, Session
    from EditorAssetSafetySmoke import hold_directory

    assets = project / "assets"
    original = assets / "scenes/2DTest.wlevel"
    content = assets / "levels/2DTest"
    renamed = assets / "scenes/01Paired.wlevel"
    moved = assets / "levels/01Paired"

    def members(folder):
        return {p.relative_to(folder): p.read_bytes() for p in folder.rglob("*") if p.is_file()}

    before, payload = original.read_bytes(), members(content)
    check(payload and not moved.exists() and not renamed.exists(), "invalid paired level fixture")
    with editor(exe, project, out, LABEL, language="en-US") as send:
        ui = Session(send, project, out)
        send("ui.activate", panel="levels")
        ui.need("level.rename.2DTest", enabled=True)
        recovery = project / ".worldengine/level-recovery"
        recovery.parent.mkdir(parents=True, exist_ok=True)
        outside = out / "outside-recovery"
        outside.mkdir()
        # Use a real NTFS reparse point without requiring symlink privileges.
        # The destination is outside the copied project but still inside this run's sandbox.
        check(recovery.parent.resolve().is_relative_to(out) and outside.resolve().is_relative_to(out)
              and not outside.resolve().is_relative_to(project) and not os.path.lexists(recovery),
              "unsafe test recovery junction")
        _winapi.CreateJunction(str(outside), str(recovery))
        try:
            check(recovery.is_junction() and recovery.samefile(outside), "junction did not redirect recovery")
            ui.click("level.delete.2DTest")
            ui.click("level.delete.move")
            ui.absent("level.delete.move")
            check(not list(outside.iterdir()) and original.read_bytes() == before and members(content) == payload,
                  "recovery followed a reparse point or changed the source")
        finally:
            check(recovery.is_junction() and recovery.samefile(outside), "test recovery junction changed")
            recovery.rmdir()

        field = "level.rename.field.2DTest"
        ui.click("level.rename.2DTest")
        ui.click(field)
        ui.text(field, "01Paired", replace=True)
        with hold_directory(content):
            ui.click("level.rename.ok.2DTest")
            ui.need(field, value="01Paired")
            check(not renamed.exists() and not moved.exists() and original.read_bytes() == before
                  and members(content) == payload, "failed rename split or rewrote the original level")
            check(not list(original.parent.glob(".rename-*")), "rename left staging files after rollback")
        ui.click("level.rename.ok.2DTest")
        ui.need("level.rename.01Paired", enabled=True)
        check(renamed.is_file() and not original.exists() and not content.exists()
              and members(moved) == payload, "renamed level lost its contents")
        ui.click("level.open.01Paired")
        wait("renamed level opens", lambda: any(e["name"] == "OneWay Platform" for e in data(send, "scene.list")))

        def check_locked(label):
            send("ui.activate", panel="levels")
            for action in ("rename", "delete"):
                ui.need("level." + action + ".01Paired", enabled=False)
            evidence(send, out, label)

        check_locked("open-level-locked")
        send("asset.edit_prefab", path=PREFAB)
        ui.need("shell.prefab.back")
        check_locked("suspended-level-locked")
        send("asset.close_prefab")
        wait("restore protected level", lambda: any(e["name"] == "OneWay Platform" for e in data(send, "scene.list")))
        print("PASS: recovery redirect refused, locked-folder rename rolled back, renamed level opened and protected",
              flush=True)

        send("ui.activate", panel="content_browser")
        hidden = "input.weinput"

        def context_menu(key):
            target = ui.need(key, enabled=True, interactive=True)
            send("ui.invoke", window=target["window"], panel=target["panel"], kind=target["kind"],
                 id=target["id"], button=1)

        for key in (hidden, "ai", "audio"):
            context_menu("browser.slice." + key)
            ui.click("browser.item.star")
        ui.click(BAR + "toggle")
        ui.need(ENTRY + hidden)
        ui.click(BAR + "new")
        ui.text(BAR + "draft", "Protected")
        ui.click(BAR + "apply")
        ui.absent(BAR + "draft")
        group = ui.store()["groups"][0]["id"]
        context_menu(ENTRY + hidden)
        ui.click(MENU + "move")
        ui.click(MENU + "move." + group)
        ui.entries({hidden: (group, False), "ai": ("", True), "audio": ("", True)})

        def select_and_fold(key):
            ui.click(ENTRY + key)
            entry = ui.need(ENTRY + key)
            send("ui.key", panel=entry["panel"], window=entry["window"], kind=entry["kind"], id=entry["id"],
                 key="A", ctrl=1)
            wait("both groups selected", lambda: all("selected" in ui.need(ENTRY + k)["states"]
                                                    for k in (hidden, key)))
            ui.click(BAR + "group." + group)
            ui.absent(ENTRY + hidden)
            check("selected" in ui.need(ENTRY + key)["states"], "fold discarded visible selection")

        select_and_fold("ai")
        context_menu(ENTRY + "ai")
        ui.click(MENU + "remove")
        ui.entries({hidden: (group, False)})
        ui.click(BAR + "group." + group)
        ui.need(ENTRY + hidden)
        context_menu("browser.slice.audio")
        ui.click("browser.item.star")
        select_and_fold("audio")
        # Folding focuses the group. Move focus without clicking the selected item,
        # which would replace the multi-selection and mask stale hidden entries.
        header = ui.need(BAR + "group." + group, focused=True)
        send("ui.key", window=header["window"], panel=header["panel"], kind=header["kind"], id=header["id"], key="Up")
        entry = ui.need(ENTRY + "audio", focused=True)
        check("selected" in entry["states"], "keyboard navigation changed the selection")
        send("ui.key", window=entry["window"], panel=entry["panel"], kind=entry["kind"], id=entry["id"], key="Delete")
        ui.absent(ENTRY + "audio")
        ui.entries({hidden: (group, False)})
        ui.click(BAR + "group." + group)
        ui.need(ENTRY + hidden)
        ui.capture("folded-favorites")
        print("PASS: context removal and Delete both retained the folded favorite", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=["Debug", "Release"], default="Release")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--level-guards", action="store_true",
                        help="Check recovery links, level rename and folded favorites in a separate project copy")
    parser.add_argument("--prefab-close", action="store_true",
                        help="Exercise per-panel close and full-mode File > Exit using disposable prefab drafts")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    if args.prefab_close:
        prefab_close(exe, project, out)
        return
    if args.level_guards:
        level_guards(exe, project, out)
        return
    assets = project / "assets"
    regressions = []
    with editor(exe, project, out, "scene-conflict", language="en-US") as send:
        compare(send, assets, out)
        failed_open_history(send, assets, out)
        prefab(send, assets, out, regressions)
    with editor(exe, project, out, "scene-reload", language="zh-CN") as send:
        send("scene.open", path=assets / "scenes/3DTest.wlevel")
        check(scale(send, name=ORANGE) == [2, 1, 1], "local version did not persist")
        check(scale(send, name=BLUE) == [4, 1, 1], "unexpected stale or mixed disk version")
        send("asset.instance_prefab", path=PREFAB)
        check(scale(send) == [2, 1, 1], "independent process loaded stale prefab")
        evidence(send, out, "independent-reload")
        apply_instance(send, assets, out)
    check(not regressions, regressions)
    print("PASS: scene conflict recheck, cancel, load and overwrite, prefab drafts, saved placement and read-only failure")


if __name__ == "__main__":
    main()
