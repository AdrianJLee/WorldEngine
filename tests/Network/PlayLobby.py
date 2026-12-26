"""Play NetworkCoop from the offline menu with two real hidden Runtime windows."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import free_port, require, wait_for
from OnlineTests import HOST
from RunMultiplayer import Peer, ROOT, SCENE
from ServerOnline import Game, Lobby, hidden, visible_window


ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
HOME = "Signed in as guest"
BUSY = "Contacting WorldOnline..."
# Real button centres at 1x UI scale. Every click is gated by the text drawn
# by the previous frame and checked against a visible result or game state.
BUTTONS = {
    "Online lobby": (200, 222), "Play as guest": (200, 130), "Back to local": (200, 226),
    "Create room": (114, 130), "Enter code": (286, 130), "Find match": (200, 166),
    "Delete": (82, 278), "Join room": (200, 278), "Ready": (114, 190),
    "Unready": (114, 190), "Start game": (286, 190), "Leave room": (200, 230),
    "Cancel match": (200, 130), "Leave game": (200, 222), "Reconnect": (200, 130),
    "Take key": (114, 180), "Open door": (286, 180),
}


class Player(Peer):
    def __init__(self, stack, directory, runtime, project, name):
        self.name = directory / name
        self.log = self.name.with_suffix(".log")
        self.stop = self.name.with_suffix(".stop")
        self.port = free_port()
        self.seq = 0
        self.connection = self.stream = None
        env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
        env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="800x600", WLD_UI_SCALE="1",
                   WLD_RESTORE_WINDOWS="none", WLD_LOG_FILE=str(self.name.with_suffix(".engine.log")))
        # No role, readiness, identity, admission ticket or host address on the
        # command line. Only the lobby's real buttons can create a session.
        cmd = [runtime, "--project", project, "--net-scene", SCENE, "--net-stop", self.stop,
               f"--ai-control={self.port}"]
        with self.log.open("wb") as output:
            self.proc = subprocess.Popen(cmd, cwd=directory, env=env, stdout=output,
                                         stderr=subprocess.STDOUT, **hidden())
        stack.callback(self.close)

        def connect():
            self.check()
            try:
                return socket.create_connection((HOST, self.port), 1)
            except OSError:
                return None

        self.connection = wait_for(name + " control", connect, 60)
        self.connection.settimeout(12)
        self.stream = self.connection.makefile("rb")
        self.expect("Online lobby")
        require(self.status()["state"] == "offline", "Game started networking before login")
        require(not visible_window(self.proc.pid), "Runtime showed a visible window")

    def status(self):
        self.check()
        return json.loads(self.command("net.status"))

    def labels(self):
        self.check()
        labels = json.loads(self.command("ui.text"))
        require(not any(re.search(r"[a-zA-Z0-9_-]{43}|[0-9a-f]{24}|WR1\|", label) for label in labels),
                "Private identity, credential or signalling data displayed in the lobby")
        return labels

    def expect(self, *labels):
        def check():
            actual = self.labels()
            return actual if BUSY not in actual and all(label in actual for label in labels) else None
        return wait_for(self.name.name + " UI " + labels[0].split(":")[0], check, 40)

    def click(self, label):
        self.expect(label)
        if label in BUTTONS:
            x, y = BUTTONS[label]
        else:
            index = ALPHABET.index(label)
            x, y = 48 + index % 8 * 44, 130 + index // 8 * 36
        self.command("ui.click", x=str(x), y=str(y))

    def playing(self, count):
        status = self.status()
        return status["state"] == "playing" and status["players"] == status["ready"] == count

    def offline(self):
        self.expect(HOME)
        require(self.status()["state"] == "offline", "Return to lobby kept a session")
        require(abs(self.height("Amber key") - 1) < .001 and abs(self.height("Vault door") - 1.5) < .001,
                "Leaving the game did not restore the authored vault")


def play_vault(collector, teammate):
    players = (collector, teammate)
    wait_for("both players ready", lambda: all(p.playing(2) for p in players), 40)
    for player in players:
        player.expect("Take key", "Open door", "Leave game")
        require(abs(player.height("Amber key") - 1) < .001 and abs(player.height("Vault door") - 1.5) < .001,
                "Round did not begin at the NetworkCoop fixture positions")
    collector.click("Take key")
    wait_for("key removed on both peers", lambda: all(abs(p.height("Amber key") + 10) < .001 for p in players))
    wait_for("private inventory", lambda: any("Inventory: key" in t for t in collector.labels()))
    require(not any("Inventory: key" in t for t in teammate.labels()), "Leaked private inventory")
    if collector.status()["role"] == "client":
        before = collector.status()["local"]
        collector.command("net.suspend")
        collector.expect("Reconnect")
        wait_for("authority retained the key during interruption",
                 lambda: teammate.status()["players"] == 1 and abs(teammate.height("Amber key") + 10) < .001)
        collector.click("Reconnect")
        wait_for("ready after reconnect", lambda: all(p.playing(2) for p in players), 40)
        require(collector.status()["local"] == before, "Reconnect did not restore the same player")
        wait_for("key restored after reconnect", lambda:
                 abs(collector.height("Amber key") + 10) < .001 and
                 any("Inventory: key" in t for t in collector.labels()))
        require(not any("Inventory: key" in t for t in teammate.labels()), "Restored key leaked")
    teammate.click("Open door")
    teammate.expect("You need the key.")
    require(all(abs(p.height("Vault door") - 1.5) < .001 for p in players), "Non-owner opened the door")
    collector.click("Open door")
    wait_for("door raised on both peers", lambda: all(abs(p.height("Vault door") - 4.7) < .001 for p in players))
    wait_for("key consumed", lambda: any("Inventory: empty" in t for t in collector.labels()))


def play_room(lobby, observer, host, guest):
    host.click("Create room")
    labels = host.expect("Host (you) - Not ready", "Waiting for a teammate...")
    code, = [t[6:] for t in labels if re.fullmatch(f"Room: [{ALPHABET}]{{8}}", t)]

    def occupancy(count):
        rooms = lobby.call("ListRooms", observer, search=code)["rooms"]
        return not rooms if not count else len(rooms) == 1 and rooms[0]["code"] == code and rooms[0]["count"] == count

    require(occupancy(1), "Displayed code did not identify the created room")
    guest.click("Enter code")
    guest.expect("Code: ________")
    guest.click("Join room")
    guest.expect("Enter all eight characters.")
    wrong = code[:-1] + ("B" if code[-1] == "A" else "A")
    for index, character in enumerate(wrong, 1):
        guest.click(character)
        guest.expect("Code: " + wrong[:index].ljust(8, "_"))
    guest.click("Join room")
    guest.expect("Room not found. Check the code.")
    require(occupancy(1), "A wrong code admitted a player")
    guest.click("Delete")
    guest.expect("Code: " + code[:-1] + "_")
    guest.click(code[-1])
    guest.expect("Code: " + code)
    guest.click("Join room")
    guest.expect("Guest (you) - Not ready", "Host - Not ready")
    host.expect("Guest - Not ready")
    require(occupancy(2), "Roster did not reflect the actual room")
    guest.click("Ready")
    host.expect("Guest - Ready")
    host.click("Ready")
    host.expect("Start game")
    guest.expect("Host - Ready", "Unready")
    guest.click("Unready")
    require("Start game" not in host.expect("Guest - Not ready"), "Start enabled before both ready")
    guest.click("Ready")
    host.click("Start game")
    play_vault(guest, host)
    for player in (host, guest):
        status = player.status()
        require(status["signaling"] == "room" and status["roomReady"] and status["port"] == 0,
                "Failed to enter through room signalling")
    require(host.status()["role"] == "host" and guest.status()["role"] == "client", "Wrong authority")
    host.click("Leave game")
    host.offline()
    guest.offline()
    wait_for("vacated room", lambda: occupancy(0))


def play_match(args, stack, directory, project, lobby, observer, first, second):
    first.click("Find match")
    first.click("Cancel match")
    first.expect(HOME, "Match cancelled.")
    second.click("Find match")
    second.expect("Cancel match")
    port = free_port()
    server = Game(stack, directory, args.server, project, "server", port, lobby.private)
    server.wait("first ticket admission", lambda s: s["lease"] == "ready" and s["players"] == 1)
    wait_for("queued player joined", lambda: second.playing(1))
    # An unobserved stale reservation from the cancelled request would occupy
    # the last seat. Probe it through the public API, then give it back.
    probe = lobby.call("FindMatch", observer, capacity=2)
    require(probe["state"] == "reserved" and probe["match"]["endpoint"] == f"{HOST}:{port}",
            "Cancelled request still holds the other seat")
    require(lobby.call("Cancel", observer)["state"] == "idle", "Probe could not return its seat")
    first.click("Find match")
    status = server.wait("both ticket admissions", lambda s: s["players"] == s["ready"] == 2)
    require(len({m.get("onlineId") for m in status["members"] if m.get("onlineId")}) == 2,
            "Server did not bind two distinct authenticated guests")
    for player in (first, second):
        status = player.status()
        require(status["role"] == "client" and status["port"] == port, "Did not join assigned server")
    play_vault(first, second)
    for player in (first, second):
        player.click("Leave game")
        player.offline()
        player.click("Back to local")
        player.expect("Online lobby", "Client build" if args.packaged and player is second else "Host local")
        require(not visible_window(player.proc.pid), "A Runtime window became visible")
    server.wait("empty session", lambda s: s["players"] == 0)


def run(args, directory, project, stack):
    # The first explicit sign-in must recover if the service is not running.
    port = free_port()
    policy = {"services": {"online": {"protocol": "http", "host": HOST, "port": port,
                                       "allowInsecure": True, "timeoutMs": 1800, "concurrency": 1}}}
    (project / "network.services.json").write_text(json.dumps(policy), encoding="utf-8")
    if args.packaged:
        for role in ("host", "client", "server"):
            subprocess.run([sys.executable, "-B", ROOT / "tools/network/PackageRole.py",
                            "--project", project, "--scene", SCENE, "--module", "skeleton",
                            "--runtime", args.runtime, "--server", args.server,
                            "--role", role, "--output", directory / role], check=True, **hidden())
        project.rename(directory / "unmounted")
        project = directory / "server"
        args.server = project / "WorldServer.exe"
        host = Player(stack, directory, directory / "host/Runtime.exe", directory / "host", "host")
        guest = Player(stack, directory, directory / "client/Runtime.exe", directory / "client", "guest")
        host.expect("Host local")
        require("Host local" not in guest.expect("Client build", "Join local"), "Client offered local hosting")
    else:
        host = Player(stack, directory, args.runtime, project, "host")
        guest = Player(stack, directory, args.runtime, project, "guest")
    host.click("Online lobby")
    host.click("Play as guest")
    wait_for("visible and recoverable sign-in error",
             lambda: any("Try again." in text for text in host.labels()))
    lobby = Lobby(stack, [secrets.token_urlsafe(32)], port)
    observer = lobby.call("Guest")
    guest.click("Online lobby")
    for player in (host, guest):
        player.click("Play as guest")
        player.expect(HOME)
    if args.packaged:
        require("Create room" not in guest.expect("Client build", "Enter code", "Find match"),
                "Client offered to create a room")
        guest.command("ui.click", x="114", y="130")
        guest.expect(HOME, "Client build")
        require(not lobby.call("ListRooms", observer)["rooms"], "Client created an unusable room")
    play_room(lobby, observer, host, guest)
    play_match(args, stack, directory, project, lobby, observer, host, guest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, type=Path)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--packaged", action="store_true", help="Use separate client, host and server releases")
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    args = parser.parse_args()
    args.runtime, args.server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldLobby-") as folder:
        directory = Path(folder)
        project = directory / "projects/default"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        with ExitStack() as stack:
            run(args, directory, project, stack)
    print("PASS offline lobby, retry, room code, readiness, play, leave, queue cancellation and ticket admission")


if __name__ == "__main__":
    main()
