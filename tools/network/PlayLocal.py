"""Launch an isolated local NetworkCoop demo from the three role packages."""
import argparse
from contextlib import contextmanager, ExitStack
import ctypes
from ctypes import wintypes
import json
import os
from pathlib import Path
import queue
import secrets
import socket
import subprocess
import sys
import tempfile
import threading
import time


def tile_players(players):
    """Place only this launcher's two game windows on the primary work area."""
    user = ctypes.windll.user32
    area = wintypes.RECT()
    if not user.SystemParametersInfoW(0x0030, 0, ctypes.byref(area), 0):  # SPI_GETWORKAREA
        return
    width = (area.right - area.left) // 2
    height = area.bottom - area.top
    if width < 832 or height < 540:
        return
    pending = {process.pid: index for index, process in enumerate(players)}

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def place(window, _):
        pid = wintypes.DWORD()
        hwnd = wintypes.HWND(window)
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value not in pending or not user.IsWindowVisible(hwnd):
            return True
        rect = wintypes.RECT()
        if not user.GetWindowRect(hwnd, ctypes.byref(rect)):
            return True
        w, h = min(width, rect.right - rect.left), min(height, rect.bottom - rect.top)
        if w < 640 or h < 480:
            return True
        x = area.left + pending.pop(pid.value) * width + (width - w) // 2
        y = area.top + (height - h) // 2
        user.SetWindowPos(hwnd, None, x, y, w, h, 0x0014)  # No activation or Z-order change.
        return bool(pending)

    user.EnumWindows(place, 0)


@contextmanager
def local_lobby(base, service, server_env):
    """Use only the loopback policy baked into all three Vault packages."""
    ports = set()
    for role in ("host", "client", "server"):
        policy = json.loads((base / role / "network.services.json").read_bytes())
        endpoint = policy["services"]["online"]
        if (endpoint.get("host") != "127.0.0.1" or endpoint.get("protocol") != "http"
                or endpoint.get("allowInsecure") is not True or endpoint.get("path", "/") != "/"):
            raise ValueError("Lobby demo requires the local HTTP policy in every role.")
        ports.add(endpoint["port"])
    if len(ports) != 1 or type(port := ports.pop()) is not int or not 1 <= port <= 65535:
        raise ValueError("All three packages must use the same local lobby port.")

    server_env["WLD_ONLINE_SERVER_KEY"] = secrets.token_urlsafe(32)
    lobby = subprocess.Popen([sys.executable, "-I", "-B", service.resolve(strict=True),
                              "--host", "127.0.0.1", "--port", str(port), "--stdin-control"],
                             env=server_env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        ready = queue.Queue()
        thread = threading.Thread(target=lambda: ready.put(lobby.stdout.readline(1024)), daemon=True)
        thread.start()
        try:
            hello = json.loads(ready.get(timeout=10))
        except (queue.Empty, ValueError) as exc:
            raise RuntimeError(f"Cannot start WorldOnline on 127.0.0.1:{port}. Check for a busy port.") from exc
        if hello != {"host": "127.0.0.1", "port": port, "tls": False} or lobby.poll() is not None:
            raise RuntimeError("Unexpected local lobby startup response.")
        yield lobby
    finally:
        # EOF stops the service. Shutdown follows the game processes so the
        # dedicated host can release its lease before the lobby exits.
        lobby.stdin.close()
        try:
            lobby.wait(timeout=10)
        except subprocess.TimeoutExpired:
            lobby.kill()
            lobby.wait()
            raise
        finally:
            lobby.stdout.close()
        if lobby.returncode and sys.exc_info()[0] is None:
            raise RuntimeError(f"WorldOnline exited with {lobby.returncode}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packages", type=Path, default=Path(__file__).resolve().parent)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--dedicated", action="store_true", help="Use WorldServer and two clients")
    modes.add_argument("--lobby", type=Path, metavar="WorldOnline.py",
                       help="Launch a loopback lobby, a registered server and two offline Vault menus")
    parser.add_argument("--check", action="store_true", help="Run a hidden connection and shutdown check")
    args = parser.parse_args()
    base = args.packages.resolve(strict=True)
    with socket.socket() as bind:
        bind.bind(("127.0.0.1", 0))
        port = str(bind.getsockname()[1])
    env = {name: value for name, value in os.environ.items() if not name.startswith(("WE_", "WLD_"))}
    env["WLD_WINDOW_SIZE"] = "960x640"
    # These sample HUDs reserve separate left and right columns at 1x scale.
    env["WLD_UI_SCALE"] = "1"
    if args.check:
        env["WLD_WINDOW_HIDDEN"] = "1"
    processes = []
    reports = []
    with tempfile.TemporaryDirectory(prefix="vault-local-") as tmp, ExitStack() as services:
        stop = Path(tmp) / "stop"
        server_env = env.copy()
        lobby = services.enter_context(local_lobby(base, args.lobby, server_env)) if args.lobby else None

        def spawn(role):
            folder = base / role
            exe = "WorldServer.exe" if role == "server" else "Runtime.exe"
            report = Path(tmp) / f"{len(processes)}.json"
            command = [folder / exe, "--project", folder, "--net-scene", "scenes/NetworkCoop.wlevel",
                       "--net-status", report, "--net-stop", stop]
            if not lobby:
                command.append("--net-ready")
            if role == "server" or (role == "host" and not lobby):
                command.extend(["--net-host", port, "--net-max", "2", "--net-bind", "127.0.0.1"])
            elif not lobby:
                command.extend(["--net-join", "127.0.0.1", port])
            processes.append(subprocess.Popen(command, cwd=folder, env=server_env if role == "server" else env,
                                              creationflags=subprocess.CREATE_NO_WINDOW))
            reports.append(report)

        def wait_state(starting):
            deadline = time.monotonic() + 40
            while time.monotonic() < deadline:
                if any(p.poll() is not None for p in processes) or (lobby and lobby.poll() is not None):
                    raise RuntimeError("A player exited before startup completed.")
                try:
                    states = [json.loads(report.read_bytes()) for report in reports]
                except (OSError, ValueError):
                    time.sleep(.1)
                    continue
                for state in states:
                    if state["state"] == "failed":
                        raise RuntimeError(state["error"])
                if lobby:
                    if (states[0]["lease"] == "ready" and states[0]["tick"] > 5
                            and all(s["state"] == "offline" for s in states[1:])):
                        return
                    time.sleep(.1)
                    continue
                if starting and states[0]["state"] in ("waiting", "playing"):
                    return
                if all(s["ready"] == 2 and s["state"] == "playing" and s["received"] and s["tick"] > 5
                       for s in states):
                    return
                time.sleep(.1)
            raise RuntimeError("No local connection within 40 seconds.")

        try:
            spawn("server" if args.dedicated or lobby else "host")
            wait_state(True)
            if lobby:
                spawn("host")
            spawn("client")
            if args.dedicated:
                spawn("client")
            wait_state(False)
            if lobby:
                print("In each window choose Online lobby, then Play as guest. Use a room code or Find match.",
                      flush=True)
            else:
                print("Two players connected. Close either window to end the session.", flush=True)
            if not args.check:
                tile_players(processes[-2:])
                while all(p.poll() is None for p in processes):
                    if lobby and lobby.poll() is not None:
                        raise RuntimeError("WorldOnline exited during the session.")
                    time.sleep(.3)
        finally:
            stop.touch()
            for p in processes:
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
            if args.check and any(p.returncode != 0 for p in processes):
                raise RuntimeError("A game process did not shut down cleanly.")


if __name__ == "__main__":
    main()
