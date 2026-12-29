"""Exercise native project, build, import and publish confirmations in disposable template copies.

python -B tests/Ui/EditorProjectSafetySmoke.py --build build/x64-Release --out build/project-safety
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import time

from AssetPreviewSmoke import ppm
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from GameUiSmoke import ROOT, project_copy


def read(path):
    return path.read_text(encoding="utf-8-sig")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def field(path, key):
    matches = re.findall(rf"(?m)^ *{key}: *([^\r\n]+)$", read(path))
    check(len(matches) == 1, (key, matches))
    return matches[0].strip('"')


def data(send, command, **kwargs):
    result = send(command, **kwargs)
    return json.loads(result) if isinstance(result, str) else result


def find(send, key):
    return next((n for n in send("ui.tree") if n["visible"] and int(n["id"]) == widget(key)), None)


def node(send, key, timeout=15, **expected):
    def match():
        item = find(send, key)
        return item if item and all(item[k] == v for k, v in expected.items()) else None
    return wait(f"{key} {expected}", match, timeout)


def click(send, key):
    item = node(send, key, enabled=True, interactive=True)
    if item["panel"] == "content_browser":
        x, y, w, h = item["hitRect"]
        check(w > 0 and h > 0, item)
        for action in ("press", "release"):
            send("ui.mouse." + action, window=item["window"], x=round(x+w/2), y=round(y+h/2), button="left")
            time.sleep(.06)
    else:
        send("ui.invoke", id=item["id"])


def close(send, key):
    click(send, key)
    wait("close " + key, lambda: not find(send, key), 15)


def replace(send, key, text):
    click(send, key)
    target = node(send, key, focused=True)
    send("ui.key", id=target["id"], key="A", ctrl=1)
    send("ui.key", id=target["id"], key="Backspace")
    wait("clear " + key, lambda: node(send, key)["value"] != target["value"])
    send("ui.type", id=target["id"], text=text)
    node(send, key, value=text)


def evidence(send, out, name, *, capture_root=None):
    capture = (capture_root or out.parent / "host") / (name + ".ppm")
    send("capture.screen", path=capture.as_posix())
    size = wait(name + " screen", lambda: ppm(capture), 25)[:2]
    payload = dict(pid=send.pid, size=size, capture=str(capture), tree=send("ui.tree"), state=data(send, "state.dump"))
    (out / (name + ".json")).write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")


def project_wizard(send, out):
    parent = out / "generated"
    parent.mkdir()
    target = parent / "Plain"
    send("project.new", name=target.name, location=parent.as_posix(), template="empty")
    node(send, "project.new.template", value="empty")
    click(send, "project.new.ok")
    node(send, "project.new.created.scene", value="scenes/Main.wlevel")
    summary = node(send, "project.new.summary")
    count = re.search(r"(\d+) files\s*/\s*(\d+) warnings", summary["label"])
    check(count, summary)
    files = [p for p in target.rglob("*") if p.is_file()]
    check(int(count[1]) == len(files), (summary, files))
    if not int(count[2]):
        click(send, "project.new.summary")
        first = node(send, "project.new.file.1")
        check((target / first["value"]).is_file(), first)
    else:
        node(send, "project.new.copy_warnings")
        node(send, "project.new.file.1", label="Warning")
    check(field(target / "project.we.yaml", "start_scene") == "scenes/Main.wlevel", target)
    check(field(target / "assets/scenes/Main.wlevel", "Id") == "Main", target)
    evidence(send, out, "new-project")
    close(send, "project.new.close")


@contextmanager
def launcher_session(exe, out, project=None, *, relaunch=False):
    """Enter the real launcher or open a project with no forced startup scene."""
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_HEADLESS="1", WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="1600x900", WLD_LANG="en-US",
               WLD_RESTORE_WINDOWS="none", WLD_MCP_AUTO_LAUNCH="0", WLD_WUI_LAYOUT_PATH=str(out / "launcher.json"))
    args = ["--launcher"] if project is None else ["--headless", "--project", str(project)]
    log = out / ("launcher.log" if project is None else "reopen.log")
    with log.open("wb") as stream:
        process = subprocess.Popen([str(exe), *args, f"--ai-control={port}"], cwd=exe.parent, env=env,
                                   stdout=stream, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        seq = 0

        def send(cmd, **kwargs):
            nonlocal seq
            seq += 1
            with socket.create_connection(("127.0.0.1", send.port), timeout=20) as connection:
                connection.sendall((json.dumps(dict(cmd=cmd, seq=seq, **kwargs)) + "\n").encode())
                with connection.makefile("rb") as reply:
                    response = json.loads(reply.readline())
            check(response["ok"] and response["seq"] == seq, response)
            value = response.get("result")
            return json.loads(value) if cmd == "ui.tree" and isinstance(value, str) else value

        send.pid = process.pid
        send.port = port
        send.process = process
        try:
            def listening():
                check(process.poll() is None, log)
                return f"control channel listening on 127.0.0.1:{port}" in log.read_text(encoding="utf-8", errors="replace")
            wait("launcher control", listening, 120)
            wait("launcher frame", lambda: send("ui.tree"), 30)
            yield send
            if not relaunch:
                send("quit")
            check(process.wait(timeout=30) == 0, log)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=15)


def create_with_conflict(send, target, original):
    """A second writer supplies an incompatible VS setting while Example is copied."""
    # Watch only our new, otherwise empty parent. No shared templates, launcher
    # binaries, or final project files are edited to simulate a warning.
    parent = target.parent
    parent.mkdir()
    incoming = parent / "incoming"
    incoming.mkdir()
    (incoming / "ProjectSettings.json").write_bytes(original)
    send("project.new", name=target.name, location=parent.as_posix(), template="example")
    node(send, "project.new.template", value="example")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.FindFirstChangeNotificationW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL, wintypes.DWORD]
    kernel.FindFirstChangeNotificationW.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.FindCloseChangeNotification.argtypes = [wintypes.HANDLE]
    event = kernel.FindFirstChangeNotificationW(str(parent), False, 2)  # FILE_NOTIFY_CHANGE_DIR_NAME
    check(event != wintypes.HANDLE(-1).value, ctypes.get_last_error())

    def place_settings():
        check(kernel.WaitForSingleObject(event, 15000) == 0, "No project staging directory")
        stage, = parent.glob(target.name + ".tmp-*")
        check(re.fullmatch(re.escape(target.name) + r"\.tmp-[a-f0-9]{8}", stage.name)
              and stage.resolve().parent == parent and not stage.is_junction() and not stage.is_symlink(), stage)
        # One rename, no overwrite. A missed notification or late insertion is
        # a test failure, never a reason to modify the published project.
        incoming.rename(stage / ".vs")
        return stage

    try:
        with ThreadPoolExecutor(max_workers=1) as pool:
            placement = pool.submit(place_settings)
            click(send, "project.new.ok")
            return placement.result(timeout=20)
    finally:
        kernel.FindCloseChangeNotification(event)


@contextmanager
def open_created_project(send, exe, port):
    """Follow the real Open Project restart, owning only this hidden process tree."""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    handle, number = wintypes.HANDLE, wintypes.DWORD
    kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    kernel.CreateJobObjectW.restype = handle
    kernel.AssignProcessToJobObject.argtypes = [handle, handle]
    kernel.QueryInformationJobObject.argtypes = [handle, ctypes.c_int, ctypes.c_void_p, number, ctypes.c_void_p]
    kernel.OpenProcess.argtypes = [number, wintypes.BOOL, number]
    kernel.OpenProcess.restype = handle
    kernel.QueryFullProcessImageNameW.argtypes = [handle, number, wintypes.LPWSTR, ctypes.POINTER(number)]
    kernel.GetExitCodeProcess.argtypes = [handle, ctypes.POINTER(number)]
    kernel.WaitForSingleObject.argtypes = [handle, number]
    kernel.TerminateJobObject.argtypes = [handle, number]
    kernel.CloseHandle.argtypes = [handle]

    class Processes(ctypes.Structure):
        _fields_ = [("assigned", number), ("listed", number), ("ids", ctypes.c_size_t * 8)]

    job = kernel.CreateJobObjectW(None, None)
    check(job, ctypes.get_last_error())
    child = None
    finished = False
    try:
        check(kernel.AssignProcessToJobObject(job, int(send.process._handle)), ctypes.get_last_error())
        click(send, "project.new.open")
        check(send.process.wait(timeout=45) == 0, "Creating editor did not close cleanly")
        members = Processes()
        check(kernel.QueryInformationJobObject(job, 3, ctypes.byref(members), ctypes.sizeof(members), None),
              ctypes.get_last_error())  # JobObjectBasicProcessIdList
        check(members.listed == 1 and members.ids[0] != send.pid, list(members.ids))
        child = kernel.OpenProcess(0x00100000 | 0x1000, False, members.ids[0])
        check(child, ctypes.get_last_error())
        name = ctypes.create_unicode_buffer(32768)
        size = number(len(name))
        check(kernel.QueryFullProcessImageNameW(child, 0, name, ctypes.byref(size))
              and Path(name.value).samefile(exe), name.value)
        send.pid, send.port = members.ids[0], port

        def started():
            check(kernel.WaitForSingleObject(child, 0) == 258, "Relaunched editor exited early")
            try:
                return data(send, "hello")["app"] == "WorldEngine.Editor"
            except ConnectionRefusedError:
                return False

        wait("restarted editor's private port", started, 120)
        yield send
        send("quit")
        code = number()
        check(kernel.WaitForSingleObject(child, 30000) == 0 and kernel.GetExitCodeProcess(child, ctypes.byref(code))
              and code.value == 0, "Relaunched editor failed to close cleanly")
        finished = True
    finally:
        if not finished:
            kernel.TerminateJobObject(job, 1)
        if child:
            kernel.CloseHandle(child)
        kernel.CloseHandle(job)


def exercise_warning(exe, out):
    out.mkdir()
    starter = project_copy(out)
    target = out / "generated/Warned"
    original = b'[{"name":"Keep my own launch settings","id":18446744073709551537}]\r\n'
    # The initial process has an explicit control port. Open Project launches
    # without that argument, so give the child a different private profile port.
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        child_port = probe.getsockname()[1]
    prefs = out / "launcher.json.workspaces/editor-prefs.json"
    prefs.parent.mkdir()
    prefs.write_text(json.dumps({"ai_control_port": child_port}), encoding="utf-8")
    with launcher_session(exe, out, starter, relaunch=True) as send:
        check(send.port != child_port, "Control ports unexpectedly coincide")
        stage = create_with_conflict(send, target, original)
        scene = "scenes/3DTest.wlevel"
        node(send, "project.new.created.scene", value=scene)
        summary = node(send, "project.new.summary")
        count = re.search(r"(\d+) files\s*/\s*(\d+) warnings", summary["label"])
        files = [p for p in target.rglob("*") if p.is_file()]
        check(count and int(count[1]) == len(files) and int(count[2]) == 1, (summary, len(files)))
        warning = node(send, "project.new.file.1", label="Warning")
        check(".vs/ProjectSettings.json" in warning["value"].replace("\\", "/")
              and "not a JSON object" in warning["value"] and warning["tooltip"] == warning["value"], warning)
        node(send, "project.new.copy_warnings", enabled=True, interactive=True)  # Never invoke the clipboard.
        for action in ("open", "launch", "explorer"):
            node(send, "project.new." + action, enabled=True, interactive=True)
        protected = target / ".vs/ProjectSettings.json"
        check(not stage.exists() and protected.read_bytes() == original, protected)
        check(field(target / "project.we.yaml", "start_scene") == scene, target)
        check(field(target / "assets" / scene, "Id") == "3DTest", target)
        check((target / ".vs/launch.vs.json").is_file(), target)
        evidence(send, out, "warning-expanded")
        click(send, "project.new.summary")
        wait("collapse warning details", lambda: not find(send, "project.new.file.1"))
        click(send, "project.new.summary")
        node(send, "project.new.file.1", label="Warning", value=warning["value"])
        result = dict(summary=summary["label"], warning=warning["value"], target=str(target),
                      conflict=str(protected), original=hashlib.sha256(original).hexdigest(), created=digest(protected),
                      creatorPid=send.pid, creatorPort=send.port, files=len(files))
        with open_created_project(send, exe, child_port) as child:
            state = data(child, "state.dump")
            check(Path(state["scene"]).samefile(target / "assets" / scene) and not state["dirty"], state)
            names = sorted(field(p, "Tag") for p in (target / "assets/levels/3DTest/entities").glob("*.entity"))
            check(names and names == sorted(e["name"] for e in state["entities"]), state)
            # Open Project changes the child working directory. Respect its
            # capture boundary instead of asking it to write into the old host.
            capture_root = target / "local"
            capture_root.mkdir(exist_ok=True)
            evidence(child, out, "warning-opened", capture_root=capture_root)
            result.update(openedScene=state["scene"], entities=len(names), openedPid=child.pid, openedPort=child.port)
        check(protected.read_bytes() == original, "Opening the new project overwrote the conflicting settings")
        result.update(reopened=digest(protected))
        (out / "warning-result.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
        check(protected.as_posix() in warning["value"].replace("\\", "/") and stage.name not in warning["value"],
              ("Warning must identify the surviving settings file, not its temporary staging path", result))
    print("PASS real project warning, preserved VS settings, expanded details, Open Project and 3DTest reload", flush=True)


def exercise_recent(exe, out):
    out.mkdir()
    store = out / "launcher.json.workspaces/projects.json"
    store.parent.mkdir()
    # The normal history service deliberately filters engine templates and
    # repository build directories. Use a real copy outside the repository.
    with tempfile.TemporaryDirectory(prefix="we-project-recent-") as temporary:
        parent = Path(temporary)
        project = parent / "Plain"
        generated = out.parent / "projects/generated/Plain"
        source = generated if generated.is_dir() else ROOT / "templates/project-empty"
        shutil.copytree(source, project, ignore=shutil.ignore_patterns("build", ".cache"))
        def hashes():
            files = [project / "project.we.yaml"] + [p for p in (project / "assets").rglob("*") if p.is_file()]
            return {p.relative_to(project).as_posix(): digest(p) for p in files}
        # The first native open regenerates the schema-derived Lua declarations.
        # Take the history baseline from a project that has actually been opened.
        pristine = hashes()
        with launcher_session(exe, out, project) as send:
            check(Path(data(send, "state.dump")["scene"]).name == "Main.wlevel", project)
        (out / "reopen.log").rename(out / "first-open.log")
        original = hashes()
        changes = {k for k in original.keys() | pristine.keys() if original.get(k) != pristine.get(k)}
        check(changes <= {"assets/scripts/intermediate/WorldEngineAPI.luau"}, changes)
        check(Path(json.loads(read(store))["recent"][0]["path"]) == project, store)
        # An invalid first entry prevents automatic relaunch even if the user's
        # normal startup preference is set to open the most recent project.
        missing = parent / "Moved"
        entries = [dict(path=str(p), name=p.name) for p in (missing, project)]
        store.write_text(json.dumps(dict(recent=entries)), encoding="utf-8")
        with launcher_session(exe, out) as send:
            row = "project.launcher.recent."
            item = node(send, row + "1", enabled=True)
            check(str(project) in item["tooltip"], item)
            node(send, row + "delete.1", enabled=True)
            evidence(send, out, "recent-before")
            close(send, row + "remove.1")
            check([Path(e["path"]) for e in json.loads(read(store))["recent"]] == [missing], store)
            check(hashes() == original, "Remove from recent changed project content")
            evidence(send, out, "recent-after")
        with launcher_session(exe, out, project) as send:
            state = data(send, "state.dump")
            check(Path(state["scene"]).name == "Main.wlevel" and not state["dirty"], state)
            names = {field(file, "Tag") for file in (project / "assets/levels/Main/entities").glob("*.entity")}
            check(names and names == {entity["name"] for entity in state["entities"]}, state)
            check(Path(json.loads(read(store))["recent"][0]["path"]) == project, store)
            evidence(send, out, "recent-reopened")
        check(hashes() == original, "Opening a removed project changed its assets")
        (out / "unchanged.json").write_text(json.dumps(original, indent=2), encoding="utf-8")
    print("PASS remove from isolated history, unchanged hashes, independent Main startup and re-registration", flush=True)


def build_entries(send, project, out):
    prefix = "modal.build_entry."
    script = project / "build.cmd"
    original = script.read_bytes()
    local = project / ".vs/launch.vs.json"
    local.parent.mkdir(exist_ok=True)
    legacy = project / "launch.vs.json"
    custom = {"name": "Local Debug", "args": ["--project", "local project"], "customId": 18446744073709551537}
    for path, name in ((legacy, "Root Debug"), (local, custom["name"])):
        path.write_text(json.dumps(dict(version="0.2.1", configurations=[dict(custom, name=name)])), encoding="utf-8")
    old_local, old_legacy = local.read_bytes(), legacy.read_bytes()
    script.unlink()

    def preview(action="generate_build_entry"):
        for key in ("menu.file", "menu.file.cat.scripting", "menu.file." + action):
            click(send, key)
        node(send, prefix + "review")

    preview("build_reload_cpp_module")
    check("build.cmd" in node(send, prefix + "warnings")["value"], "Missing build script diagnostic")
    check(".vs/launch.vs.json" in node(send, prefix + "merged")["value"], "Missing launch merge")
    evidence(send, out, "build-review")
    close(send, prefix + "cancel")
    check(not script.exists() and local.read_bytes() == old_local and legacy.read_bytes() == old_legacy, "Cancel wrote files")

    preview()
    changed = old_local + b"\r\n"
    local.write_bytes(changed)
    click(send, prefix + "safe")
    check("Changed since preview" in node(send, prefix + "error")["value"], "Missing stale review diagnostic")
    check(not script.exists() and local.read_bytes() == changed, "Stale preview was applied")
    close(send, prefix + "close")

    preview()
    click(send, prefix + "safe")
    node(send, prefix + "close")
    check(script.read_bytes() == original, "Generated script differs from the source template")
    configs = json.loads(read(local))["configurations"]
    check(custom in configs and any(c.get("projectTarget", "").startswith("ProjectRun.exe") for c in configs), configs)
    check(any(p.read_bytes() == changed for p in local.parent.glob(local.name + ".bak-*")), "No launch file backup")
    close(send, prefix + "close")

    modified = b"@rem Local build options\r\n" + original
    script.write_bytes(modified)
    preview()
    check("build.cmd" in node(send, prefix + "upgraded")["value"], "Missing script replacement warning")
    check(script.read_bytes() == modified, "Preview changed script")
    click(send, prefix + "apply")
    node(send, prefix + "close")
    check(script.read_bytes() == original and legacy.read_bytes() == old_legacy, "Wrong script or root launch contents")
    check(any(p.read_bytes() == modified for p in project.glob("build.cmd.bak-*")), "Missing requested script backup")
    evidence(send, out, "build-applied")
    close(send, prefix + "close")


def plugin_wizard(send, project, out):
    manifest = ROOT / "plugins/EOSOnline/plugin.we.yaml"
    duplicate = field(manifest, "id")
    click(send, "menu.file")
    click(send, "menu.file.new_plugin")
    target = Path(node(send, "plugin.new.location")["value"])
    check(target.parent == project / "plugins" and not target.exists(), target)
    replace(send, "plugin.new.id", duplicate)
    warning = node(send, "plugin.new.error")
    check(duplicate in warning["value"] and manifest.as_posix() in warning["value"].replace("\\", "/"), warning)
    node(send, "plugin.new.create", enabled=False)
    check(not target.exists(), "Rejected plugin wrote files")
    evidence(send, out, "duplicate-plugin")
    unique = "com.smoke.project-plugin"
    replace(send, "plugin.new.id", unique)
    click(send, "plugin.new.create")
    node(send, "plugin.new.done")
    check(field(target / "plugin.we.yaml", "id") == unique, target)
    check((target / "CMakeLists.txt").is_file() and list(target.rglob("*.cpp")), target)
    close(send, "plugin.new.close")
    return unique


def model_import(send, project, out):
    fixture = ROOT / "tests/fixtures/content/models/tests"
    models = {}
    for name in ("D5Fixture", "D5SkinFixture"):
        source = out / name / "Same.gltf"
        source.parent.mkdir()
        src = fixture / (name + ".gltf")
        shutil.copy2(src, source)
        info = data(send, "asset.import_gltf", path=source, dest="models/safety")
        logical = info["wmodel"]
        file = project / "assets" / logical
        check(logical not in models and file.is_file() and source.read_bytes() == src.read_bytes(), info)
        header = file.read_bytes()[:28]
        reference = (fixture / (name + ".wmodel")).read_bytes()[:28]
        check(header[:4] == b"WMDL" and header[20:28] == reference[20:28], (name, header, reference))
        models[logical] = dict(sha256=digest(file), geometry=struct.unpack_from("<II", header, 20))
    check(len({entry["geometry"] for entry in models.values()}) == 2, models)
    (out / "imported.json").write_text(json.dumps(models, indent=2), encoding="utf-8")
    return models


def exercise_projects(exe, out):
    out.mkdir()
    project = project_copy(out)
    with editor(exe, project, out, "projects", language="en-US") as send:
        project_wizard(send, out)
        build_entries(send, project, out)
        plugin = plugin_wizard(send, project, out)
        models = model_import(send, project, out)
    with editor(exe, project, out, "reload", language="en-US") as send:
        plugins = data(send, "plugin.list")["plugins"]
        found = next((p for p in plugins if p["id"] == plugin), None)
        check(found and Path(found["root"]).parent == project / "plugins", plugins)
        check(found["scope"] == "project" and found["state"] != "loaded" and "MyPlugin.dll" in found["loadError"], found)
        (out / "discovery.json").write_text(json.dumps(found, indent=2), encoding="utf-8")
        for logical, proof in models.items():
            check(digest(project / "assets" / logical) == proof["sha256"], logical)
            before = len(data(send, "scene.list"))
            send("asset.instance_model", path=logical)
            check(len(data(send, "scene.list")) > before, logical)
        evidence(send, out, "imported-reload")
    print("PASS project summary, build review, stale preview, backups, plugin collision and model reload", flush=True)


def exercise_assets(exe, out):
    out.mkdir()
    project = project_copy(out)
    material = "materials/pbr_gold_mirror.wmat"
    shader = "shaders/material_shader.slang"
    disk = {}
    for kind, path, temp_suffix in (("material", material, ".tmp"), ("shader", shader, ".tmp-write")):
        file = project / "assets" / path
        original = file.read_bytes()
        prefix = kind + ".new."
        with editor(exe, project, out, kind, language="en-US") as send:
            def open_existing():
                for key in ("browser.more", "browser.toolbar.menu.0", "browser.toolbar.menu.new.cat.material",
                            "browser.toolbar.menu.new.sub." + kind):
                    click(send, key)
                if node(send, prefix + "name")["value"] != file.stem:
                    replace(send, prefix + "name", file.stem)
                node(send, prefix + "preview", value=path)
                node(send, prefix + "ok", label="Overwrite")
                node(send, prefix + "keep_both", enabled=True)
                check(path in node(send, prefix + "warning")["value"], path)

            open_existing()
            evidence(send, out, "existing-" + kind)
            click(send, prefix + "name")
            send("ui.key", id=node(send, prefix + "name", focused=True)["id"], key="Enter")
            wait("Enter proposes a new path", lambda: node(send, prefix + "preview")["value"] != path)
            other = project / "assets" / node(send, prefix + "preview")["value"]
            check(other.parent == file.parent and not other.exists() and file.read_bytes() == original, path)
            close(send, prefix + "cancel")
            check(not other.exists() and file.read_bytes() == original, "Cancel changed files")

            open_existing()
            # A second writer already owns the neighbouring temporary file.
            blocked = Path(str(file) + temp_suffix)
            check(not blocked.exists(), blocked)
            blocked.write_bytes(original)
            click(send, prefix + "ok")
            wait("write conflict", lambda: temp_suffix in node(send, prefix + "warning")["value"])
            check(file.read_bytes() == original == blocked.read_bytes(), "Failed replacement touched files")
            evidence(send, out, "blocked-" + kind)
            blocked.unlink()
            close(send, prefix + "ok")
            check(file.read_bytes() != original and not blocked.exists(), file)
            if kind == "material":
                check(field(file, "AssetId").lower() == field(ROOT / "templates/project-example/assets" / path, "AssetId").lower(),
                      "Overwrite changed the material identity")
                disk[kind] = data(send, "material.get", path=path)
                check(disk[kind]["metallic"] == float(field(file, "Metallic")) != 0.96, disk[kind])
            else:
                check("Engine standard surface" in read(file) and "Surface Evaluate(MaterialInputs input)" in read(file), path)
                disk[kind] = digest(file)
    with editor(exe, project, out, "asset-reload", language="en-US") as send:
        send("asset.open_material", path=material)
        loaded = data(send, "material.get", path=material, source="draft")
        for key in ("baseColor", "metallic", "roughness", "blendMode", "doubleSided"):
            check(loaded[key] == disk["material"][key], (key, loaded))
        send("asset.open_material", path=shader)
        node(send, "material.shader.code", value=shader)
        check(digest(project / "assets" / shader) == disk["shader"], shader)
        evidence(send, out, "asset-reload")
    print("PASS material and shader Enter, cancel, failed write, explicit overwrite and independent reload", flush=True)


def reject(send, path, message):
    try:
        send("project.cook_preview", path=path)
    except AssertionError as ex:
        check(message in str(ex), ex)
        return
    raise AssertionError("Unexpectedly accepted " + str(path))


def runtime(package, scene, out):
    work = out / ("runtime-" + scene)
    work.mkdir()
    capture = work / "frame.ppm"
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_CAPTURE_PRESENT=str(capture), WLD_CAPTURE_PRESENT_FRAME="32",
               WLD_CAPTURE_PRESENT_QUIT="2", WLD_MCP_AUTO_LAUNCH="0")
    log = work / "runtime.log"
    with log.open("wb") as stream:
        run = subprocess.run([str(package / "Runtime.exe")], cwd=work, env=env, stdout=stream,
                             stderr=subprocess.STDOUT, timeout=140, creationflags=subprocess.CREATE_NO_WINDOW)
    text = log.read_text(encoding="utf-8", errors="replace")
    check(run.returncode == 0 and ppm(capture), (log, run.returncode))
    for part in ("[runtime] published project=", "Mounted package", "[runtime] packaged module=",
                 f"LevelService: level '{scene}' active"):
        check(part in text, (log, part))
    check("GameHost::LoadLevel failed" not in text, log)


def check_package(project, package, scene, module):
    logical = f"scenes/{scene}.wlevel"
    check(field(package / "project.we.yaml", "start_scene") == logical, package)
    copied = package / "bin/Game.dll"
    check(digest(module) == digest(copied) and module.stat().st_mtime_ns == copied.stat().st_mtime_ns, module)
    check((package / "runtime.package").is_file() and list(package.glob("*.wpak")), package)
    files = [Path(logical)]
    entities = Path("levels") / scene / "entities"
    expected = sorted(p.name for p in (project / "assets" / entities).glob("*.entity"))
    check(expected and expected == sorted(p.name for p in (package / "assets" / entities).glob("*.entity")), scene)
    files.extend(entities / filename for filename in expected)
    for path in files:
        check(digest(project / "assets" / path) == digest(package / "assets" / path), path)
    return dict(scene=logical, module=str(module), sha256=digest(module), mtime_ns=module.stat().st_mtime_ns, entities=len(expected))


def stale_cook(send, project, out):
    # Deliberately retain both length and mtime when updating the manifest.
    manifest = project / "project.we.yaml"
    stat = manifest.stat()
    old = manifest.read_bytes()
    new = old.replace(b"version: 1.0.0", b"version: 1.0.1", 1)
    check(old != new and len(old) == len(new), manifest)
    log = out / "cook.log"
    changed = "The approved project, scene, Game.dll or destination changed."
    for case in ("manifest", "directory"):
        relative = f"build/stale-{case}/release"
        data(send, "project.cook_preview", path=relative)
        node(send, "cook.confirm", enabled=False)
        click(send, "cook.accept_module")
        click(send, "cook.accept_saved")
        node(send, "cook.confirm", enabled=True)
        before = read(log).count(changed)
        redirect = out / "redirect"
        link = (project / relative).parent
        if case == "manifest":
            manifest.write_bytes(new)
            os.utime(manifest, ns=(stat.st_atime_ns, stat.st_mtime_ns))
            check(manifest.stat().st_mtime_ns == stat.st_mtime_ns, manifest)
        else:
            redirect.mkdir()
            link.parent.mkdir(exist_ok=True)
            # An NTFS junction exercises reparse-point handling without
            # requiring developer mode or symlink-creation privileges.
            import _winapi
            _winapi.CreateJunction(str(redirect), str(link))
            check(link.samefile(redirect), link)
        try:
            click(send, "cook.confirm")
            node(send, "modal.cooking.ok", timeout=90)
            check(read(log).count(changed) == before + 1, log)
            check(not (project / relative).exists() and not (redirect / "release").exists(), case)
            close(send, "modal.cooking.ok")
            if case == "directory":
                reject(send, relative, "build/<folder>")
        finally:
            if case == "manifest":
                manifest.write_bytes(old)
                os.utime(manifest, ns=(stat.st_atime_ns, stat.st_mtime_ns))
            else:
                link.rmdir()


def exercise_cook(exe, out, config):
    out.mkdir()
    project = project_copy(out)
    module = project / f"build/x64-{config}/bin/{config}/Game/{config}/Game.dll"
    original = digest(project / "project.we.yaml")
    packages = {}
    with editor(exe, project, out, "cook", language="en-US") as send:
        for path in ("build", "assets", "build/../assets", "build/NUL", "build/unsafe.", "build/ui.wui", str(out)):
            reject(send, path, "build/<folder>")
        check(not find(send, "cook.confirm"), "Rejected path opened the wizard")
        send("scene.set", name="ArenaFloor", property="Scale", value="27,0.5,28")
        check(data(send, "state.dump")["dirty"], "The current scene must have an unsaved modification")
        stale_cook(send, project, out)
        for index, scene in enumerate(("3DTest", "ScriptingShowcase")):
            if index:
                module.parent.mkdir(parents=True, exist_ok=True)
                # The real module is the same build. A fresh copy keeps its binary
                # content valid while giving the project file a distinct timestamp.
                shutil.copyfile(exe.parent / "bin/Game.dll", module)
                check(module.stat().st_mtime_ns != packages["3DTest"]["mtime_ns"], module)
            rel = "build/publish-" + scene
            target = project / rel

            def preview():
                check(Path(data(send, "project.cook_preview", path=rel)["path"]) == target, target)
                node(send, "cook.startup", value="scenes/3DTest.wlevel")
                node(send, "cook.current", value="scenes/ScriptingShowcase.wlevel")
                node(send, "cook.selected", value="scenes/3DTest.wlevel")
                check(Path(node(send, "cook.output")["value"]) == target, target)
                check(not target.exists() and not find(send, "cook.error"), target)
                node(send, "cook.confirm", enabled=False)

            preview()
            reject(send, rel, "active dialog")
            close(send, "cook.cancel")
            check(not target.exists(), "Cancelled preview left output behind")
            preview()
            source = node(send, "cook.module", label="Project module" if index else "Engine module")
            approved = Path(source["value"])
            check(re.fullmatch(r"[0-9a-fA-F]{64}", node(send, "cook.version")["value"]), source)
            if index:
                check(approved == module and not find(send, "cook.accept_module"), source)
                before = node(send, "cook.version")["value"]
                click(send, str(widget("cook.selection")) + ".segment.1")
                node(send, "cook.selected", value=f"scenes/{scene}.wlevel")
                check(node(send, "cook.version")["value"] != before, "Displayed disk version did not follow selection")
            else:
                check(approved.is_file() and approved != module and not module.exists(), source)
                click(send, "cook.accept_module")
                node(send, "cook.confirm", enabled=False)
            click(send, "cook.accept_saved")
            node(send, "cook.confirm", enabled=True)
            evidence(send, out, "confirm-" + scene)
            click(send, "cook.confirm")
            node(send, "modal.cooking.ok", timeout=600)
            check((target / "project.we.yaml").exists(), ("Cook failed", out / "cook.log"))
            close(send, "modal.cooking.ok")
            check(digest(project / "project.we.yaml") == original and data(send, "state.dump")["dirty"], project)
            packages[scene] = check_package(project, target, scene, approved)
            print("Verified", packages[scene], flush=True)
    sources = re.findall(r"(?m)\[cook\] Game.dll source: (.+)$", read(out / "cook.log"))
    check([Path(p) for p in sources] == [Path(entry["module"]) for entry in packages.values()], sources)
    (out / "packages.json").write_text(json.dumps(packages, indent=2), encoding="utf-8")
    for scene in packages:
        runtime(project / "build" / ("publish-" + scene), scene, out)
    print("PASS package source, selection, confirmations, disk bytes and first launch for both modules", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=["Debug", "Release"], default="Release")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--phase", choices=["all", "projects", "warning", "recent", "assets", "cook"], default="all")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    if args.phase in ("all", "projects"):
        exercise_projects(exe, out / "projects")
    if args.phase in ("all", "warning"):
        exercise_warning(exe, out / "warning")
    if args.phase in ("all", "recent"):
        exercise_recent(exe, out / "recent")
    if args.phase in ("all", "assets"):
        exercise_assets(exe, out / "assets")
    if args.phase in ("all", "cook"):
        exercise_cook(exe, out / "cook", args.config)


if __name__ == "__main__":
    main()
