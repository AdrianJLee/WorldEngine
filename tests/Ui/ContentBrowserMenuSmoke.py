"""Drive the native three-column New menu in a private Editor and reload its files.

python -B tests/Ui/ContentBrowserMenuSmoke.py --build build/x64-Debug --out build/menu-smoke
"""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import socket
import subprocess
import time

from GameUiSmoke import project_copy, stage


def check(ok, detail):
    if not ok:
        raise AssertionError(detail)


def widget(key):
    result = 2166136261
    for byte in key.encode():
        result = ((result ^ byte) * 16777619) & 0xffffffff
    return result


def wait(description, probe, timeout=6):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = probe()
        if value:
            return value
        time.sleep(.06)
    raise RuntimeError("Timed out waiting for " + description)


@contextmanager
def editor(exe, project, out, label, width=1920):
    # A full-width browser lets the same asset grid exercise both window edges.
    layout = out / (label + ".layout.json")
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "column", "ratio": .52, "children": [
            {"type": "tabs", "panels": ["view", "hierarchy", "properties"], "active": 0},
            {"type": "tabs", "panels": ["content_browser", "memory"], "active": 0}]}}), encoding="utf-8")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_HEADLESS="1", WLD_RESTORE_WINDOWS="0", WLD_UI_SCALE="1",
               WLD_WINDOW_SIZE=f"{width}x1080", WLD_WUI_LAYOUT_PATH=str(layout), WLD_U30_TRACE="1",
               WLD_MCP_AUTO_LAUNCH="0", WLD_PROJECT_DIR=str(project))
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    command = [str(exe), "--headless", "--project", str(project), "-scene", str(scene), f"--ai-control={port}"]
    log = out / (label + ".log")
    with log.open("wb") as stream:
        process = subprocess.Popen(command, env=env, cwd=exe.parent, stdout=stream, stderr=subprocess.STDOUT,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        print(label, process.pid, exe, project, flush=True)
        seq = 0

        def send(cmd, **kwargs):
            nonlocal seq
            seq += 1
            payload = dict(cmd=cmd, seq=seq, **{k: str(v) for k, v in kwargs.items()})
            with socket.create_connection(("127.0.0.1", port), timeout=15) as link:
                link.sendall((json.dumps(payload) + "\n").encode())
                with link.makefile("rb") as reader:
                    reply = json.loads(reader.readline(16 * 1024 * 1024))
            check(reply["seq"] == seq and reply["ok"], (cmd, reply))
            value = reply.get("result")
            return json.loads(value) if cmd in ("ui.tree", "ui.authoring.snapshot") and isinstance(value, str) else value

        def ready():
            check(process.poll() is None, log)
            return f"control channel listening on 127.0.0.1:{port}" in log.read_text(encoding="utf-8", errors="replace")

        try:
            wait("private control channel", ready, 150)
            wait("content browser", lambda: any(n["panel"] == "content_browser" for n in send("ui.tree")), 30)
            yield send
        finally:
            try:
                if process.poll() is None and ready():
                    send("quit")
                    process.wait(timeout=25)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
        check(process.returncode == 0, (process.returncode, log))


def exercise(send, project, out, compact=False):
    assets = project / "assets"
    root = "browser.blank.new"
    prefix = root + "."

    def nodes():
        return {int(n["id"]): n for n in send("ui.tree") if n["panel"] == "content_browser" and n["visible"]}

    def row(key):
        return wait(key, lambda: nodes().get(widget(key)))

    def center(key):
        x, y, w, h = row(key)["rect"]
        return round(x + w / 2), round(y + h / 2)

    def mouse(event, x, y, button="left"):
        send("ui.mouse." + event, window="main", button=button, x=x, y=y)
        time.sleep(.06)

    def click(x, y, button="left"):
        mouse("press", x, y, button)
        mouse("release", x, y, button)

    def open_new(side):
        # Use the gap between real tiles, not an assumed empty grid cell.
        tiles = sorted(n["rect"] for n in nodes().values() if n["kind"] == "asset-slice")
        gaps = sorted({round(x - 4) for x, y, w, h in tiles if x > 250})
        check(gaps, "Expected multiple columns in the sample asset grid")
        click(min(gaps, key=lambda x: abs(x - (1599 if side == "left" else 328))), 970, "right")
        click(*center(root))
        row(prefix + "cat.ui")
        check(widget(prefix + "sub.ui") not in nodes(), "Stale submenu after reopening")

    def create(branch, leaf, filename, side):
        parent = branch + "cat.ui"
        target = branch + "sub." + leaf
        click(*center(parent))
        x, y = center(parent)
        u, v = center(target)
        check((u < x) == (side == "left"), (side, x, u))
        if branch == prefix:
            rectangles = [row(key)["rect"] for key in (root, parent, target)]
            ordered = sorted(rectangles)
            check(all(a[0] + a[2] <= b[0] for a, b in zip(ordered, ordered[1:])), rectangles)
        # The pointer crosses other category rows on its way to the first leaf.
        for step in range(1, 7):
            mouse("move", round(x + (u - x) * step / 6), round(y + (v - y) * step / 6))
        check(widget(target) in nodes(), "Lost " + target + " while crossing adjacent rows")
        capture = out / "host" / (filename + ".ppm")
        send("capture.screen", path=capture.as_posix())
        wait("screenshot", lambda: capture.exists() and capture.stat().st_size > 1024)
        before = set(assets.iterdir())
        click(u, v)
        wait(filename, lambda: (assets / filename).is_file())
        wait("popup dismissal", lambda: not any(n["kind"] == "menu-item" for n in nodes().values()))
        check(set(assets.iterdir()) - before == {assets / filename}, "Unexpected creation alongside " + filename)
        print(side, target, filename, flush=True)

    if compact:
        click(*center("browser.more"))
        click(*center("browser.toolbar.menu.0"))
        branch = "browser.toolbar.menu.new."
        click(*center(branch + "cat.animation"))
        row(branch + "sub.sequence")
        click(*center(branch + "back"))
        row(branch + "cat.ui")
        click(*center(branch + "cat.ui"))
        row(branch + "sub.ui_menu")
        send("ui.key", id=widget(branch + "back"), key="Escape")
        row(branch + "cat.ui")
        click(*center(branch + "cat.ui"))
        leaf = branch + "sub.ui_luau_menu"
        x, _, w, _ = row(leaf)["rect"]
        check(w > 0 and x >= 0 and x + w <= 240, (x, w))
        click(*center(leaf))
        wait("compact menu creation", lambda: (assets / "menu.ui.luau").is_file())
        wait("compact menu dismissal", lambda: not any(n["kind"] == "menu-item" for n in nodes().values()))
        print("Compact navigation, Back, Escape and leaf creation passed", flush=True)
        return

    open_new("left")
    for category, leaf in (("material", "shader"), ("vfx", "vfx"), ("2d", "tilemap"),
                           ("audio", "sound_synth"), ("physics", "curve"), ("animation", "sequence"),
                           ("pcg", "pcggraph"), ("ai", "blackboard"), ("script", "script")):
        click(*center(prefix + "cat." + category))
        row(prefix + "sub." + leaf)
    # Moving away from the old leaf's vertical span should change categories immediately.
    click(*center(prefix + "cat.material"))
    x, y = center(prefix + "cat.ui")
    mouse("move", x - 48, y)
    check(widget(prefix + "sub.ui") in nodes(), "Unrelated submenu retained on diagonal switch")
    create(prefix, "ui_menu", "menu.wui", "left")
    open_new("right")
    create(prefix, "ui", "hud.wui", "right")
    open_new("left")
    click(*center(prefix + "cat.material"))
    click(*center(prefix + "sub.material"))
    wait("material wizard", lambda: any(n["id"] == widget("material.new.name") for n in send("ui.tree")))
    send("ui.key", id=widget("material.new.name"), key="Escape")
    wait("material wizard dismissed", lambda: all(n["id"] != widget("material.new.name") for n in send("ui.tree")))
    open_new("left")
    click(*center(prefix + "cat.ui"))
    row(prefix + "sub.ui")
    send("ui.key", id=widget(root), key="Escape")
    wait("close New", lambda: widget(prefix + "cat.ui") not in nodes())
    row(root)
    send("ui.key", id=widget(root), key="Escape")
    wait("close root", lambda: widget(root) not in nodes())
    open_new("right")
    click(*center(prefix + "cat.ui"))
    # Click empty space above the root, inside the old combined bounding box.
    click(center(root)[0], center(prefix + "cat.material")[1])
    wait("outside dismissal", lambda: widget(root) not in nodes())
    click(*center("browser.more"))
    click(*center("browser.toolbar.menu.0"))
    create("browser.toolbar.menu.new.", "ui_luau", "hud.ui.luau", "left")


def readback(send, include_compact=False):
    restored = {}
    paths = ["menu.wui", "hud.wui", "hud.ui.luau"]
    if include_compact:
        paths.append("menu.ui.luau")
    for path in paths:
        data = send("ui.authoring.snapshot", path=path)
        check(data["path"] == path and data["nodes"] and not data["dirty"], path)
        restored[path] = {key: data[key] for key in ("documentKey", "layout", "nodes")}
    return restored


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    with editor(exe, project, out, "menu") as send:
        exercise(send, project, out)
        saved = readback(send)
        (out / "saved.json").write_text(json.dumps(saved, ensure_ascii=False), encoding="utf-8")
    with editor(exe, project, out, "reload", width=240) as send:
        check(readback(send) == saved, "File content changed across independent Editor processes")
        exercise(send, project, out, compact=True)
        saved = readback(send, include_compact=True)
    with editor(exe, project, out, "reload-compact") as send:
        check(readback(send, include_compact=True) == saved, "Compact selection did not survive reload")
    print("PASS: all ten categories, both directions, toolbar, dismissal and independent reload")
