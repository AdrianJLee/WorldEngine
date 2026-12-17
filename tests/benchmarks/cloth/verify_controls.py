"""Check the cloth inspector in a private hidden Editor using only its WUI command queue.

Run with python -B tests/benchmarks/cloth/verify_controls.py --build build/cloth-Debug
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


def studio(send, query, tree, level, out, backend):
    """Drive only this hidden child, using its own WUI event queue."""
    def node(key):
        nodes = tree()
        if key in ("Density", "Weight"):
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


def exercise(stream, level, size, out, asset_page=False, backend="opengl"):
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

    def reachable(node):
        return node and node["visible"] and node["enabled"] and node["interactive"]

    def anchor():
        nodes = tree()
        for key in ("Tool", "Enabled", "Pause", "damage.TearMode", "physics.AllowGrab"):
            node = nodes.get(widget(key))
            if reachable(node):
                return node

    # Scroll on the panel at the location of a known reachable widget.
    # The inspector consumes 40 design units per notch, independently of DPI.
    x, y, width, height = wait("cloth inspector", anchor)["rect"]

    def reveal(key):
        name = widget(key)
        node = wait(key, lambda: tree().get(name))
        if not reachable(node):
            send("ui.wheel", x=str(x + width / 2), y=str(y + height / 2),
                 delta=str((y - node["rect"][1]) / 40))
        wait("interactive " + key, lambda: reachable(tree().get(name)))
        return tree()[name]

    def capture(tag):
        write_json(out / (tag + ".json"), list(tree().values()))
        path = level.parents[2] / (tag + ".ppm")
        send("capture.screen", path=str(path))
        wait(tag + " capture", lambda: path.exists() and path.stat().st_size >= size[0] * size[1] * 3)
        with path.open("rb") as image:
            check(image.readline().strip() == b"P6" and list(map(int, image.readline().split())) == size,
                  f"Incorrect capture size in {path}")

    stats = reveal("FragmentStats")
    if stats["value"] == "closed":
        send("ui.invoke", id=str(stats["id"]))
    metrics = ("ActiveFragments", "SleepingFragments", "ActiveVertices", "ContactConstraints",
               "RecycledFragments", "PerformancePressure", "SolveMs", "CollisionMs", "TopologyMs",
               "PublishMs", "GpuMs")
    wait("timing group", lambda: tree().get(widget("ro.GpuMs")))
    nodes = tree()
    report = {}
    for key in metrics:
        node = nodes[widget("ro." + key)]
        check(node["kind"] == "text" and node["value"] and node["tooltip"], f"Missing {key}")
        if key.endswith("Ms") and (key != "GpuMs" or node["value"].endswith(" ms")):
            check(node["value"].endswith(" ms") and float(node["value"][:-3]) >= 0, node)
    active = int(nodes[widget("ro.ActiveVertices")]["value"])
    check(0 < active <= damaged["vertices"], f"Invalid active vertex count: {active}")
    capture("timings")
    send("ui.invoke", id=str(stats["id"]))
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
    parser.add_argument("--studio", action="store_true", help="Exercise the independent cloth asset workspace")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    args = parser.parse_args()
    check(sys.platform == "win32", "Windows Editor required")
    build = args.build.resolve(strict=True)
    out = build / "benchmarks" / ("cloth-controls-" + datetime.now().strftime("%Y%m%d-%H%M%S-%f"))
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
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
    level = project / "assets/scenes/ClothShowcase.wlevel"
    exe = build / "Editor" / args.config / "Editor.exe"
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=args.size, WLD_HEADLESS="1",
               WLD_WUI_LAYOUT_PATH=str(out / "layout.json"), WLD_LOG_FILE=str(out / "editor.log"))
    if args.backend == "vulkan":
        env["WLD_VULKAN_VALIDATION"] = "1"
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    cmd = [exe, "--project", project, "-scene", level, f"--ai-control={port}"]
    with (out / "console.log").open("wb") as log, subprocess.Popen(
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
                    exercise(stream, level, list(map(int, args.size.split("x"))), out, args.studio, args.backend)
            check(proc.wait(timeout=30) == 0, "Editor exited with an error")
        finally:
            if proc.poll() is None:
                proc.terminate()
    check("VUID-" not in (out / "console.log").read_text(encoding="utf-8", errors="replace"), "Vulkan validation")
    print("Cloth studio round trip passed" if args.studio else "Cloth inspector round trip passed")


if __name__ == "__main__":
    main()
