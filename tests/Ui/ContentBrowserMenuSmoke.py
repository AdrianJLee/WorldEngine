"""Exercise browser pointer ownership and the New menu in an isolated native Editor.

python -B tests/Ui/ContentBrowserMenuSmoke.py --build build/x64-Debug --out build/menu-smoke
"""
import argparse
from collections import deque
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
def editor(exe, project, out, label, width=1920, restore_layout=None, ui_scale=1, language=None, height=1080,
           interrupt_for_recovery=False, vs_dry_run=False, use_saved_restore_mode=False, trace_ui=False,
           ui_theme=None):
    # A full-width browser lets the same asset grid exercise both window edges.
    layout = out / (label + ".layout.json")
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "column", "ratio": .52, "children": [
            {"type": "tabs", "panels": ["view", "hierarchy", "properties"], "active": 0},
            {"type": "tabs", "panels": ["content_browser", "memory"], "active": 0}]}}), encoding="utf-8")
    if restore_layout is not None:
        layout.write_bytes(restore_layout.read_bytes())
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_HEADLESS="1", WLD_RESTORE_WINDOWS="layout" if restore_layout else "none", WLD_UI_SCALE=str(ui_scale),
               WLD_WINDOW_SIZE=f"{width}x{height}", WLD_WUI_LAYOUT_PATH=str(layout), WLD_U30_TRACE="1",
               WLD_MCP_AUTO_LAUNCH="0", WLD_PROJECT_DIR=str(project))
    if language:
        env["WLD_LANG"] = language
    if ui_theme:
        env["WLD_UI_THEME"] = ui_theme
    if vs_dry_run:
        env["WLD_VS_DRYRUN"] = "1"
    if trace_ui:
        env["WLD_TRACE_UI"] = "1"
    if use_saved_restore_mode:
        env.pop("WLD_RESTORE_WINDOWS", None)
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    command = [str(exe), "--headless", "--project", str(project), "-scene", str(scene), f"--ai-control={port}"]
    log = out / (label + ".log")
    with log.open("wb") as stream:
        process = subprocess.Popen(command, env=env, cwd=exe.parent, stdout=stream, stderr=subprocess.STDOUT,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        print(label, process.pid, exe, project, flush=True)
        seq = 0
        recent_inputs = deque(maxlen=80)
        last_tree = []

        def send(cmd, **kwargs):
            nonlocal seq, last_tree
            seq += 1
            payload = dict(cmd=cmd, seq=seq, **{k: str(v) for k, v in kwargs.items()})
            trace = None
            if cmd.startswith("ui.mouse.") or cmd in ("ui.invoke", "ui.key"):
                # Use the last observed tree without injecting extra frames between mouse messages.
                trace = {"request": payload, "at": time.monotonic(), "targets": []}
                recent_inputs.append(trace)
                for node in last_tree:
                    if node["window"] != payload.get("window", "main") or not node["visible"]:
                        continue
                    if "x" in kwargs and "y" in kwargs:
                        x, y, w, h = node["hitRect"]
                        if not (x <= float(kwargs["x"]) <= x + w and y <= float(kwargs["y"]) <= y + h):
                            continue
                    elif str(node["id"]) != payload.get("id"):
                        continue
                    trace["targets"].append({key: node[key] for key in
                                             ("id", "panel", "kind", "frame", "mount", "generation", "hitRect")})
            with socket.create_connection(("127.0.0.1", port), timeout=15) as link:
                link.sendall((json.dumps(payload) + "\n").encode())
                with link.makefile("rb") as reader:
                    reply = json.loads(reader.readline(16 * 1024 * 1024))
            if trace is not None:
                trace["reply"] = reply
            check(reply["seq"] == seq and reply["ok"], (cmd, reply))
            value = reply.get("result")
            if cmd in ("hello", "ui.tree", "ui.authoring.snapshot") and isinstance(value, str):
                value = json.loads(value)
            if cmd == "ui.tree":
                last_tree = value
            return value

        def ready():
            check(process.poll() is None, log)
            return f"control channel listening on 127.0.0.1:{port}" in log.read_text(encoding="utf-8", errors="replace")

        completed = False
        try:
            wait("private control channel", ready, 150)
            if restore_layout is not None:
                wait("restored UI", lambda: send("ui.tree"), 30)
            else:
                wait("content browser", lambda: any(n["panel"] == "content_browser" for n in send("ui.tree")), 30)
            send.port = port
            send.pid = process.pid
            try:
                yield send
                completed = True
            except Exception as failure:
                # Capture before quit or a subsequent reload can replace the host's operation log.
                evidence = {"pid": process.pid, "error": repr(failure), "inputs": list(recent_inputs)}
                if process.poll() is None:
                    for command in ("ops.tail", "hello", "ui.windows", "ui.tree"):
                        try:
                            value = send(command, count=512) if command == "ops.tail" else send(command)
                            if command == "ui.windows" and isinstance(value, str):
                                value = json.loads(value)
                            evidence[command] = value.splitlines() if command == "ops.tail" else value
                        except Exception as error:
                            evidence[command] = {"error": repr(error)}
                            if isinstance(error, OSError):
                                break
                try:
                    output = out / (label + ".input-failure.json")
                    output.write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
                    print("Input evidence", output, flush=True)
                except OSError as error:
                    print("Could not save input evidence", error, flush=True)
                raise
        finally:
            try:
                if completed and interrupt_for_recovery:
                    check(process.poll() is None and project.resolve().is_relative_to(out.resolve())
                          and exe.resolve().is_relative_to(out.resolve()), "expected a live disposable host")
                    process.kill()
                    process.wait(timeout=25)
                    check(process.returncode != 0, "unexpected graceful exit")
                elif completed and process.poll() is None and ready():
                    send("quit")
                    process.wait(timeout=25)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
        if not interrupt_for_recovery:
            check(process.returncode == 0, (process.returncode, log))


def native_mouse(send):
    """Post only to the main window of this isolated hidden Editor."""
    import ctypes
    from ctypes import wintypes

    user = ctypes.WinDLL("user32", use_last_error=True)
    candidates = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def collect(handle, _):
        hwnd = wintypes.HWND(handle)
        pid = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == send.pid:
            name = ctypes.create_unicode_buffer(64)
            client = wintypes.RECT()
            if (user.GetClassNameW(hwnd, name, len(name)) and name.value.startswith("GLFW")
                    and user.GetClientRect(hwnd, ctypes.byref(client)) and client.right and client.bottom):
                candidates.append((client.right * client.bottom, handle))
        return True

    check(user.EnumWindows(collect, 0) and candidates, ("Editor window", send.pid))
    hwnd = wintypes.HWND(max(candidates)[1])

    def post(message, point, buttons=0):
        x, y = point
        check(user.PostMessageW(hwnd, message, buttons, (x & 0xffff) | ((y & 0xffff) << 16)),
              ("PostMessageW", message, point))

    return post


def same_frame_clicks(send, first, last, after, kind="asset-slice"):
    """AI commands individually cross frame boundaries, so use Win32 for the burst."""
    post = native_mouse(send)

    ids = [str(widget(key)) for key, _ in (first, last)]
    for _ in range(3):
        previous = set(send("ops.tail", count=80).splitlines())
        for _, point in (first, last):
            post(0x0200, point)     # WM_MOUSEMOVE
            post(0x0201, point, 1)  # WM_LBUTTONDOWN
            post(0x0202, point)     # WM_LBUTTONUP
        post(0x0200, after)         # A different hover must not inherit either click.

        def edges():
            lines = [line.split() for line in send("ops.tail", count=80).splitlines() if line not in previous]
            events = [(r[1], r[2], r[3]) for r in lines if len(r) >= 4 and r[3] in ids
                      and r[2] in ("input/press", "input/release")]
            return events if len(events) >= 4 else None

        events = wait("both native press/release pairs", edges)
        if len({frame for frame, _, _ in events}) == 1:
            check(sorted((event, target) for _, event, target in events) ==
                  sorted((event, target) for event in ("input/press", "input/release") for target in ids), events)
            print("Same-frame clicks", events, flush=True)
            break
        # A frame boundary split the burst. Alternate targets keep double-click detection out of the test.
    else:
        raise AssertionError(("No same-frame burst observed", events))

    # Release on a different tile and move back before paint. The cancellation record
    # identifies the captured generation, whereas the press identifies the widget ID.
    target = next(n for n in send("ui.tree") if n["window"] == "main" and n["panel"] == "content_browser"
                  and n["kind"] == kind and str(n["id"]) == ids[0] and n["interactive"])
    origin = first[1]
    for _ in range(3):
        previous = set(send("ops.tail", count=80).splitlines())
        post(0x0200, origin)
        post(0x0201, origin, 1)
        post(0x0200, after, 1)
        post(0x0202, after)
        post(0x0200, origin)

        def cancelled():
            lines = [r.split() for r in send("ops.tail", count=80).splitlines() if r not in previous]
            edges = [r[1:] for r in lines if len(r) >= 4 and r[2] in ("input/press", "input/release", "input/cancel")]
            return edges if len(edges) >= 2 else None

        events = wait("press and outside release", cancelled)
        check(len(events) == 2 and events[0][1:3] == ["input/press", ids[0]] and
              events[1][1:] == ["input/cancel", str(target["generation"]), "release-different-target"],
              ("Unexpected release or capture loss", events))
        if events[0][0] == events[1][0]:
            print("Same-frame outside release", origin, after, events, flush=True)
            return
    raise AssertionError(("Outside release did not land in one frame", events))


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

    def root_input():
        keys = ["browser.root." + name for name in ("content", "engine-content", "project-sources")]
        content, engine, sources = map(center, keys)
        post = native_mouse(send)

        def matches(index):
            tree = nodes()
            current = [k for k in keys if "selected" in tree.get(widget(k), {}).get("states", "")]
            if current != [keys[index]]:
                return False
            directory = Path(tree[widget(current[0])]["value"])
            entries = [n["value"] for n in tree.values() if n["kind"] == "asset-slice"]
            expected = ("ai", "materials", "GameProject.cpp")[index]
            return (expected in entries and (index != 1 or "ai" not in entries)
                    and all((directory / path).exists() for path in entries))

        wait("initial content root", lambda: matches(0))
        # Button coordinates supersede the previous move. A subsequent hover
        # does not own either edge, even when all four messages land together.
        post(0x0200, content)
        post(0x0201, engine, 1)
        post(0x0202, engine)
        post(0x0200, sources)
        wait("engine root without a preceding move", lambda: matches(1))
        mouse("press", *content)
        check(matches(1), "press changed root before release")
        mouse("release", *sources)
        check(matches(1), "cross-target release switched roots")
        for index in (2, 0, 1, 0, 1, 2):
            click(*center(keys[index]))
            wait("single click " + keys[index], lambda: matches(index))
        # Reverse paint order. Both commands must run in native release order.
        same_frame_clicks(send, (keys[1], engine), (keys[0], content), sources, "list-item")
        wait("last native root click wins", lambda: matches(0))
        print("PASS: root selection, native coordinates, release ownership and click order", flush=True)

    def browser_input():
        def selected(path):
            wait("selection " + path, lambda: row("browser.selection")["value"] == path)

        def rename_then_cancel(target, menu, name):
            node = row(target)
            send("ui.invoke", window="main", panel="content_browser", id=node["id"], kind=node["kind"], button=1)
            row(menu)
            check(widget(root) not in nodes(), "Item context also opened the blank menu")
            if node["kind"] == "asset-slice":
                selected(name)
            click(*center(menu))
            check(row("browser.rename")["value"] == name, ("Wrong rename target", name))
            send("ui.key", id=widget("browser.rename"), key="Escape")
            wait("rename cancellation", lambda: widget("browser.rename") not in nodes())

        def drag(start, end):
            x, y = start
            mouse("press", x, y)
            mouse("move", x + 12, y)
            mouse("move", *end)
            mouse("release", *end)

        ai, animation, audio = ("browser.slice." + name for name in ("ai", "animation", "audio"))
        tree = "browser.tree.ai"
        row(tree)
        # Two clicks in reverse paint order, then a move to a third tile.
        same_frame_clicks(send, (animation, center(animation)), (ai, center(ai)), center(audio))
        selected("ai")
        # A range selection followed by Ctrl-toggle must leave the original anchor selected.
        send("ui.invoke", panel="content_browser", kind="asset-slice", id=widget(animation), shift=1)
        selected("animation")
        send("ui.invoke", panel="content_browser", kind="asset-slice", id=widget(animation), ctrl=1)
        selected("ai")
        rename_then_cancel(audio, "browser.item.rename", "audio")
        rename_then_cancel(tree, "browser.tree.menu.rename", "ai")

        source = assets / "README-animation-showcase.md"
        moved = assets / "ai" / source.name
        check(source.is_file() and not moved.exists(), source)
        original = source.read_bytes()
        file_key = "browser.slice." + source.name
        x, y, w, h = row(file_key)["rect"]
        gap = round(x + w / 2), round(y - 4)
        check(not any(tx <= gap[0] <= tx + tw and ty <= gap[1] <= ty + th
                      for tx, ty, tw, th in (n["rect"] for n in nodes().values() if n["kind"] == "asset-slice")),
              ("Expected an empty grid gap", gap))
        # A press outside a file must never arm it as a drag source.
        mouse("press", *gap)
        mouse("move", *center(file_key))
        mouse("move", *center(tree))
        mouse("release", *center(tree))
        check(source.is_file() and not moved.exists(), "Sliding in from the gap moved a file")
        mouse("press", *center(animation))
        check(row("browser.selection")["value"] == "audio", "Grid activated before release")
        mouse("release", *gap)
        check(row("browser.selection")["value"] == "audio", "Release outside selected a tile")
        mouse("press", *center(tree))
        check(widget("browser.crumb.1") not in nodes(), "Tree navigated before release")
        mouse("release", *gap)
        check(widget("browser.crumb.1") not in nodes(), "Release outside navigated the tree")

        # Move a real sample file into a tree folder and back via the visible breadcrumb.
        # Dropping into a folder and immediately clicking a different root
        # must finish the move against the original content root.
        post = native_mouse(send)
        start, dest = center(file_key), center(tree)
        post(0x0200, start)
        post(0x0201, start, 1)
        wait("armed file drag", lambda: "drag/press file:" + source.name in send("ops.tail", count=12))
        post(0x0200, dest, 1)
        wait("active file drag", lambda: "drag/active file:" + source.name in send("ops.tail", count=12))
        engine = center("browser.root.engine-content")
        post(0x0202, dest)
        post(0x0201, engine, 1)
        post(0x0202, engine)
        wait("drop into ai", lambda: moved.is_file() and not source.exists())
        check(moved.read_bytes() == original, "File contents changed on drop")
        wait("click after drop", lambda: "selected" in row("browser.root.engine-content")["states"])
        click(*center("browser.root.content"))
        row(tree)
        click(*center(tree))
        nested = "browser.slice.ai/" + source.name
        row(nested)
        drag(center(nested), center("browser.crumb.0"))
        wait("drop back to root", lambda: source.is_file() and not moved.exists())
        check(source.read_bytes() == original, "File contents changed on return")
        click(*center("browser.crumb.0"))
        row(file_key)
        click(*center("browser.more"))
        click(*center("browser.toolbar.menu.2"))
        wait("list rows", lambda: row(ai)["rect"][3] < h)
        click(*center(ai))
        selected("ai")
        click(*center("browser.more"))
        click(*center("browser.toolbar.menu.2"))
        wait("grid tiles", lambda: row(ai)["rect"][3] == h)
        x, y = center(animation)
        click(x, y)
        click(x, y)
        check(row("browser.crumb.1")["label"] == "animation", "Double-click opened the wrong folder")
        click(*center("browser.crumb.0"))
        row(file_key)
        print("Browser capture, context selection, rename, file round-trip, list and double-click passed", flush=True)

    def open_new(side):
        # Use the gap between real tiles, not an assumed empty grid cell.
        tiles = sorted(n["rect"] for n in nodes().values() if n["kind"] == "asset-slice")
        gaps = sorted({round(x - 4) for x, y, w, h in tiles if x > 250})
        check(gaps, "Expected multiple columns in the sample asset grid")
        # There may be only a handful of populated tiles. Use empty space
        # past the last tile to anchor the right edge when necessary.
        edge = send("hello")["window"][0] - 32
        x = min(gaps, key=lambda x: abs(x - 328))
        if side == "left":
            x = max(gaps + [edge] if all(not (tx <= edge < tx + tw and ty <= 970 < ty + th)
                                         for tx, ty, tw, th in tiles) else gaps)
        click(x, 970, "right")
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

    root_input()
    browser_input()
    open_new("left")
    for category, leaf in (("material", "shader"), ("vfx", "vfx"), ("2d", "tilemap"),
                           ("audio", "sound_synth"), ("physics", "curve"), ("animation", "sequence"),
                           ("pcg", "pcggraph"), ("ai", "blackboard"), ("script", "script")):
        click(*center(prefix + "cat." + category))
        row(prefix + "sub." + leaf)
    # A pinned branch survives motion over another category until an explicit click.
    click(*center(prefix + "cat.material"))
    x, y = center(prefix + "cat.ui")
    mouse("move", x - 48, y)
    time.sleep(.35)
    check(widget(prefix + "sub.shader") in nodes() and widget(prefix + "sub.ui") not in nodes(),
          "Hover displaced a pinned category")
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
    wait("close category only", lambda: widget(prefix + "sub.ui") not in nodes())
    row(prefix + "cat.ui")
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
