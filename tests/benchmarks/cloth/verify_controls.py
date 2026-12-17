"""Check the cloth inspector in a private hidden Editor using only its WUI command queue.

Run with python -B tests/benchmarks/cloth/verify_controls.py --build build/cloth-Debug
"""

import argparse
import json
import math
import os
import shutil
import socket
import subprocess
import sys
import time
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


def widget(key):
    value = 2166136261
    for byte in ("inspect.fabric." + key).encode():
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value


def exercise(stream, level, size, out):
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
    args = parser.parse_args()
    check(sys.platform == "win32", "Windows Editor required")
    build = args.build.resolve(strict=True)
    out = build / "benchmarks" / ("cloth-controls-" + datetime.now().strftime("%Y%m%d-%H%M%S-%f"))
    out.mkdir(parents=True)
    print("Evidence:", out, flush=True)
    project = out / "project"
    shutil.copytree(TEMPLATE, project, ignore=shutil.ignore_patterns("build", ".we", ".vscode", ".luau-lsp"))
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
                    exercise(stream, level, list(map(int, args.size.split("x"))), out)
            check(proc.wait(timeout=30) == 0, "Editor exited with an error")
        finally:
            if proc.poll() is None:
                proc.terminate()
    print("Cloth inspector round trip passed")


if __name__ == "__main__":
    main()
