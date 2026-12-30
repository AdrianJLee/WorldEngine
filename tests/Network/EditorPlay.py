"""Drive Run > Network Play through WUI, with real Runtime/WorldServer processes.

python tests/Network/EditorPlay.py --editor build/x64-Debug/Editor/Debug/Editor.exe \
    --project templates/project-example --clients 2 [--dedicated]
"""

import argparse
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
TURN_MARKER = "editorplay-private-test-"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def wait_for(description, probe, timeout=25):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = probe()
        if result:
            return result
        time.sleep(0.12)
    raise TimeoutError(f"Waiting for {description}")


def widget_id(key):
    result = 2166136261
    for byte in key.encode("utf-8"):
        result = ((result ^ byte) * 16777619) & 0xFFFFFFFF
    return result


def free_port():
    # Windows can exclude a range for just one protocol. Alternate the ephemeral
    # allocator and keep the first socket bound until the other bind succeeds.
    attempts = 32
    for attempt in range(attempts):
        with socket.socket() as tcp, socket.socket(type=socket.SOCK_DGRAM) as udp:
            first, second = (udp, tcp) if attempt % 2 else (tcp, udp)
            port = 0
            try:
                first.bind(("127.0.0.1", port))
                port = first.getsockname()[1]
                second.bind(("127.0.0.1", port))
                return port
            except OSError as exc:
                if attempt + 1 == attempts:
                    failed = second if port else first
                    protocol = "TCP" if failed is tcp else "UDP"
                    raise RuntimeError(f"No shared loopback port after {attempts} attempts. "
                                       f"Last {protocol} bind failed on 127.0.0.1:{port}: {exc}") from exc


def save_json(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")


class Editor:
    def __init__(self, args, project, output, name, *, extra_env=None):
        self.folder = output / name
        self.folder.mkdir()
        self.project = project
        self.port = free_port()
        self.sequence = 0
        self.sock = self.stream = None
        env = dict(os.environ, WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE=args.size,
                   WLD_UI_SCALE=str(args.scale), WLD_RESTORE_WINDOWS="none",
                   WLD_LANG=args.language, WLD_PROJECT_DIR=str(project),
                   WLD_WUI_LAYOUT_PATH=str(project / "local" / f"{name}-layout.json"))
        for key in ("WLD_START_SCENE", "WLD_INPUT_SCRIPT", "WLD_SMOKE_FRAMES"):
            env.pop(key, None)
        if extra_env:
            env.update(extra_env)
        cmd = [str(args.editor), "--project", str(project), f"--ai-control={self.port}"]
        with (self.folder / "editor.log").open("wb") as log:
            # Relative editor caches and operation logs belong to this test run.
            self.process = subprocess.Popen(cmd, cwd=self.folder, env=env, stdout=log,
                                            stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)

    def connect(self):
        def try_connect():
            require(self.process.poll() is None, f"Editor exited early. See {self.folder / 'editor.log'}")
            try:
                return socket.create_connection(("127.0.0.1", self.port), timeout=1)
            except OSError:
                return None
        self.sock = wait_for("editor control channel", try_connect, 120)
        self.sock.settimeout(60)
        self.stream = self.sock.makefile("rb")
        hello = json.loads(self.command("hello"))
        require(hello["app"] == "WorldEngine.Editor", hello)
        save_json(self.folder / "hello.json", hello)

    def command(self, cmd, **params):
        self.sequence += 1
        request = {"seq": self.sequence, "cmd": cmd, **params}
        line = json.dumps(request) + "\n"
        if cmd != "ui.tree":
            with (self.folder / "commands.jsonl").open("a", encoding="utf-8") as trace:
                trace.write(line)
        self.sock.sendall(line.encode("utf-8"))
        response = json.loads(self.stream.readline())
        require(response.get("ok"), f"{request} failed: {response.get('error')}")
        return response["result"]

    def tree(self):
        nodes = json.loads(self.command("ui.tree"))
        return {node["id"]: node for node in nodes}

    def node(self, key, match=lambda _: True):
        def read():
            node = self.tree().get(widget_id(key))
            if node and node["visible"] and match(node):
                return node
        return wait_for(f"visible {key}", read)

    def click(self, key):
        node = self.node(key)
        require(node["enabled"] and node["interactive"], node)
        self.command("ui.invoke", id=node["id"])

    def open_from_menu(self):
        self.click("menu.run")
        self.click("menu.run.network")
        self.node("network.start")

    def number(self, key, value, *, final=None, kind="drag-int"):
        self.click(key)
        node = self.node(key, lambda n: n["kind"] == "text-field" and n["focused"])
        # ui.type sends a click before typing. Clear first so the caret cannot
        # land in the middle of the previous port or client count.
        self.command("ui.key", id=node["id"], key="A", ctrl=1)
        self.command("ui.key", id=node["id"], key="Backspace")
        self.node(key, lambda n: n["value"] == "")
        self.command("ui.type", id=node["id"], text=str(value))
        self.node(key, lambda n: n["value"] == str(value))
        self.command("ui.key", id=node["id"], key="Enter")
        self.node(key, lambda n: n["kind"] == kind and n["value"] == (final if final is not None else str(value)))

    def capture(self, name):
        save_json(self.folder / f"{name}.tree.json", list(self.tree().values()))
        capture = self.project / "local" / f"{name}.ppm"
        self.command("capture.screen", path=str(capture))

        def complete():
            if not capture.is_file():
                return False
            try:
                with capture.open("rb") as stream:
                    if stream.readline().strip() != b"P6":
                        return False
                    width, height = map(int, stream.readline().split())
                    return stream.readline().strip() == b"255" and capture.stat().st_size == stream.tell() + width * height * 3
            except (OSError, ValueError):
                return False
        wait_for("complete frame capture", complete)
        shutil.copyfile(capture, self.folder / capture.name)
        capture.unlink()

    def quit(self):
        self.command("quit")
        require(self.process.wait(timeout=60) == 0, f"Editor exit code {self.process.returncode}")

    def close(self):
        if self.process.poll() is None:
            try:
                if self.stream:
                    self.quit()
            finally:
                if self.process.poll() is None:
                    self.process.terminate()
                    self.process.wait(timeout=15)
        if self.stream:
            self.stream.close()
        if self.sock:
            self.sock.close()


class Children:
    """Hold specific process handles across Stop/quit so a reused PID cannot pass."""

    def __init__(self):
        self.handles = []
        self.kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        self.kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        self.kernel.OpenProcess.restype = wintypes.HANDLE
        self.kernel.QueryFullProcessImageNameW.argtypes = [
            wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)]
        self.kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
        self.kernel.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
        self.kernel.CloseHandle.argtypes = [wintypes.HANDLE]

    def track(self, pid, expected):
        handle = self.kernel.OpenProcess(0x00100000 | 0x1000, False, pid)
        require(handle, f"Cannot inspect process {pid}: {ctypes.get_last_error()}")
        self.handles.append((pid, handle))
        path = ctypes.create_unicode_buffer(32768)
        length = wintypes.DWORD(len(path))
        require(self.kernel.QueryFullProcessImageNameW(handle, 0, path, ctypes.byref(length)), f"PID {pid} has no image")
        require(Path(path.value).samefile(expected), f"PID {pid}: {path.value} vs {expected}")
        require(self.kernel.WaitForSingleObject(handle, 0) == 258, f"PID {pid} is not running")

    def check_exit(self):
        for pid, handle in self.handles:
            require(self.kernel.WaitForSingleObject(handle, 10000) == 0, f"Leaked PID {pid}")
            code = wintypes.DWORD()
            require(self.kernel.GetExitCodeProcess(handle, ctypes.byref(code)) and code.value == 0,
                    f"PID {pid} failed to exit gracefully: {code.value}")

    def close(self):
        for _, handle in self.handles:
            self.kernel.CloseHandle(handle)


def check_session(editor, args, children, expected):
    choices = {key: editor.node(key)["value"] for key in ("network.pathPolicy", "network.emulation")}
    editor.click("network.start")
    players = args.clients + int(not args.dedicated)
    root = editor.project / "local" / "network-play"
    roles = ["server" if args.dedicated else "host"] + ["client"] * args.clients

    def playing():
        nodes = editor.tree()
        error = nodes.get(widget_id("network.error"))
        require(not error, error and error["value"])
        dirs = list(root.glob(f"{editor.process.pid}-*"))
        if len(dirs) != 1:
            return False
        peers = []
        for i, role in enumerate(roles):
            try:
                status = json.loads((dirs[0] / f"{i}.json").read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                return False
            require(status["role"] == role and status["state"] != "failed", status)
            if status["state"] != "playing" or status["players"] != players or status["ready"] != players:
                return False
            require(status.get("pathPolicy") == expected.get("pathPolicy", "direct")
                    and status.get("emulation") == expected.get("emulation", "off"),
                    f"Process {i} ({role}) did not apply the session's path policy and emulation")
            require(status["delayed"] == 0 if status["emulation"] == "off" else status["delayed"] > 0,
                    f"Process {i} ({role}) reported unexpected outgoing delay activity")
            if not status["sent"] or not status["received"] or not status["scene"]:
                return False
            node = nodes.get(widget_id(f"network.peer.{i}"))
            if not node or node["states"] != status["state"]:
                return False
            match = re.search(r"\bPID (\d+)", node["value"])
            require(match, node)
            peers.append((int(match[1]), status))
        counts = nodes.get(widget_id("network.counts"))
        if not counts or list(map(int, re.findall(r"\d+", counts["value"]))) != [players, expected["capacity"], players]:
            return False
        return peers

    peers = wait_for("all editor-launched peers playing with matching lobby state", playing, 150)
    for key, label in choices.items():
        editor.node(key, lambda n: not n["interactive"] and n["value"] == label and n["tooltip"])
    save_json(editor.folder / "processes.json", peers)
    require(len({pid for pid, _ in peers}) == len(roles), "Duplicate process ID")
    require(len({status["local"] for _, status in peers if status["role"] != "server"}) == players,
            "Players did not receive distinct identities")
    require(len({status["scene"] for _, status in peers}) == 1, "Scene epochs disagree")
    require(peers[0][1]["port"] == expected["port"], "Authority did not use the edited port")
    for pid, status in peers:
        server = status["role"] == "server"
        target = args.editor.parents[2] / ("Server" if server else "Runtime") / args.editor.parent.name
        children.track(pid, target / ("WorldServer.exe" if server else "Runtime.exe"))
    editor.capture("playing")
    return root


def choice(editor, key, current, target=None):
    field = editor.node(key)
    require(field["kind"] == "combo" and field["label"] and field["tooltip"], field)
    editor.click(key)
    prefix = f"{widget_id(key)}.option."
    options = [editor.node(prefix + str(index)) for index in range(3)]
    require(len({item["label"] for item in options}) == 3, options)
    require([item["value"] for item in options] == [str(i == current).lower() for i in range(3)]
            and field["value"] == options[current]["label"], field)
    if target is None:
        editor.click(key)  # Inspect the value restored from disk without changing it.
    else:
        editor.click(prefix + str(target))
        editor.node(key, lambda n: n["value"] == options[target]["label"])


def saved_options(editor, expected):
    def read():
        try:
            text = (editor.project / "local/network-play.json").read_text(encoding="utf-8")
            require(TURN_MARKER not in text, "TURN credentials in local settings")
            config = json.loads(text)
        except (OSError, json.JSONDecodeError):
            return None
        return config if all(config.get(k) == v for k, v in expected.items()) else None
    return wait_for(f"saved options {expected}", read)


def check_relay_error(editor):
    editor.click("network.start")
    message = editor.node("network.error")["value"]
    require(TURN_MARKER not in message and all("WE_TURN_" + name in message
            for name in ("HOST", "PORT", "USER", "PASSWORD")), "Missing or unsafe TURN guidance")
    editor.node("network.start")
    root = editor.project / "local/network-play"
    require(not list(root.glob(f"{editor.process.pid}-*")), "Started a session without valid TURN settings")
    editor.capture("turn-error")


def run(args, project, output, expected, reload):
    # Do not depend on (or send traffic using) a developer's TURN credentials.
    turn = {"WE_TURN_HOST": TURN_MARKER + "host.invalid", "WE_TURN_USER": TURN_MARKER + "user",
            "WE_TURN_PASSWORD": TURN_MARKER + "password" if reload else "",
            "WE_TURN_PORT": TURN_MARKER + "port" if reload else "3478"}
    editor = Editor(args, project, output, "reload" if reload else "initial", extra_env=turn)
    children = Children()
    try:
        editor.connect()
        editor.open_from_menu()
        mode = f"{widget_id('network.mode')}.segment."
        selected = int(args.dedicated)
        if reload:
            choice(editor, "network.emulation", 2)
            check_relay_error(editor)
            choice(editor, "network.pathPolicy", 2, 0)
        else:
            # A v1 file without either setting must open at Direct only / Off.
            choice(editor, "network.pathPolicy", 0, 1)
            choice(editor, "network.emulation", 0, 1)
            check_relay_error(editor)
            saved_options(editor, {"pathPolicy": "prefer", "emulation": "typical"})
            editor.click("network.reset")
            wait_for("default settings hide reset", lambda: widget_id("network.reset") not in editor.tree())
            choice(editor, "network.pathPolicy", 0)
            choice(editor, "network.emulation", 0)
            editor.click(mode + str(1 - selected))
            editor.node(mode + str(1 - selected), lambda n: n["value"] == "true")
            editor.click(mode + str(selected))
            editor.node(mode + str(selected), lambda n: n["value"] == "true")
            for key in ("port", "capacity", "clients"):
                editor.number("network." + key, expected[key])
            editor.click("network.ready")
            editor.node("network.ready", lambda n: n["value"] == "false")
            editor.click("network.ready")
        for key in ("port", "capacity", "clients"):
            node = editor.node("network." + key)
            require(node["value"] == str(expected[key]) and node["tooltip"], node)
        require(editor.node(mode + str(selected))["value"] == "true", "Authority mode did not persist")
        editor.node("network.ready", lambda n: n["value"] == "true")
        editor.capture("setup")
        expected = dict(expected, pathPolicy="direct", emulation="poor" if reload else "off")
        root = check_session(editor, args, children, expected)
        save_json(editor.folder / "config.json", saved_options(editor, expected))
        if not reload:
            editor.click("network.stop")
            editor.node("network.start")
            require(widget_id("network.error") not in editor.tree(), "Session stopped with an error")
            children.check_exit()
            choice(editor, "network.pathPolicy", 0, 2)
            choice(editor, "network.emulation", 0, 2)
            pending = dict(expected, pathPolicy="relay", emulation="poor")
            save_json(editor.folder / "pending.json", saved_options(editor, pending))
        # On reload exit with players still connected, exercising EditorLayer::OnDetach.
        editor.quit()
        if reload:
            children.check_exit()
        require(not list(root.glob(f"{editor.process.pid}-*")), "Session files were not reclaimed")
        for path in editor.folder.iterdir():
            if path.suffix in (".json", ".jsonl", ".log"):
                require(TURN_MARKER.encode() not in path.read_bytes(), f"TURN data leaked into {path.name}")
    finally:
        children.close()
        editor.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--clients", type=int, default=1)
    parser.add_argument("--dedicated", action="store_true")
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--renderer", choices=["opengl", "vulkan"])
    parser.add_argument("--language", choices=["en", "zh-CN"], default="en")
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--size", default="1280x720")
    args = parser.parse_args()
    args.editor = args.editor.resolve(strict=True)
    args.project = args.project.resolve(strict=True)
    require(1 <= args.clients <= (32 if args.dedicated else 31), "Invalid client count")
    require((args.project / "project.we.yaml").is_file() and (args.project / "assets").is_dir(), "Expected an unpacked project")
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    artifacts = args.artifacts or build
    artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="editor-network-", dir=artifacts)).resolve()
    print(f"Editor network artifacts: {output}", flush=True)
    expected = {"version": 1, "dedicated": args.dedicated, "autoReady": True, "port": free_port(),
                "clients": args.clients, "capacity": max(4, args.clients + int(not args.dedicated))}
    # Repo build/ is excluded from recent projects. Never touch the original manifest,
    # project-local settings, or the user's docking layout.
    with tempfile.TemporaryDirectory(prefix="network play ", dir=build) as temp:
        project = Path(temp) / "projects/default"
        project.mkdir(parents=True)
        manifest = project / "project.we.yaml"
        shutil.copyfile(args.project / manifest.name, manifest)
        for name in ("assets", "plugins", "src"):
            if (args.project / name).is_dir():
                shutil.copytree(args.project / name, project / name)
        if args.renderer:
            text = manifest.read_text(encoding="utf-8")
            text, count = re.subn(r"(?m)^renderer:.*$", f"renderer: {args.renderer}", text)
            require(count == 1, "Expected one top-level renderer entry")
            manifest.write_text(text, encoding="utf-8")
        (project / "local").mkdir()
        expected["legacyField"] = "preserve"
        save_json(project / "local/network-play.json", {"version": 1, "legacyField": expected["legacyField"]})
        run(args, project, output, expected, False)
        run(args, project, output, expected, True)
    print("PASS: menu, path policy, TURN validation, default and poor WAN sessions, lobby, Stop, reload and shutdown")


if __name__ == "__main__":
    main()
