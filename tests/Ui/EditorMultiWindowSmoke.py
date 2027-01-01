"""Native workspace lifecycle, presentation, editing and independent restarts on Windows.

python -B tests/Ui/EditorMultiWindowSmoke.py --build build/x64-Release --config Release \
    --backend opengl --out build/multi-window-gl
Repeat with --backend vulkan --validate-vulkan and another empty output directory.
Optionally use --legacy-layout to replay a v2 snapshot with Chrome and Gold detached.
Use --legacy-session for a real v3 snapshot of the closed-main multi-window run.
"""
import argparse
from contextlib import contextmanager
import ctypes as ct
from ctypes import wintypes as wt
import datetime
import hashlib
import json
import msvcrt
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import time
import traceback

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, wait, widget
from EditorImeSmoke import private_desktop, Startup, Process, user, kernel
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import CHROME, GOLD, SLIDER, at, button, click, lookup, target, ui_node
from EditorWindowLifecycleSmoke import state, top_pages
from EditorWorkspaceSmoke import checkout_state, monitor_work_areas
from GameUiSmoke import ROOT, project_copy
from MaterialFloatingSmoke import visible, wait_frames
from MaterialPreviewSmoke import model_cases


PANEL = "material:" + CHROME
OTHER = "material:" + GOLD
SOURCE = "material.preview.source"
SURFACE = "viewport.surface"
LINK = "viewport.selection.link"
COMMON = ("source", "compare", "display", "lighting", "background", "frame")
READ = {"state.dump", "ui.tree", "ui.windows", "ui.layout.get", "material.get", "scene.list"}
BINARIES = ("Editor.exe", "WorldRuntime.dll", "bin/Game.dll")


def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def loaded_modules(process, folder):
    expected = {folder / name for name in BINARIES}
    names = {path.name.lower() for path in expected}
    modules = (wt.HMODULE * 1024)()
    required = wt.DWORD()
    check(kernel.K32EnumProcessModules(process, modules, ct.sizeof(modules), ct.byref(required))
          and required.value <= ct.sizeof(modules), "enumerate private editor modules")
    buffer = ct.create_unicode_buffer(32768)
    found = []
    for handle in modules[:required.value // ct.sizeof(wt.HMODULE)]:
        if kernel.K32GetModuleFileNameExW(process, wt.HMODULE(handle), buffer, len(buffer)):
            path = Path(buffer.value)
            if path.name.lower() in names:
                found.append(path)
    check(set(found) == expected, ("unexpected loaded modules", expected, found))
    return [str(path) for path in found]


def checked_window(handle, pid):
    hwnd, owner = wt.HWND(handle), wt.DWORD()
    check(user.GetWindowThreadProcessId(hwnd, ct.byref(owner)) and owner.value == pid, (handle, pid, owner.value))
    return hwnd


def focus(handle, pid):
    """Activate only this editor on its private desktop, never the input desktop."""
    class GuiThreadInfo(ct.Structure):
        _fields_ = [("size", wt.DWORD), ("flags", wt.DWORD)] + [
            (name, wt.HWND) for name in ("active", "focus", "capture", "menu", "move", "caret")
        ] + [("rect", wt.RECT)]

    info = GuiThreadInfo(size=ct.sizeof(GuiThreadInfo))
    hwnd = checked_window(handle, pid)
    tid, own = user.GetWindowThreadProcessId(hwnd, None), kernel.GetCurrentThreadId()
    msg = wt.MSG()
    user.PeekMessageW(ct.byref(msg), None, 0, 0, 0)
    check(user.AttachThreadInput(own, tid, True), "AttachThreadInput")
    try:
        check(user.SetWindowPos(hwnd, None, 0, 0, 0, 0, 0x0003), "activate private window")
        user.SetActiveWindow(hwnd)
        user.SetFocus(hwnd)
    finally:
        check(user.AttachThreadInput(own, tid, False), "detach private input")
    wait("native activation", lambda: user.GetGUIThreadInfo(tid, ct.byref(info))
         and handle == info.active == info.focus)
    return dict(requested=handle, active=info.active, focus=info.focus)


@contextmanager
def editor(exe, project, out, desktop, rec, args, run, *, ui_scale=1):
    """Keep the same private profile, asset files and layout for every new process."""
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    profile = out / "profile"
    for path in ("AppData/Local", "AppData/Roaming", "Temp"):
        (profile / path).mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(USERPROFILE=str(profile), HOME=str(profile), HOMEDRIVE=profile.drive,
               HOMEPATH=str(profile)[len(profile.drive):], APPDATA=str(profile / "AppData/Roaming"),
               LOCALAPPDATA=str(profile / "AppData/Local"), TEMP=str(profile / "Temp"), TMP=str(profile / "Temp"),
               WLD_PROJECT_DIR=str(project), WLD_WINDOW_SIZE=f"{args.width}x{args.height}", WLD_UI_SCALE=str(ui_scale),
               WLD_WUI_LAYOUT_PATH=str(out / "layout.json"), WLD_RESTORE_WINDOWS="layout",
               WLD_MCP_AUTO_LAUNCH="0", WLD_LANG=args.lang, WLD_TRACE_UI="1")
    if args.validate_vulkan:
        env["WLD_VULKAN_VALIDATION"] = "1"
    block = ct.create_unicode_buffer("".join(f"{k}={v}\0" for k, v in sorted(env.items(), key=lambda p: p[0].upper())))
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    command = subprocess.list2cmdline([str(exe), "--project", str(project), "-scene", str(scene), f"--ai-control={port}"])
    log = out / (run + ".log")
    rec.update(command=command, desktop=desktop, port=port, started=datetime.datetime.now().astimezone().isoformat(),
               log=str(log), inputs=[])
    proc = Process()
    with log.open("wb") as stream, open(os.devnull, "rb") as devnull:
        stdin, stdout = (msvcrt.get_osfhandle(f.fileno()) for f in (devnull, stream))
        for handle in (stdin, stdout):
            os.set_handle_inheritable(handle, True)
        startup = Startup(cb=ct.sizeof(Startup), desktop=desktop, flags=subprocess.STARTF_USESTDHANDLES,
                          stdin=stdin, stdout=stdout, stderr=stdout)
        if not kernel.CreateProcessW(str(exe), ct.create_unicode_buffer(command), None, None, True,
                                     subprocess.CREATE_NO_WINDOW | 0x400, block, str(exe.parent),
                                     ct.byref(startup), ct.byref(proc)):
            raise ct.WinError(ct.get_last_error())
    kernel.CloseHandle(wt.HANDLE(proc.thread))
    process = wt.HANDLE(proc.process)
    rec["pid"] = proc.pid
    print(run, proc.pid, command, log, flush=True)
    seq = 0

    def alive():
        return kernel.WaitForSingleObject(process, 0) == 258

    def send(cmd, *, reject=False, **params):
        nonlocal seq
        check(alive(), ("editor exited", log))
        seq += 1
        request = dict(seq=seq, cmd=cmd, **{k: str(v) for k, v in params.items()})
        with socket.create_connection(("127.0.0.1", port), timeout=15) as link:
            link.sendall((json.dumps(request) + "\n").encode())
            with link.makefile("rb") as reader:
                reply = json.loads(reader.readline(16 * 1024 * 1024))
        if cmd not in READ:
            rec["inputs"].append(dict(request=request, reply=reply))
        check(reply["seq"] == seq and reply["ok"] == (not reject), (cmd, reply))
        if reject:
            return
        value = reply.get("result")
        return loaded(value) if cmd in READ else value

    def ready():
        check(alive(), log)
        return f"control channel listening on 127.0.0.1:{port}" in log.read_text("utf-8", errors="replace")

    listening = False
    try:
        listening = wait("private control channel", ready, 150)
        wait("editor ready", lambda: send("ui.tree"), 45)
        snapshot = send("state.dump")
        check(Path(snapshot["scene"]) == scene and snapshot["entities"], snapshot["scene"])
        rec["sceneEntities"] = len(snapshot["entities"])
        rec["loaded"] = loaded_modules(process, exe.parent)
        try:
            yield send
        except Exception:
            rec["failure"] = traceback.format_exc()
            if alive():
                for cmd in ("ui.tree", "ui.windows"):
                    try:
                        write(out / f"{run}-failure-{cmd}.json", send(cmd))
                    except Exception:
                        break
            raise
    finally:
        try:
            if listening and alive():
                try:
                    send("quit")
                except (OSError, ValueError, AssertionError):
                    # A crash can close the control channel before Win32 signals
                    # the process handle. Recover its actual exit status below.
                    rec["quitError"] = traceback.format_exc()
                check(kernel.WaitForSingleObject(process, 25000) == 0, "private editor failed to quit")
            code = wt.DWORD()
            check(kernel.GetExitCodeProcess(process, ct.byref(code)), log)
            rec["exitCode"] = code.value
            check(code.value == 0, (log, code.value))
        finally:
            if alive():
                rec["cleanup"] = "terminated this test's private process after shutdown failed"
                kernel.TerminateProcess(process, 1)
                kernel.WaitForSingleObject(process, 5000)
            kernel.CloseHandle(process)
            text = log.read_text("utf-8", errors="replace")
            rec["backend"] = re.findall(r"RHI backend initialized: (\w+)", text)
            rec["validation"] = "Validation layers enabled (VK_LAYER_KHRONOS_validation)" in text
            rec["diagnostics"] = re.findall(
                r".*(?:VUID-|VK_ERROR_DEVICE_LOST|Validation Error:|GL_INVALID_(?:OPERATION|ENUM|VALUE)|"
                r"device lost in |frame failed for |Failed to save WUI layout|Workspace recovery:).*", text, re.I)[:25]
    check(rec["backend"] == [args.backend] and not rec["diagnostics"], (log, rec["backend"], rec["diagnostics"]))
    check(not args.validate_vulkan or rec["validation"], "Vulkan validation was requested but not active")


def windows(send):
    rows = [row for row in send("ui.windows") if row["visible"]]
    result = {row["window"]: row for row in rows}
    check(len(result) == len(rows), ("duplicate live window key", rows))
    return result


def snapshot(out):
    data = json.loads((out / "layout.json.v4").read_text("utf-8"))
    check(data["version"] == 4, data)
    return data


def groups(data):
    """Map each view to one window and either a dock group or its top strip."""
    result = {}
    owners = set()

    def visit(key, node):
        if node["type"] == "split":
            check(len(node["children"]) >= 2, node)
            for child in node["children"]:
                visit(key, child)
            return
        group = node["group_id"]
        check(node["type"] == "tabs" and group and group not in owners
              and 0 <= node["active"] < len(node["panels"]), (key, node))
        owners.add(group)
        for panel in node["panels"]:
            check(panel not in result, ("duplicate panel", panel))
            result[panel] = (key, group)

    def collect(key, layout):
        top = top_pages(layout, key)
        root = layout["root"]
        if root["type"] == "tabs" and not root["panels"]:
            check(top, ("empty workspace", key))
        else:
            visit(key, root)
        for panel in top:
            check(panel not in result, ("duplicate top page", key, panel))
            result[panel] = (key, "top:" + key)

    if not data["main_closed"]:
        collect("main", data["main"])
    for window in data["windows"]:
        collect(window["key"], window["layout"])
    return result


def capture(send, panel, out, label, rec, key=SOURCE):
    node = wait_frames(send, panel, key)
    path = out / "host" / (label + ".ppm")
    check(not path.exists(), path)
    if node["window"] == "main":
        send("capture.screen", path=path.as_posix())
    else:
        send("capture.float", panel=panel, path=path.as_posix())
    image = wait("presented " + label, lambda: ppm(path), 30)
    w, h, rgb = image
    check(max(rgb) != min(rgb), ("flat capture", label))
    tree = send("ui.tree")
    write(out / (label + "-tree.json"), tree)
    rec.setdefault("captures", {})[label] = dict(window=node["window"], panel=panel, frame=node["frame"],
                                                 size=[w, h], sha256=hashlib.sha256(rgb).hexdigest())
    print(label, node["window"], w, h, flush=True)
    return image


def values(send, panels, expected, dirty):
    def check_values():
        tree = send("ui.tree")
        fields = [n for n in tree if n["panel"] in panels and n["visible"] and int(n["id"]) == widget(SLIDER)]
        if {n["panel"] for n in fields} != set(panels):
            return
        check(len(fields) == len(panels), fields)
        draft = send("material.get", path=CHROME, source="draft")
        if draft["dirty"] == dirty and abs(draft["metallic"] - expected) < .0011 and all(
                abs(float(n["value"]) - expected) < .0051 for n in fields):
            return dict(draft=draft, fields=fields)
    return wait(f"metallic {expected} on {panels}, dirty={dirty}", check_values, 20)


def drag(send, panel):
    node = ui_node(send, panel, SLIDER)
    original = send("material.get", path=CHROME, source="draft")["metallic"]
    button(send, "press", at(node, .20))
    button(send, "move", at(node, .34))
    button(send, "release", at(node, .34))
    return wait("slider changed draft", lambda: v if 0 < (v := send(
        "material.get", path=CHROME, source="draft")["metallic"]) < original else None)


def selectors(send, out, project, rec, args):
    def toolbar(label):
        send("ui.mouse.move", window="main", button="left", x=2, y=2)
        image = capture(send, PANEL, out, label, rec)
        check(image[:2] == (args.width, args.height), ("unexpected window size", image[:2]))
        nodes = {key: ui_node(send, PANEL, "material.preview." + key) for key in COMMON}
        check(nodes["source"]["rect"][2:] == [176, 24], nodes["source"])
        for left, right in zip(COMMON, COMMON[1:]):
            x, y, w, h = nodes[left]["rect"]
            nx, ny, nw, nh = nodes[right]["rect"]
            check(x + w <= nx and y == ny and h == nh and nw > 0, (nodes[left], nodes[right]))
        rec[label] = nodes
        return nodes

    send("asset.open_material", path=CHROME)
    send("ui.attach", panel=PANEL)
    wait("attached material", lambda: state(send, PANEL) == "attached", 20)
    sphere = toolbar("01-sphere")
    entity, path, mesh, *_ = next(model_cases(project))
    rec["model"] = dict(entity=entity, path=path, sha256=digest(mesh))
    click(send, sphere["source"])
    search = wait("model search field", lambda: next((n for n in send("ui.tree") if n["panel"] == PANEL
                  and n["visible"] and int(n["id"]) == (widget(SOURCE) ^ 0x5A19)), None))
    send("ui.type", **target(search), text=Path(path).name)
    option = wait("real project model " + path, lambda: next((n for n in send("ui.tree") if n["panel"] == PANEL
                  and n["visible"] and n["kind"] == "combo-option" and n["label"] == path), None), 25)
    rec["model"]["option"] = option
    click(send, option)
    wait("mesh loaded", lambda: (n := lookup(send, PANEL, "material.preview.model"))
         and path in n["value"] and "complete=1" in n["value"], 35)
    model = toolbar("02-model")
    rec["toolbarDeltaX"] = {k: model[k]["rect"][0] - sphere[k]["rect"][0] for k in COMMON}
    check(all(sphere[k]["rect"] == model[k]["rect"] for k in COMMON), rec["toolbarDeltaX"])


def lifecycle(send, desktop, project, out, rec, args):
    pid = rec["pid"]

    def native(count):
        return wait(f"{count} native windows", lambda: ws if len(ws := visible(desktop, pid)) == count else None, 20)

    initial, = native(1)
    hwnd = initial["hwnd"]
    main = checked_window(hwnd, pid)
    rec.update(initial=initial, workAreas=monitor_work_areas(user), dpi=user.GetDpiForWindow(main))
    rect = wt.RECT()
    check(user.GetClientRect(main, ct.byref(rect)), "private client")
    if (rect.right, rect.bottom) != (args.width, args.height):
        check(user.SetWindowPos(main, None, 0, 0, args.width, args.height, 0x0016), "restore requested client size")
        wait("requested native size", lambda: user.GetClientRect(main, ct.byref(rect))
             and (rect.right, rect.bottom) == (args.width, args.height))
    write(out / "initial-layout.json", send("ui.layout.get"))
    original = project / "assets" / CHROME
    before = digest(original)
    identity = re.search(r"(?m)^AssetId:\s*(0x[0-9a-fA-F]+)", original.read_text("utf-8"))[1]
    selectors(send, out, project, rec, args)
    baseline = send("material.get", path=CHROME, source="draft")["metallic"]
    changed = drag(send, PANEL)
    rec["dirty"] = values(send, [PANEL], changed, True)
    send("ui.detach", panel=PANEL)
    send("ui.resize", panel=PANEL, width=1280, height=800)
    send("ui.activate", panel="view")
    wait_frames(send, "view", SURFACE)
    first, = [w["hwnd"] for w in native(2) if w["hwnd"] != hwnd]
    send("ui.detach", panel=OTHER)
    wait_frames(send, OTHER, SOURCE)
    second, = [w["hwnd"] for w in native(3) if w["hwnd"] not in (hwnd, first)]
    rec["focus"] = [focus(handle, pid) for handle in (first, hwnd, second, first)]
    send("asset.open_material", path=CHROME)
    check(state(send, PANEL) == "floating", "ordinary reopen moved the edited document")
    rec["reopened"] = values(send, [PANEL], changed, True)
    capture(send, PANEL, out, "03-reopened", rec)
    send("ui.attach", panel=PANEL)
    check(second in [w["hwnd"] for w in native(2)], "reattaching Chrome lost the Gold window")
    wait("reattached Chrome", lambda: (n := lookup(send, PANEL, SLIDER)) and n["window"] == "main")
    click(send, ui_node(send, PANEL, "material.undo"))
    rec["undo"] = values(send, [PANEL], baseline, False)
    send("ui.detach", panel=PANEL)
    send("ui.activate", panel="view")
    native(3)
    owner = wait_frames(send, PANEL, SOURCE)["window"]
    other = wait_frames(send, OTHER, SOURCE)["window"]
    check(owner != other and set(windows(send)) == {"main", owner, other}, (owner, other))

    def frames():
        tree = send("ui.tree")
        # The top strip in main has an attach-tag with the document's
        # panel ID. Each window has its own clock, so never mix those tags
        # with controls presented by the actual document window.
        result = {}
        for panel, window, key in ((PANEL, owner, SOURCE), (OTHER, other, SOURCE), ("view", "main", SURFACE)):
            hits = [n["frame"] for n in tree if n["window"] == window and n["panel"] == panel
                    and n["visible"] and int(n["id"]) == widget(key)]
            check(len(hits) <= 1, (window, panel, key, hits))
            result[panel] = hits[0] if hits else -1
        return result

    mini = rec["minimize"] = dict(start=frames())
    time.sleep(.84)
    mini["end"] = frames()
    check(all(mini["end"][p] > mini["start"][p] >= 0 for p in mini["start"]), mini)
    check(user.ShowWindowAsync(main, 6), "SW_MINIMIZE")
    try:
        wait("native minimize", lambda: user.IsIconic(main))
        time.sleep(.2)
        start = time.monotonic()
        send("ui.activate", panel=OTHER)
        mini["minimizedStart"] = frames()
        mini["responseSeconds"] = time.monotonic() - start
        time.sleep(.84)
        mini["minimizedEnd"] = frames()
        check(all(mini["minimizedEnd"][p] > mini["minimizedStart"][p] >= 0 for p in (PANEL, OTHER)), mini)
        capture(send, OTHER, out, "04-first-minimized", rec)
        check(user.IsIconic(main), "control or capture unexpectedly restored main")
        # With no presentable surface we cannot depend on an AI request being
        # serviced. Drive both the minimize and the recovery through Win32.
        auxiliary = [checked_window(w["hwnd"], pid) for w in native(3) if w["hwnd"] != hwnd]
        try:
            for handle in auxiliary:
                check(user.ShowWindowAsync(handle, 6), "minimize additional workspace")
            wait("all windows minimized", lambda: all(user.IsIconic(h) for h in [main, *auxiliary]))
            mini["allMinimized"] = True
        finally:
            for handle in auxiliary:
                check(user.ShowWindowAsync(handle, 9), "restore additional workspace")
        wait("auxiliary windows restored", lambda: all(not user.IsIconic(h) for h in auxiliary))
        wait_frames(send, OTHER, SOURCE)
        check(user.IsIconic(main), "restoring auxiliary windows also restored main")
    finally:
        if user.IsIconic(main):
            check(user.ShowWindowAsync(main, 9), "SW_RESTORE")
    wait("main restored", lambda: not user.IsIconic(main))
    wait_frames(send, "view", SURFACE)

    clone = send("ui.workspace", op="view-window", panel=PANEL)
    check(re.fullmatch(r"docview#\d+", clone), clone)
    send("ui.resize", panel=clone, width=1280, height=800)
    native(4)
    clone_key = wait_frames(send, clone, SLIDER)["window"]
    check(clone_key == "float:" + clone, clone_key)
    send("ui.activate", panel=PANEL)
    shared = drag(send, PANEL)
    rec["both"] = values(send, [PANEL, clone], shared, True)
    send("ui.activate", panel=clone)
    click(send, ui_node(send, clone, "material.undo"))
    rec["sharedUndo"] = values(send, [PANEL, clone], baseline, False)
    click(send, ui_node(send, clone, "material.redo"))
    rec["sharedRedo"] = values(send, [PANEL, clone], shared, True)
    # Use the built-in sphere for the color probe. The real project weapon
    # selected earlier is thin and may not cover the center of the preview.
    # Changing just this view must leave its sibling's weapon untouched.
    click(send, ui_node(send, clone, SOURCE))
    primitive = wait("primitive preview option", lambda: next((n for n in send("ui.tree")
                     if n["panel"] == clone and n["visible"] and n["kind"] == "combo-option"
                     and not n["label"].lower().endswith(".wmodel")), None))
    click(send, primitive)
    sphere = rec["01-sphere"]["source"]["value"]
    wait("independent primitive preview", lambda: ui_node(send, clone, SOURCE)["value"] == sphere)
    rec["previewSources"] = [ui_node(send, panel, SOURCE) for panel in (PANEL, clone)]
    check(rec["previewSources"][0]["value"] == rec["model"]["path"], rec["previewSources"])
    check(digest(original) == before, "unsaved changes escaped the draft")
    check(user.PostMessageW(checked_window(hwnd, pid), 0x0010, 0, 0), "WM_CLOSE")
    wait("initial workspace retired", lambda: set(windows(send)) == {owner, other, clone_key}, 20)
    rec["afterFirstClose"] = dict(native=native(3), windows=windows(send))
    check(not user.IsWindowVisible(main), "first HWND still visible")
    send("ui.mouse.press", window="main", button="left", x=1, y=1, reject=True)
    send("ui.activate", panel=clone)
    wait_frames(send, clone, SOURCE)
    rec["afterFirstClose"]["both"] = values(send, [PANEL, clone], shared, True)
    send("ui.workspace", op="close", panel=PANEL)
    wait("remaining view owns the unsaved draft", lambda: set(windows(send)) == {other, clone_key})
    native(2)
    send("ui.workspace", op="close-window", panel=owner, reject=True)
    rec["remaining"] = values(send, [clone], shared, True)
    send("ui.activate", panel=clone)
    preview = wait_frames(send, clone, "material.preview")
    x, y, w, h = preview["rect"]
    sample = (x + w * .4, y + h * .4, w * .2, h * .2)
    old = crop(capture(send, clone, out, "05-before-edit", rec), sample)
    new_value = round(shared * .5, 3)
    send("material.set", source="draft", path=CHROME, metallic=new_value, baseColor="0.9,0.07,0.04,1")
    rec["reverse"] = values(send, [clone], new_value, True)
    wait_frames(send, clone, "material.preview", 12)
    new = crop(capture(send, clone, out, "06-after-edit", rec), sample)
    different = pixel_changes(old, new)
    total = len(old) * len(old[0]) // 3
    rec["previewPixels"] = dict(changed=different, total=total, rect=sample)
    check(different > .05 * total, ("stale presented material", rec["previewPixels"]))
    check(digest(original) == before, "disk changed before Save")
    click(send, ui_node(send, clone, "material.save"))
    wait("saved file", lambda: digest(original) != before)
    rec["saved"] = values(send, [clone], new_value, False)
    rec["savedHash"] = digest(original)
    saved = original.read_text("utf-8")
    check(re.search(r"(?m)^FormatVersion:\s*\d+", saved) and
          re.search(r"(?m)^AssetId:\s*(0x[0-9a-fA-F]+)", saved)[1] == identity, "material identity changed")
    rec["materialId"] = identity
    return clone, clone_key, other


def pick(send, panel, rec, image, out):
    """Match a real viewport click to the renderer's integer attachment and the selected scene entity."""
    log = Path(rec["log"])
    x, y, w, h = wait_frames(send, panel, SURFACE)["rect"]
    key = ui_node(send, panel, SURFACE)["window"]
    send("viewport.set_gizmo_op", op="none")
    # The default perspective looks along the floor. Its horizon has empty
    # ID texels as well as an octree pick proxy. Choose an interior texel of
    # the red door in the actual presented image, away from the yellow pawn
    # occluding its center, and verify against the serialized scene entity.
    source = out / "project/assets/levels/ScriptingShowcase/entities/995000000000000004.entity"
    gate = source.read_text("utf-8-sig")
    name = re.search(r"(?m)^    Tag: (.+)$", gate)[1].strip().strip('"')
    color = json.loads(re.search(r"(?m)^    Color: (\[[^\n]+\])", gate)[1])
    check(color[0] > color[1] > color[2] and "World::MeshRendererComponent:" in gate, source)
    width, height, rgb = image
    check(0 <= x < x + w <= width and 0 <= y < y + h <= height, (x, y, w, h, width, height))
    spans = []
    for py in range(round(y + h * .3), round(y + h * .5)):
        start = None
        for px in range(round(x + w * .3), round(x + w * .7)):
            offset = 3 * (py * width + px)
            r, g, b = rgb[offset:offset+3]
            if r > 1.2 * g and g > b:
                if start is None:
                    start = px
            elif start is not None:
                if px - start > w * .02:
                    spans.append((start, px, py))
                start = None
    check(spans, ("no visible door surface", source))
    rec["pickSource"] = dict(path=str(source), name=name, color=color, spans=len(spans))
    for left, right, row in (spans[len(spans) * i // 4] for i in (2, 1, 3)):
        point = (key, (left + right) // 2, row)
        offset = log.stat().st_size
        button(send, "move", point)
        button(send, "press", point)
        button(send, "release", point)

        def readback():
            with log.open("rb") as stream:
                stream.seek(offset)
                text = stream.read().decode("utf-8", errors="replace")
            clicks = re.findall(r"\[ui\] viewport click .*? -> handle=(\d+) valid=(\d+)", text)
            if not clicks:
                return
            ids = re.findall(r"\[pick\] readback (\d+x\d+) at\((\d+),(\d+)\) id=(-?\d+)", text)
            check(len(clicks) == len(ids) == 1, (clicks, ids))
            return clicks[0], ids[0]

        (handle, valid), (size, px, py, gpu) = wait("private viewport GPU pick", readback, 10)
        selected = [e for e in send("scene.list") if e["selected"]]
        rec.setdefault("picks", []).append(dict(point=point, size=size, texel=[px, py], gpu=gpu, selected=selected))
        check([int(e["handle"]) for e in selected] == ([int(handle)] if valid == "1" else []), rec["picks"])
        # A ray through an empty texel may still hit an editor gizmo or a
        # proxy in the scene octree. It does not count as the GPU pick.
        if int(gpu) >= 0:
            check(valid == "1" and int(gpu) == int(handle) and selected[0]["name"] == name, rec["picks"])
            return True
    return False


def workspace(send, out, rec, clone, clone_key, gold_key):
    def op(action, panel="", dest=""):
        return send("ui.workspace", op=action, panel=panel, target=dest)

    left = op("new-window")
    check(re.fullmatch(r"view#\d+", left), left)
    key = "float:" + left
    send("ui.resize", panel=left, width=1760, height=960)
    check(wait_frames(send, left, SURFACE)["window"] == key, key)
    generation = windows(send)[key]["generation"]
    check(generation > 0, generation)
    image = capture(send, left, out, "06-pick-view", rec, SURFACE)
    rec["gpuPick"] = pick(send, left, rec, image, out)
    right = op("view-right", left)
    a, b = [wait_frames(send, p, SURFACE) for p in (left, right)]
    check(a["window"] == b["window"] == key and a["rect"][0] + a["rect"][2] <= b["rect"][0], (a, b))
    rec["split"] = [a, b]
    capture(send, right, out, "07-viewports", rec, SURFACE)
    linked = ui_node(send, left, LINK)["label"]
    check(linked == ui_node(send, right, LINK)["label"], "viewports not linked by default")
    click(send, ui_node(send, right, LINK))
    wait("right selection unlinked", lambda: ui_node(send, right, LINK)["label"] != linked)
    rec["linkState"] = [ui_node(send, p, LINK) for p in (left, right)]
    check(rec["linkState"][0]["label"] == linked, "selection link leaked to sibling")
    click(send, ui_node(send, right, LINK))
    wait("right selection rejoined", lambda: ui_node(send, right, LINK)["label"] == linked)
    extras = [op("view-right", panel) for panel in (left, right)]
    rec["fourViews"] = [wait_frames(send, panel, SURFACE) for panel in (left, right, *extras)]
    check(len({tuple(n["rect"]) for n in rec["fourViews"]}) == 4, rec["fourViews"])
    capture(send, left, out, "08-four-views", rec, SURFACE)
    for panel in extras:
        op("close", panel)

    browser = op("tool", "content_browser", right)
    peer = op("new-view", browser, left)
    check(browser != peer and all(k.startswith("content_browser#") for k in (browser, peer)), (browser, peer))

    def field(panel, name="search"):
        return ui_node(send, panel, panel + ".browser." + name)

    def search(panel, query):
        node = field(panel)
        send("ui.type", **target(node), text=query)
        wait("search typed " + panel, lambda: field(panel)["value"] == query and field(panel)["focused"])
        send("ui.key", **target(node), key="Enter")
        wait("search committed " + panel, lambda: not field(panel)["focused"] and field(panel)["value"] == query)

    asset = "materials/glass_red.wmat"
    click(send, field(browser, "tree.materials"))
    wait("materials directory", lambda: field(browser, "crumb.1")["label"] == "materials")
    search(browser, Path(asset).stem)
    search(peer, "audio")
    rec["browserFields"] = [field(p) for p in (browser, peer)]
    check([f["value"] for f in rec["browserFields"]] == [Path(asset).stem, "audio"], rec["browserFields"])
    capture(send, browser, out, "09-browsers", rec, browser + ".browser.search")
    op("move", peer, OTHER)
    wait("browser moved to second window", lambda: field(peer)["window"] == gold_key)
    check(field(peer)["value"] == "audio", "moving a browser lost its filter")
    dest = groups(snapshot(out))[peer][1]
    op("target", browser, dest)
    check(snapshot(out)["targets"][browser] == dest, "browser destination was not saved")
    send("ui.activate", panel=browser)
    tile = field(browser, "slice." + asset)
    check(tile["value"] == asset and tile["window"] == key, tile)
    for _ in range(2):
        click(send, tile)
    document = "material:" + asset
    opened = wait_frames(send, document, SOURCE)
    check(opened["window"] == gold_key, ("browser ignored its target", opened))
    rec["openedFromBrowser"] = opened
    op("close", document)
    send("ui.activate", panel=peer)
    check(field(peer)["value"] == "audio", "neighbor browser mutated its search")
    op("close", peer)
    check(field(browser)["value"] == Path(asset).stem, "surviving browser lost its search")
    wait_frames(send, OTHER, SOURCE)
    # Merge while carrying a real document and a destination that points at its group.
    previous = groups(snapshot(out))
    op("merge", gold_key, key)
    wait("merged workspace", lambda: set(windows(send)) == {key, clone_key})
    merged = groups(snapshot(out))
    check(set(merged) == set(previous) and merged[OTHER] == (key, dest), (previous, merged))
    send("ui.workspace", op="merge", panel=gold_key, target=key, reject=True)
    op("move", left, browser)
    op("left", left, browser)
    op("close", right)
    send("ui.activate", panel=browser)
    wait_frames(send, left, SURFACE)
    wait_frames(send, browser, browser + ".browser.search")
    window = windows(send)[key]
    check(window["generation"] == generation and window["active"] == browser, window)
    capture(send, left, out, "10-merged", rec, SURFACE)
    # Retire a whole window, including its viewport, without closing the project.
    temp = op("new-window")
    temporary_key = wait_frames(send, temp, SURFACE)["window"]
    op("close-window", temporary_key)
    wait("temporary workspace retired", lambda: set(windows(send)) == {key, clone_key})
    data = snapshot(out)
    ownership = groups(data)
    check(data["main_closed"] and data["sources"].get(clone) == PANEL and data["targets"].get(browser) == dest,
          data)
    check(set(ownership) == {clone, browser, left, OTHER} and ownership[clone][0] == clone_key, ownership)
    rec.update(views=dict(clone=clone, browser=browser, viewport=left), generation=generation)
    write(out / "preserved-splits.json", data)
    top_workspace(send, out, rec, key, clone_key, asset)


def open_top_target(send, browser, asset, key):
    """Use the browser tile, not asset.open, to check its persisted destination."""
    send("ui.activate", panel=browser)
    search = browser + ".browser.search"
    field = wait_frames(send, browser, search)
    check(field["window"] != key, ("browser needs an explicit cross-window target", field))
    if field["value"] != Path(asset).stem:
        click(send, field)
        send("ui.key", **target(field), key="A", ctrl=1)
        send("ui.type", **target(field), text=Path(asset).stem)
        send("ui.key", **target(field), key="Enter")
    tile = ui_node(send, browser, browser + ".browser.slice." + asset)
    check(tile["value"] == asset, tile)
    for _ in range(2):
        click(send, tile)
    page = "material:" + asset
    node = wait_frames(send, page, SOURCE)
    window = windows(send)[key]
    check(node["window"] == key and window["active"] == page and window["top_tabs"].count(page) == 1, window)
    send("ui.workspace", op="close", panel=page)
    wait("closed routed document", lambda: page not in windows(send)[key]["top_tabs"])
    send("ui.activate", panel=browser)
    wait_frames(send, browser, search)
    return window


def top_workspace(send, out, rec, key, clone_key, asset):
    """Exercise the command path after retiring main, independently of native drag tests."""
    def op(action, panel, dest=""):
        return send("ui.workspace", op=action, panel=panel, target=dest)

    def item(data, name):
        return next(w for w in data["windows"] if w["key"] == name)

    clone, browser = rec["views"]["clone"], rec["views"]["browser"]
    materials = out / "project/assets/materials"
    before = {p.name: digest(p) for p in materials.glob("*.wmat")}
    original = snapshot(out)
    root = item(original, key)["layout"]["root"]
    check(root["type"] == "split", root)
    # A second editable view in the other window must reference the surviving
    # draft even though its original page and the initial HWND are both gone.
    sibling = op("copy-top", clone, key)
    check(re.fullmatch(r"docview#\d+", sibling) and sibling != clone, sibling)
    check(wait_frames(send, sibling, SLIDER)["window"] == key and windows(send)[key]["top_tabs"] == [sibling], sibling)
    saved = rec["saved"]["draft"]["metallic"]
    values(send, [clone, sibling], saved, False)
    slider = ui_node(send, sibling, SLIDER)
    button(send, "press", at(slider, .42))
    button(send, "move", at(slider, .58))
    button(send, "release", at(slider, .58))
    changed = wait("copy-top draft edit", lambda: v if (v := send(
        "material.get", path=CHROME, source="draft")["metallic"]) > saved else None)
    rec["topEdit"] = values(send, [clone, sibling], changed, True)
    click(send, ui_node(send, clone, "material.undo"))
    rec["topUndo"] = values(send, [clone, sibling], saved, False)
    op("top", sibling, clone_key)
    op("top", clone, clone_key)
    pure = windows(send)[clone_key]
    check(pure["top_tabs"] == [sibling, clone] and not pure["groups"] and pure["active"] == clone, pure)
    capture(send, clone, out, "11-top-only", rec)

    # Build a source with a top page, a nested row/column and one inactive
    # tab. Here 'top' targets a PAGE: it must retain its old split meaning.
    first = op("view-window", OTHER)
    # At 480x340 the inspector hides the preview behind a tab.
    send("ui.resize", panel=first, width=1640, height=960)
    source = wait_frames(send, first, SOURCE)["window"]
    second = op("view-right", first)
    inactive = op("new-view", second)
    upper = op("new-view", first)
    op("top", upper, second)
    head = op("copy-top", clone, source)
    send("ui.activate", panel=second)
    send("ui.activate", panel=upper)
    source_live = windows(send)[source]
    check([g["pages"] for g in source_live["groups"]] == [[first], [upper], [second, inactive]]
          and source_live["groups"][-1]["active"] == second and source_live["top_tabs"] == [head]
          and source_live["active"] == upper, source_live)
    # Open from a different, tool-only window. Falling back to the browser's
    # own window cannot accidentally satisfy the routing check.
    remote = op("view-window", browser)
    send("ui.resize", panel=remote, width=1000, height=720)
    remote_key = wait_frames(send, remote, remote + ".browser.search")["window"]
    check(remote != browser and not windows(send)[remote_key]["top_tabs"], remote)
    op("target", remote, source_live["groups"][-1]["id"])
    previous = snapshot(out)
    write(out / "before-merge-top.json", previous)
    source_root = item(previous, source)["layout"]["root"]
    check(source_root["direction"] == "row" and source_root["children"][1]["direction"] == "column", source_root)
    op("merge-top", source, key)
    wait("top merge retired only its source", lambda: set(windows(send)) == {key, clone_key, remote_key})
    merged = windows(send)[key]
    ordered = [head, first, upper, second, inactive]
    check(merged["top_tabs"] == ordered and merged["active"] == upper and merged["generation"] == rec["generation"],
          merged)
    check(wait_frames(send, upper, SOURCE)["window"] == key, merged)
    data = snapshot(out)
    check(set(groups(data)) == set(groups(previous)) and item(data, key)["layout"]["root"] == root, data)
    check(data["targets"][remote] == "top:" + key and data["targets"][browser] == original["targets"][browser],
          data["targets"])
    rec["mergeTop"] = dict(source=source_live, destination=merged, asset=asset, remote=remote)
    capture(send, upper, out, "12-merged-top", rec)
    # Replaying a retired source must not duplicate views or steal activation.
    send("ui.workspace", op="merge-top", panel=source, target=key, reject=True)
    compare_layout(data, snapshot(out))
    rec["routedTop"] = open_top_target(send, remote, asset, key)
    send("ui.activate", panel=browser)
    wait_frames(send, browser, browser + ".browser.search")
    # Activation alone is an in-memory change until the next layout save.
    # After proving automatic remapping, also exercise explicit strip binding.
    check(snapshot(out)["targets"][remote] == "top:" + key, remote)
    op("target", remote, "top:" + key)
    check(before == {p.name: digest(p) for p in materials.glob("*.wmat")}, "a view operation modified material assets")
    data = snapshot(out)
    rec.update(groups=groups(data), windows=windows(send))
    check(data["main_closed"] and set(rec["windows"]) == {key, clone_key, remote_key}, data)
    for name, pages in ((key, ordered), (clone_key, [sibling, clone])):
        saved_window = item(data, name)
        check(top_pages(saved_window["layout"], name) == rec["windows"][name]["top_tabs"] == pages
              and saved_window["active"] == rec["windows"][name]["active"], saved_window)
        for panel in pages:
            check(rec["groups"][panel] == (name, "top:" + name)
                  and data["sources"][panel] == (PANEL if panel in (clone, sibling, head) else OTHER), (panel, data))
    write(out / "before-quit.json", data)


def compare_layout(original, current):
    def layout(data):
        return dict(mainClosed=data["main_closed"], views=groups(data), sources=data["sources"],
                    targets=data["targets"], windows={w["key"]: (w["layout"]["root"], top_pages(w["layout"], w["key"]),
                                                               w["active"]) for w in data["windows"]})
    check(layout(original) == layout(current), ("workspace changed after restart", layout(original), layout(current)))


def restart(send, desktop, out, project, rec, first, run):
    expected = first["windows"]
    live = wait("restored window identities", lambda: w if set(w := windows(send)) == set(expected) else None, 30)
    rec["windows"] = live
    rec["native"] = wait("restored private HWNDs", lambda: native if len(
        native := visible(desktop, rec["pid"])) == len(expected) else None, 20)
    for key, window in live.items():
        check(all(window[field] == expected[key][field] for field in ("tabs", "top_tabs", "groups", "active")),
              (expected[key], window))
    clone, browser, viewport = [first["views"][key] for key in ("clone", "browser", "viewport")]
    for panel, key in ((clone, SLIDER), (browser, browser + ".browser.search"), (viewport, SURFACE), (OTHER, SOURCE)):
        node = wait_frames(send, panel, key)
        check(node["window"] == first["groups"][panel][0], (panel, node))
    saved = first["saved"]["draft"]
    rec["reloaded"] = values(send, [clone], saved["metallic"], False)
    rec["library"] = send("material.get", path=CHROME, source="library")
    for actual in (rec["reloaded"]["draft"], rec["library"]):
        for k in ("path", "albedo", "normal", "metallic", "roughness", "blendMode", "shadingModel", "doubleSided"):
            check(actual[k] == saved[k], (k, actual, saved))
        check(len(actual["baseColor"]) == 4 and all(abs(a - b) < .0001 for a, b in zip(
            actual["baseColor"], saved["baseColor"])), (actual, saved))
    check(digest(project / "assets" / CHROME) == first["savedHash"], "restart rewrote the material")
    capture(send, clone, out, run + "-material", rec)
    capture(send, viewport, out, run + "-workspace", rec, SURFACE)
    for name, window in expected.items():
        for panel in window["top_tabs"]:
            send("ui.activate", panel=panel)
            check(wait_frames(send, panel, SOURCE)["window"] == name and windows(send)[name]["active"] == panel,
                  (name, panel))
        send("ui.activate", panel=window["active"])
    route = first["mergeTop"]
    rec["routedTop"] = open_top_target(send, route["remote"], route["asset"], first["groups"][browser][0])
    send("ui.activate", panel=browser)
    wait_frames(send, browser, browser + ".browser.search")
    send("ui.mouse.press", window="main", button="left", x=1, y=1, reject=True)


def migrate_session(exe, project, out, desk, desktop, args, rec):
    source = args.legacy_session.resolve()
    data = json.loads(source.read_text("utf-8"))
    check(data["version"] == 3 and data["main_closed"] and data["targets"] and data["sources"], source)
    views = groups(data)
    clone, = [p for p, owner in data["sources"].items() if owner == PANEL]
    check(OTHER in views and clone in views and views[OTHER][0] != views[clone][0], views)
    old = out / "legacy-session"
    old.mkdir()
    legacy = old / "layout.json.v3"
    shutil.copy2(source, legacy)
    rec.update(source=str(source), hash=digest(source))
    with editor(exe, project, old, desk, rec, args, "v3-import") as send:
        for panel in (clone, OTHER):
            check(wait_frames(send, panel, SOURCE)["window"] == views[panel][0], panel)
        live = rec["windows"] = windows(send)
        check(set(live) == {w["key"] for w in data["windows"]} and "main" not in live
              and len(visible(desktop, rec["pid"])) == len(live), live)
        for browser, target_group in data["targets"].items():
            node = wait_frames(send, browser, browser + ".browser.search")
            check(node["window"] == views[browser][0] and target_group in {v[1] for v in views.values()}, node)
    check(digest(legacy) == rec["hash"] == digest(source) and not (old / "layout.json.v3.bak").exists(),
          "v3 import was overwritten")
    compare_layout(data, snapshot(old))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--build", type=Path)
    source.add_argument("--staged-host", type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), required=True)
    parser.add_argument("--validate-vulkan", action="store_true")
    parser.add_argument("--width", type=int, default=2520)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--lang", default="zh-CN")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--legacy-layout", type=Path)
    parser.add_argument("--legacy-session", type=Path)
    args = parser.parse_args()
    check(not args.validate_vulkan or args.backend == "vulkan", "--validate-vulkan requires Vulkan")
    out = args.out.resolve()
    check(ROOT / "build" in out.parents, "use a fresh output directory under build/")
    out.mkdir(parents=True, exist_ok=False)
    if args.build:
        exe = stage(args.build.resolve(), out, args.config)
    else:
        exe = out / "host/Editor.exe"
        (exe.parent / "bin").mkdir(parents=True)
        for file in BINARIES:
            shutil.copy2(args.staged_host.resolve() / file, exe.parent / file)
    project = project_copy(out)
    manifest = project / "project.we.yaml"
    text, count = re.subn(r"(?m)^renderer:.*", "renderer: " + args.backend, manifest.read_text("utf-8"))
    check(count == 1, "renderer setting")
    manifest.write_text(text, "utf-8")
    result = dict(config=args.config, backend=args.backend, language=args.lang, project=str(project),
                  binaryHashes={file: digest(exe.parent / file) for file in BINARIES}, first={})
    before = checkout_state()
    gold = digest(project / "assets" / GOLD)
    try:
        first = result["first"]
        with private_desktop() as (desk, desktop):
            with editor(exe, project, out, desk, first, args, "first") as send:
                ids = lifecycle(send, desktop, project, out, first, args)
                workspace(send, out, first, *ids)
            saved = snapshot(out)
            compare_layout(json.loads((out / "before-quit.json").read_text("utf-8")), saved)
            for run in ("restart1", "restart2"):
                rec = result[run] = {}
                write(out / (run + "-input.json"), snapshot(out))
                with editor(exe, project, out, desk, rec, args, run) as send:
                    restart(send, desktop, out, project, rec, first, run)
                compare_layout(saved, snapshot(out))
            if args.legacy_layout:
                source = args.legacy_layout.resolve()
                data = json.loads(source.read_text("utf-8"))
                check(data["version"] == 2 and {w["panel"] for w in data["floating"]} == {PANEL, OTHER}, data)
                old = out / "legacy"
                old.mkdir()
                legacy = old / "layout.json"
                shutil.copy2(source, legacy)
                rec = result["legacy"] = dict(source=str(source), hash=digest(legacy))
                with editor(exe, project, old, desk, rec, args, "migration") as send:
                    for panel in (PANEL, OTHER):
                        wait("v2 restored " + panel, lambda: state(send, panel) == "floating", 20)
                        wait_frames(send, panel, SOURCE)
                    rec["windows"] = windows(send)
                    check(len(rec["windows"]) == len(visible(desktop, rec["pid"])) == 3, rec["windows"])
                check(digest(legacy) == rec["hash"] == digest(source), "overwrote the v2 layout")
                check({PANEL, OTHER}.issubset(groups(snapshot(old))), "v2 documents missing from v4")
                check(not (old / "layout.json.v3").exists(), "unexpected v3 session write after v2 import")
            if args.legacy_session:
                result["legacySession"] = {}
                migrate_session(exe, project, out, desk, desktop, args, result["legacySession"])
        check(first["gpuPick"], ("no real GPU geometry picked in ScriptingShowcase", first["picks"]))
        check(gold == digest(project / "assets" / GOLD), "editing Chrome changed Gold")
        result["ok"] = True
    except BaseException:
        result["failure"] = traceback.format_exc()
        raise
    finally:
        result["localJsonUnchanged"] = before == checkout_state()
        write(out / "result.json", result)
        check(result["localJsonUnchanged"], "checkout-local settings changed")
    print("PASS: native multi-window editing, presentation and two independent restarts", args.backend, flush=True)


if __name__ == "__main__":
    main()
