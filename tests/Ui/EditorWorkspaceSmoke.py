"""Exercise workspace persistence and off-desktop recovery in private, hidden Editor sessions.

python -B tests/Ui/EditorWorkspaceSmoke.py --build build/x64-Debug --out build/workspace-smoke
"""
import argparse
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import time

from ContentBrowserMenuSmoke import check, wait, widget
from EditorDraftAudioSmoke import pointer, value
from EditorPanelInputSmoke import ui_node
from EditorWindowLifecycleSmoke import state, top_pages
from GameUiSmoke import ROOT, project_copy, stage


CASES = {
    "A": ("script:ui/showcase_actions.ui.luau", "ai", "DefaultFlank", "DefaultFlank.weqs"),
    "B": ("script:scripts/levels/ScriptingShowcase.luau", "animation", "mannequin", "mannequin_corrective.wpsd"),
}
PRESET = "SharedScene"


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def checkout_state():
    # Editor reads these at startup. These scenarios never change preferences, plugins,
    # recent components or legacy layouts. ProjectLauncher excludes <repo>/build/**.
    local = ROOT / "local"
    check(local.is_dir() and local.resolve() == local, "Expected an existing checkout-local directory")
    return {p.name: (p.stat().st_mtime_ns, p.stat().st_size) for p in local.glob("*.json")}


@contextmanager
def editor(exe, project, out, label, record, ui_scale=1):
    # Headless mode suppresses persistence. WLD_WUI_LAYOUT_PATH would sidestep
    # directory identity and give each project a *different* personal preset folder.
    profile = out / "profile"
    local = profile / "AppData/Local"
    temp = profile / "Temp"
    check(project.resolve() == project and out in project.parents and local.resolve() == local, project)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(USERPROFILE=str(profile), HOME=str(profile), HOMEDRIVE=profile.drive,
               HOMEPATH=str(profile)[len(profile.drive):], LOCALAPPDATA=str(local),
               APPDATA=str(profile / "AppData/Roaming"), TMP=str(temp), TEMP=str(temp),
               WLD_PROJECT_DIR=str(project), WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="1920x1080",
               WLD_UI_SCALE=str(ui_scale), WLD_LANG="en", WLD_RESTORE_WINDOWS="layout", WLD_MCP_AUTO_LAUNCH="0")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    cmd = [str(exe), "--project", str(project), "-scene", str(scene), f"--ai-control={port}"]
    log = out / (label + ".log")
    before = checkout_state()
    with log.open("wb") as stream:
        process = subprocess.Popen(cmd, cwd=exe.parent, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        record.update(pid=process.pid, project=str(project), log=str(log))
        print(label, process.pid, project, flush=True)
        seq = 0

        def send(command, **params):
            nonlocal seq
            check(process.poll() is None, (process.returncode, log))
            seq += 1
            payload = dict(cmd=command, seq=seq, **{k: str(v) for k, v in params.items()})
            with socket.create_connection(("127.0.0.1", port), timeout=15) as link:
                link.sendall((json.dumps(payload) + "\n").encode())
                with link.makefile("rb") as reader:
                    reply = json.loads(reader.readline(16 * 1024 * 1024))
            check(reply["seq"] == seq and reply["ok"], (command, reply))
            value = reply.get("result")
            if command in ("ui.tree", "ui.layout.get", "ui.windows", "state.dump") and isinstance(value, str):
                return json.loads(value)
            return value

        def ready():
            check(process.poll() is None, log)
            return f"control channel listening on 127.0.0.1:{port}" in log.read_text("utf-8", errors="replace")

        listening = False
        try:
            listening = wait("private Editor channel", ready, 150)
            wait("Window menu", lambda: find(send, "menu.window"), 30)
            snapshot = send("state.dump")
            check(Path(snapshot["scene"]) == scene and snapshot["entities"], snapshot["scene"])
            check("[project] not recording '" in log.read_text("utf-8", errors="replace"), log)
            check(checkout_state() == before, "Unexpected checkout-local write during startup")
            record.update(window=snapshot["window"], scene=snapshot["scene"], entities=len(snapshot["entities"]))
            yield send
        except Exception:
            if listening and process.poll() is None:
                try:
                    record.update(lastTree=send("ui.tree"), lastLayout=send("ui.layout.get"))
                except (OSError, ValueError, AssertionError):
                    pass
            raise
        finally:
            try:
                if listening and process.poll() is None:
                    send("quit")
                    process.wait(timeout=25)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
                record["exitCode"] = process.returncode
                check(checkout_state() == before, "Unexpected checkout-local write")
        check(process.returncode == 0, (process.returncode, log))


def find(send, key, **attrs):
    matches = [n for n in send("ui.tree") if int(n["id"]) == widget(key) and n["window"] == "main"
               and n["visible"] and all(n.get(k) == v for k, v in attrs.items())]
    # A menu tooltip can repeat its item's target with the same bounds.
    check(len({tuple(n["rect"]) for n in matches}) <= 1, (key, matches))
    return matches[-1] if matches else None


def node(send, key, **attrs):
    return wait(f"{key} {attrs}", lambda: find(send, key, **attrs))


def center(target):
    x, y, w, h = target["rect"]
    check(w > 0 and h > 0, target)
    return round(x + w / 2), round(y + h / 2)


def mouse(send, event, point):
    send("ui.mouse." + event, window="main", button="left", x=point[0], y=point[1])
    time.sleep(.06)


def click(send, key):
    point = center(node(send, key, enabled=True, interactive=True))
    for event in ("move", "press", "release"):
        mouse(send, event, point)


def workspace(send, action):
    print("Window > Workspace >", action, flush=True)
    click(send, "menu.window")
    mouse(send, "move", center(node(send, "menu.window.workspace")))
    click(send, "workspace." + action)
    wait("workspace menu dismissed", lambda: not find(send, "menu.window.workspace"))


def enter(send, key, text):
    # An empty search field exposes its localized placeholder as the accessibility value.
    field = node(send, key, kind="text-field", enabled=True)
    target = {k: field[k] for k in ("window", "panel", "kind", "id")}
    send("ui.type", **target, text=text)
    node(send, key, value=text, focused=True)
    if key == "browser.search":
        send("ui.key", **target, key="Enter")
        node(send, key, value=text, focused=False)


def dock(layout):
    return {key: layout[key] for key in ("version", "root", "content_collapsed") if key in layout}


def preset_dock(layout):
    # Personal presets describe the shape of a dock. Applying a preset can
    # replace groups, while reopening a project must preserve their identities.
    def shape(node):
        result = dict(node)
        if node["type"] == "split":
            result["children"] = [shape(child) for child in node["children"]]
        else:
            result.pop("group_id", None)
        return result

    return dict(dock(layout), root=shape(layout["root"]))


def snapshot(path):
    data = read(path)
    check(data["version"] == 4 and not data["main_closed"] and data["main"]["version"] == 2, data)
    return data


def check_groups(send, data):
    # ui.windows reports live group owners, page order and active pages. Check
    # the saved tree independently, including uniqueness across native windows.
    owners = set()

    def groups(node):
        if node["type"] == "split":
            for child in node["children"]:
                yield from groups(child)
            return
        group, pages = node["group_id"], node["panels"]
        check(group and group not in owners and 0 <= node["active"] < len(pages), node)
        owners.add(group)
        yield dict(id=group, pages=pages, active=pages[node["active"]])

    expected = {"main": list(groups(data["main"]["root"]))}
    tops = {"main": top_pages(data["main"], "main")}
    for window in data["windows"]:
        check(window["key"] not in expected, window)
        expected[window["key"]] = list(groups(window["layout"]["root"]))
        tops[window["key"]] = top_pages(window["layout"], window["key"])
    live = [w for w in send("ui.windows") if w["visible"]]
    check(len(live) == len(expected) and {w["window"]: w["groups"] for w in live} == expected, (live, expected))
    check({w["window"]: w["top_tabs"] for w in live} == tops, (live, tops))
    return expected


def viewport(send):
    return node(send, "viewport.surface", kind="viewport", panel="view")["rect"]


def resize(send, delta):
    x, y, width, height = viewport(send)
    start = (round(x), round(y + height / 2))
    end = (start[0] + delta, start[1])
    before = send("ui.layout.get")["root"]["children"][0]["ratio"]
    mouse(send, "move", start)
    mouse(send, "press", start)
    mouse(send, "move", end)
    mouse(send, "release", end)
    after = send("ui.layout.get")["root"]["children"][0]["ratio"]
    check((after - before) * delta > 0, ("split ratio", before, after))
    rect = viewport(send)
    check(abs(rect[0] - end[0]) <= 2 and (width - rect[2]) * delta > 0, ("split bounds", x, width, rect))
    return rect


def document(send, case):
    panel = CASES[case][0]
    check(state(send, panel) == "attached", ("missing document", panel))
    check(all(state(send, c[0]) == "hidden" for k, c in CASES.items() if k != case), "Foreign document")
    send("ui.activate", panel=panel)
    target = node(send, "script.editor", panel=panel, kind="editor", value=panel.split(":", 1)[1],
                  enabled=True, interactive=True)
    click(send, "script.editor")
    node(send, "script.editor", panel=panel, focused=True)
    send("ui.activate", panel="view")
    viewport(send)
    return target


def browser(send, case, edit):
    _, folder, query, filename = CASES[case]
    if edit:
        click(send, "browser.tree." + folder)
    crumb = node(send, "browser.crumb.1", kind="crumb", label=folder, value="current")
    if edit:
        enter(send, "browser.search", query)
    field = node(send, "browser.search", value=query)
    result = node(send, f"browser.slice.{folder}/{filename}", kind="asset-slice", interactive=True)
    return dict(crumb=crumb, search=field, result=result)


def private_layout(send, store, known):
    # Verify a real save by this Editor before ever enabling the personal preset path.
    files = set((store / "projects").glob("*/layout.json.v4")) - known
    check(len(files) == 1, ("No unique private project layout", files))
    path = files.pop()
    check(path.resolve() == path and (store / "personal").resolve() == store / "personal", path)
    data = snapshot(path)
    check(dock(data["main"]) == dock(send("ui.layout.get")), path)
    check_groups(send, data)
    return path


def floating_draft(send, record):
    panel = "physics_material_editor"
    name = "materials/WorkspaceSurface.wphysmat"
    path = Path(record["project"]) / "assets" / name
    check(not path.exists(), path)
    send("asset.create_physmat", path=name, friction=.5, restitution=.1)
    baseline = path.read_bytes()
    check(value(path, "Friction") == .5, "Unexpected material on disk")
    send("asset.open", path=name)
    send("ui.detach", panel=panel)
    window = "float:" + panel

    def control(key):
        return ui_node(send, panel, "pmat." + key)

    wait("native material window", lambda: state(send, panel) == "floating"
         and control("slider.f")["window"] == window, 15)
    # Pin input to this window generation throughout the preset changes.
    title, = [n["label"] for n in send("ui.tree") if n["window"] == window and n["kind"] == "tab" and n["visible"]]
    original, = [w for w in send("ui.windows") if w["window"] == window and w["visible"]]
    check(title and original["active"] == panel and original["groups"][0]["id"], original)

    def float_mouse(command, **params):
        check(params["window"] == window, params)
        return send(command, generation=original["generation"], **params)

    check(float(control("slider.f")["value"]) == .5, "Wrong material loaded")
    pointer(float_mouse, control("slider.f"), .82)
    wait("modified floating material", lambda: "*" in control("btn.save")["label"])
    edited = float(control("slider.f")["value"])
    check(abs(edited - 1.64) < .02, edited)
    send("ui.activate", panel="view")
    viewport(send)
    steps = record["floatingDraft"] = {}

    def inspect(step):
        slider, save = control("slider.f"), control("btn.save")
        active = next((w for w in send("ui.windows") if w["window"] == window and w["visible"]), None)
        layout = send("ui.layout.get")
        check(active and state(send, panel) == "floating", (step, active))
        check(active["groups"] == original["groups"] and active["generation"] == original["generation"], (step, active))
        check(slider["window"] == save["window"] == window and float(slider["value"]) == edited
              and "*" in save["label"], (step, slider, save))
        check(path.read_bytes() == baseline, ("Workspace wrote the draft", step))
        steps[step] = dict(window=active, slider=slider, save=save, diskFriction=value(path, "Friction"),
                           diskSha256=hashlib.sha256(baseline).hexdigest(),
                           ratio=layout["root"]["children"][0]["ratio"],
                           collapsed=layout.get("content_collapsed", False))
        if step == "restored":
            check(steps["custom"]["ratio"] == steps[step]["ratio"] != steps["scene"]["ratio"]
                  and steps["wide"]["collapsed"] and not steps[step]["collapsed"], steps)
            pointer(float_mouse, control("undo"))
            wait("undo in restored floating draft", lambda: float(control("slider.f")["value"]) == .5
                 and "*" not in control("btn.save")["label"])
            send("ui.close", panel=panel)
            wait("clean material closed", lambda: state(send, panel) == "hidden")
            check(path.read_bytes() == baseline, "Closing after undo changed the material")
            send("ui.activate", panel="view")

    inspect("before")
    return inspect


def prepare(send, store, case, known, record):
    initial = dock(send("ui.layout.get"))
    check(not initial.get("content_collapsed") and abs(initial["root"]["children"][0]["ratio"] - .20) < .001,
          ("Expected a fresh Scene layout", initial))
    check(all(state(send, c[0]) == "hidden" for c in CASES.values()), "Leaked project documents")
    check(node(send, "browser.search")["value"] not in {c[2] for c in CASES.values()}, "Leaked search")
    node(send, "browser.crumb.0", kind="crumb", value="current")
    record["sceneViewport"] = viewport(send)
    workspace(send, "wide")
    wait("collapsed dock", lambda: send("ui.layout.get").get("content_collapsed"))
    wide = viewport(send)
    record["wideViewport"] = wide
    check(all(wide[i] > record["sceneViewport"][i] for i in (2, 3)), record)
    path = private_layout(send, store, known)
    record["layoutPath"] = str(path)
    workspace(send, "collapse")
    node(send, "browser.search")
    send("ui.open", panel=CASES[case][0])
    wait("attached document", lambda: state(send, CASES[case][0]) == "attached")
    document(send, case)
    preset = store / "personal" / ("preset-" + PRESET + ".json")
    if case == "A":
        inspect = floating_draft(send, record)
        record["customViewport"] = resize(send, 96)
        custom = dock(send("ui.layout.get"))
        inspect("custom")
        check(not list(preset.parent.glob("*")) and not preset.exists(), preset)
        workspace(send, "save_as")
        enter(send, "workspace.name", PRESET)
        click(send, "workspace.confirm")
        wait("saved private preset", preset.is_file)
        wait("save dialog dismissed", lambda: not find(send, "workspace.confirm"))
        saved = read(preset)
        check(saved == dock(saved) and preset_dock(saved) == preset_dock(custom), saved)
        check("script:" not in preset.read_text("utf-8"), saved)
        check("physics_material_editor" not in preset.read_text("utf-8"), "Project float in personal preset")
        inspect("saved")
    check(list(preset.parent.iterdir()) == [preset] and preset.resolve() == preset, preset)
    workspace(send, "scene")
    wait("built-in Scene restored", lambda: preset_dock(send("ui.layout.get")) == preset_dock(initial))
    check(state(send, CASES[case][0]) == "attached", case)
    if case == "A":
        inspect("scene")
        workspace(send, "wide")
        wait("collapsed dock with dirty float", lambda: send("ui.layout.get").get("content_collapsed"))
        inspect("wide")
    workspace(send, "load")
    node(send, "workspace.select", value=PRESET)
    click(send, "workspace.confirm")
    wait("personal layout applied", lambda: preset_dock(send("ui.layout.get")) == preset_dock(read(preset)))
    record["presetViewport"] = viewport(send)
    if case == "A":
        inspect("restored")
        print("PASS: floating unsaved material, split ratio, bottom strip, preset restore and undo", flush=True)
    record["document"] = document(send, case)
    if case == "B":
        resize(send, -64)
    record.update(viewport=viewport(send), layout=dock(send("ui.layout.get")), browser=browser(send, case, True),
                  groups=check_groups(send, snapshot(path)))
    return path


def check_disk(path, case, record):
    data = snapshot(path)
    layout = data["main"]
    panel, folder, query, _ = CASES[case]
    check(dock(layout) == record["layout"], layout)
    check(not data["windows"] and len(layout["floating"]) == 1, data)
    check([w["panel"] for w in layout["floating"] if w.get("attached") and w["group"] == "main"] == [panel], layout)
    bucket = read(path.with_name("browser.json"))["roots"]["content"]
    check((bucket["current"], bucket["search"]) == (folder, query), bucket)


def monitor_work_areas(user):
    class MonitorInfo(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("monitor", wintypes.RECT), ("work", wintypes.RECT),
                    ("flags", wintypes.DWORD)]

    areas = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HANDLE, wintypes.HDC,
                        ctypes.POINTER(wintypes.RECT), wintypes.LPARAM)
    def collect(handle, dc, rect, data):
        info = MonitorInfo()
        info.cbSize = ctypes.sizeof(info)
        if not user.GetMonitorInfoW(wintypes.HANDLE(handle), ctypes.byref(info)):
            return False
        work = info.work
        areas.append([work.left, work.top, work.right, work.bottom])
        return True

    check(user.EnumDisplayMonitors(None, None, collect, 0) and areas, "Monitor enumeration failed")
    return areas


def client_bounds(user, hwnd):
    client, origin = wintypes.RECT(), wintypes.POINT()
    if user.GetClientRect(hwnd, ctypes.byref(client)) and user.ClientToScreen(hwnd, ctypes.byref(origin)):
        return [origin.x, origin.y, client.right, client.bottom]
    return None


def private_float(user, pid, rect):
    # Locate the exact client rectangle from ui.windows in this private process.
    # No foreground activation, display reconfiguration or global input injection.
    matches = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def collect(handle, _):
        hwnd = wintypes.HWND(handle)
        owner, name = wintypes.DWORD(), ctypes.create_unicode_buffer(64)
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if (owner.value == pid and user.GetClassNameW(hwnd, name, len(name))
                and name.value.startswith("GLFW") and client_bounds(user, hwnd) == rect):
            matches.append(hwnd)
        return True

    check(user.EnumWindows(collect, 0) and len(matches) == 1, ("Ambiguous private float", pid, rect, len(matches)))
    return matches[0]


def move_private_float(user, hwnd, point):
    # SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER
    check(user.SetWindowPos(hwnd, None, *point, 0, 0, 0x0215), ("SetWindowPos", ctypes.get_last_error()))
    moved = client_bounds(user, hwnd)
    check(moved and moved[:2] == point, ("Native position did not change", point, moved))
    return moved


def off_desktop(exe, project, out, path, evidence):
    user = ctypes.WinDLL("user32", use_last_error=True)
    # Match GLFW's per-monitor-aware physical pixel coordinates on this thread.
    user.SetThreadDpiAwarenessContext.restype = ctypes.c_void_p
    previous = user.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4))
    check(previous, "Could not query the desktop in physical pixels")
    try:
        areas = monitor_work_areas(user)
        panel = CASES["A"][0]
        off_right = max(work[2] for work in areas) + 800
        off_bottom = max(work[3] for work in areas) + 600

        # Obtain a real detached tree, group ID and display record from the
        # Editor. Only the topology and coordinates are changed while offline.
        detached = evidence["detach"] = {}
        with editor(exe, project, out, "detach", detached) as send:
            check(state(send, panel) == "attached", panel)
            send("ui.detach", panel=panel)
            wait("detached script", lambda: state(send, panel) == "floating", 15)
            detached["groups"] = check_groups(send, snapshot(path))
        data = snapshot(path)
        item, = data["windows"]
        window = item["key"]
        check(item["active"] == panel and item["layout"]["root"]["panels"] == [panel]
              and not data["main"].get("floating"), item)
        check(dock(data["main"]) == evidence["A"]["layout"], data)

        def display(data):
            displays = json.loads(data["displays"])
            check(displays["version"] == 1, displays)
            memory, = [w for w in displays["windows"] if w["key"] == window]
            return displays, memory

        displays, memory = display(data)
        # Position format: device path, DPI, work xywh, normal xywh, maximized.
        monitor, dpi, _, _, width, height, *rest = memory["current"]
        check(rest[:4] == item["rect"] and not rest[4], memory)
        left = min(work[0] for work in areas) - width
        top = min(work[1] for work in areas) - height
        w, h = min(width, 800), min(height, 560)
        item["rect"] = [left + (width - w) // 2, top + (height - h) // 2, w, h]
        home = ["offline:" + monitor, dpi, left, top, width, height, *item["rect"], False]
        memory.update(screens=len(areas) + 1, home=home, current=home, user=None)
        data["displays"] = json.dumps(displays)
        path.write_text(json.dumps(data), encoding="utf-8")

        def visible():
            active = next((w for w in send("ui.windows") if w["window"] == window and w["visible"]), None)
            if not active:
                return None
            x, y, width, height = [active[k] for k in ("x", "y", "w", "h")]
            if width > 0 and height > 0 and any(l <= x and t <= y and x + width <= r and y + height <= b
                                               for l, t, r, b in areas):
                return [x, y, width, height]
            return None

        def text_panel():
            return next((n for n in send("ui.tree") if n["window"] == window and n["panel"] == panel
                         and n["kind"] == "editor" and n["value"] == panel.split(":", 1)[1]
                         and n["visible"] and n["interactive"] and n["enabled"]), None)

        def stored():
            saved = snapshot(path)
            actual, = saved["windows"]
            _, position = display(saved)
            check(actual["key"] == window and actual["layout"] == item["layout"]
                  and dock(saved["main"]) == dock(data["main"]), saved)
            check(position["home"] == home and position["screens"] == len(areas) + 1
                  and position["user"] is None, position)
            check(position["current"][6:10] == actual["rect"], (position, actual))
            return actual["rect"]

        def recovered():
            rect = visible()
            return rect if rect and stored() == rect else None

        def inspect(record, rect):
            record["control"] = wait("restored script editor", text_panel)
            record["groups"] = check_groups(send, snapshot(path))
            check(record["groups"] == detached["groups"] and state(send, panel) == "floating", record)
            hwnd = private_float(user, record["pid"], rect)
            record["dpi"] = user.GetDpiForWindow(hwnd)
            _, record["display"] = display(snapshot(path))
            current = record["display"]["current"]
            check(current[0] != home[0] and current[1] == record["dpi"] and current[6:10] == rect, record)
            return hwnd

        record = evidence["off-desktop"] = {"workAreas": areas, "requested": item["rect"], "uiScale": 1.0}
        with editor(exe, project, out, "off-desktop", record) as send:
            restored = record["startup"] = wait("recover stale saved monitor", recovered, 15)
            hwnd = inspect(record, restored)
            # Deliberately displace a live HWND on an unchanged desktop. This tests
            # lost-window recovery, not an actual hardware disconnect.
            record["displaced"] = move_private_float(user, hwnd, [off_right, off_bottom])
            repaired = record["live"] = wait("recover live window inside a work area", visible, 12)
            check(repaired != record["displaced"] and repaired[2:] == restored[2:], record)
            wait("corrected float persisted", lambda: stored() == repaired)
            check(state(send, panel) == "floating" and text_panel(), record)
        record = evidence["off-desktop-reload"] = {"uiScale": 1.5}
        with editor(exe, project, out, "off-desktop-reload", record, ui_scale=1.5) as send:
            record["reloaded"] = wait("reopen repaired window at another UI scale", recovered, 15)
            check(record["reloaded"] == repaired, record)
            inspect(record, repaired)
            # Equal editor margins let us compare logical width with the HWND
            # using the actual per-window DPI and the independent UI scale.
            for case, rect in (("off-desktop", restored), ("off-desktop-reload", repaired)):
                sample = evidence[case]
                x, _, width, _ = sample["control"]["rect"]
                scale = sample["uiScale"] * sample["dpi"] / 96
                check(abs((2 * x + width) * scale - rect[2]) < 1, (case, width, rect))
        check(stored() == repaired, "Recovery changed dock layout or position")
    finally:
        user.SetThreadDpiAwarenessContext(ctypes.c_void_p(previous))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    build, out = args.build.resolve(), args.out.resolve()
    cache = (build / "CMakeCache.txt").read_text("utf-8").splitlines()
    check(os.name == "nt" and any(line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL=")
          and Path(line.split("=", 1)[1]) == ROOT for line in cache), "Use this checkout's Windows Editor build")
    check((ROOT / "build").resolve() == ROOT / "build" and ROOT / "build" in out.parents,
          "Use a fresh --out under this checkout's build directory to exclude recent-project writes")
    checkout_state()
    out.mkdir(parents=True, exist_ok=False)
    for subdir in ("AppData/Local", "AppData/Roaming", "Temp"):
        (out / "profile" / subdir).mkdir(parents=True)
    store = out / "profile/AppData/Local/WorldEngine/Editor/workspaces"
    exe = stage(build, out, "Editor")
    projects = {key: project_copy(out / key) for key in CASES}
    check(len({(p / "project.we.yaml").read_bytes() for p in projects.values()}) == 1, projects)
    documents = {p / "assets" / CASES[k][0].split(":", 1)[1] for k, p in projects.items()}
    protected = {p: p.read_bytes() for p in documents}
    evidence, paths, previous = {}, {}, {}
    try:
        for case in ("A", "B", "A-restart", "B-restart"):
            key = case[0]
            record = evidence[case] = {}
            with editor(exe, projects[key], out, case, record) as send:
                if case == key:
                    paths[key] = prepare(send, store, key, set(paths.values()), record)
                    custom = evidence["A"]["customViewport"]
                    check(all(abs(x - y) <= 2 for x, y in zip(custom, record["presetViewport"])), record)
                else:
                    original = evidence[key]
                    check(dock(send("ui.layout.get")) == original["layout"], case)
                    record["groups"] = check_groups(send, snapshot(paths[key]))
                    check(record["groups"] == original["groups"], record)
                    wait("document restored before activation", lambda: state(send, CASES[key][0]) == "attached")
                    record["document"] = document(send, key)
                    record.update(viewport=viewport(send), browser=browser(send, key, False))
                    check(all(abs(x - y) <= 2 for x, y in zip(original["viewport"], record["viewport"])), record)
            check_disk(paths[key], key, evidence[key])
            check(set((store / "projects").glob("*/layout.json.v4")) == set(paths.values()), paths)
            for legacy in ("layout.json", "layout.json.v3"):
                check(not list((store / "projects").glob("*/" + legacy)), "Unexpected write to " + legacy)
            check(all(p.read_bytes() == data for p, data in protected.items()), "Unexpected change outside active project")
            if case == "A":
                preset = store / "personal" / ("preset-" + PRESET + ".json")
                protected[preset] = preset.read_bytes()
            for p, data in previous.items():
                if p.parent != paths[key].parent:
                    check(p.read_bytes() == data, ("Other project changed", p))
            for p in (paths[key], paths[key].with_name("browser.json")):
                previous[p] = p.read_bytes()
        check(preset_dock(evidence["A"]["layout"]) != preset_dock(evidence["B"]["layout"]),
              "Projects have identical layouts")
        off_desktop(exe, projects["A"], out, paths["A"], evidence)
        check(paths["B"].read_bytes() == previous[paths["B"]], "Recovery changed the other project")
        check(all(p.read_bytes() == data for p, data in protected.items()), "Recovery changed a protected asset")
    finally:
        (out / "workspaces.json").write_text(json.dumps(evidence, indent=2, ensure_ascii=False), encoding="utf-8")
    print("PASS: personal workspaces, project isolation, off-desktop startup, live recovery and scaled reload")


if __name__ == "__main__":
    main()
