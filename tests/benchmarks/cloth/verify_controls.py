"""Check the cloth inspector in a private hidden Editor using only its WUI command queue.

Run with python -B tests/benchmarks/cloth/verify_controls.py --build build/cloth-Debug
Add --quality for two independent launches that check project settings and isolated preview pages.
"""

import argparse
import json
import math
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from collections import Counter
from datetime import datetime
from pathlib import Path

from run import TEMPLATE, check, write_json


def wait(description, probe, timeout=15):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        result = probe()
        if result:
            return result
        time.sleep(0.08)
    raise RuntimeError("Timed out waiting for " + description)


def widget(key, prefix="inspect.fabric."):
    value = 2166136261
    for byte in (prefix + key).encode():
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value


def select_option(send, tree, control, index):
    check(control["visible"] and control["enabled"] and control["interactive"], control)
    send("ui.invoke", id=str(control["id"]))
    option = widget(str(index), str(control["id"]) + ".option.")
    item = wait("combo option " + str(index), lambda: tree().get(option))
    check(item["kind"] == "combo-option" and item["visible"] and item["enabled"], item)
    send("ui.invoke", id=str(option))
    wait("combo closed", lambda: option not in tree())
    return item["label"]


def studio(send, query, tree, level, out, backend, quality=False):
    """Drive only this hidden child, using its own WUI event queue."""
    def node(key):
        nodes = tree()
        if key in ("Density", "Weight", "PreviewQuality", "PreviewBudget", "Detail", "SelfCollision", "ro.EffectiveQuality"):
            preview = nodes.get(widget("preview", "cloth."))
            return nodes.get(widget(key, preview["panel"] + ".")) if preview else None
        return nodes.get(widget(key, "cloth."))

    def read(key="preview"):
        item = node(key)
        return dict(re.findall(r"(\w+)=([\w.-]+)", item["value"])) if item else {}

    def click(key):
        item = wait(key, lambda: node(key))
        check(item["visible"] and item["enabled"], f"Unavailable {key}: {item}")
        send("ui.invoke", id=str(item["id"]))
        time.sleep(.16)

    def drag(key, start, end, button="left"):
        view = node(key)
        x, y, w, h = view["rect"]

        def event(action, t):
            u, v = (a + t * (b - a) for a, b in zip(start, end))
            send("ui.mouse." + action, x=str(round(x + w*u)), y=str(round(y + h*v)),
                 button=button, window=view["window"])
            time.sleep(.05)

        event("move", 0)
        event("press", 0)
        try:
            if key in ("preview", "pattern"):
                # These messages are posted to the child's window. Do not
                # advance the pointer until WUI has consumed the press.
                wait("focus on " + key, lambda: node(key)["focused"])
            for i in range(1, 11):
                event("move", i / 10)
        finally:
            event("release", 1)
        time.sleep(.2)

    def capture(name):
        write_json(out / (name + ".json"), list(tree().values()))
        path = out / "project" / (name + ".ppm")
        send("capture.screen", path=str(path))
        wait(name, lambda: path.exists() and path.stat().st_size > 0)

    check(query("hello")["backend"] == backend, "Wrong renderer")
    logical = "cloth/curtain.wcloth"
    src = level.parents[1] / logical
    original, scene = src.read_bytes(), level.read_bytes()
    entities = query("scene.list")
    if quality:
        check(not query("state.dump")["dirty"], "Project quality changes marked the level dirty")
        level_cloth = query("scene.get", component="ClothComponent")["component"]["fields"]
        level_physics = query("scene.get", component="ClothInteractionComponent")["component"]["fields"]
        # Only the page owns these settings. Compare each UI choice with the
        # published frame, including a recorded frame and a second open page.
        manifest = level.parents[2] / "project.we.yaml"
        settings = manifest.read_bytes()
        send("asset.open", path=logical)
        wait("curtain page", lambda: read().get("live") == "1")
        click("layout3d")
        click("settings")
        inherit = wait("page quality", lambda: node("PreviewQuality"))["value"]
        check(not node("PreviewBudget")["enabled"] and node("PreviewBudget")["tooltip"], "Inherited budget editable")

        def policy(expected, inherited=False):
            def sample():
                value = read()
                return value if (value.get("quality") == expected and value.get("inherited") == str(int(inherited))
                                 and int(value["substeps"]) and int(value["iterations"])) else None
            return wait("preview frame " + expected, sample)

        def choose(index, expected):
            label = select_option(send, tree, node("PreviewQuality"), index)
            wait("preview choice", lambda: node("PreviewQuality")["value"] == label)
            return policy(expected, index == 0)

        initial = policy("adaptive", True)
        check(float(initial["budgetMs"]) == 6, initial)
        click("play")
        wait("paused preview", lambda: read().get("playing") == "0")
        marker = read()["frame"]
        click("step")
        paused = wait("recorded single step", lambda: read() if read()["frame"] != marker else None)
        full_label = select_option(send, tree, node("PreviewQuality"), 2)
        check(read()["playing"] == "0", "Quality change resumed the preview")
        full_paused = policy("full")
        check(full_paused["frame"] == paused["frame"] and float(full_paused["targetMs"]) == 0
              and float(full_paused["storedBudgetMs"]) == 6, full_paused)
        click("timeline.pin")
        click("timeline.compare")
        pinned = wait("pinned paused frame", lambda: read() if read().get("live") == "0" else None)
        check(all(pinned[k] == full_paused[k] for k in ("frame", "topology", "quality", "targetMs",
                                                       "storedBudgetMs", "detail", "renderDetail")), pinned)
        click("timeline.compare")
        wait("return to paused preview", lambda: read().get("live") == "1" and read()["playing"] == "0")
        click("step")
        full = policy("full")
        check(full["playing"] == "0", "Single step resumed the preview")
        check(float(full["budgetMs"]) == 0 and not node("PreviewBudget")["enabled"], full)
        click("play")
        wait("running preview", lambda: read().get("playing") == "1")
        # Shared numeric and checkbox rows must only edit the preview entity.
        # Compare the control with the frame published by the private scene.
        old_detail = int(node("Detail")["value"])
        check(old_detail == int(read()["detail"]) > 1, "Missing initial preview detail")
        drag("Detail", (.65, .5), (.25, .5))
        wait("preview detail reached the renderer", lambda: node("Detail")["value"] == "1"
             and read()["detail"] == read()["renderDetail"] == "1")
        check(not query("state.dump")["dirty"], "Preview detail marked the level dirty")
        for expected in range(2, old_detail + 1):
            send("ui.key", id=str(node("Detail")["id"]), key="Right")
            wait("restore preview detail", lambda: int(node("Detail")["value"]) == int(read()["detail"]) == expected)
        scroll = node("scroll")
        sx, sy, sw, sh = scroll["rect"]
        def scroll_fields(delta):
            send("ui.wheel", window=scroll["window"], x=str(sx+sw/2), y=str(sy+sh/2), delta=str(delta))
        offset = (node("SelfCollision")["rect"][1] - sy - node("SelfCollision")["rect"][3]) / 40
        scroll_fields(-offset)
        wait("preview collision row", lambda: node("SelfCollision")["enabled"] and
             sy <= node("SelfCollision")["rect"][1] < sy + sh / 2)
        initial_collision = node("SelfCollision")["value"]
        click("SelfCollision")
        wait("preview collision toggled", lambda: node("SelfCollision")["value"] != initial_collision)
        check(not query("state.dump")["dirty"] and node("place")["enabled"], "Preview toggles dirtied level or asset")
        check(query("scene.get", component="ClothComponent")["component"]["fields"] == level_cloth and
              query("scene.get", component="ClothInteractionComponent")["component"]["fields"] == level_physics,
              "Preview settings changed the selected level instance")
        capture("quality-local-controls")
        click("SelfCollision")
        wait("preview collision restored", lambda: node("SelfCollision")["value"] == initial_collision)
        scroll_fields(offset + 1)
        wait("preview controls restored", lambda: node("PreviewQuality")["enabled"])
        click("timeline.pin")
        choose(3, "budget")
        check(node("PreviewBudget")["enabled"], "Missing page budget")
        click("PreviewBudget")
        wait("edited page budget", lambda: float(read()["budgetMs"]) != 6)
        custom = policy("budget")
        value = float(custom["budgetMs"])
        check(.5 <= value <= 16 and abs(float(node("PreviewBudget")["value"].split()[0])-value) < .0051, custom)
        click("undo")
        wait("undo page budget", lambda: float(read()["budgetMs"]) == 6 and read()["quality"] == "budget")
        click("redo")
        wait("redo page budget", lambda: float(read()["budgetMs"]) == value)
        click("timeline.compare")
        wait("recorded quality", lambda: read().get("live") == "0" and read()["quality"] == "full")
        check(node("PreviewQuality")["value"] == full_label, "Recorded frame shows the live override")
        for key in ("PreviewQuality", "PreviewBudget"):
            item = node(key)
            check(not item["enabled"] and not item["interactive"] and item["tooltip"], item)
        capture("quality-recording")
        click("timeline.compare")
        wait("return to preview", lambda: read().get("live") == "1" and float(read()["budgetMs"]) == value)
        previous = node("mannequin")["label"]
        click("mannequin")
        wait("character switch", lambda: node("mannequin")["label"] != previous)
        check(float(policy("budget")["budgetMs"]) == value, "Character switch dropped page quality")
        click("mannequin")
        wait("character removal", lambda: node("mannequin")["label"] == previous)
        check(float(policy("budget")["budgetMs"]) == value, "Character removal dropped page quality")
        choose(1, "adaptive")
        check(float(choose(3, "budget")["budgetMs"]) == value, "Switch lost the custom budget")
        choose(0, "adaptive")
        check(node("PreviewQuality")["value"] == inherit, "Project inheritance not restored")
        drag("preview", (.09, .5), (.51, .49), "right")
        cut = read()
        check(int(cut["cuts"]) > 0, "Preview test did not cut the mesh")
        choose(2, "full")
        click("undo")
        restored = policy("adaptive", True)
        click("redo")
        redone = policy("full")
        check(all(v["cuts"] == cut["cuts"] and v["topology"] == cut["topology"] for v in (restored, redone)),
              "Switching quality or undoing it reset the cut")
        check(src.read_bytes() == original and node("place")["enabled"] and not query("state.dump")["dirty"],
              "Page override changed the document or marked the level dirty")
        capture("quality-preview")
        click("fabric")
        old_density = float(read()["density"])
        click("Density")
        wait("new asset density", lambda: float(read()["density"]) != old_density)
        density = float(read()["density"])
        click("save")
        saved = wait("saved fabric", lambda: src.read_bytes() if src.read_bytes() != original else None)
        keys = rb"(?m)^([A-Za-z0-9_]+):"
        check(re.findall(keys, original) == re.findall(keys, saved)
              and abs(float(re.search(rb"(?m)^Fabric: (\S+)", saved)[1]) - density) < 1e-5,
              "Preview state leaked into the saved asset or fabric edit was lost")
        check(policy("full")["inherited"] == "0", "Save discarded the temporary override")
        click("reload")
        policy("adaptive", True)
        check(abs(float(read()["density"]) - density) < 1e-5, "Reload lost the saved density")
        click("settings")
        check(node("PreviewQuality")["value"] == inherit, "Reload kept the temporary override")
        choose(2, "full")
        curtain = "cloth:" + logical
        send("ui.detach", panel=curtain)
        send("asset.open", path="cloth/cape.wcloth")

        def distinct():
            views = {n["panel"]: dict(re.findall(r"(\w+)=([\w.-]+)", n["value"]))
                     for n in query("ui.tree") if n["id"] == widget("preview", "cloth.") and n["visible"]}
            cape = views.get("cloth:cloth/cape.wcloth", {})
            a = views.get(curtain, {})
            return views if (a.get("quality") == "full" and a.get("inherited") == "0" and
                             cape.get("quality") == "adaptive" and cape.get("inherited") == "1"
                             and int(cape.get("substeps", 0))) else None

        pages = wait("independent cloth policies", distinct)
        check(query("cloth.stats")["quality"] == "adaptive" and not query("state.dump")["dirty"]
              and manifest.read_bytes() == settings
              and level.read_bytes() == scene and query("scene.list") == entities, "Preview changed the project or level")
        write_json(out / "quality-pages.json", dict(initial=initial, full=full, custom=custom, cut=cut, pages=pages))
        write_json(out / "quality-page-tree.json", query("ui.tree"))
        send("quit")
        return
    # Verify the actual browser gesture, then use asset.open further down to
    # exercise the second entry point. Both target our private project copy.
    send("ui.open", panel="content_browser")

    def browser_item(kind, field, text):
        return next((n for n in tree().values() if n["panel"] == "content_browser" and
                     n["kind"] == kind and n["visible"] and n[field] == text), None)

    directory = wait("cloth directory", lambda: browser_item("tree-item", "label", "cloth"))
    send("ui.invoke", id=str(directory["id"]))
    tile = wait("curtain asset", lambda: browser_item("asset-slice", "value", logical))
    x, y, w, h = tile["rect"]
    for _ in range(2):
        for action in ("press", "release"):
            send("ui.mouse." + action, window=tile["window"], x=str(round(x + w/2)),
                 y=str(round(y + h/2)), button="left")
            time.sleep(.05)
    wait("live cloth", lambda: read().get("live") == "1")
    check(node("preview")["panel"] == "cloth:" + logical, "Wrong document after double-click")
    capture("opened")
    count = int(read()["vertices"])
    check(node("openCloth") and node("previewCharacter"), "Missing asset switchers")
    initial = node("mannequin")["label"]
    click("mannequin")
    wait("preview mannequin", lambda: node("mannequin")["label"] != initial)
    click("modelHelp")
    wait("binding guide", lambda: node("guideImport") and node("guideImport")["visible"])
    capture("character")
    click("mannequin")
    wait("remove mannequin", lambda: node("mannequin")["label"] == initial)
    check(src.read_bytes() == original, "Changing preview characters changed the asset")
    click("fabric")
    click("split")
    click("uvFit")
    wait("editable pattern", lambda: read("pattern").get("locked") == "0")
    drag("pattern", (.24, .31), (.74, .71))
    selected = int(read("pattern")["selected"])
    check(1 < selected < count, f"UV box selected {selected} of {count} points")
    wait("UV to 3D selection", lambda: int(read()["selected"]) == selected)
    click("expand")
    check(int(read("pattern")["selected"]) > selected, "Selection did not grow")
    click("shrink")
    before = float(read()["weightMean"])
    click("fill")
    filled = float(read()["weightMean"])
    check(filled > before, "Fill did not change simulation weights")
    click("nextCloth")
    wait("next cloth", lambda: node("preview") and node("preview")["panel"] == "cloth:cloth/flag.wcloth")
    capture("next")
    send("ui.close", panel=node("preview")["panel"])
    send("asset.open", path=logical)
    wait("return to draft", lambda: node("preview") and node("preview")["panel"] == "cloth:" + logical)
    check(float(read()["weightMean"]) == filled and src.read_bytes() == original,
          "Switching cloth lost or wrote the unsaved draft")
    click("undo")
    check(float(read()["weightMean"]) == before, "UV undo")
    click("redo")
    check(float(read()["weightMean"]) == filled, "UV redo")
    click("ramp")
    drag("pattern", (.24, .31), (.74, .71))
    gradient = float(read()["weightMean"])
    check(before < gradient < filled, "Gradient did not vary the selected weights")
    check(read()["playing"] == "0" and read()["torn"] == "0", "Live tearing invalidated weight edits")
    capture("gradient")
    click("paint")
    wait("active paint mask", lambda: read()["masked"] == "1" and read()["weights"] == "1")
    protected = float(read()["outsideSum"])
    drag("preview", (.16, .52), (.82, .52))
    check(float(read()["weightMean"]) > gradient and float(read()["outsideSum"]) == protected,
          "Brush missed the selection or changed protected vertices")
    click("undo")
    check(float(read()["weightMean"]) == gradient, "One stroke must undo as one edit")
    click("mask")
    wait("unmasked brush", lambda: read()["masked"] == "0")
    drag("preview", (.16, .52), (.82, .52))
    check(float(read()["outsideSum"]) > protected, "Brush mask did not switch off")
    click("undo")
    click("mask")
    click("boundary")
    rows = original.decode("utf-8").splitlines()
    start = next(i for i, row in enumerate(rows) if row.startswith("Triangles:"))
    edges = Counter()
    for row in rows[start + 1:start + 1 + int(rows[start].split()[1])]:
        tri = list(map(int, row.split()))
        edges.update(tuple(sorted(pair)) for pair in zip(tri, tri[1:] + tri[:1]))
    boundary = {vertex for pair, uses in edges.items() if uses == 1 for vertex in pair}
    check(len(boundary) == int(read("pattern")["selected"]) > 0, "Incorrect hem selection")
    click("clear")
    click("pick")
    drag("preview", (.5, .4), (.5, .4))
    check(int(read("pattern")["selected"]) == 1, "3D to UV selection")
    click("pick")
    send("ui.close", panel=node("preview")["panel"])
    wait("unsaved guard", lambda: node("prompt"))
    click("cancel")
    check(src.read_bytes() == original and float(read()["weightMean"]) == gradient, "Cancel lost changes")
    click("fabric")
    old_density = float(read()["density"])
    click("Density")
    density = float(read()["density"])
    check(density != old_density and abs(float(node("Density")["value"].split()[0])-density) < .001,
          "Property and live simulation disagree")
    click("save")
    saved = src.read_bytes()
    check(saved != original, "Asset not written")
    click("reload")
    wait("reloaded", lambda: read().get("density") and float(read()["density"]) == density)
    check(float(read()["weightMean"]) == gradient, "Reloaded weight mismatch")
    click("saveAs")
    copy = level.parents[1] / wait("copy path", lambda: node("path"))["value"]
    click("confirmSaveAs")
    wait("copied", lambda: copy.exists() and node("preview") and
         node("preview")["panel"].endswith(copy.name))
    rows, old = copy.read_bytes().splitlines(), saved.splitlines()
    check(rows[1] != old[1] and rows[2:] == old[2:], "Invalid copy identity or payload")
    # Reopen the original template in a fresh document with its pinned rail
    # intact. Edits to the private copy must not be used to prop up this test.
    send("ui.close", panel=node("preview")["panel"])
    wait("close copy", lambda: not node("preview"))
    src.write_bytes(original)
    send("asset.open", path=logical)
    wait("original", lambda: read().get("vertices") == str(count))
    click("layout3d")
    click("reset")
    click("timeline.clear")
    wait("timeline data", lambda: int(read("timeline.status").get("count", 0)) >= 8)
    click("timeline.pin")
    drag("preview", (.09, .5), (.51, .49), "right")
    cut = read()
    check(int(cut["cuts"]) > 0 and int(cut["vertices"]) > count, "Missed test cut")
    capture("slit")
    click("timeline.compare")
    check(read("timeline.status")["mode"] == "A" and read()["cuts"] == "0", "Reference lost its topology")
    click("timeline.compare")
    drag("timeline.scrub", (.12, .5), (.01, .5))
    check(read()["live"] == "0" and read()["cuts"] == "0", "Timeline seek")
    click("timeline.replay")
    wait("advancing replay", lambda: int(read("timeline.status")["index"]) > 1)
    click("timeline.live")
    check(read()["live"] == "1" and read()["cuts"] == cut["cuts"], "Playback changed live cloth")
    timeline = read("timeline.status")
    # Both independent renderers and the level now share a frame. Check that
    # the two simulations advance independently and keep their own fields.
    curtain, cape = "cloth:" + logical, "cloth:cloth/cape.wcloth"
    send("ui.detach", panel=curtain)
    send("asset.open", path="cloth/cape.wcloth")
    wait("cape page", lambda: node("preview") and node("preview")["panel"] == cape)
    send("ui.detach", panel=cape)

    def views():
        nodes = query("ui.tree")
        fields = {n["id"] for n in nodes if n["visible"]}
        if not all(widget("Density", panel + ".") in fields for panel in (curtain, cape)):
            return {}
        return {n["panel"]: dict(re.findall(r"(\w+)=([\w.-]+)", n["value"]))
                for n in nodes if n["id"] == widget("preview", "cloth.") and n["visible"]}

    def documents():
        current = views()
        return current if curtain in current and cape in current else None

    first = wait("two visible documents", documents)

    def both_advance():
        current = views()
        return current if all(panel in current and int(current[panel]["frame"]) > int(first[panel]["frame"])
                              for panel in (curtain, cape)) else None

    final = wait("multi-view render", both_advance)
    check(final[curtain]["cuts"] == cut["cuts"] and final[cape]["cuts"] == "0"
          and final[curtain]["density"] != final[cape]["density"], "Mixed cloth documents")
    write_json(out / "multi-view.json", query("ui.tree"))
    check(src.read_bytes() == original and level.read_bytes() == scene and query("scene.list") == entities,
          "Preview modified level or asset")
    write_json(out / "checks.json", dict(backend=backend, selected=selected, boundary=len(boundary),
               masked_paint=True, before=before, filled=filled,
               gradient=gradient, density=density, cut=cut, timeline=timeline, views=final))
    send("quit")


def quality_project(send, query, tree, level, out, backend, phase, step, fields, capture, damaged):
    """Read the live solver, the real inspector and the manifest independently."""
    check(query("hello")["backend"] == backend, "Wrong renderer")
    manifest = level.parents[2] / "project.we.yaml"
    source = level.read_bytes()
    saved_fields = [fields(name) for name in ("ClothComponent", "ClothInteractionComponent", "ClothDamageComponent")]
    evidence = {}
    mode = "settings.physics.cloth_quality"
    budget = "settings.physics.cloth_budget_ms"

    def control(key):
        return wait(key, lambda: tree().get(widget(key, "")))

    def invoke(key):
        item = control(key)
        check(item["visible"] and item["enabled"] and item["interactive"], item)
        send("ui.invoke", id=str(item["id"]))
        time.sleep(.16)

    def settings():
        send("ui.open", panel="settings")
        category = control("settings.category.physics")
        if category["value"] != "active":
            invoke("settings.category.physics")
        wait("physics category", lambda: control("settings.category.physics")["value"] == "active")
        check(control(mode)["tooltip"] and control(budget)["tooltip"], "Missing project help")

    def persisted(expected, ms):
        def probe():
            text = manifest.read_text(encoding="utf-8")
            modes = re.findall(r'(?m)^\s+cloth_quality:\s*["\']?(\w+)', text)
            values = re.findall(r"(?m)^\s+cloth_budget_ms:\s*([\d.eE+-]+)", text)
            return modes == [expected] and len(values) == 1 and math.isclose(float(values[0]), ms, abs_tol=1e-4)
        wait(f"saved {expected} with {ms} ms", probe)

    def check_setting(expected, ms):
        wait("project mode " + expected, lambda: control(mode)["value"] == expected)
        wait("project budget " + str(ms), lambda: math.isclose(float(control(budget)["value"]), ms, abs_tol=1e-4))
        item = control(budget)
        check(item["enabled"] == item["interactive"] == (expected == "budget"), item)
        persisted(expected, ms)
        check(not query("state.dump")["dirty"], "Project cloth settings or undo marked the level dirty")

    def inspect(expected, ms, tag):
        send("ui.close", panel="settings")
        send("ui.open", panel="properties")
        sample = step()
        target = 0 if expected == "full" else 6 if expected == "adaptive" else ms
        check(sample["quality"] == expected and math.isclose(sample["budgetMs"], ms, abs_tol=1e-4)
              and math.isclose(sample["targetMs"], target, abs_tol=1e-4), sample)
        check(sample["cutSegments"] == damaged["cutSegments"] > 0 and
              sample["topologyRevision"] == damaged["topologyRevision"], "Project quality edit reset the cut")
        check(sample["effectiveSubsteps"] > 0 and sample["effectiveIterations"] > 0
              and sample["qualityReasons"] >= 0 and sample["cutMs"] >= 0, sample)
        actual = f'{sample["effectiveSubsteps"]} / {sample["effectiveIterations"]}'
        wait("solver to inspector", lambda: tree().get(widget("ro.EffectiveSolver"), {}).get("value") == actual)
        nodes = tree()
        for key in ("EffectiveQuality", "EffectiveSolver", "EffectiveDetail", "QualityReasons"):
            item = nodes[widget("ro." + key)]
            check(item["value"] and item["tooltip"] and not item["interactive"], item)
        effective = nodes[widget("ro.EffectiveQuality")]["value"]
        check((f"{target:.2f} ms" in effective) if target else " ms" not in effective, effective)
        if expected == "full":
            for key in ("AutoLod", "damage.AutoPerformance", "damage.InteractionPriority", "damage.SimplifyMesh",
                        "damage.MinCutDetail", "damage.RecycleDust", "damage.DustDelay"):
                item = nodes[widget(key)]
                check(not item["enabled"] and not item["interactive"] and "\n" in item["tooltip"], item)
            check(sample["effectiveSubsteps"] >= saved_fields[1]["Substeps"]
                  and sample["effectiveIterations"] >= saved_fields[1]["Iterations"], sample)
        check(saved_fields == [fields(name) for name in ("ClothComponent", "ClothInteractionComponent", "ClothDamageComponent")]
              and level.read_bytes() == source, "Project edit mutated a level override")
        capture("quality-" + tag)
        evidence[tag] = sample

    def drag(delta):
        item = control(budget)
        x, y, w, h = item["rect"]
        def event(action, dx):
            send("ui.mouse." + action, window=item["window"], button="left",
                 x=str(round(x + w / 2) + dx), y=str(round(y + h / 2)))
            time.sleep(.12)
        event("move", 0)
        event("press", 0)
        try:
            for pos in (delta // 4, delta // 2, delta):
                event("move", pos)
        finally:
            event("release", delta)

    settings()
    if phase == "write":
        check(control(mode)["value"] == "adaptive" and float(control(budget)["value"]) == 6
              and not control(budget)["enabled"] and damaged["quality"] == "adaptive", "Old manifest defaults")
        capture("quality-default")
        select_option(send, tree, control(mode), 1)
        check_setting("full", 6)
        inspect("full", 6, "full")
        settings()
        select_option(send, tree, control(mode), 2)
        check_setting("budget", 6)
        drag(140)
        check_setting("budget", 16)
        drag(-200)
        check_setting("budget", .5)
        drag(64)
        custom = float(control(budget)["value"])
        check(6.7 <= custom <= 7.1, f"Expected about 6.9 ms after a 64-unit drag, got {custom}")
        check_setting("budget", custom)
        send("ui.key", id=str(control(budget)["id"]), key="Z", ctrl="1")
        check_setting("budget", .5)
        send("ui.key", id=str(control(budget)["id"]), key="Y", ctrl="1")
        check_setting("budget", custom)
        select_option(send, tree, control(mode), 0)
        check_setting("adaptive", custom)
        invoke("settings.physics.cloth_undo")
        check_setting("budget", custom)
        invoke("settings.physics.cloth_redo")
        check_setting("adaptive", custom)
        invoke("settings.physics.cloth_undo")
        check_setting("budget", custom)
        capture("quality-project")
        inspect("budget", custom, "custom")
        write_json(out / "quality-write.json", dict(budgetMs=custom, samples=evidence))
        send("quit")
        return

    custom = json.loads((out / "quality-write.json").read_text(encoding="utf-8"))["budgetMs"]
    check(damaged["quality"] == "budget" and math.isclose(damaged["targetMs"], custom, abs_tol=1e-4), damaged)
    check_setting("budget", custom)
    inspect("budget", custom, "reloaded")
    settings()
    invoke(budget + ".reset")
    check_setting("budget", 6)
    invoke(mode + ".reset")
    check_setting("adaptive", 6)
    inspect("adaptive", 6, "reset")
    write_json(out / "quality-reload.json", evidence)
    studio(send, query, tree, level, out, backend, quality=True)


def control_channel(stream):
    seq = 0

    def send(cmd, **kwargs):
        nonlocal seq
        seq += 1
        data = json.dumps(dict(cmd=cmd, seq=seq, **kwargs), ensure_ascii=False)
        stream.write((data + "\n").encode())
        stream.flush()
        reply = json.loads(stream.readline())
        check(reply.get("ok"), f"{cmd} {kwargs}: {reply.get('error')}")
        return reply["result"]

    def query(cmd, **kwargs):
        return json.loads(send(cmd, **kwargs))

    def tree():
        return {n["id"]: n for n in query("ui.tree") if n["window"] == "main"}

    return send, query, tree


def exercise(stream, level, size, out, asset_page=False, backend="opengl", phase=None):
    send, query, tree = control_channel(stream)

    def fields(component="ClothDamageComponent"):
        return query("scene.get", component=component)["component"]["fields"]

    def step():
        last = query("cloth.stats")["revision"]
        send("cloth.step")
        wait("physics step", lambda: query("cloth.stats")["revision"] > last)
        return query("cloth.stats")

    # No writes or UI input before the child has opened our exact private level.
    def loaded():
        state = query("state.dump")
        return (Path(state["scene"]) == level and state["window"] == size
                and any(e["name"] == "Linen curtain" for e in state["entities"]))

    wait("private ClothShowcase level and requested client size", loaded, 60)
    send("scene.select", name="Linen curtain")
    if asset_page:
        return studio(send, query, tree, level, out, backend)
    send("ui.open", panel="properties")
    send("cloth.preview", enabled="false")
    frame = query("cloth.stats")
    check(frame["ready"] and frame["paused"], f"No paused preview: {frame}")
    cloth = fields("ClothComponent")
    cols = cloth["Columns"]
    check(cols * cloth["Rows"] == frame["vertices"], "Unexpected curtain grid")

    # Cut across the actual deformed curtain. The same opening must survive
    # all edits, including an undo/redo and a subsequent simulation step.
    def at(i):
        return query("cloth.stats", vertex=str(i))["position"]

    row = (cloth["Rows"] // 2) * cols
    points = [at(i) for i in (row, row + cols - 1, row + cols, row + 2 * cols - 1)]
    start, end = [[(a + b) * .5 for a, b in zip(p, q)]
                  for p, q in zip(points[:2], points[2:])]
    pitch = math.dist(start, end) / (cols - 1)
    extent = [2 * (b - a) / (cols - 1) for a, b in zip(start, end)]
    cut = query("cloth.cut", **{
        "from": ",".join(str(a - d) for a, d in zip(start, extent)),
        "to": ",".join(str(b + d) for b, d in zip(end, extent)),
        "radius": str(min(1., pitch * 2)),
    })
    check(cut["segments"] > 0, f"Missed curtain: {cut}")
    wait("published cut", lambda: query("cloth.stats")["cutSegments"] == cut["segments"])
    damaged = step()

    def reveal(key):
        name = widget(key)
        up = widget("up", "properties.properties.scroll.")
        down = widget("down", "properties.properties.scroll.")

        def layout():
            # A group header can be marked visible in the client window while
            # clipped by the inspector. The two scroll buttons span its viewport.
            nodes = tree()
            if not all(item in nodes for item in (name, up, down)):
                return None
            first, last = nodes[up]["rect"], nodes[down]["rect"]
            return nodes[name], first[1], last[1] + last[3]

        def reachable(snapshot):
            if not snapshot:
                return None
            item, top, bottom = snapshot
            _, y, _, h = item["rect"]
            if (item["visible"] and item["enabled"] and item["interactive"]
                    and top <= y and y + h <= bottom):
                return item

        snapshot = wait("inspector layout for " + key, layout)
        if reachable(snapshot):
            return snapshot[0]
        item, top, bottom = snapshot
        x, y, w, h = item["rect"]
        # Aim one row below the clip edge so the expanded rows also fit.
        # PropertiesPanel consumes 40 design units per notch, independently of DPI.
        send("ui.wheel", window=item["window"], x=str(x + w / 2), y=str((top + bottom) / 2),
             delta=str((top + h - y) / 40))
        return wait("unclipped interactive " + key, lambda: reachable(layout()))

    def capture(tag):
        write_json(out / (tag + ".json"), list(tree().values()))
        path = level.parents[2] / (tag + ".ppm")
        send("capture.screen", path=str(path))
        wait(tag + " capture", lambda: path.exists() and path.stat().st_size >= size[0] * size[1] * 3)
        with path.open("rb") as image:
            check(image.readline().strip() == b"P6" and list(map(int, image.readline().split())) == size,
                  f"Incorrect capture size in {path}")

    if phase:
        return quality_project(send, query, tree, level, out, backend, phase, step, fields, capture, damaged)

    stats = reveal("FragmentStats")
    if stats["value"] == "closed":
        send("ui.invoke", id=str(stats["id"]))
    metrics = ("ActiveFragments", "SleepingFragments", "ActiveVertices", "ContactConstraints",
               "RecycledFragments", "PerformancePressure", "SolveMs", "CollisionMs", "TopologyMs",
               "CutMs", "PublishMs", "GpuMs")
    def timing_rows():
        nodes = tree()
        if (nodes.get(widget("FragmentStats"), {}).get("value") == "open"
                and widget("ro.GpuMs") in nodes):
            return nodes

    nodes = wait("timing group", timing_rows)
    report = {}
    for key in metrics:
        node = nodes[widget("ro." + key)]
        check(node["kind"] == "text" and node["value"] and node["tooltip"], f"Missing {key}")
        if key.endswith("Ms") and (key != "GpuMs" or node["value"].endswith(" ms")):
            check(node["value"].endswith(" ms") and float(node["value"][:-3]) >= 0, node)
    active = int(nodes[widget("ro.ActiveVertices")]["value"])
    check(0 < active <= damaged["vertices"], f"Invalid active vertex count: {active}")
    capture("timings")
    send("ui.invoke", id=str(reveal("FragmentStats")["id"]))
    wait("timing group closed", lambda: widget("ro.GpuMs") not in tree())

    controls = {
        "AutoPerformance": (1, 1, ""), "InteractionPriority": (1, 1.5, "x"),
        "FragmentSleep": (1, 1, ""), "WakeSensitivity": (1, 2.25, "x"),
        "SimplifyMesh": (1, 1, ""), "MinCutDetail": (.002, .0035, "mm"),
        "RecycleDust": (1, 1, ""), "DustDelay": (5, 7.5, "s"),
    }
    for key, (default, reverse, unit) in controls.items():
        node = reveal("damage." + key)
        ident = node["id"]
        check(node["tooltip"] and node["kind"] == ("slider" if unit else "checkbox"), node)
        before = fields()
        check(math.isclose(before[key], default, abs_tol=1e-7), f"Legacy default: {key}={before[key]}")
        send("ui.invoke", id=str(ident))
        wait("UI to component " + key, lambda: fields()[key] != before[key])
        changed = fields()
        check(changed == {**before, key: changed[key]}, f"Unrelated edit on {key}")
        check(query("state.dump")["dirty"], f"Level inspector edit did not mark the level dirty: {key}")

        def reflects(value):
            text = tree()[ident]["value"]
            if not unit:
                return text == ("true" if value else "false")
            return (text.endswith(" " + unit)
                    and abs(float(text.split()[0]) - value * (1000 if unit == "mm" else 1)) < .0051)

        wait("edited readout " + key, lambda: reflects(changed[key]))
        if key in ("FragmentSleep", "MinCutDetail"):
            for shortcut, expected in (("Z", before), ("Y", changed)):
                send("ui.key", id=str(ident), key=shortcut, ctrl="1")
                wait("Ctrl+" + shortcut, lambda: fields() == expected and reflects(expected[key]))
        send("scene.set", component="ClothDamageComponent", property=key, value=str(reverse))
        wait("component to UI " + key, lambda: reflects(reverse))
        check(math.isclose(fields()[key], reverse, abs_tol=1e-7), key)
        report[key] = dict(initial=node, edited=changed[key], reverse=tree()[ident])
    capture("controls")
    final = step()
    check(final["cutSegments"] == damaged["cutSegments"] == cut["segments"]
          and final["topologyRevision"] == damaged["topologyRevision"],
          "Control edits changed the existing cut topology")
    write_json(out / "checks.json", dict(controls=report, cut=cut, damaged=damaged, final=final))
    send("quit")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    parser.add_argument("--size", choices=("1280x720", "2560x1440"), default="2560x1440")
    scope = parser.add_mutually_exclusive_group()
    scope.add_argument("--studio", action="store_true", help="Exercise the independent cloth asset workspace")
    scope.add_argument("--quality", action="store_true", help="Check project quality, restart, reset and isolated previews")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    args = parser.parse_args()
    check(sys.platform == "win32", "Windows Editor required")
    build = args.build.resolve(strict=True)
    out = build / "benchmarks" / ("cloth-controls-" + datetime.now().strftime("%Y%m%d-%H%M%S-%f"))
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    project = private_project(args, build, out)
    for phase in (("write", "reload") if args.quality else (None,)):
        run_editor(args, build, project, out, phase)
    print("Cloth quality round trip passed" if args.quality else
          "Cloth studio round trip passed" if args.studio else "Cloth inspector round trip passed")


def private_project(args, build, out):
    project = out / "project"
    shutil.copytree(TEMPLATE, project, ignore=shutil.ignore_patterns("build", ".we", ".vscode", ".luau-lsp"))
    if args.backend == "vulkan":
        manifest = project / "project.we.yaml"
        manifest.write_text(manifest.read_text(encoding="utf-8").replace("renderer: opengl", "renderer: vulkan"),
                            encoding="utf-8")
    game = Path(f"bin/{args.config}/Game/{args.config}/Game.dll")
    target = project / f"build/x64-{args.config}" / game
    target.parent.mkdir(parents=True)
    shutil.copy2(build / game, target)
    return project


def run_editor(args, build, project, out, phase=None, *, timing_driver=None):
    suffix = "-" + phase if phase else ""
    level = project / "assets/scenes/ClothShowcase.wlevel"
    exe = build / "Editor" / args.config / "Editor.exe"
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=args.size, WLD_HEADLESS="1",
               WLD_WUI_LAYOUT_PATH=str(out / ("layout" + suffix + ".json")),
               WLD_LOG_FILE=str(out / ("editor" + suffix + ".log")))
    if timing_driver:
        env.update(WLD_FRAME_TIMING_CSV=str(out / "frames.csv"),
                   WLD_CLOTH_STUDIO_TIMING_CSV=str(out / "studio.csv"), WLD_CLOTH_CPU_TIMING="1")
    elif args.backend == "vulkan":
        env["WLD_VULKAN_VALIDATION"] = "1"
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    cmd = [exe, "--project", project, "-scene", level, f"--ai-control={port}"]
    console = out / ("console" + suffix + ".log")
    with console.open("wb") as log, subprocess.Popen(
            cmd, cwd=project, env=env, stdout=log, stderr=subprocess.STDOUT, startupinfo=startup) as proc:
        def connect():
            check(proc.poll() is None, "Editor exited before opening the control channel")
            try:
                return socket.create_connection(("127.0.0.1", port), timeout=2)
            except OSError:
                return None

        try:
            with wait("Editor control channel", connect, 90) as client:
                client.settimeout(60)
                with client.makefile("rwb") as stream:
                    if timing_driver:
                        timing_driver(stream, level)
                    else:
                        exercise(stream, level, list(map(int, args.size.split("x"))), out, args.studio, args.backend, phase)
            check(proc.wait(timeout=30) == 0, "Editor exited with an error")
        finally:
            if proc.poll() is None:
                proc.terminate()
    check("VUID-" not in console.read_text(encoding="utf-8", errors="replace"), "Vulkan validation")


if __name__ == "__main__":
    main()
