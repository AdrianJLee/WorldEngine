"""Exercise WorldServer leases and one-use admission with a real hidden Runtime."""

import argparse
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import queue
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from EditorPlay import free_port, require, wait_for
from OnlineTests import HOST, SERVICE, Service
from RunMultiplayer import ROOT, SCENE


LEASE_SECONDS = 3


def hidden():
    info = subprocess.STARTUPINFO()
    info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    info.wShowWindow = subprocess.SW_HIDE
    return {"creationflags": subprocess.CREATE_NO_WINDOW, "startupinfo": info}


def visible_window(pid):
    user = ctypes.windll.user32
    found = []

    @ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_ssize_t)
    def visit(hwnd, _):
        owner = ctypes.c_ulong()
        user.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
        if owner.value == pid and user.IsWindowVisible(ctypes.c_void_p(hwnd)):
            found.append(hwnd)
        return 1

    require(user.EnumWindows(visit, 0), "Could not inspect window visibility")
    return bool(found)


class Lobby(Service):
    # Retain the same deployment credentials and address across a real process
    # restart. No test API or in-memory lobby access is used.
    def __init__(self, stack, private, port=0, *, lease_seconds=LEASE_SECONDS):
        self.private = private
        self.key = private[0]
        self.process = subprocess.Popen(
            [sys.executable, "-I", "-B", SERVICE, "--host", HOST, "--port", str(port),
             "--stdin-control", "--lease-ttl", str(lease_seconds), "--ticket-ttl", "90"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env={**os.environ, "WLD_ONLINE_SERVER_KEY": self.key}, **hidden())
        ready = queue.Queue()
        threading.Thread(target=lambda: ready.put(self.process.stdout.readline(1024)), daemon=True).start()
        try:
            self.startup = ready.get(timeout=10)
            self.port = json.loads(self.startup)["port"]
            require(not port or self.port == port, "Lobby restarted on a different address")
            require(self.request("/health")[0] == 200, "Lobby is not healthy")
        except Exception:
            self.process.kill()
            self.process.communicate(timeout=5)
            raise
        stack.callback(self.close)

    def close(self):
        if self.process.poll() is None:
            super().close()


def game_environment(directory, name):
    env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
    env.update(WLD_LOG_FILE=str(directory / (name + ".engine.log")), WLD_WINDOW_HIDDEN="1",
               WLD_WINDOW_SIZE="800x600", WLD_RESTORE_WINDOWS="none")
    return env


class Game:
    def __init__(self, stack, directory, exe, project, name, port, private, ticket=None,
                 *, region=None, mode=None):
        self.name = name
        self.report = directory / (name + ".json")
        self.stop = directory / (name + ".stop")
        self.private = private
        args = [exe, "--project", project, "--net-scene", SCENE, "--net-ready",
                "--net-status", self.report, "--net-stop", self.stop]
        env = game_environment(directory, name)
        if ticket is None:
            self.drain = directory / (name + ".drain")
            args += ["--net-host", str(port), "--net-bind", HOST, "--net-max", "2",
                     "--net-drain", self.drain, "--net-trace", directory / (name + ".jsonl")]
            env["WLD_ONLINE_SERVER_KEY"] = private[0]
            if region is not None:
                env["WE_ONLINE_REGION"] = region
            if mode is not None:
                env["WE_ONLINE_MODE"] = mode
        else:
            args += ["--net-join", HOST, str(port)]
            env["WE_NET_ADMISSION"] = ticket
        with (directory / (name + ".log")).open("wb") as output:
            self.process = subprocess.Popen(args, cwd=directory, env=env, stdout=output,
                                            stderr=subprocess.STDOUT, **hidden())
        stack.callback(self.close)

    def wait(self, description, predicate, *, rejected=False):
        def check():
            require(self.process.poll() is None, f"{self.name} exited before {description}")
            require(not visible_window(self.process.pid), f"{self.name} created a visible window")
            try:
                raw = self.report.read_bytes()
                status = json.loads(raw)
            except (OSError, ValueError):
                return None
            require(not any(s.encode() in raw for s in self.private), "Credential leaked in session status")
            if status["state"] == "failed" and not rejected:
                raise RuntimeError(f"{self.name} failed before {description}")
            return status if predicate(status) else None
        return wait_for(self.name + " " + description, check, 60)

    def close(self):
        if self.stop.exists():
            return
        self.stop.touch()
        try:
            self.process.wait(20)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait(5)
            raise RuntimeError(f"{self.name} failed to stop") from None
        require(self.process.returncode == 0, f"{self.name} exited with {self.process.returncode}")


def run(args, directory, project, private):
    with ExitStack() as stack:
        lobby = Lobby(stack, private)
        policy = {"services": {"online": {"protocol": "http", "host": HOST, "port": lobby.port,
                                           "allowInsecure": True, "timeoutMs": 1800, "concurrency": 2}}}
        (project / "network.services.json").write_text(json.dumps(policy), encoding="utf-8")
        port = free_port()
        invalid_settings = (("WE_ONLINE_REGION", "   "), ("WE_ONLINE_MODE", "x" * 33),
                            ("WE_ONLINE_REGION", "西"), ("WE_ONLINE_MODE", "duo\t1"))
        for index, (setting, invalid) in enumerate(invalid_settings):
            env = game_environment(directory, f"invalid-{index}")
            env["WLD_ONLINE_SERVER_KEY"] = private[0]
            env[setting] = invalid
            result = subprocess.run([args.server, "--project", project, "--net-scene", SCENE,
                                     "--net-host", str(port), "--net-bind", HOST, "--ticks", "1"],
                                    cwd=directory, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    timeout=30, **hidden())
            require(result.returncode == 1 and b"online server registration configuration rejected" in result.stdout,
                    f"Server did not reject invalid {setting} at startup")
            require(private[0].encode() not in result.stdout, "Credential in rejected startup log")

        profile = {"region": "eu-central", "mode": "duo"}

        def check_filters():
            # The dedicated server and all requests use the same content version.
            probe = lobby.call("Guest")
            for key, other in (("region", "local"), ("mode", "default")):
                wrong = {**profile, key: other}
                require(lobby.call("FindMatch", probe, **wrong)["state"] == "queued",
                        f"A different {key} was matched to the server")
                lobby.call("Cancel", probe)

        server = Game(stack, directory, args.server, project, "server", port, private, **profile)
        server.wait("registration", lambda s: s["role"] == "server" and s["lease"] == "ready" and s["tick"])
        check_filters()
        first = lobby.call("Guest")
        match = lobby.call("FindMatch", first, **profile)["match"]
        require(match and match["endpoint"] == f"{HOST}:{port}", "Wrong endpoint or no reserved seat")
        # The *same* reservation must survive beyond the initial lease.
        time.sleep(LEASE_SECONDS + 0.5)
        current = lobby.call("Poll", first)
        require(current["state"] == "reserved" and current["match"]["ticket"] == match["ticket"]
                and current["match"]["serverId"] == match["serverId"], "Heartbeat lost the reservation")

        def join(name, guest, reservation, count):
            client = Game(stack, directory, args.runtime, project, name, port, private, reservation["ticket"])
            status = client.wait("admission", lambda s: s["state"] == "playing" and s["players"] == count)
            require(status["local"] and all("onlineId" not in m for m in status["members"]),
                    "Invalid client identity or leaked server-only identity")
            server.wait("verified identity", lambda s: s["players"] == count and any(
                m["player"] == status["local"] and m.get("onlineId") == guest["playerId"] for m in s["members"]))
            result = lobby.call("Poll", guest)
            require(result["state"] == "admitted" and "ticket" not in result["match"],
                    "Admission did not consume the ticket")
            return client

        one = join("first", first, match, 1)
        replay = Game(stack, directory, args.runtime, project, "replay", port, private, match["ticket"])
        replay.wait("replayed ticket rejection", lambda s: s["state"] == "failed" and
                    s["error"] == "invalid ticket" and not s["local"], rejected=True)
        replay.close()
        before = server.wait("single admission", lambda s: s["players"] == 1 and s["rejected"] >= 1)

        lobby.close()
        lost = server.wait("lobby outage", lambda s: s["lease"] == "retrying" and s["tick"] > before["tick"])
        server.wait("uninterrupted game", lambda s: s["state"] == "playing" and s["tick"] > lost["tick"] + 10)
        # Longer than the complete restart check: expiry cannot mask a failed
        # unregister when we later restart only the game on the same endpoint.
        lobby = Lobby(stack, private, lobby.port, lease_seconds=300)
        server.wait("re-registration", lambda s: s["lease"] == "ready" and s["players"] == 1)
        check_filters()
        one.wait("retained connection", lambda s: s["state"] == "playing" and s["players"] == 1)
        second, queued = lobby.call("Guest"), lobby.call("Guest")
        fresh = lobby.call("FindMatch", second, **profile)["match"]
        require(fresh and fresh["serverId"] != match["serverId"] and fresh["endpoint"] == match["endpoint"],
                "Re-registration failed to replace the lease")
        require(lobby.call("FindMatch", queued, **profile)["state"] == "queued",
                "Re-registration overbooked the still-connected player")
        two = join("second", second, fresh, 2)
        one.close()
        wait_for("old seat released after leave or reconnect grace",
                 lambda: lobby.call("Poll", queued)["state"] == "reserved", 40)
        server.drain.touch()
        server.wait("drain acknowledgement", lambda s: s["lease"] == "drained" and s["players"] == 1)
        require(lobby.call("Poll", queued)["state"] == "expired", "Drain did not revoke pending admission")
        require(lobby.call("FindMatch", queued, **profile)["state"] == "queued", "Drained server offered a new place")
        lobby.deny("EndpointInUse", "RegisterServer", lobby.key, endpoint=fresh["endpoint"], **profile)
        require(lobby.call("Poll", second)["state"] == "admitted", "Drain evicted an active player")
        two.wait("surviving drain", lambda s: s["state"] == "playing" and s["players"] == 1)
        two.close()
        wait_for("admission released by server", lambda: lobby.call("Poll", second)["state"] == "idle", 40)
        require(lobby.call("Poll", queued)["state"] == "queued", "Drained server resumed matchmaking")
        server.close()
        server = Game(stack, directory, args.server, project, "replacement", port, private, **profile)
        server.wait("same-port restart", lambda s: s["lease"] == "ready" and s["tick"])
        reassigned = lobby.call("Poll", queued)["match"]
        require(reassigned and reassigned["endpoint"] == fresh["endpoint"]
                and reassigned["serverId"] != fresh["serverId"], "Queue did not move to the new lease")
        third = join("third", queued, reassigned, 1)
        third.close()
        wait_for("replacement seat released", lambda: lobby.call("Poll", queued)["state"] == "idle", 40)
        server.close()
        trace = (directory / "server.jsonl").read_bytes()
        require(trace and b"onlineId" not in trace, "Missing trace or unredacted identity")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    args = parser.parse_args()
    args.server = args.server.resolve(strict=True)
    args.runtime = args.runtime.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldOnlineSession-") as folder:
        directory = Path(folder)
        project = directory / "projects/default"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        private = [secrets.token_urlsafe(32)]
        try:
            run(args, directory, project, private)
        finally:
            for path in directory.iterdir():
                if path.suffix in (".log", ".jsonl", ".json"):
                    data = path.read_bytes()
                    require(not any(value.encode() in data for value in private),
                            f"Credential in {path.name}")
    print("PASS playlist validation, lease renewal, one-use identity, lobby restart, capacity, drain and same-port restart")


if __name__ == "__main__":
    main()
