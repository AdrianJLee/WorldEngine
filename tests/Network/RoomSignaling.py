"""Negotiate a private room through real WorldOnline and play NetworkCoop with no TCP signaling port."""

import argparse
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
import OnlineTests
from EditorPlay import free_port, require, wait_for
from OnlineTests import HOST, Service
from RelayDeployment import Node, RELAY_ADDRESS
from RunMultiplayer import Peer, ROOT, SCENE
from ServerOnline import hidden, visible_window


def diagnostic_status(status):
    # Never export arbitrary strings from a response, project, command or log.
    safe = {k: v for k, v in status.items() if type(v) in (bool, int, float)}
    for key, valid in (("state", ("offline", "waiting", "connecting", "playing", "failed")),
                       ("route", ("unknown", "relay", "direct")), ("signaling", ("room", "direct"))):
        if status.get(key) in valid:
            safe[key] = status[key]
    for key in ("members", "traffic"):
        safe[key] = []
        for row in status.get(key, []):
            values = {k: v for k, v in row.items() if type(v) in (bool, int, float)}
            if key == "traffic" and re.fullmatch(r"[0-9]{1,20}", row.get("object", "")):
                values["object"] = int(row["object"])
            safe[key].append(values)
    return safe


def diagnostics(directory, output, private):
    for role in ("host", "client", "late"):
        rows = []
        trace = directory / (role + ".jsonl")
        if trace.exists():
            for line in trace.read_bytes().splitlines():
                rows.append(diagnostic_status(json.loads(line)))
        events = {}
        for suffix in (".log", ".engine.log"):
            path = directory / (role + suffix)
            if not path.exists():
                continue
            text = path.read_text("utf-8", errors="replace")
            for marker in ("granted once to 1", "granted once to 2", "opened once", "private inventory key",
                           "private inventory empty", "NetworkCoop.luau", "error", "assertion failed",
                           "invalid argument", "stack traceback", "Script::CoopKey", "script error"):
                events[marker] = max(events.get(marker, 0), text.lower().count(marker.lower()))
            events["scriptLines"] = sorted(set(events.get("scriptLines", [])) |
                                           set(map(int, re.findall(r"NetworkCoop\.luau:(\d+)", text))))
        snapshot = directory / (role + ".snapshot")
        if not rows and not snapshot.exists():
            continue
        data = json.dumps(dict(trace=rows, events=events, final=json.loads(snapshot.read_bytes())
                               if snapshot.exists() else {}), indent=2).encode()
        require(not any(secret.encode() in data for secret in private), "Secret in diagnostics")
        (output / (role + ".json")).write_bytes(data)


def listening_ports(pid):
    # Inspect the OS table independently of the game's status report. The only
    # expected IPv4 listener is the loopback automation socket used by this test.
    get_table = ctypes.windll.iphlpapi.GetExtendedTcpTable
    size = ctypes.c_ulong()
    table = None
    for _ in range(4):
        result = get_table(table, ctypes.byref(size), False, socket.AF_INET, 3, 0)  # OWNER_PID_LISTENER
        if result == 0:
            count, = struct.unpack_from("=I", table)
            rows = (struct.unpack_from("=6I", table, 4 + i * 24) for i in range(count))
            return [socket.ntohs(port & 65535) for _, _, port, _, _, owner in rows if owner == pid]
        require(result == 122, "Cannot inspect TCP listeners")
        table = ctypes.create_string_buffer(size.value)
    raise RuntimeError("TCP listener table kept changing")


class RoomPeer(Peer):
    def __init__(self, stack, directory, args, project, role, code, account, relay, expected_error=None):
        self.name = directory / role
        self.log = self.name.with_suffix(".log")
        self.report = self.name.with_suffix(".json")
        self.stop = self.name.with_suffix(".stop")
        self.port = free_port()
        self.seq = 0
        self.connection = self.stream = None
        env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
        env.update(WLD_LOG_FILE=str(self.name.with_suffix(".engine.log")),
                   WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="800x600", WLD_RESTORE_WINDOWS="none",
                   WLD_ONLINE_TOKEN=account["token"])
        cmd = [args.runtime, "--project", project, "--net-scene", SCENE, "--net-ready",
               "--net-status", self.report, "--net-stop", self.stop, "--net-max", "4",
               "--net-trace", self.name.with_suffix(".jsonl"), f"--ai-control={self.port}",
               "--net-host-room" if role == "host" else "--net-join-room", code]
        if relay:
            cmd.append("--net-relay")
            env.update(relay.bootstrap, WE_TURN_HOST=RELAY_ADDRESS, WE_TURN_PORT=str(relay.port))
        if args.restart:
            cmd.extend(["--net-room-service", "studio-lobby"])
        with self.log.open("wb") as out:
            self.proc = subprocess.Popen(cmd, cwd=directory, env=env, stdout=out,
                                         stderr=subprocess.STDOUT, **hidden())
        stack.callback(self.close)

        def connect():
            self.check()
            try:
                return socket.create_connection((HOST, self.port), 1)
            except OSError:
                return None

        self.connection = wait_for(role + " control", connect, 60)
        self.connection.settimeout(12)
        self.stream = self.connection.makefile("rb")
        if args.artifacts:
            stack.callback(self.capture)
        if expected_error:
            self.wait_offline("failed", expected_error)
        else:
            wait_for(role + " verified membership", lambda: (self.status() or {}).get("roomReady"), 30)
        self.check_listener()

    def capture(self):
        if self.proc.poll() is not None:
            return
        snapshot = diagnostic_status(self.raw_status() or {})
        for name in ("Amber key", "Vault door", "Coral player", "Cobalt player"):
            try:
                xyz = json.loads(self.command("scene.get", name=name))["location"]
                if len(xyz) == 3 and all(type(v) in (int, float) for v in xyz):
                    snapshot[name] = xyz
            except (OSError, KeyError, ValueError, AssertionError):
                break
        self.name.with_suffix(".snapshot").write_text(json.dumps(snapshot), encoding="utf-8")

    def check_listener(self):
        require(listening_ports(self.proc.pid) == [self.port], "Unexpected TCP signaling listener")
        require(not visible_window(self.proc.pid), "Runtime showed a visible window")

    def raw_status(self):
        self.check()
        try:
            return json.loads(self.report.read_bytes())
        except (OSError, ValueError):
            return None

    def status(self):
        status = self.raw_status()
        if not status or status["state"] == "offline":
            return None
        require(status["state"] != "failed", f"{self.name.name} session failed")
        require(status["signaling"] == "room" and status["port"] == 0, "TCP signaling fallback")
        return status

    def wait_offline(self, state, error=None):
        def probe():
            status = self.raw_status()
            return status if status and status["state"] == state else None

        status = wait_for(self.name.name + " " + state, probe, 20)
        require(status["role"] == "offline" and not status["roomReady"] and not status["roomFrozen"]
                and status["players"] == status["port"] == status["local"] == 0,
                "Ended session retained authority, players or a listener")
        require(error is None or status["error"] == error, "Unexpected session failure reason")


def invite(lobby, owner, code):
    guest = lobby.call("Guest")
    offer = lobby.call("Invite", owner, playerId=guest["playerId"])
    room = lobby.call("JoinRoom", guest, code=code, invite=offer["invite"])["room"]
    require(room["hostId"] == owner["playerId"] and room["private"], "Wrong room or authority")
    return guest


def probe_mailbox(lobby, owner, code):
    # Use an ordinary invited member, with no test-only service hooks. A
    # misaddressed hello must not replace a genuine outstanding challenge.
    probe = invite(lobby, owner, code)
    source, target = probe["playerId"], owner["playerId"]
    attempt = secrets.token_hex(16)
    lobby.private.append(attempt)

    def send(data):
        lobby.call("Signal", probe, to=target, data=data)

    hello = f"WR1|H|{code}|{source}|{target}|{attempt}|-|"
    send(hello)
    send(f"WR1|H|{code}|{source}|{source}|{secrets.token_hex(16)}|-|")
    send(f"WR1|H|{code}|{target}|{target}|{secrets.token_hex(16)}|-|")
    messages = wait_for("host challenge", lambda: lobby.call("Poll", probe)["signals"], 12)
    require(len(messages) == 1 and messages[0]["from"] == target, "Wrong challenge sender or count")
    parts = messages[0]["data"].split("|")
    require(len(parts) == 8 and parts[:6] == ["WR1", "R", code, target, source, attempt]
            and len(parts[6]) == 32 and not parts[7], "Accepted a spoofed or misaddressed attempt")
    lobby.private.append(parts[6])
    send(hello)
    send(f"WR1|O|{code}|{source}|{target}|{attempt}|{secrets.token_hex(16)}|stale")
    lobby.deny("SignalTooLarge", "Signal", probe, to=target, data="x" * 16384)
    return probe


def run(args, directory, project, stack, lobby):
    service = "studio-lobby" if args.restart else "online"
    policy = {"services": {service: {"protocol": "http", "host": HOST, "port": lobby.port,
                                       "allowInsecure": True, "timeoutMs": 1800, "concurrency": 1}}}
    (project / "network.services.json").write_text(json.dumps(policy), encoding="utf-8")
    relay = Node(stack, args.relay, "--quota", "8") if args.relay else None
    if relay:
        stack.callback(relay.stop)
        lobby.private.extend(relay.secrets)
    route = "relay" if relay else "direct"
    owner = lobby.call("Guest")
    code = lobby.call("CreateRoom", owner, capacity=4, private=True)["room"]["code"]
    outsider = lobby.call("Guest")
    lobby.deny("PeerNotAuthorized", "Signal", owner, to=outsider["playerId"], data="outside")

    def launch(name, account, expected_error=None):
        return RoomPeer(stack, directory, args, project, name, code, account, relay, expected_error)

    def ready(peer, players):
        status = peer.status()
        return status and status["state"] == "playing" and status["players"] == status["ready"] == players \
            and status["route"] == route and min(status["sent"], status["received"]) > 0

    host = launch("host", owner)
    probe = None if args.restart else probe_mailbox(lobby, owner, code)
    guest = invite(lobby, owner, code)
    if args.restart:
        # Before handing the token to Runtime, inspect a real, two-member
        # snapshot. Never run a second mailbox consumer while the game owns it.
        nonce = secrets.token_hex(16)
        snapshot = lobby.call("Poll", guest, pollNonce=nonce)
        original = snapshot["instanceId"]
        require(re.fullmatch("[a-f0-9]{32}", original) and snapshot["pollNonce"] == nonce
                and 0 < snapshot["pairExpiresInMs"] <= owner["expiresIn"] * 1000, "Invalid pair grant")
        lobby.deny("InvalidField", "Poll", guest, pollNonce="invalid")
        denied = lobby.call("Poll", secrets.token_urlsafe(32), errors=("Unauthorized",), pollNonce=nonce)
        require(not denied["ok"] and denied["instanceId"] == original and denied["pollNonce"] == nonce,
                "Same-instance rejection lost its identity")
        invitation = lobby.call("Invite", owner, playerId=outsider["playerId"])["invite"]
    client = launch("client", guest)
    wait_for("room handshake", lambda: ready(host, 2) and ready(client, 2), 35)
    if probe:
        # The host has now processed further Poll cycles, including the replay.
        require(not lobby.call("Poll", probe)["signals"], "Replayed hello accepted twice")
        lobby.call("Leave", probe)
    identities = {m["player"]: m.get("onlineId") for m in host.status()["members"]}
    require(host.status()["local"] == 1 and client.status()["local"] == 2,
            "NetworkCoop participants did not receive player slots 1 and 2")
    require(identities == {host.status()["local"]: owner["playerId"], client.status()["local"]: guest["playerId"]},
            "RTC links not bound to authenticated room members")
    require(abs(client.height("Amber key") - 1) < .001 and abs(host.height("Vault door") - 1.5) < .001,
            "Unexpected NetworkCoop fixture")
    if args.restart:
        pair = (host, client)
        # Give both games several normal 200 ms Poll cycles after admission.
        # A snapshot from the RTC handshake alone must never grant continuity.
        stable_at = time.monotonic() + 1
        wait_for("post-admission room checks",
                 lambda: all(ready(p, 2) for p in pair) and time.monotonic() >= stable_at, 10)
        prior = [p.status() for p in pair]
        require(all(not s["roomFrozen"] for s in prior), "Healthy lobby reported as frozen")
        lobby.close()
        stopped = time.monotonic()
        replacement = Service("--port", str(lobby.port), registration=False)
        stack.callback(replacement.close)
        require(replacement.port == lobby.port, "Replacement lobby moved to another endpoint")
        nonce = secrets.token_hex(16)
        rejected = replacement.call("Poll", outsider, errors=("Unauthorized",), pollNonce=nonce)
        require(not rejected["ok"] and rejected["instanceId"] != original
                and re.fullmatch("[a-f0-9]{32}", rejected["instanceId"]) and rejected["pollNonce"] == nonce,
                "Restart did not invalidate previous identities on a distinct instance")
        wait_for("both peers detect a real restart",
                 lambda: all((p.status() or {}).get("roomFrozen") for p in pair), 8)
        newcomer = replacement.call("Guest")
        replacement.deny("RoomNotFound", "JoinRoom", newcomer, code=code, invite=invitation)
        replacement.deny("NotInRoom", "Signal", newcomer, to=owner["playerId"], data="outside")
        lobby.private.extend(replacement.private)
        launch("late", newcomer, "room membership or role invalid")

        def survived():
            for peer, old in zip(pair, prior):
                current = peer.status()
                if not current:
                    return False
                require(current["state"] == "playing" and current["route"] == "direct"
                        and current["roomReady"] and current["roomFrozen"] and current["players"] == 2
                        and current["members"] == old["members"] and current["local"] == old["local"],
                        "Frozen direct session changed participants or route")
                if current["tick"] <= old["tick"]:
                    return False
            return time.monotonic() - stopped >= 7

        # Cross the ordinary six-second deadline before triggering gameplay.
        wait_for("original pair beyond lobby outage deadline", survived, 10)
    before = relay.health() if relay else None
    client.send("take", 11)
    wait_for("replicated key", lambda: all(abs(p.height("Amber key") + 10) < .001 for p in (host, client)))
    client.send("open", 12)
    wait_for("replicated door", lambda: all(abs(p.height("Vault door") - 4.7) < .001 for p in (host, client)))
    if args.restart:
        wait_for("same participants after gameplay", survived)
        for peer in pair:
            peer.check_listener()
        client.command("net.suspend")
        client.wait_offline("offline")
        host.wait_offline("failed", "room direct pair unavailable after lobby restart")
        # Even a formerly admitted client cannot resume on stale credentials.
        client.command("net.resume")
        client.wait_offline("failed", "room service rejected request")
        return
    if relay:
        after = relay.health()
        require(after["active"] >= 2 and all(after[k] > before[k] for k in ("forwarded", "delivered")),
                "Gameplay did not move traffic through the relay")
    late = launch("late", invite(lobby, owner, code))
    wait_for("late baseline", lambda: all(ready(p, 3) for p in (host, client, late)) and
             abs(late.height("Vault door") - 4.7) < .001 and abs(late.height("Amber key") + 10) < .001, 35)
    for peer in (host, client, late):
        peer.check_listener()
    lobby.call("Kick", owner, playerId=guest["playerId"])
    wait_for("membership revocation", lambda: (client.raw_status() or {}).get("state") == "failed"
             and ready(host, 2) and ready(late, 2), 15)
    require(all(m.get("onlineId") != guest["playerId"] for m in host.status()["members"]),
            "Revoked member still admitted")

    # While the HTTP worker retries, both peers must continue ticking. As
    # soon as one peer's membership expires it also tears down the RTC link,
    # so the other may observe a disconnect before its own timer expires.
    survivors = (host, late)
    ticks = [p.status()["tick"] for p in survivors]
    stopped = time.monotonic()
    lobby.close()
    wait_for("nonblocking lobby outage", lambda: all(
        (p.status() or {}).get("tick", 0) > tick + 5 for p, tick in zip(survivors, ticks)), 4)

    def expired():
        results = [p.raw_status() for p in survivors]
        return results if all(s and s["state"] == "failed" for s in results) else None

    failures = wait_for("membership timeout", expired, 12)
    require(4.5 <= time.monotonic() - stopped <= 12 and
            any(s["error"] == "room membership timed out" for s in failures),
            "Lobby loss did not enforce the membership deadline")
    require(all(not s["roomReady"] and s["port"] == s["players"] == s["local"] == 0 for s in failures),
            "Expired membership retained a session or opened a listener")
    for peer in survivors:
        peer.check_listener()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, default=OnlineTests.SERVICE, help="WorldOnline.py")
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--relay", type=Path, help="WorldRelay executable, forces relay-only ICE")
    mode.add_argument("--restart", action="store_true", help="Restart WorldOnline under an admitted direct pair")
    parser.add_argument("--artifacts", type=Path, help="Parent directory for sanitized numeric diagnostics")
    args = parser.parse_args()
    OnlineTests.SERVICE = args.server.resolve(strict=True)
    args.runtime = args.runtime.resolve(strict=True)
    if args.relay:
        args.relay = args.relay.resolve(strict=True)
    if args.artifacts:
        args.artifacts.mkdir(parents=True, exist_ok=True)
        args.artifacts = Path(tempfile.mkdtemp(prefix="room-", dir=args.artifacts))
        print(f"Sanitized diagnostics: {args.artifacts}", flush=True)
    with tempfile.TemporaryDirectory(prefix="WorldRoom-") as folder:
        directory = Path(folder)
        project = directory / "projects/default"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        lobby = Service(registration=False)
        lobby.private.extend(["WR1|", "a=ice-pwd:", "a=ice-ufrag:"])
        try:
            with ExitStack() as stack:
                stack.callback(lambda: lobby.close() if lobby.process.poll() is None else None)
                run(args, directory, project, stack, lobby)
        finally:
            for path in directory.iterdir():
                if path.suffix in (".log", ".jsonl", ".json"):
                    data = path.read_bytes()
                    require(not any(value.encode() in data for value in lobby.private),
                            f"Credential or private signal in {path.name}")
            if args.artifacts:
                diagnostics(directory, args.artifacts, lobby.private)
    if args.restart:
        print("PASS lobby restart, original direct pair only, NetworkCoop, late join and stale resume denied")
    else:
        print("PASS private room, no TCP signaling, replay rejection, NetworkCoop, late join, kick and lobby timeout,"
              f" route={'relay' if args.relay else 'direct'}")


if __name__ == "__main__":
    main()
