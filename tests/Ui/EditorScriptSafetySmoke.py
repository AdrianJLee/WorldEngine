"""Exercise real Luau, input, binding, save and AI workflows in a disposable Editor.

python -B tests/Ui/EditorScriptSafetySmoke.py --build build/x64-Release --config Release --out build/script-safety
"""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import time
import traceback
import uuid

from AssetPreviewSmoke import loaded, ppm
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import click_target, stage
from EditorPanelInputSmoke import lookup, target, ui_node
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import ROOT, project_copy


SOURCE = "scripts/levels/ScriptingShowcase.luau"
LEVEL = "scenes/ScriptingShowcase.wlevel"
DEMO = "scenes/SmartObjectBehaviorDemo.wlevel"
TREE = "ai/SmartObjectDemo.wbt"
BOARD = "ai/DefaultEnemyBlackboard.wbb"


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def observe(send, panel, name):
    path = send.out / "host" / (name + ".ppm")
    send("capture.screen", path=path.as_posix())
    size = wait("screenshot " + name, lambda: ppm(path), 20)[:2]
    nodes = [n for n in send("ui.tree") if n["visible"] and n["panel"] == panel]
    check(nodes, ("No visible panel", panel))
    write(path.with_suffix(".json"), dict(pid=send.pid, panel=panel, size=size, nodes=nodes))


def entity(send, name):
    return wait(name, lambda: next((n["handle"] for n in loaded(send("scene.list"))
                                    if n["name"] == name), None), 25)


def location(send, handle):
    return loaded(send("scene.get", handle=handle))["location"]


def enter_panel(send, panel):
    send("ui.activate", panel=panel)
    wait(panel + " active", lambda: any(n["visible"] and n["interactive"] and n["kind"] not in ("attach-tag", "tab") and n["panel"] == panel
                                       for n in send("ui.tree")), 15)


def play_state(send, value):
    wait("scene state " + str(value), lambda: loaded(send("state.dump"))["playState"] == value, 20)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def scripts(session, root, out):
    path = root / SOURCE
    original = path.read_bytes()
    check(original.startswith(b"--!strict") and b"Level-scoped" in original, "Unexpected showcase header")
    panel = "script:" + SOURCE
    with session("conflict") as send:
        enter_panel(send, "scripts")
        click_target(send, ui_node(send, "scripts", "scripts.level_script.open"))
        get = lambda key: ui_node(send, panel, "script." + key)
        status = lambda: get("status")["value"]
        dirty = lambda: "  *" in status()
        compare = lambda: lookup(send, panel, "script.compare")
        post = private_keyboard(send.pid)

        def edit(marker):
            node = get("editor")
            x, y, w, h = node["hitRect"]
            check(w > 140 and h > 40 and node["enabled"], node)
            for event in ("move", "press", "release"):
                send("ui.mouse." + event, window=node["window"], x=round(x + 98), y=round(y + 10), button="left")
                time.sleep(.07)
            wait("script editor focus", lambda: get("editor")["focused"])
            send("ui.key", **target(get("editor")), key="End")
            time.sleep(.18)
            for char in marker:
                post(0x102, ord(char), 1)
            wait("script draft changed", dirty)
            return target(get("editor"))

        # Positive control: a working keyboard route must save when the file has not changed.
        baseline_marker = " LOCAL_BASELINE"
        send("ui.key", **edit(baseline_marker), key="S", ctrl=1)
        wait("uncontested Ctrl+S", lambda: not dirty() and baseline_marker.encode() in path.read_bytes())
        baseline = path.read_bytes()
        check(baseline.replace(baseline_marker.encode(), b"", 1) == original, "Unrelated script bytes changed")
        def at_first_line_end(data, suffix):
            end = len(data.splitlines()[0])
            return data[:end] + suffix + data[end:]

        check(baseline == at_first_line_end(original, baseline_marker.encode()), "Unexpected local insertion point")
        evidence = []
        # Independent changes must survive both the Save check and the disk poll.
        # In each case only Save may write the combined version to the project.
        for delayed in (False, True):
            tag = "delayed" if delayed else "immediate"
            marker = " LOCAL_MERGE_" + tag.upper()
            shortcut = edit(marker)
            check(path.read_bytes() == baseline and not compare(), "Premature save or conflict")
            external = baseline + b"\n-- EXTERNAL_MERGE_" + tag.upper().encode() + b"\n"
            expected = at_first_line_end(external, marker.encode())
            started = time.monotonic()
            path.write_bytes(external)
            if delayed:
                wait("poll merged independent script edits", lambda: "Merged independent changes" in status(), 10)
                check(dirty() and not compare() and path.read_bytes() == external, "Poll wrote or lost the local edit")
            submitted = time.monotonic() - started
            send("ui.key", **shortcut, key="S", ctrl=1)
            wait("saved both independent edits", lambda: not dirty() and path.read_bytes() == expected)
            check(delayed or submitted < .5, ("Immediate merge exceeded the poll interval", submitted))
            check(not compare(), "Disjoint edits opened the conflict pane")
            evidence.append(dict(test="merge-" + tag, secondsToShortcut=submitted, external=sha(external),
                                 final=sha(expected), status=status()))
            baseline = expected

        for delayed in (False, True):
            tag = "delayed" if delayed else "immediate"
            marker = " LOCAL_" + tag.upper()
            shortcut = edit(marker)
            check(path.read_bytes() == baseline and not compare(), "Editing wrote or conflicted early")
            # The two authors insert at exactly the same position before the
            # first line terminator. An automatic ordering would lose intent.
            external = at_first_line_end(baseline, b" EXTERNAL_REVIEW")
            started = time.monotonic()
            path.write_bytes(external)
            if delayed:
                wait("poll detected disk change", compare, 10)
            submitted = time.monotonic() - started
            send("ui.key", **shortcut, key="S", ctrl=1)
            wait("conflict after Ctrl+S", compare)
            check(delayed or submitted < .5, ("Immediate Ctrl+S exceeded the poll interval", submitted))
            click_target(send, get("save"))
            check(path.read_bytes() == external and dirty(), tag + " save lost a version")
            if delayed:
                # The close dialog must use the same version check as Ctrl+S.
                from EditorRecoverySmoke import visible, click
                try:
                    send("ui.close", panel=panel)
                except AssertionError as exc:
                    if "waiting for confirmation" not in str(exc):
                        raise
                wait("review script close", lambda: visible(send, "draft.cancel"))
                click(send, "draft.save")
                check(visible(send, "draft.cancel") and path.read_bytes() == external,
                      "Close saved over an externally edited script")
                click(send, "draft.cancel")
                wait("cancel kept script draft", lambda: dirty() and compare())
            check(get("copy")["enabled"] and not lookup(send, panel, "script.overwrite"), "Premature overwrite")
            full_width = get("editor")["rect"][2]
            click_target(send, get("compare"))
            overwrite = get("overwrite")
            check(get("editor")["rect"][2] < full_width and get("reload_external")["enabled"], "No comparison pane")
            observe(send, panel, tag + "-comparison")
            if not delayed:
                # A third party edits the already-compared revision without changing its size or mtime.
                stamp = path.stat()
                changed = external.replace(b"EXTERNAL_REVIEW", b"EXTERNAL_SECOND")
                check(changed != external and len(changed) == len(external), "Expected equal-length revisions")
                path.write_bytes(changed)
                os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                click_target(send, overwrite)
                wait("second comparison required", lambda: not lookup(send, panel, "script.overwrite"))
                check(path.read_bytes() == changed and dirty(), "Stale confirmation replaced newer disk version")
                click_target(send, get("compare"))
                click_target(send, get("overwrite"))
                wait("confirmed replacement", lambda: not dirty() and not compare())
                saved = path.read_bytes()
                check(marker.encode() in saved and saved.replace(marker.encode(), b"", 1) == baseline,
                      "The confirmed save did not preserve the exact local draft")
                baseline = saved
            else:
                click_target(send, get("reload_external"))
                wait("explicit external reload", lambda: not dirty() and not compare())
                check(path.read_bytes() == external, "Reload modified external bytes")
                # Save the reloaded buffer plus a marker, proving what was in memory.
                verify = " VERIFY_DISK"
                send("ui.key", **edit(verify), key="S", ctrl=1)
                wait("save reloaded contents", lambda: not dirty() and verify.encode() in path.read_bytes())
                check(path.read_bytes().replace(verify.encode(), b"", 1) == external, "Reload lost the disk revision")
            evidence.append(dict(test=tag, secondsToShortcut=submitted, external=sha(external),
                                 final=sha(path.read_bytes()), status=status()))
        write(out / "conflicts.json", evidence)
    path.write_bytes(original)


def input_map(session, root, out):
    path = root / "input.weinput"
    source = path.read_bytes()
    action = "CameraMove2D"
    check(b"name: Jump" in source and b"Walking" in source and action.encode() not in source, path)
    with session("input") as send:
        enter_panel(send, "input")
        get = lambda name: ui_node(send, "input", "input." + name)
        check(not get("save")["enabled"], "Input starts dirty")
        click_target(send, get("action.new.type"))
        option = wait("Axis 2D", lambda: next((n for n in send("ui.tree") if n["visible"] and
                                               n["kind"] == "combo-option" and n["label"] == "Axis 2D"), None))
        click_target(send, option)
        wait("2D selected", lambda: get("action.new.type")["value"] == "Axis 2D")
        send("ui.type", **target(get("action.new.name")), text=action)
        wait("action name", lambda: get("action.new.name")["value"] == action)
        click_target(send, get("action.new.add"))
        wait("input action unsaved", lambda: get("save")["enabled"])
        jump = get("action.Jump.rebind")
        click_target(send, jump)
        send("ui.key", **target(jump), key="J")
        time.sleep(.3)
        enter_panel(send, "view")
        enter_panel(send, "input")
        check(get("save")["enabled"] and path.read_bytes() == source, "Changing panels wrote or lost the input draft")
        observe(send, "input", "input-before-save")
        click_target(send, get("save"))
        wait("save inputs", lambda: not get("save")["enabled"] and path.read_bytes() != source)
        text = path.read_text(encoding="utf-8")
        check(re.search(r"name: CameraMove2D\s+type: axis2d\b", text), text)
        check(re.search(r"name: Jump\s+type: button\s+bindings:\s+- device: key\s+code: 74\b", text), text)
        check(re.search(r"name: Walking\s+priority: 0\s+consume: false\s+default: true\b", text), text)
    with session("input-reload") as send:
        enter_panel(send, "input")
        action_node = ui_node(send, "input", "input.action.CameraMove2D.rebind")
        check(action_node["label"] == action and not ui_node(send, "input", "input.save")["enabled"], action_node)
        observe(send, "input", "input-reloaded")


def saves(session, root, out):
    slot = out / "local" / session.project_id / "saves/slot-0.wsave"
    check(not slot.exists(), "Expected empty isolated save root")
    with session("save-source") as send:
        switch = entity(send, "Switch_Alpha")
        initial = location(send, switch)
        enter_panel(send, "save")
        click_target(send, ui_node(send, "save", "save.empty.create"))
        wait("slot 0", slot.is_file)
        saved = slot.read_bytes()
        text = saved.decode("utf-8")
        check("ProjectId: " + session.project_id in text and "LevelId: " + LEVEL in text and
              "SceneMode: edit" in text and "995000000000000005" in text, text[:280])
        may_load = lambda: ui_node(send, "save", "load.slot.0")["enabled"]
        wait("matching save slot", may_load)
        observe(send, "save", "save-original")
        send("play.enter")
        play_state(send, 1)
        enter_panel(send, "save")
        wait("cannot load edit slot in Play", lambda: not may_load())
        send("play.exit")
        play_state(send, 0)
        send("scene.open", path=root / DEMO)
        agent = entity(send, "AI Agent")
        before = location(send, agent)
        enter_panel(send, "save")
        wait("cannot load slot in other level", lambda: not may_load())
        observe(send, "save", "save-other-level")
        button = ui_node(send, "save", "load.slot.0")
        x, y, w, h = button["hitRect"]
        for event in ("move", "press", "release"):
            send("ui.mouse." + event, window=button["window"], x=round(x+w/2), y=round(y+h/2), button="left")
            time.sleep(.08)
        check(before == location(send, agent) and not any(e["name"] == "Switch_Alpha"
              for e in loaded(send("scene.list"))), "Wrong-level load modified the scene")
        send("scene.open", path=root / LEVEL)
        switch = entity(send, "Switch_Alpha")
        enter_panel(send, "save")
        wait("load available on original level", may_load)
        beta = location(send, entity(send, "Switch_Beta"))
        check(beta != initial, (initial, beta))
        send("scene.set", handle=switch, property="Location", value=",".join(map(str, beta)))
        wait("changed transform", lambda: location(send, switch) == beta)
        click_target(send, ui_node(send, "save", "load.slot.0"))
        wait("restored original transform", lambda: location(send, switch) == initial)
        check(slot.read_bytes() == saved, "Load changed the save")
        write(out / "save-roundtrip.json", dict(original=initial, changed=beta, restored=location(send, switch),
                                               otherLevel=before, header=text.split("Entities:")[0]))


def bindings(session, root, out):
    level = root / LEVEL
    original = level.read_bytes()
    source = root / SOURCE
    previous = set(source.parent.glob("*.luau"))
    with session("binding-discard") as send:
        from EditorRecoverySmoke import click
        enter_panel(send, "scripts")
        click_target(send, ui_node(send, "scripts", "scripts.level_script.create_bind"))
        created = wait("file created before discarding binding", lambda: set(source.parent.glob("*.luau")) - previous)
        check(len(created) == 1 and loaded(send("state.dump"))["dirty"], "Expected one new script and a dirty level")
        unbound = created.pop()
        text = unbound.read_bytes()
        enter_panel(send, "levels")
        click_target(send, ui_node(send, "levels", "level.open.2DTest"))
        click(send, "modal.unsaved.nosave")
        entity(send, "OneWay Platform")
        check(level.read_bytes() == original and text and unbound.read_bytes() == text,
              "Discarding the level changed the saved script or level")
    previous.add(unbound)
    with session("binding") as send:
        entity(send, "Switch_Alpha")
        get = lambda name: ui_node(send, "scripts", "scripts.level_script." + name)
        enter_panel(send, "scripts")
        check(get("value")["value"] == SOURCE and unbound.read_bytes() == text, "Discard did not survive restart")
        for mode in (2, 1):
            if mode == 2:
                enter_panel(send, "view")
                click_target(send, ui_node(send, "view", "viewport.tool.simulate"))
            else:
                send("play.enter")
            play_state(send, mode)
            enter_panel(send, "scripts")
            check(get("value")["value"] == SOURCE, get("value"))
            check(not get("unbind")["enabled"] and not get("create_bind")["enabled"], "Live binding was editable")
            check(get("open")["enabled"], "Read-only source should remain accessible")
            observe(send, "scripts", "scripts-" + ("simulate" if mode == 2 else "play"))
            if mode == 2:
                enter_panel(send, "view")
                stop = ui_node(send, "view", "viewport.tool.simulate")
                check(stop["label"] == "Stop Simulate", stop)
                send("ui.invoke", **target(stop))
            else:
                send("play.exit")
            play_state(send, 0)
        enter_panel(send, "scripts")
        wait("binding editable after stop", lambda: get("unbind")["enabled"] and get("create_bind")["enabled"])
        click_target(send, get("create_bind"))
        created = wait("new level script file", lambda: set(source.parent.glob("*.luau")) - previous)
        check(len(created) == 1, created)
        script = created.pop()
        logical = script.relative_to(root).as_posix()
        check(script.stat().st_size > 0 and level.read_bytes() == original, "Creation implicitly saved the level")
        enter_panel(send, "scripts")
        wait("new in-memory binding", lambda: get("value")["value"] == logical)
        check(loaded(send("state.dump"))["dirty"], "New binding did not mark the level dirty")
        send("scene.save")
        wait("binding persisted", lambda: logical in level.read_text(encoding="utf-8"))
        observe(send, "scripts", "binding-saved")
    # Drive the same two switch events used by the native scripting showcase regression.
    test = (ROOT / "tests/World/ScriptOverhaulTests.cpp").read_text(encoding="utf-8")
    events = re.findall(r'events.emit\("ShowcaseActivateSwitch", [12]\)', test)
    check(len(events) == 2, events)
    script.write_bytes(source.read_bytes() + ("\ntask.spawn(function()\n    task.wait(0.85)\n    " +
                       "\n    ".join(events) + "\nend)\n").encode())
    with session("binding-reload") as send:
        enter_panel(send, "scripts")
        check(ui_node(send, "scripts", "scripts.level_script.value")["value"] == logical, "Binding lost on reload")
        enter_panel(send, "view")
        gate = entity(send, "Door_Gate")
        start = location(send, gate)[1]
        entries = (root / "levels/ScriptingShowcase/entities").glob("*.entity")
        heights = [float(match[1]) for path in entries
                   if (match := re.search(r"OpenHeight:\s*([\d.]+)", path.read_text(encoding="utf-8")))]
        check(heights and len(set(heights)) == 1, heights)
        end = start + heights[0]
        send("play.enter")
        play_state(send, 1)
        gate = entity(send, "Door_Gate")
        trace = []
        began = time.monotonic()
        while time.monotonic() - began < 7:
            y = location(send, gate)[1]
            trace.append([time.monotonic() - began, y])
            if abs(y - end) < .01:
                break
            time.sleep(.05)
        send("play.exit")
        play_state(send, 0)
        restored = location(send, entity(send, "Door_Gate"))[1]
        write(out / "bound-gate.json", dict(script=logical, events=events, start=start, target=end,
                                            trace=trace, restored=restored))
        check(any(start < y < end - .01 for _, y in trace) and abs(trace[-1][1] - end) < .01 and
              abs(restored - start) < .01, ("Bound script did not raise and restore the actual gate", trace))


def behavior(session, root, out):
    tree = root / TREE
    bench = root / "levels/SmartObjectBehaviorDemo/entities/980000000000000005.entity"
    duration = float(re.search(r"CooldownDuration:\s*([\d.]+)", bench.read_text(encoding="utf-8"))[1])
    contents = tree.read_text(encoding="utf-8")
    check(contents.count('ActionType: "Patrol"') == 1 and duration > 0, TREE)
    contents = contents.replace("  - Id: 6\n", "  - Id: 70001\n").replace(
        'ActionType: "Patrol"', 'ActionType: "Wait"\n    FloatParam: ' + str(duration))
    tree.write_text(contents, encoding="utf-8")
    get = lambda key: ui_node(send, "behaviortree", "bt." + key)
    phase = lambda: get("execution")["value"]
    with session("tree-bind") as send:
        send("scene.open", path=root / DEMO)
        agent = entity(send, "AI Agent")
        send("scene.select", handle=agent)
        send("asset.open", path=TREE)
        enter_panel(send, "behaviortree")
        check("#1" in phase(), phase())
        click_target(send, get("tb.apply"))
        wait("bound to disk asset", lambda: TREE in phase() and "70001" not in phase())
        check(loaded(send("state.dump"))["dirty"], "Binding did not mark the scene dirty")
        send("scene.save")
        source = root / "levels/SmartObjectBehaviorDemo/entities/980000000000000006.entity"
        wait("binding on disk", lambda: TREE in source.read_text(encoding="utf-8"))
        observe(send, "behaviortree", "tree-bound")
    for missing in (False, True):
        if missing:
            tree.rename(tree.with_suffix(".unavailable"))
        with session("tree-missing" if missing else "tree-cold") as send:
            send("scene.open", path=root / DEMO)
            entity(send, "AI Agent")
            if not missing:
                send("asset.open", path=TREE)
            enter_panel(send, "behaviortree")
            send("play.enter")
            play_state(send, 1)
            agent = entity(send, "AI Agent")
            send("scene.select", handle=agent)
            enter_panel(send, "behaviortree")
            if missing:
                wait("missing tree diagnostic", lambda: TREE in phase() and "Failed to load" in phase())
                check("70001" not in phase(), phase())
                observe(send, "behaviortree", "tree-failed")
            else:
                wait("running asset node #70001", lambda: TREE in phase() and "70001" in phase(), 15)
                send("play.pause")
                wait("paused AI step", lambda: get("dbg.step")["enabled"])

                def timer():
                    return float(loaded(send("scene.get", handle=agent, component="BehaviorTreeComponent",
                                             property="ExecutionTimer"))["component"]["value"])

                start = timer()
                check(0 < start < duration, start)
                stationary = location(send, agent)
                time.sleep(.25)
                check(start == timer(), ("paused tree advanced", start, timer()))
                send("ui.invoke", **target(get("dbg.step")))
                expected = 0. if start + .1 >= duration else start + .1
                wait("one real AI tick", lambda: timer() != start)
                after = timer()
                write(out / "tree-step.json", dict(start=start, after=after, expected=expected, phase=phase(), interval=.1))
                check(abs(after - expected) < .001 and location(send, agent) == stationary, (start, after, expected))
                observe(send, "behaviortree", "tree-running")
            send("play.exit")
            play_state(send, 0)



def blackboard(session, root, out):
    path = root / BOARD
    source = path.read_bytes()
    keys = re.findall(r"(?m)^\s*- Name: (\w+)", source.decode("utf-8"))
    index = next(i for i, key in enumerate(keys) if key == "Value")
    linked = "ai/LinkedShowcase.wbt"
    tree = root / linked
    tree.write_text((root / TREE).read_text(encoding="utf-8").replace(
        "Blackboard:\n", "BlackboardAsset: " + BOARD + "\nBlackboard:\n", 1), encoding="utf-8")
    before = tree.read_bytes()
    panel = "behaviortree"
    get = lambda key: ui_node(send, panel, "bt." + key)
    value = lambda: get("bb.v." + str(index))

    def open_tree():
        send("asset.open", path=linked)
        enter_panel(send, panel)
        click_target(send, get("tb.tab_bb"))
        check(get("tb.bound_bb_combo")["value"] == BOARD, get("tb.bound_bb_combo"))
        check(not lookup(send, panel, "bt.bb.v." + str(index)), "External keys editable on the tree itself")

    with session("board") as send:
        open_tree()
        click_target(send, get("bb.btn_open_indep"))
        check(float(value()["value"]) == 0., value())
        click_target(send, value())
        send("ui.key", **target(value()), key="A", ctrl=1)
        time.sleep(.18)
        post = private_keyboard(send.pid)
        for char in "7.25":
            post(0x102, ord(char), 1)
        wait("blackboard edited", lambda: value()["value"] == "7.25")
        check(path.read_bytes() == source, "Blackboard changed on disk before explicit save")
        open_tree()
        click_target(send, get("bb.btn_open_indep"))
        check(value()["value"] == "7.25", "Switching assets dropped the board draft")
        click_target(send, get("tb.save"))
        wait("saved external key", lambda: b"7.25" in path.read_bytes())
        text = path.read_text(encoding="utf-8")
        check(re.search(r"Name: Value\s+Type: Float\s+Default: 7\.25\b", text) and tree.read_bytes() == before,
              "The external edit must update only the standalone board")
        open_tree()
        check(float(get("bb.external.Value")["value"]) == 7.25, "Tree did not refresh the saved external key")
        observe(send, panel, "linked-board")
    with session("board-cold") as send:
        open_tree()
        check(float(get("bb.external.Value")["value"]) == 7.25, "Cold-loaded external value differs")
        click_target(send, get("bb.btn_open_indep"))
        check(float(value()["value"]) == 7.25, value())
        observe(send, panel, "board-cold")


def eqs(session, root, out):
    logical = "ai/DefaultRetreat.weqs"
    path = root / logical
    source = path.read_bytes()
    panel = "behaviortree"
    get = lambda key: ui_node(send, panel, "bt.eqs." + key)

    def radius(side, view=panel):
        node = ui_node(send, view, "bt.eqs.gen_" + side + "_r")
        return float(re.search(r"[\d.]+", node["value"])[0])

    def drag(side, pixels):
        node = get("gen_" + side + "_r")
        x, y, w, h = node["hitRect"]
        initial = radius(side)
        for event, move in (("move", 0), ("press", 0), ("move", pixels//2), ("move", pixels), ("release", pixels)):
            send("ui.mouse." + event, window=node["window"], x=round(x+w/2+move), y=round(y+h/2), button="left")
            time.sleep(.09)
        wait(side + " radius changed", lambda: abs(radius(side) - initial) > .01)
        return radius(side)

    for cold in (False, True):
        with session("eqs-cold" if cold else "eqs") as send:
            send("scene.open", path=root / DEMO)
            agent = entity(send, "AI Agent")
            send("scene.select", handle=agent)
            send("asset.open", path=logical)
            enter_panel(send, panel)
            if not cold:
                click_target(send, get("gen_mode_combo"))
                choices = wait("EQS generator options", lambda: sorted(
                    (n for n in send("ui.tree") if n["visible"] and n["kind"] == "combo-option"),
                    key=lambda n: n["hitRect"][1]))
                check(len(choices) == 4 and "Circle" in choices[1]["label"], choices)
                click_target(send, choices[1])
                inner = drag("inner", 12)
                outer = drag("outer", 16)
                check(0. < inner < outer and abs(inner - outer/4.) > .01, (inner, outer))
                check(path.read_bytes() == source, "Editing wrote the query")

                # Loading another query must not replace the dirty generator or rules in either view.
                other = "ai/DefaultTacticalCover.weqs"
                untouched = (root / other).read_bytes()
                clone = send("ui.workspace", op="new-view", panel=panel)
                check((radius("inner", clone), radius("outer", clone)) == (inner, outer), "Missing shared EQS edits")
                send("asset.open", path=other)
                peer = "assetpage:" + panel + ":" + other
                grid = ui_node(send, peer, "bt.eqs.gen_radius")
                check(float(grid["value"]) == float(re.search(rb"(?m)^  Radius:\s*([\d.]+)", untouched)[1]), grid)
                enter_panel(send, clone)
                check((radius("inner", clone), radius("outer", clone)) == (inner, outer), "Query changed on tab switch")
                check(path.read_bytes() == source, "Switching documents saved the draft")
                click_target(send, ui_node(send, clone, "bt.tb.save"))
                wait("saved independent radii", lambda: path.read_bytes() != source)
                text = path.read_text(encoding="utf-8")
                rules = r"(?m)^[ \t]*- Name: ([^\r\n]+)"
                expected = re.findall(rules, source.decode("utf-8"))
                check(expected and expected != re.findall(rules, untouched.decode("utf-8")), "Expected distinct rules")
                check(re.findall(rules, text) == expected, "Saved a different EQS rule pipeline")
                check((root / other).read_bytes() == untouched, "Saving the clone overwrote another query")
                check("Type: Circle" in text and all(abs(float(re.search(k + r":\s*([\d.]+)", text)[1]) - v) < .001
                      for k, v in (("InnerRadius", inner), ("OuterRadius", outer))), text)
                continue
            check((radius("inner"), radius("outer")) == (inner, outer), "Reopened radii do not match")
            saved = path.read_bytes()

            def state():
                fields = ["BlackboardTargetPos", "BlackboardValue", "BlackboardTag", "TargetEntity", "Status"]
                return {key: loaded(send("scene.get", handle=agent, component="BehaviorTreeComponent",
                                         property=key))["component"]["value"] for key in fields}

            before = state()
            check(not loaded(send("state.dump"))["dirty"], "Scene dirty before preview")
            click_target(send, get("btn_sim_editor"))
            sample = get("sample_range")["value"]
            measured = [float(v) for v in re.findall(r"[\d.]+", sample)]
            check(len(measured) == 2 and abs(measured[0] - inner) < .001 and abs(measured[1] - outer) < .001,
                  ("Actual XZ sample bounds", measured, inner, outer))
            check(state() == before and not loaded(send("state.dump"))["dirty"] and path.read_bytes() == saved,
                  "Preview changed the actor, query or level")
            observe(send, panel, "ring-preview")
            write(out / "eqs-distance.json", dict(expected=[inner, outer], measured=measured, before=before, after=state()))



def component(session, root, out):
    folder = root / "scripts/components"
    before = set(folder.glob("*.luau"))
    stub = root / "scripts/intermediate/WorldEngineAPI.luau"
    with session("lua-component") as send:
        enter_panel(send, "scripts")
        click_target(send, ui_node(send, "scripts", "scripts.new_component"))
        paths = wait("generated Luau component", lambda: set(folder.glob("*.luau")) - before)
        check(len(paths) == 1, paths)
        source = paths.pop()
        logical = source.relative_to(root).as_posix()
        declaration = source.read_text(encoding="utf-8")
        name = re.search(r"---@component (\w+)\b", declaration)[1]
        speed = float(re.search(r"---@field Speed number ([\d.]+)", declaration)[1])
        check(name == source.stem, declaration)
        wait("fresh component declaration in generated stubs",
             lambda: stub.is_file() and "---@class " + name + "\n" in stub.read_text(encoding="utf-8"))
        panel = "script:" + logical
        check(ui_node(send, panel, "script.editor")["value"] == logical, "Source not opened")
        observe(send, panel, "lua-component-open")
        handle = entity(send, "Switch_Alpha")
        registered = send("scene.add_component", handle=handle, component="Script::" + name)
        check("added Script::" + name in registered, registered)
        value = loaded(send("scene.get", handle=handle, component="Script::" + name, property="Speed"))
        check(abs(float(value["component"]["value"]) - speed) < .001, value)
        send("scene.save")
        entry = root / "levels/ScriptingShowcase/entities/995000000000000005.entity"
        wait("registered script component on disk", lambda: "Script::" + name in entry.read_text(encoding="utf-8"))
    with session("lua-component-reload") as send:
        handle = entity(send, "Switch_Alpha")
        value = loaded(send("scene.get", handle=handle, component="Script::" + name, property="Speed"))
        check(abs(float(value["component"]["value"]) - speed) < .001, value)
        write(out / "lua-registration.json", dict(script=logical, name=name, default=speed,
                                                   component=value["component"], stub=sha(stub.read_bytes())))


def cpp_component(session, root, out):
    from EditorProjectSafetySmoke import click, node
    ledger = root.parent / "src/Generated/Game.manifest"
    header = root.parent / "src/Components/MyComponent.h"
    check(not ledger.exists() and not header.exists(), "Expected pristine example sources")

    def wizard(send):
        for control in ("menu.file", "menu.file.cat.scripting", "menu.file.new_cpp_script"):
            click(send, control)
        return node(send, "script.new.name")["value"]

    with session("cpp-component") as send:
        check(wizard(send) == "MyComponent", "Unexpected C++ default")
        click(send, "script.new.ok")
        wait("generated C++ header and type ledger", lambda: header.exists() and ledger.exists())
        original = (header.read_bytes(), ledger.read_bytes())
        lines = original[1].decode("utf-8").splitlines()
        for entry in ("struct World::MyComponent", "struct World::MyComponentData", "enum World::MyComponentMode"):
            check(lines.count(entry) == 1, lines)
        check(b"WE_SCHEMA_BODY" in original[0] and b"MyComponentMode" in original[0], header)
    with session("cpp-component-reload") as send:
        message = wizard(send)
        check("already exists" in message and "src/Components/MyComponent.h" in message, message)
        node(send, "script.new.ok", enabled=False)
        click(send, "script.new.cancel")
    check(original == (header.read_bytes(), ledger.read_bytes()), "Duplicate wizard altered existing C++ sources")
    if not session.build_component:
        return
    with session("cpp-build") as send:
        def build():
            for control in ("menu.file", "menu.file.cat.scripting", "menu.file.build_reload_cpp_module"):
                click(send, control)

        status = lambda: loaded(send("module.status"))
        before = status()
        check(before["moduleLoaded"] and not before["buildRunning"], before)
        build()
        wait("real project build", lambda: status()["buildRunning"], 15)
        build()
        node(send, "modal.build_entry.close")
        wait("build complete", lambda: not status()["buildRunning"], 300)
        result = status()
        write(out / "cpp-module.json", result)
        check(result["buildExitCode"] == 0 and result["moduleLoaded"] and result["ok"]
              and not result["rolledBack"] and result["sequence"] > before["sequence"], result)
        check(Path(result["modulePath"]).resolve().is_relative_to(root.parent / "build"), result)
        click(send, "modal.build_entry.close")
    with session("cpp-cold") as send:
        cold = loaded(send("module.status"))
        check(cold["moduleLoaded"] and Path(cold["modulePath"]).resolve() == Path(result["modulePath"]).resolve(), cold)


def cpp_system(session, root, out):
    from EditorProjectSafetySmoke import click, node, replace
    source = root.parent / "src/GameProject.cpp"
    ledger = root.parent / "src/Generated/Game.manifest"
    manifest = lambda: ledger.read_bytes() if ledger.exists() else None
    original, schema = source.read_bytes(), manifest()
    results = {}

    def create(label, name):
        relative = f"src/Systems/{name}.h"
        header = root.parent / relative
        check(not header.exists(), header)
        with session(label) as send:
            for control in ("menu.file", "menu.file.cat.scripting", "menu.file.new_cpp_script"):
                click(send, control)
            click_target(send, node(send, "script.new.kind"))
            option = wait("System kind", lambda: next((n for n in send("ui.tree") if n["visible"]
                          and n["kind"] == "combo-option" and n["label"] == "System"), None))
            click_target(send, option)
            node(send, "script.new.kind", value="System")
            replace(send, "script.new.name", name)
            node(send, "script.new.target", value=relative)
            observe(send, "shell", label + "-preview")
            click(send, "script.new.ok")
            wait("generated C++ system", header.is_file)
            observe(send, "shell", label + "-created")
        declaration = header.read_text(encoding="utf-8")
        for line in ("namespace World::Game", f"class {name} : public ISystem",
                     f'Name() const override {{ return "{name}"; }}', "void Update(Scene& scene, Timestep dt) override"):
            check(declaration.count(line) == 1, (line, declaration))
        check(manifest() == schema, "System wizard changed component schema")
        log = (out / (label + ".log")).read_text(encoding="utf-8", errors="replace")
        notice = next((line for line in log.splitlines() if "[notice]" in line and relative in line
                       and "GameProject.cpp" in line), None)
        route = next((line for line in log.splitlines() if "[vsopen] file=" + header.as_posix() in line), None)
        check(notice and route and ("mode=dte-match" in route or "[vsopen] dry-run:" in log
                                     or "mode=none (Visual Studio not found" in route), (notice, route))
        results[label] = dict(header=relative, sha256=sha(header.read_bytes()), notice=notice, route=route,
                              gameProject=sha(source.read_bytes()))
        return notice

    # A user-edited entry point must survive a registration failure, along with the new header.
    damaged = original.replace(b"void DetachProjectSystems(", b"void CustomDetachProjectSystems(", 1)
    check(damaged != original, "Expected project-example system entry points")
    source.write_bytes(damaged)
    failure = create("cpp-system-unregistered", "SafetyManualSystem")
    check("could not be registered" in failure and "DetachProjectSystems" in failure, failure)
    check(source.read_bytes() == damaged, "Failed registration overwrote the custom entry point")
    results["cpp-system-unregistered"]["customSource"] = sha(damaged)
    source.write_bytes(original)

    name = "SafetyPatrolSystem"
    notice = create("cpp-system", name)
    check("registered it in GameProject.cpp" in notice, notice)
    updated = source.read_text(encoding="utf-8")
    additions = [f'#include "Systems/{name}.h"', f"scene.RegisterSystem<{name}>();",
                 f"scene.UnregisterSystem<{name}>();"]
    lines = [line.strip() for line in updated.splitlines() if line.strip()]
    check(all(lines.count(line) == 1 for line in additions), updated)
    check([line for line in lines if line not in additions] ==
          [line.strip() for line in original.decode("utf-8").splitlines() if line.strip()], updated)
    for action, statement in zip(("Attach", "Detach"), additions[1:]):
        body = re.search(rf"void {action}ProjectSystems\([^)]*\)\s*\{{([^}}]*)\}}", updated)
        check(body and statement in body[1], (action, updated))
    results["cpp-system"].update(additions=additions, original=sha(original))
    write(out / "cpp-system.json", results)


def main():
    cases = dict(scripts=scripts, saves=saves, input=input_map, blackboard=blackboard, eqs=eqs,
                 behavior=behavior, bindings=bindings, component=component, cpp=cpp_component,
                 **{"cpp-system": cpp_system})
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", default="Debug", choices=("Debug", "Release"))
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cases", nargs="+", choices=cases, default=list(cases))
    parser.add_argument("--build-component", action="store_true",
                        help="Build the generated C++ component in the disposable project's private build tree")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    root = project / "assets"
    original = (ROOT / "templates/project-example/assets" / SOURCE).read_bytes()
    project_id = "com.worldengine.safety" + uuid.uuid4().hex[:12]
    manifest = project / "project.we.yaml"
    manifest.write_text(re.sub(r"(?m)^id:.*$", "id: " + project_id,
                               manifest.read_text(encoding="utf-8")), encoding="utf-8")
    for variable, folder in (("LOCALAPPDATA", "local"), ("APPDATA", "roaming")):
        (out / folder).mkdir()
        os.environ[variable] = str(out / folder)
    layout = out / "layout.json"
    write(layout, {"version": 2, "root": {"type": "tabs", "panels": [
        "view", "scripts", "input", "save", "behaviortree"], "active": 0}})
    record = {"project": str(project), "projectId": project_id, "executable": str(exe), "hosts": [], "cases": {}}

    @contextmanager
    def session(label):
        with editor(exe, project, out, label, width=1640, height=1000, ui_scale=1, language="en-US",
                    restore_layout=layout, vs_dry_run=True) as send:
            send.out = out
            record["hosts"].append(dict(label=label, pid=send.pid, port=send.port, hello=send("hello")))
            entity(send, "Switch_Alpha")
            yield send

    session.project_id = project_id
    session.build_component = args.build_component
    for name in args.cases:
        try:
            cases[name](session, root, out)
            record["cases"][name] = "pass"
            print("PASS", name, flush=True)
        except Exception:
            record["cases"][name] = traceback.format_exc()
            print("FAILED", name, record["cases"][name], flush=True)
        write(out / "results.json", record)
    check((ROOT / "templates/project-example/assets" / SOURCE).read_bytes() == original, "Template changed")
    check(all(value == "pass" for value in record["cases"].values()), out / "results.json")


if __name__ == "__main__":
    main()
