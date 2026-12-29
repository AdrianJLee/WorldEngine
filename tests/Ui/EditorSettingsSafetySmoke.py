"""Check readouts, plugin entry points, input maps and theme repair in a private Editor.

python -B tests/Ui/EditorSettingsSafetySmoke.py --build build/x64-Debug --out build/settings-smoke
"""
import argparse
import base64
import math
import struct
import json
import re
import stat
from pathlib import Path
import shutil
import tempfile

from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorPluginPanelSmoke import PLUGIN, PANEL, PING, commands, data, invoke, panel
from EditorProjectSafetySmoke import launcher_session
from GameUiSmoke import ROOT, project_copy
from UiThemeEditorSmoke import LAYOUT, Native, PACKAGE


def node(send, key, expected=None):
    def read():
        match = [n for n in send("ui.tree") if n["visible"] and int(n["id"]) == widget(key)]
        if len(match) != 1:
            return None
        return match[0] if expected is None or match[0]["value"] == expected else None
    return wait(key, read, 15)


def metrics(send, key):
    value = node(send, key)["value"]
    return {k: float(v) for k, v in (token.split("=", 1) for token in value.split() if "=" in token)}


def tab(send, name):
    item = wait(name, lambda: next((n for n in send("ui.tree") if n["panel"] == "settings"
                and n["kind"] == "tab" and n["visible"] and n["label"] == name), None), 15)
    if item["value"] != "true":
        invoke(send, item)


def imports(send):
    send("ui.open", panel="settings")
    tab(send, "Import Defaults")
    return node(send, "settings.import.model.export_materials")


def saved_false(path, field):
    text = path.read_text(encoding="utf-8-sig")
    return bool(re.search(r"(?m)^\s*(?:model\.)?" + re.escape(field) + r":\s*false\s*$", text))


def preferences(exe, out, report):
    # Recent-project history deliberately ignores engine build directories.
    # Use a fresh external copy for this run and the real history service.
    run = out / "startup"
    run.mkdir()
    profile = run / "launcher.json.workspaces"
    prefs = profile / "editor-prefs.json"
    recent = profile / "projects.json"
    field = "startup_auto_open_last_project"
    key = "settings.editor.workflow." + field

    def saved(value):
        return prefs.is_file() and json.loads(prefs.read_text(encoding="utf-8-sig"))[field] == value

    with tempfile.TemporaryDirectory(prefix="we-settings-startup-") as tmp:
        project = Path(tmp) / "Plain"
        shutil.copytree(ROOT / "templates/project-empty", project, ignore=shutil.ignore_patterns("build", ".cache"))
        with launcher_session(exe, run, project) as send:
            log = (run / "reopen.log").read_text(encoding="utf-8", errors="replace")
            check(prefs.as_posix() in log.replace(chr(92), "/"), "refusing to edit a non-isolated preference store")
            check(Path(json.loads(recent.read_text(encoding="utf-8-sig"))["recent"][0]["path"]) == project,
                  "missing recent project")
            send("ui.open", panel="prefs")
            invoke(send, node(send, "prefs.category.Workflow"))
            invoke(send, node(send, key, "false"))
            node(send, key, "true")
            check(saved(True) and "Restart" in node(send, "prefs.status")["value"], "missing restart notice")
            invoke(send, node(send, "settings.only_modified"))
            node(send, "settings.only_modified", "true")
            row = node(send, key, "true")
            invoke(send, node(send, key + ".reset"))
            wait("reset removed the modified preference", lambda: saved(False) and not any(
                n["visible"] and int(n["id"]) == widget(key) for n in send("ui.tree")))
            Native(send, out).capture("reset-preferences")
        check(saved(False), "shutdown changed preference")
        with launcher_session(exe, run) as send:
            entry = node(send, "project.launcher.recent.0")
            check(entry["enabled"] and str(project) in entry["tooltip"], entry)
            check(not data(send, "state.dump")["scene"], "project was automatically loaded")
            Native(send, out).capture("launcher-after-reset")
            report["preferences"] = {"modified": row["label"], "autoOpen": False, "launcher": entry["label"]}


def settings_save(send, project, out, report):
    manifest = project / "project.we.yaml"
    original = manifest.read_bytes()
    material = imports(send)
    check(material["value"] == "true", material)
    # The real project manifest stays readable, but Windows rejects writes.
    mode = manifest.stat().st_mode
    try:
        manifest.chmod(stat.S_IREAD)
        invoke(send, material)
        node(send, "settings.import.model.export_materials", "false")
        try:
            send("ui.close", panel="settings")
        except AssertionError as error:
            check("cannot ui.close panel 'settings'" in str(error), error)
        else:
            raise AssertionError("Closing settings silently discarded an unsaved import default")
        failed = node(send, "settings.retry")
        status = node(send, "settings.status")["value"]
        check(failed["enabled"] and failed["tooltip"] and "write manifest" in status, (failed, status))
        check(manifest.read_bytes() == original, "failed save touched the manifest")
        node(send, "settings.import.model.export_materials", "false")
        Native(send, out).capture("save-blocked")
    finally:
        manifest.chmod(mode)
    invoke(send, node(send, "settings.retry"))
    wait("retry committed import defaults", lambda: saved_false(manifest, "export_materials"))
    # Concurrent edit in this very import block, while the controls still hold 1.0.
    source = manifest.read_bytes()
    changed, matches = re.subn(rb"(?m)^([ \t]*model\.scale:[ \t]*)1(?:\.0+)?(?=[ \t]*\r?$)",
                               rb"\g<1>1.5", source)
    check(matches == 1, "expected the saved model scale in the import block")
    manifest.write_bytes(changed + b"\n# external authoring note\n")
    texture = node(send, "settings.import.model.export_textures", "true")
    invoke(send, texture)
    node(send, "settings.import.model.export_textures", "false")
    send("ui.close", panel="settings")
    check(saved_false(manifest, "export_materials") and saved_false(manifest, "export_textures"),
          "close failed to flush the latest import default")
    saved = manifest.read_bytes()
    check(b"# external authoring note" in saved and re.search(rb"(?m)^\s*model\.scale:\s*1\.5\s*$", saved),
          "closing overwrote another editor's import change")
    report["settings"] = {"blocked": status, "retry": "saved", "immediateClose": "saved", "mergedScale": 1.5}


def settings_reload(send, report):
    check(imports(send)["value"] == "false", "independent load lost material export setting")
    node(send, "settings.import.model.export_textures", "false")
    check(abs(float(node(send, "settings.import.model.scale")["value"]) - 1.5) < 1e-5,
          "external scale missing after independent load")
    report["settings"]["independentReload"] = True
    send("ui.close", panel="settings")


def drag_setting(send, key, pixels):
    item = node(send, key)
    check(item["enabled"] and item["interactive"] and item["kind"] == "drag-number", item)
    x, y, width, height = item["hitRect"]
    x, y = round(x + width / 2), round(y + height / 2)
    initial = float(item["value"])
    for event, delta in (("press", 0), ("move", pixels), ("release", pixels)):
        send("ui.mouse." + event, window=item["window"], button="left", x=x + delta, y=y)
        send("ui.tree")
    # Both Model Scale and Scene Gravity specify a step of 0.1 per logical pixel.
    expected = initial + pixels * .1
    wait(key + " after drag", lambda: math.isclose(float(node(send, key)["value"]), expected, abs_tol=1e-5))
    return expected


def scaled_import(send, project, out, name, expected):
    fixture = ROOT / "tests/fixtures/content/models/tests/D5Fixture.gltf"
    source = out / (name + ".gltf")
    shutil.copy2(fixture, source)
    imported = data(send, "asset.import_gltf", path=source, dest="models/scale-check")
    path = project / "assets" / imported["wmodel"]
    check(path.resolve().is_relative_to((project / "assets/models/scale-check").resolve()), imported)
    check(fixture.read_bytes() == source.read_bytes(), "import changed the glTF")
    model = path.read_bytes()
    magic, version, _, layout, _, vertices, indices = struct.unpack_from("<4s6I", model)
    check((magic, version, layout) == (b"WMDL", 7, 1) and min(vertices, indices) > 0, imported)
    # WModelIO v7 stores the effective scale and the independent settings
    # snapshot after its 52-byte header, then a variable-length source path.
    axis, scale, _, source_size = struct.unpack_from("<BfII", model, 52 + 8 + 4 + 8)
    has_settings, saved_scale, saved_axis, materials, textures = struct.unpack_from("<BfBBB", model, 85 + source_size)
    check(axis == saved_axis == 0 and has_settings == 1 and materials == textures == 0, imported)
    check(math.isclose(scale, expected, abs_tol=1e-6) and saved_scale == scale, (scale, saved_scale, expected))

    # Compare every authored position to the real imported mesh, independent
    # of metadata and of the importer's own bounds calculation.
    gltf = json.loads(source.read_text(encoding="utf-8"))
    buffer = base64.b64decode(gltf["buffers"][0]["uri"].split(",", 1)[1], validate=True)
    positions = []
    for primitive in gltf["meshes"][0]["primitives"]:
        accessor = gltf["accessors"][primitive["attributes"]["POSITION"]]
        view = gltf["bufferViews"][accessor["bufferView"]]
        check((accessor["componentType"], accessor["type"], view["buffer"]) == (5126, "VEC3", 0), accessor)
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        positions.extend(struct.unpack_from("<3f", buffer, offset + i * view.get("byteStride", 12))
                         for i in range(accessor["count"]))
    check(len(positions) == vertices and model.count(b"COLL") == 1, (vertices, len(positions)))
    end = model.index(b"COLL") - indices * 4
    actual = list(struct.iter_unpack("<3f20x", model[end - vertices * 32:end]))
    for original, converted in zip(sorted(positions), sorted(actual), strict=True):
        check(all(math.isclose(a * expected, b, abs_tol=1e-5) for a, b in zip(original, converted)),
              (original, expected, converted))
    spans = [max(axis) - min(axis) for axis in zip(*actual)]
    check(min(spans) > 0, spans)
    return {"model": imported["wmodel"], "vertices": vertices, "indices": indices, "scale": scale,
            "assetScale": saved_scale, "dimensions": spans}


def check_level(send, path, mode, gravity):
    state = data(send, "state.dump")
    check(Path(state["scene"]).name == path.name and not state["dirty"], (state["scene"], state["dirty"]))
    send("ui.open", panel="settings")
    tab(send, "World")
    node(send, "settings.world.physics.gravity_mode", mode)
    value = node(send, "settings.world.physics.gravity")
    check(value["enabled"] == (mode == "custom") and math.isclose(float(value["value"]), gravity, abs_tol=1e-5), value)
    script = node(send, "settings.world.scripting.level_script")["value"]
    check(script == f"scripts/levels/{path.stem}.luau", (path, script))
    send("ui.close", panel="settings")
    return {"level": path.name, "gravityMode": mode, "gravity": float(value["value"]), "script": script}


def edit_level_gravity(send, project, report):
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    other = scene.with_name("ClothShowcase.wlevel")
    manifest = (project / "project.we.yaml").read_bytes()
    project_gravity = float(re.search(rb"(?m)^[ \t]+gravity:[ \t]*([-.0-9]+)", manifest)[1])
    check_level(send, scene, "project", project_gravity)
    send("ui.open", panel="settings")
    tab(send, "World")
    invoke(send, node(send, "settings.world.physics.gravity_mode", "project"))
    custom = wait("custom gravity option", lambda: next((n for n in send("ui.tree") if n["visible"]
                  and n["panel"] == "settings" and n["kind"] == "combo-option" and n["label"] == "Custom"), None))
    invoke(send, custom)
    node(send, "settings.world.physics.gravity_mode", "custom")
    gravity = drag_setting(send, "settings.world.physics.gravity", 12)
    check(data(send, "state.dump")["dirty"], "editing a level override did not mark the scene dirty")
    send("ui.close", panel="settings")
    send("scene.save")
    override = float(re.search(rb"(?m)^[ \t]+gravity:[ \t]*([-.0-9]+)", scene.read_bytes())[1])
    check(math.isclose(gravity, override, abs_tol=1e-5), (gravity, override))
    check(manifest == (project / "project.we.yaml").read_bytes(), "level override touched the project")
    send("scene.open", path=other)
    result = {"projectGravity": project_gravity, "savedOverride": override,
              "other": check_level(send, other, "project", project_gravity)}
    send("scene.open", path=scene)
    result["edited"] = check_level(send, scene, "custom", gravity)
    check(other.read_bytes() == (ROOT / "templates/project-example/assets/scenes" / other.name).read_bytes(),
          "saving the edited level changed the other level")
    report["world"]["levels"] = result


def settings_contracts(exe, project, out):
    report = {}
    assets = project / "assets"
    try:
        with editor(exe, project, out, "contracts", language="en") as send:
            settings_save(send, project, out, report)
            world_settings(send, out, report)
            edit_level_gravity(send, project, report)
            input_preview(send, assets, report)
            input_preview_limit(send, assets, report)
            report["firstImport"] = scaled_import(send, project, out, "BeforeScaleEdit", 1.5)
            original_model = assets / report["firstImport"]["model"]
            original_bytes = original_model.read_bytes()
        with editor(exe, project, out, "contracts-reload", language="en") as send:
            levels = report["world"]["levels"]
            for name, mode, value in (("ScriptingShowcase", "custom", levels["savedOverride"]),
                                      ("ClothShowcase", "project", levels["projectGravity"])):
                path = assets / "scenes" / (name + ".wlevel")
                if mode == "project":
                    send("scene.open", path=path)
                levels.setdefault("independentReload", []).append(check_level(send, path, mode, value))
            settings_reload(send, report)
            imports(send)
            scale = drag_setting(send, "settings.import.model.scale", 5)
            send("ui.close", panel="settings")
            saved = (project / "project.we.yaml").read_bytes()
            check(math.isclose(float(re.search(rb"(?m)^[ \t]+model\.scale:[ \t]*([.0-9]+)", saved)[1]),
                               scale, abs_tol=1e-6), "immediate close did not persist edited scale")
            report["secondImport"] = scaled_import(send, project, out, "AfterScaleEdit", scale)
            check(original_model.read_bytes() == original_bytes, "new project scale changed an existing asset")
            report["settings"]["independentAssetUnchanged"] = True
    finally:
        (out / "settings.json").write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    print("PASS: model scale and all imported positions, independent level gravity, locate active input map")


def collision(send, project, out, report, to_object=True):
    send("ui.open", panel="settings")
    tab(send, "Collision Matrix")
    source, target = ("trace", "object") if to_object else ("object", "trace")
    button = {"trace": "settings.collision.filter.trace", "object": "settings.collision.filter.obj"}
    key = "settings.collision.ch.type.48"
    invoke(send, node(send, button[source]))
    invoke(send, node(send, key, source))
    wait("channel leaves previous group", lambda: not any(
        n["visible"] and int(n["id"]) == widget(key) for n in send("ui.tree")))
    invoke(send, node(send, button[target]))
    item = node(send, key, target)
    check("Visibility" in item["label"], item)
    if to_object:
        Native(send, out).capture("collision-object")
    send("ui.close", panel="settings")
    text = (project / "project.we.yaml").read_text(encoding="utf-8-sig")
    if to_object or "channels:" in text:
        check(re.search(r"(?m)^\s*48:\s*\n\s*name:.*Visibility.*\n\s*type:\s*" + target + r"\s*$", text),
              ("missing persisted type", target))
    report.setdefault("collision48", []).append({"from": source, "to": target, "label": item["label"]})


def world_settings(send, out, report):
    def controls(editable):
        send("ui.open", panel="settings")
        tab(send, "World")
        rows = [node(send, "settings.world." + key)
                for key in ("physics.gravity_mode", "scripting.level_script", "ui_entry")]
        check(all(n["enabled"] == editable for n in rows), rows)
        return rows

    def toggle_simulation():
        send("ui.activate", panel="view")
        invoke(send, node(send, "viewport.tool.simulate"))

    initial = controls(True)
    report["world"] = {}
    for mode in (1, 2):
        label = "play" if mode == 1 else "simulate"
        if mode == 1:
            send("play.enter")
        else:
            toggle_simulation()
        wait(label, lambda: data(send, "state.dump")["playState"] == mode)
        try:
            locked = controls(False)
            for key in ("settings.world.physics.gravity", "settings.reset_scope"):
                row = node(send, key)
                check(not row["enabled"] and not row["interactive"], row)
            check("Stop Play" in node(send, "settings.scope")["value"], locked)
            Native(send, out).capture("runtime-world-" + label)
        finally:
            if mode == 1:
                send("play.exit")
            else:
                toggle_simulation()
        wait("edit mode", lambda: data(send, "state.dump")["playState"] == 0)
        later = controls(True)
        check([n["value"] for n in initial] == [n["value"] for n in later], (initial, later))
        report["world"][label] = {"protected": [n["label"] for n in locked], "restored": [n["value"] for n in later]}
    send("ui.close", panel="settings")


def readouts(send, report):
    send("ui.open", panel="profiler")
    node(send, "profiler.summary")
    before = data(send, "prof.stats")["frameMs"]
    wait("a new profiler sample", lambda: metrics(send, "profiler.summary")["cumulativeSamples"] > before["samples"])
    shown = metrics(send, "profiler.summary")
    after = data(send, "prof.stats")["frameMs"]
    check(before["samples"] < shown["cumulativeSamples"] <= after["samples"], (before, shown, after))
    check(shown["chartFrames"] == min(600, shown["cumulativeSamples"]), shown)
    report["profiler"] = shown
    send("ui.open", panel="memory")
    snapshot = wait("paired memory samples", lambda: (v if (v := metrics(send, "memory.summary"))["trendFrames"] else None))
    check(snapshot["maxMiB"] - snapshot["minMiB"] >= .999, snapshot)
    for series in ("trendHeapMiB", "trendGpuMiB"):
        check(snapshot["minMiB"] <= snapshot[series] <= snapshot["maxMiB"], snapshot)
    report["memory"] = snapshot


def systems(send, report):
    # A fixed step may be absent in individual display frames. Once observed,
    # its checkbox must remain interactive, with one row per registration.
    key = "systems.enabled.timer-system"

    def start():
        send("play.enter")
        send("ui.open", panel="systems")
        return node(send, key, "true")

    def stable(value):
        frames = set()
        def observe():
            tree = send("ui.tree")
            rows = [n for n in tree if n["visible"] and n["id"] == widget(key)]
            check(len(rows) == 1 and rows[0]["interactive"] and rows[0]["value"] == value, rows)
            frames.add(rows[0]["frame"])
            return rows[0] if len(frames) >= 12 else None
        return wait("stable system state " + value, observe, 10)

    first = start()
    try:
        invoke(send, stable("true"))
        node(send, key, "false")
        disabled = stable("false")
        off = metrics(send, "systems.pipeline")
        check(off["disabled"] >= 1, off)
        invoke(send, disabled)
        node(send, key, "true")
        enabled = stable("true")
        on = metrics(send, "systems.pipeline")
        check(on["disabled"] == off["disabled"] - 1, (on, off))
        invoke(send, enabled)
        node(send, key, "false")
    finally:
        send("play.exit")
    start()
    try:
        restored = stable("true")
    finally:
        send("play.exit")
    report["systems"] = {"name": first["label"], "firstRun": disabled["value"], "secondRun": restored["value"],
                         "disabledSummary": off, "enabledSummary": on}


def long_history(send, assets, out, report):
    send("ui.activate", panel="view")
    send("scene.open", path=assets / "scenes/ClothShowcase.wlevel")
    high = wait("cloth scene rendered", lambda: (s if (s := data(send, "stats.scene"))["objects"] else None), 20)
    start = data(send, "prof.stats")["frameMs"]["samples"]
    wait("cloth scene frames", lambda: data(send, "prof.stats")["frameMs"]["samples"] > start + 100, 40)
    high = data(send, "stats.scene")
    send("scene.open", path=assets / "scenes/ScriptingShowcase.wlevel")
    low = wait("lighter scene", lambda: (s if (s := data(send, "stats.scene"))["objects"] < high["objects"] else None), 20)
    send("ui.open", panel="profiler")
    start = data(send, "prof.stats")["frameMs"]["samples"]
    wait("more than 3600 frames after changing scenes",
         lambda: data(send, "prof.stats")["frameMs"]["samples"] > start + 3600, 240)

    def consistent():
        before = data(send, "prof.stats")["frameMs"]
        shown = metrics(send, "profiler.summary")
        after = data(send, "prof.stats")["frameMs"]
        check(before["samples"] <= shown["cumulativeSamples"] <= after["samples"], (before, shown, after))
        check(shown["chartFrames"] == 600 and shown["cumulativeSamples"] > start + 3600, shown)
        keys = ("p50", "p95", "p99")
        if all(before[k] == shown[k] == after[k] for k in keys):
            return {"heavy": high, "light": low, "lightStart": start, "display": shown, "telemetry": after}

    report["history"] = wait("matching cumulative telemetry and percentile guides", consistent, 15)
    Native(send, out).capture("profiler-history")


def input_preview(send, assets, report):
    active, alternate = assets / "input.weinput", assets / "alternate.weinput"
    original = active.read_bytes()
    send("asset.open", path=alternate.name)
    key = "asset_info:" + alternate.name
    summary = node(send, key + ".summary")["value"]
    check("different input map" in summary and active.name in summary, summary)
    check("Full file" in summary and f"{len(original)} B" in summary, summary)
    invoke(send, node(send, key + ".locate"))
    node(send, "browser.selection", alternate.name)
    send("ui.activate", panel=key)
    locate = node(send, key + ".locate_active")
    check(locate["tooltip"] == active.name, locate)
    invoke(send, locate)
    located = node(send, "browser.selection", active.name)
    report["locatedInputMap"] = {"from": alternate.name, "to": located["value"]}
    send("ui.activate", panel=key)
    invoke(send, node(send, key + ".open_active"))
    wait("input editor", lambda: any(n["panel"] == "input" and n["visible"] and n["kind"] != "attach-tag"
                                     for n in send("ui.tree")))
    check(active.read_bytes() == alternate.read_bytes() == original, "viewing an input map changed its bytes")
    report["alternate"] = summary


def input_preview_limit(send, assets, report):
    # Keep the real bindings intact. YAML comments change only the sample length.
    original = (assets / "input.weinput").read_bytes()
    comment = b"\n# Sample boundary for read-only input mapping preview."
    evidence = report["previewLimit"] = []
    for size, label, unexpected in ((65536, "Full file", "First 64 KiB"), (65537, "First 64 KiB", "Full file")):
        path = assets / f"preview-{size}.weinput"
        check(not path.exists() and len(original) < size, path)
        contents = (original + comment * (size // len(comment) + 1))[:size]
        path.write_bytes(contents)
        send("asset.open", path=path.name)
        summary = node(send, "asset_info:" + path.name + ".summary")["value"]
        check(label in summary and unexpected not in summary and f"{size} B" in summary, summary)
        check(path.read_bytes() == contents and (assets / "input.weinput").read_bytes() == original, path)
        evidence.append({"bytes": size, "summary": summary})


def plugin_entry_points(send, report):
    send("ui.open", panel="plugins")
    invoke(send, node(send, "plugins.row." + PLUGIN))
    detail = node(send, "plugins.detail." + PLUGIN)["value"]
    check("available-panels=1" in detail and "available-commands=2" in detail, detail)
    available = commands(send)
    report["pluginCommands"] = [item["name"] for item in available.values()]
    before = available[PING]
    invoke(send, node(send, "plugins.run." + before["name"]))
    wait("one plugin callback", lambda: commands(send)[PING]["invokes"] == before["invokes"] + 1)
    for _ in range(2):
        send("ui.open", panel="plugins")
        invoke(send, node(send, "plugins.open." + PANEL))
        panel(send, "attached", True)
    report["plugin"] = detail


def disabled_plugin(send, store, out, report):
    # A profile that disabled the extension must expose no stale callbacks.
    state = data(send, "plugin.info", id=PLUGIN)["plugin"]
    check(state["disabled"] and not state["restartPending"] and state["state"] != "loaded", state)
    send("ui.open", panel="plugins")
    invoke(send, node(send, "plugins.row." + PLUGIN))
    detail = node(send, "plugins.detail." + PLUGIN)["value"]
    check(all(s in detail for s in ("state=Disabled", "available-panels=0", "available-commands=0")), detail)
    check(not commands(send), "disabled plugin retained commands")
    expected_actions = {widget("plugins.open." + PANEL)}
    expected_actions.update(widget("plugins.run." + name) for name in report["pluginCommands"])
    check(not any(n["visible"] and n["id"] in expected_actions for n in send("ui.tree")),
          "disabled plugin retained menu actions")
    Native(send, out).capture("disabled-plugin")
    # Only engine plugins have an editor Enable button. Verify persistence in
    # the same isolated profile, without connecting to the online service.
    engine = "we.online.eos"
    before = data(send, "plugin.info", id=engine)["plugin"]
    check(before["disabled"] and before["scope"] == "engine" and not before["restartPending"], before)
    invoke(send, node(send, "plugins.row." + engine))
    node(send, "plugins.detail." + engine)
    toggle = node(send, "plugins.action.toggle")
    check(toggle["label"] == "Enable" and toggle["enabled"], toggle)
    invoke(send, toggle)
    wait("isolated engine plugin preference", lambda: json.loads(store.read_text(encoding="utf-8-sig"))["disabled"] == [PLUGIN])
    after = data(send, "plugin.info", id=engine)["plugin"]
    check(not after["disabled"] and after["restartPending"] and after["state"] != "loaded", after)
    report["disabledPlugin"] = {"detail": detail, "enablePending": after["restartPending"]}


def prepare_plugin_build(project, package):
    # The private copy owns a single DLL target. Never run its original
    # add_subdirectory-based project build, which also compiles the engine.
    check(package.resolve() == project / "plugins" / PLUGIN and not any((project / "build").rglob("CMakeCache.txt")),
          "expected a fresh private plugin workspace")
    source = ROOT / "tests/plugins"
    for name in ("WePluginTestEditorUi.cpp", "PluginTestSupport.h"):
        shutil.copy2(source / name, package / name)
    (project / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.20)
project(EditorSettingsSmoke LANGUAGES CXX)
set(plugin WePlugin_test.editorui)
set(package "${CMAKE_CURRENT_SOURCE_DIR}/plugins/test.editorui")
add_library(${plugin} SHARED "${package}/WePluginTestEditorUi.cpp")
target_compile_features(${plugin} PRIVATE cxx_std_17)
target_compile_definitions(${plugin} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WLD_PLATFORM_WINDOWS)
target_compile_options(${plugin} PRIVATE /utf-8)
target_include_directories(${plugin} PRIVATE "${WE_ROOT}/Engine/src")
set_target_properties(${plugin} PROPERTIES OUTPUT_NAME test.editorui
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${package}/bin" RUNTIME_OUTPUT_DIRECTORY_RELEASE "${package}/bin")
""", encoding="utf-8")


def plugin_rebuild(send, project, package, out, report):
    send("ui.open", panel="plugins")
    info = data(send, "plugin.info", id=PLUGIN)
    check(info["plugin"]["scope"] == "project" and Path(info["plugin"]["root"]).resolve() == package,
          "refusing to build a plugin outside this isolated project")
    check(project == (out / "project").resolve() and package.parent.parent == project, project)
    target = package / "WePluginTestEditorUi.cpp"
    working = target.read_bytes()
    marker = "V05_EXPECTED_PLUGIN_COMPILE_ERROR"
    target.write_bytes(("#error " + marker + "\n").encode("ascii") + working)
    detail = "plugins.detail." + PLUGIN
    node(send, detail)
    try:
        invoke(send, node(send, "plugins.action.reload"))

        def failed():
            state = data(send, "plugin.info", id=PLUGIN)
            return state if not state["building"] and state["buildExitCode"] not in (-1, 0) else None

        failure = wait("isolated plugin compile failure", failed, 120)
        check(failure["plugin"]["state"] == "unloaded" and marker in failure["buildOutput"], failure)
        diagnostic = node(send, "plugins.diagnostic." + PLUGIN)["value"]
        check(marker in diagnostic and "Unloaded" in diagnostic and
              "exit " + str(failure["buildExitCode"]) in diagnostic, diagnostic)
        # Do not replace the user's global Windows clipboard during unattended runs.
        check(node(send, "plugins.action.copy-diagnostics")["enabled"], diagnostic)
        check("available-panels=0" in node(send, detail)["value"] and not commands(send), failure)
        Native(send, out).capture("plugin-failure")
        report["pluginError"] = {"diagnostic": diagnostic, "code": failure["buildExitCode"]}
    finally:
        target.write_bytes(working)

    invoke(send, node(send, "plugins.action.reload"))

    def restored():
        state = data(send, "plugin.info", id=PLUGIN)
        return state if not state["building"] and state["buildExitCode"] == 0 and state["plugin"]["state"] == "loaded" else None

    success = wait("isolated plugin rebuild and load", restored, 120)
    check(marker not in success["buildOutput"], success)
    check(marker not in node(send, detail)["tooltip"], success)
    check(not node(send, "plugins.action.copy-diagnostics")["enabled"], success)
    check(len(commands(send)) == 2, success)
    invoke(send, node(send, "plugins.open." + PANEL))
    panel(send, "attached", True)
    report["pluginRetry"] = {"state": success["plugin"]["state"], "exit": success["buildExitCode"]}


def repair(send, assets, out, report):
    ui = Native(send, out)
    ui.open(PACKAGE)
    ui.press("install")
    logical = ui.need("locateInstalled", True)["tooltip"]
    installed = assets / logical
    lock = installed.parent / "theme.lock.yaml"
    texture = installed.with_suffix(".wtex")
    original = {f: f.read_bytes() for f in (installed, texture, lock)}
    page = assets / LAYOUT
    page_bytes = page.read_bytes()
    ui.select_page(LAYOUT)
    ui.need("apply", True)
    texture.rename(out / texture.name)
    ui.press("install")
    ui.need("repair", True)
    problem = ui.need("package.state")["value"]
    check(texture.name in problem, problem)
    check(texture.name in ui.need("apply", False)["tooltip"], problem)
    ui.capture("damaged-package")
    ui.press("repair")
    backup = Path(ui.need("package.backup")["value"])
    check(backup.is_dir() and backup.parent == installed.parent.parent and backup != installed.parent, backup)
    check((backup / lock.name).read_bytes() == original[lock] and not (backup / texture.name).exists(), backup)
    check(all(f.read_bytes() == expected for f, expected in original.items()), installed)
    ui.press("install")
    wait("verified after repair", lambda: logical in ui.need("status")["value"])
    ui.need("apply", True)
    check(page.read_bytes() == page_bytes and not send("ui.authoring.snapshot", path=LAYOUT)["dirty"],
          "repair changed the page or left an unsaved draft")
    report["repair"] = {"missing": problem, "backup": str(backup), "theme": logical}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--settings-contracts-only", action="store_true",
                        help="Check scale, level overrides and input map navigation without rebuilding plugins.")
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    args = parser.parse_args()
    build, out = args.build.resolve(), args.out.resolve()
    check(ROOT / "build" in out.parents and (ROOT / "build").resolve() == ROOT / "build", out)
    out.mkdir(parents=True, exist_ok=False)
    config = args.config
    exe = out / "host/Editor.exe"
    (exe.parent / "bin").mkdir(parents=True)
    for name in ("Editor.exe", "WorldRuntime.dll"):
        shutil.copy2(build / "Editor" / config / name, exe.parent / name)
    module = build / "bin" / config / "Game" / config / "Game.dll"
    if not module.is_file():
        module = build / "bin/Game" / config / "Game.dll"
    shutil.copy2(module, exe.parent / "bin/Game.dll")
    project = project_copy(out)
    game = project / f"build/x64-{config}/bin/{config}/Game/{config}/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    assets = project / "assets"
    shutil.copy2(assets / "input.weinput", assets / "alternate.weinput")
    if args.settings_contracts_only:
        return settings_contracts(exe, project, out)
    package = project / "plugins" / PLUGIN
    (package / "bin").mkdir(parents=True, exist_ok=False)
    shutil.copy2(build / "tests" / config / "WePluginTestEditorUi.dll", package / "bin" / (PLUGIN + ".dll"))
    (package / "plugin.we.yaml").write_text(
        f"id: {PLUGIN}\nname: Test Editor UI\nversion: 1.0.0\nscope: project\nship: never\n", encoding="utf-8")
    prepare_plugin_build(project, package)
    report = {}
    try:
        preferences(exe, out, report)
        with editor(exe, project, out, "settings", language="en") as send:
            settings_save(send, project, out, report)
            collision(send, project, out, report)
            world_settings(send, out, report)
            readouts(send, report)
            input_preview(send, assets, report)
            plugin_entry_points(send, report)
            repair(send, assets, out, report)
            plugin_rebuild(send, project, package, out, report)
        store = out / "settings-reload.layout.json.workspaces/plugins.json"
        store.parent.mkdir(exist_ok=True)
        store.write_text(json.dumps({"version": 1, "disabled": [PLUGIN, "we.online.eos"]}), encoding="utf-8")
        with editor(exe, project, out, "settings-reload", language="en") as send:
            disabled_plugin(send, store, out, report)
            settings_reload(send, report)
            collision(send, project, out, report, to_object=False)
            long_history(send, assets, out, report)
            systems(send, report)
    finally:
        (out / "settings.json").write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    print("PASS: isolated preference reset and launcher restart, import save failure and retry, immediate close, "
          "reload, collision, world protection, telemetry scopes, memory range, scene system toggles, input maps, "
          "plugin controls, profile disablement, failed build, successful retry and theme repair")


if __name__ == "__main__":
    main()
