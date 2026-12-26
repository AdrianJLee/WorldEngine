"""Drive the Luau motion example on two real Runtime clients and WorldServer."""

import argparse
from contextlib import ExitStack
from dataclasses import dataclass
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import free_port, require, wait_for
from RunMultiplayer import Peer, ROOT, SCENE
from ServerOnline import visible_window


BUTTONS = {
    "Forward": (252, 142), "Back": (344, 142), "Right": (160, 142), "Stop": (436, 142),
    "Pause link": (284, 190), "Resume": (120, 106), "Leave": (420, 190),
    # Runtime's network overlay at the 800x600 viewport used by Peer.
    "Not ready": (572, 86), "Ready": (572, 86),
}
COBALT, CORAL = "Cobalt player", "Coral player"
OBJECTS = {COBALT: "996000000000000006", CORAL: "996000000000000007"}


@dataclass(frozen=True)
class Reading:
    player: int
    hz: int
    generation: int
    x: float
    z: float
    gap: float
    ack: int
    pending: int
    corrections: int
    peak: float
    remote_lag: float


class Client(Peer):
    def labels(self):
        self.check()
        return json.loads(self.command("ui.text"))

    def click(self, label):
        wait_for(f"{self.name.name} button {label}", lambda: label in self.labels())
        x, y = BUTTONS[label]
        self.command("ui.click", x=str(x), y=str(y))

    def hud(self, pawn):
        # Parse one submitted frame. A lobby or in-flight reconnect has no readings.
        frame = "\n".join(self.labels())
        seat = re.search(rf"^{pawn.split()[0]} +Player (\d+) +Prediction +(\d+) Hz +Seat (\d+)$", frame, re.M)
        if not seat:
            return None
        position = re.search(r"^Server ([-.\d]+), ([-.\d]+) m +Gap ([.\d]+) m +Ack (\d+) +Pending (\d+)$", frame, re.M)
        stats = re.search(r"^Corrections (\d+) +Peak ([.\d]+) m +Remote peak lag ([.\d]+) m$", frame, re.M)
        require(position and stats, f"Missing motion readings in {frame}")
        return Reading(*map(int, seat.groups()), *map(float, position.groups()[:3]),
                       *map(int, position.groups()[3:]), int(stats[1]), float(stats[2]), float(stats[3]))

    def scene(self, name):
        return json.loads(self.command("scene.get", name=name))

    def location(self, name):
        return self.scene(name)["location"]

    def reject(self, pawn, target, generation, axes, label):
        # The real-time lane can lose or supersede a request. Repeat the probe
        # until we receive a *targeted server response*, never a local failure.
        def attempt():
            if label in self.labels():
                return True
            # Probe ahead of normal traffic but within the current seat's
            # 256-step window. A session tick could itself cause a rejection.
            tick = self.hud(pawn).ack + 128
            self.command("net.send", message="4201", object=OBJECTS[target], data=f"{generation},{tick},{axes}")
            return False
        wait_for(label, attempt, 12)


def ready(peer, count):
    state = peer.status()
    return state and state["state"] == "playing" and state["players"] == state["ready"] == count


def one_unready(peer):
    state = peer.status()
    return state and state["state"] == "waiting" and state["players"] == 2 and state["ready"] == 1


def close_to(a, b):
    return math.dist(a, b) < .003  # positions on the wire are rounded to millimetres


def settled(owner, observer, pawn, target, after=0):
    def sample():
        reading = owner.hud(pawn)
        if not reading or reading.ack <= after or reading.gap > .003:
            return None
        if not close_to([reading.x, target[1], reading.z], target):
            return None
        if all(close_to(p.location(pawn), target) for p in (owner, observer)):
            return reading
    return wait_for(f"{pawn} converged to {target} on owner and observer", sample)


def physics_rate(project, override):
    # Keep the real level, gravity and all other settings. Only change the
    # requested rate in our disposable copy, before either role is cooked.
    manifest = project / "project.we.yaml"
    field = re.compile(r"^physics:[ \t]*\n(?:[ \t]+.*\n)*?[ \t]+fixed_step_hz:[ \t]*(\d+)[ \t]*(?:#.*)?$", re.M)
    text = manifest.read_text(encoding="utf-8-sig")
    rate = field.search(text)
    require(rate, f"Missing physics.fixed_step_hz in {manifest}")
    if override is not None:
        manifest.write_text(text[:rate.start(1)] + str(override) + text[rate.end(1):], encoding="utf-8")
        rate = field.search(manifest.read_text(encoding="utf-8-sig"))
        require(rate and int(rate[1]) == override, "Could not configure the requested fixed rate")
    return int(rate[1])


def play(args, directory, project, packages, stack, expected_hz):
    port = free_port()
    extra = ["--net-emulate", args.emulate] if args.emulate else []

    def start(name):
        server = name == "server"
        role = "server" if server else "client"
        binary = args.server if server else args.runtime
        if packages:
            binary = packages[role] / binary.name
        peer = Peer if server else Client
        return peer(stack, directory, binary, packages.get(role, project), name, port, extra,
                    {"WLD_UI_SCALE": "1"}, capacity=2)

    server = start("server")
    wait_for("dedicated listener", lambda: server.status()["state"] == "waiting")
    blue = start("one")
    wait_for("first seat", lambda: ready(blue, 1) and blue.hud(COBALT), 40)
    red = start("two")
    peers = (server, blue, red)
    wait_for("two ready clients", lambda: all(ready(p, 2) for p in peers), 40)
    if args.emulate:
        require(all(p.status()["emulation"] == args.emulate and p.status()["delayed"] for p in peers),
                "The requested impairment did not delay traffic on all three processes")
    if packages:
        require(all("source=network.wpak" in p.text() for p in peers), "A process ran from loose assets")
    require(not any(visible_window(p.proc.pid) for p in peers), "Visible process window")

    floor, door = blue.scene("Floor"), blue.scene("Vault door")
    cobalt, coral = blue.scene(COBALT), blue.scene(CORAL)
    a, b = cobalt["location"], coral["location"]
    ground = floor["location"][1] + floor["scale"][1] / 2
    for mesh in (cobalt, coral):
        require(abs(mesh["location"][1] - mesh["scale"][1] / 2 - ground) < .001, "Pawn floated above floor")
    first = settled(blue, red, COBALT, a)
    second = settled(red, blue, CORAL, b)
    require(first.player == blue.status()["local"] and second.player == red.status()["local"]
            and first.player != second.player, "Inconsistent ownership")
    require(first.hz == second.hz == expected_hz,
            f"Fixed callbacks ran at {first.hz}/{second.hz} Hz, project requested {expected_hz} Hz")

    red.reject(CORAL, COBALT, first.generation, "1,0", "Not your pawn")
    red.reject(CORAL, CORAL, second.generation, "9,0", "Invalid input")
    require("Not your pawn" not in blue.labels() and "Invalid input" not in blue.labels(), "Leaked rejection")
    settled(blue, red, COBALT, a, first.ack + first.hz // 3)
    settled(red, blue, CORAL, b, second.ack + second.hz // 3)

    # The shipped door is a real, axis-aligned mesh. Cobalt overlaps its X span
    # and should stop at face-to-face contact, before the far edge of the pad.
    wall = door["location"][2] + (door["scale"][2] + cobalt["scale"][2]) / 2
    require(abs(a[0] - door["location"][0]) < (door["scale"][0] + cobalt["scale"][0]) / 2
            and floor["location"][2] - floor["scale"][2] / 4 + cobalt["scale"][2] / 2 < wall < a[2],
            "The fixture no longer exercises the server-only door constraint")
    blue.click("Forward")

    def predicted_motion():
        r = blue.hud(COBALT)
        return r and r.pending > 0 and r.gap > .005 and blue.location(COBALT)[2] < a[2] - .005

    wait_for("local prediction before confirmation", predicted_motion)
    wait_for("remote actor moved towards the door", lambda: red.location(COBALT)[2] < (wall + a[2]) / 2)
    wait_for("server resolved contact", lambda: abs(blue.hud(COBALT).z - wall) < .003)
    wait_for("nonzero replay correction", lambda: blue.hud(COBALT).peak > .005)
    blue.click("Stop")
    contact = settled(blue, red, COBALT, [a[0], a[1], wall], first.ack)
    observer = red.hud(CORAL)
    require(contact.corrections and observer.remote_lag > .005, "No correction or delayed remote pose")
    wait_for("prediction diagnostics agree with the visible correction", lambda:
             blue.status()["corrections"] > 0 and abs(blue.status()["peakCorrectionMm"] - contact.peak * 1000) <= 1)

    # The second client drives its own pawn. Compute the limit from the asset.
    edge = floor["location"][0] + floor["scale"][0] / 4 - coral["scale"][0] / 2
    red.click("Right")
    wait_for("second authority pose at the edge", lambda: abs(red.hud(CORAL).x - edge) < .003)
    red.click("Stop")
    at_edge = [edge, b[1], b[2]]
    previous = settled(red, blue, CORAL, at_edge, max(256, second.ack))
    settled(blue, red, COBALT, [a[0], a[1], wall], contact.ack)

    # Release without disconnecting. The session clock must keep running,
    # while the new seat starts its own input and acknowledgement clock.
    red.click("Not ready")
    wait_for("Coral released while both clients remain connected", lambda:
             all(one_unready(p) for p in peers) and "Waiting for a seat..." in red.labels())
    released_at = json.loads(red.command("net.status"))["tick"]
    red.click("Ready")
    wait_for("both players ready again", lambda: all(ready(p, 2) for p in peers))
    reclaimed = settled(red, blue, CORAL, at_edge)
    now = json.loads(red.command("net.status"))["tick"]
    require(reclaimed.player == previous.player and reclaimed.generation > previous.generation
            and 0 < reclaimed.ack <= now - released_at and reclaimed.pending < 256,
            f"Expected a fresh seat-relative confirmation after tick {released_at}, got {reclaimed} at {now}")
    red.reject(CORAL, CORAL, previous.generation, "-1,0", "Stale seat")
    still = settled(red, blue, CORAL, at_edge, reclaimed.ack + expected_hz // 2)
    require("Stale seat" not in blue.labels(), "Stale-generation rejection leaked to the observer")

    # Moving along the edge misses the door. Both meshes must reach the
    # authored floor limit under fresh, acknowledged input after re-seating.
    far = floor["location"][2] - floor["scale"][2] / 4 + coral["scale"][2] / 2
    require(abs(edge - door["location"][0]) > (door["scale"][0] + coral["scale"][0]) / 2
            and far < b[2], "Coral no longer has a clear path to the far edge")
    red.click("Forward")
    wait_for("reclaimed Coral moving on the authority", lambda: red.hud(CORAL).z < (b[2] + far) / 2)
    wait_for("reclaimed Coral at the far edge", lambda: abs(red.hud(CORAL).z - far) < .003)
    red.click("Stop")
    moved = settled(red, blue, CORAL, [edge, b[1], far], still.ack)
    require(moved.generation == reclaimed.generation and moved.pending < 256,
            f"Lost confirmation while moving the reclaimed pawn: {moved}")

    # Cut a held axis mid-run. Only the server's final frozen location can be
    # used as the next baseline. Poll a fresh ack well past the input timeout.
    blue.click("Back")
    wait_for("moving away from the door", lambda: blue.hud(COBALT).z > wall + .12)
    blue.click("Pause link")
    wait_for("released seat", lambda: ready(server, 1) and ready(red, 1) and "Resume" in blue.labels())
    require(close_to(blue.location(COBALT), a), "Suspended client kept a predicted transform")
    blue.click("Resume")
    wait_for("resumed roster", lambda: all(ready(p, 2) for p in peers), 12)

    def restored():
        r = blue.hud(COBALT)
        return r if r and r.generation > first.generation and r.ack else None

    resumed = wait_for("new generation and confirmed input", restored)
    near = floor["location"][2] + floor["scale"][2] / 4 - cobalt["scale"][2] / 2
    require(resumed.player == first.player and wall + .05 < resumed.z < near - .05,
            f"Resume did not preserve an in-flight authority pose: {resumed}")
    frozen = [a[0], a[1], resumed.z]
    stable = settled(blue, red, COBALT, frozen, resumed.ack + resumed.hz // 2)
    require(stable.peak < .003 and stable.corrections == 0, "Reused pre-suspend prediction history")
    blue.click("Leave")
    def returned_to_menu():
        if not ready(server, 1):
            return False
        labels = blue.labels()
        if "Join [J]" not in labels:
            return False
        require(("Host [H]" in labels) == (not args.packaged) and
                ("Client build" in labels) == args.packaged, "Wrong hosting permission after leave")
        return json.loads(blue.command("net.status"))["state"] == "offline"

    wait_for("left game", returned_to_menu)
    require(close_to(blue.location(COBALT), a) and close_to(blue.location(CORAL), b), "Leave kept old transforms")
    red.click("Leave")
    wait_for("empty server", lambda: server.status()["players"] == 0)
    print(f"PASS motion {first.hz} Hz, {args.emulate or 'direct'}, contact={wall:.3f} m, "
          f"peak correction={contact.peak:.3f} m, remote lag={observer.remote_lag:.3f} m, "
          f"reclaimed ack={previous.ack}->{reclaimed.ack}->{moved.ack}, "
          f"resumed gap={stable.gap:.3f} m, ownership and bounds checked", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, type=Path)
    parser.add_argument("--server", required=True, type=Path)
    parser.add_argument("--project", type=Path, help="Existing generated motion project")
    parser.add_argument("--emulate", choices=("typical", "poor"))
    parser.add_argument("--fixed-hz", type=int, choices=(30, 60), help="Override only the temporary project's physics rate")
    parser.add_argument("--packaged", action="store_true")
    args = parser.parse_args()
    args.runtime, args.server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldMotion-") as tmp:
        directory = Path(tmp)
        project = directory / "projects/default"
        if args.project:
            shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        else:
            subprocess.run([sys.executable, "-B", ROOT / "tools/network/CreateExample.py", "--language", "luau",
                            "--mode", "motion", "--output", project], check=True)
        expected_hz = physics_rate(project, args.fixed_hz)
        packages = {}
        if args.packaged:
            for role in ("server", "client"):
                packages[role] = directory / role
                subprocess.run([sys.executable, "-B", ROOT / "tools/network/PackageRole.py", "--module", "skeleton",
                                "--server", args.server, "--runtime", args.runtime, "--role", role,
                                "--scene", SCENE, "--project", project, "--output", packages[role]],
                               check=True, creationflags=subprocess.CREATE_NO_WINDOW)
            project.rename(directory / "source-unmounted")
        with ExitStack() as peers:
            play(args, directory, project, packages, peers, expected_hz)


if __name__ == "__main__":
    main()
