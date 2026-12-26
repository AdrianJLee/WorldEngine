"""Drive the two-player Luau vault range on a dedicated or playable authority."""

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


KEY, PUSHER, SHOOTER = "996000000000000005", "996000000000000006", "996000000000000007"
BOX, TARGET = "Range crate", "Range target"
BLUE, RED = "Cobalt player", "Coral player"
BUTTONS = {"Fire [F]": 108, "Push [D]": 72, "Reset [R]": 324}
NUMBER = r"(-?\d+\.\d+)"
VEC = ", ".join([NUMBER] * 3)


@dataclass(frozen=True)
class Reading:
    role: str
    player: int
    round: int
    hz: int
    tick: int
    pusher: float
    box: tuple
    velocity: tuple
    fall: float
    contact: float
    impulse_speed: float
    shots: int
    result: str
    distance: float
    sampled: int
    age: int
    eye: tuple
    labels: list


class Player(Peer):
    def labels(self):
        self.check()
        return json.loads(self.command("ui.text"))

    def scene(self, name):
        return json.loads(self.command("scene.get", name=name))

    def click(self, label):
        wait_for(label, lambda: label in self.labels())
        self.command("ui.click", x=str(BUTTONS[label]), y="230")

    def reject(self, pawn, data, reason):
        self.command("net.send", message="4401", object=pawn, data=data)
        wait_for(reason, lambda: reason in self.labels())

    def hud(self):
        labels = self.labels()
        text = "\n".join(labels)
        seat = re.search(r"^(Cobalt|Coral) +Player (\d+) +Round (\d+) +(\d+) Hz$", text, re.M)
        if not seat:
            return None
        step = re.search(rf"^Step (\d+) +Cobalt X {NUMBER} m +Crate {VEC} m$", text, re.M)
        velocity = re.search(rf"^Velocity {VEC} m/s +Fall {NUMBER} m/s$", text, re.M)
        contact = re.search(rf"^Contact X {NUMBER} m +Crate speed {NUMBER} m/s$", text, re.M)
        shot = re.search(rf"^Shot (\d+) +(\w+) +{NUMBER} m +Step (\d+) +Age (\d+)$", text, re.M)
        eye = re.search(rf"^Eye {VEC} m$", text, re.M)
        require(step and velocity and contact and shot and eye, f"Incomplete range HUD: {text}")
        return Reading(seat[1], *map(int, seat.groups()[1:]), int(step[1]), float(step[2]),
                       tuple(map(float, step.groups()[2:])), tuple(map(float, velocity.groups()[:3])),
                       float(velocity[4]), float(contact[1]), float(contact[2]), int(shot[1]), shot[2],
                       float(shot[3]), int(shot[4]), int(shot[5]), tuple(map(float, eye.groups())), labels)


def fixture(project):
    entities = project / "assets/levels/NetworkCoop/entities"

    def read(uuid, field):
        path = entities / f"{uuid}.entity"
        found = re.search(rf"^    {field}: (.+)$", path.read_text(encoding="utf-8-sig"), re.M)
        require(found, f"Missing {field} in {path}")
        return json.loads(found[1])

    for suffix in ("008", "009", "010"):
        uuid = KEY[:-3] + suffix
        require(read(uuid, "HalfExtents") == [.5] * 3 and read(uuid, "Offset") == [0] * 3,
                "Expected the stage's unit box colliders to match the rendered meshes")
    manifest = (project / "project.we.yaml").read_text(encoding="utf-8-sig")
    gravity = float(re.search(r"^  gravity: ([-.\d]+)", manifest, re.M)[1])
    return read(KEY, "Lift"), read(KEY[:-3] + "009", "Location"), gravity


def inverse_rotation(vector, rotation):
    # scene.get reports GLM Euler angles in radians. Undo Z, Y, X in order.
    local = list(vector)
    for axis in (2, 1, 0):
        i, j = (axis + 1) % 3, (axis + 2) % 3
        c, s = math.cos(rotation[axis]), math.sin(rotation[axis])
        local[i], local[j] = c * local[i] + s * local[j], -s * local[i] + c * local[j]
    return local


def entry(eye, mesh):
    # Independent slab intersection against the actual oriented mesh.
    origin = inverse_rotation([a - b for a, b in zip(eye, mesh["location"])], mesh["rotation"])
    direction = inverse_rotation((0, 0, -1), mesh["rotation"])
    near, far = 0, math.inf
    for start, slope, size in zip(origin, direction, mesh["scale"]):
        half = size / 2
        if abs(slope) < 1e-8:
            if abs(start) > half:
                return math.inf
            continue
        a, b = (-half - start) / slope, (half - start) / slope
        near, far = max(near, min(a, b)), min(far, max(a, b))
    return near if near <= far else math.inf


def ready(peer, count):
    state = peer.status()
    return state and state["state"] == "playing" and state["players"] == state["ready"] == count


def aligned(players, name, position):
    return all(math.dist(p.scene(name)["location"], position) < .004 for p in players)


def fire(players, before, expected):
    blue, red = players
    # A packet can arrive outside the 250 ms window under the poor preset.
    # Retry only on an explicit refusal, never silently replace a valid miss.
    for _ in range(8):
        sent_after = red.hud().tick
        red.click("Fire [F]")

        def reply():
            f = red.hud()
            if f and (f.shots > before or (f.tick > sent_after and "Shot expired. Fire again." in f.labels)):
                return f

        shot = wait_for("accepted or explicitly expired shot", reply)
        if shot.shots > before:
            break
    require(shot.shots == before + 1 and shot.result == expected, f"Unexpected shot: {shot}")
    require(0 < shot.age <= shot.hz // 4 and shot.sampled > 0, f"Bad historical step: {shot}")
    def received():
        f = blue.hud()
        return f if f and f.shots == shot.shots else None

    other = wait_for("shot reached pusher", received)
    require((other.result, other.sampled, other.age, other.eye, other.distance) ==
            (shot.result, shot.sampled, shot.age, shot.eye, shot.distance), "Divergent shot feedback")
    return shot


def play(args, directory, project, packages, stack, geometry):
    port = free_port()
    extra = ["--net-emulate", args.emulate] if args.emulate else []

    def launch(name):
        role = name if name in ("host", "server") else "client"
        binary = args.server if role == "server" else args.runtime
        if packages:
            binary = packages[role] / binary.name
        cls = Peer if role == "server" else Player
        return cls(stack, directory, binary, packages.get(role, project), name, port, extra,
                   {"WLD_UI_SCALE": "1"}, capacity=2)

    lift, spawn, gravity = geometry
    authority = launch("host" if args.listen else "server")
    if not args.listen:
        wait_for("dedicated listener", lambda: authority.status()["state"] == "waiting")
    blue = authority if args.listen else launch("one")
    wait_for("first seat", lambda: ready(blue, 1) and "Waiting for two ready players." in blue.labels(), 40)
    red = launch("two")
    players = (blue, red)
    peers = players if args.listen else (authority, *players)
    wait_for("two participants", lambda: all(ready(p, 2) for p in peers), 40)
    wait_for("crate landed on both screens", lambda: "Push [D]" in blue.labels() and "Fire [F]" in red.labels())
    initial, second = blue.hud(), red.hud()
    require(initial.role == "Cobalt" and second.role == "Coral" and initial.player == blue.status()["local"]
            and second.player == red.status()["local"] and initial.player != second.player
            and initial.round == second.round and initial.hz == second.hz, "Bad seats or clocks")
    if packages:
        require(all("source=network.wpak" in p.text() for p in peers), "A process ran from loose assets")
    require(not any(visible_window(p.proc.pid) for p in peers), "Visible process window")
    if args.emulate:
        require(all(p.status()["emulation"] == args.emulate and p.status()["delayed"] for p in peers),
                "The impairment did not affect every process")
    require(all(any(re.fullmatch(rf"{args.emulate or 'off'} +RTT \d+ ms", text) for text in f.labels)
                for f in (initial, second)), "Missing network readings")

    floor, collider = blue.scene("Floor"), blue.scene("Range floor collider")
    require(all(floor[field] == collider[field] for field in ("location", "rotation", "scale")),
            "Physical floor and visible floor disagree")
    ground = floor["location"][1] + floor["scale"][1] / 2
    wait_for("replicated resting pose", lambda: aligned(players, BOX, initial.box))
    box, plate = blue.scene(BOX), blue.scene(TARGET)
    pusher, shooter = blue.scene(BLUE), blue.scene(RED)
    closed, lock = blue.scene("Vault door")["location"], blue.scene("Amber key")["location"]
    rest = ground + box["scale"][1] / 2
    free_fall = math.sqrt(-2 * gravity * (spawn[1] - rest))
    require(-1.1 * free_fall < initial.fall < -.8 * free_fall and abs(initial.box[1] - rest) < .025
            and abs(initial.box[0] - spawn[0]) < .005 and abs(initial.box[2] - spawn[2]) < .005,
            f"Bad gravity, landing or unsolicited lateral motion: {initial}")
    for pawn in (pusher, shooter):
        require(abs(pawn["location"][1] - pawn["scale"][1] / 2 - ground) < .003, "Floating player")
    eye = shooter["location"].copy()
    eye[1] += shooter["scale"][1] * .3
    cover_distance, target_distance = entry(eye, box), entry(eye, plate)
    require(0 < cover_distance < target_distance < floor["scale"][2], "No cover in front of the target")
    require(abs(pusher["location"][2] - initial.box[2]) < .003, "Pusher outside the crate's lane")

    # No drive input while real fixed steps and rejected commands go by.
    r = initial.round
    red.reject(PUSHER, f"{r},1,push,{second.tick}", "Not your pawn.")
    red.reject(SHOOTER, f"{r},1,push,{second.tick}", "Wrong role or command.")
    wait_for("a full second of neutral input", lambda: red.hud().tick >= second.tick + second.hz)
    red.reject(SHOOTER, f"{r},1,fire,{second.tick}", "Shot expired. Fire again.")
    red.reject(SHOOTER, f"{r},1,fire,9007199254740991", "Invalid shot time.")
    idle = blue.hud()
    require(not idle.shots and not idle.impulse_speed and math.dist(initial.box, idle.box) < .005
            and math.dist(idle.velocity, (0, 0, 0)) < .02 and abs(initial.pusher - idle.pusher) < .001
            and "Invalid shot time." not in idle.labels and aligned(players, BOX, idle.box),
            f"Unauthorized movement or leaked rejection: {idle}")
    blocked = fire(players, 0, "Blocked")
    require(math.dist(blocked.eye, eye) < .003 and abs(blocked.distance - cover_distance) < .008,
            f"Historical ray missed the front face: {blocked}")
    red.reject(SHOOTER, f"{r},1,fire,{blocked.sampled}", "Out of sequence.")
    require(all(p.hud().shots == 1 for p in players) and aligned(players, "Vault door", closed),
            "Blocked or duplicate shot opened the vault")

    blue.click("Push [D]")
    wait_for("positive contact velocity", lambda: blue.hud().impulse_speed > 0)

    def settled():
        f = blue.hud()
        if not f or f.box[0] <= initial.box[0] + box["scale"][0] / 2 or math.dist(f.velocity, (0, 0, 0)) > .02:
            return None
        return f if aligned(players, BOX, f.box) else None

    pushed = wait_for("crate cleared the firing lane and stopped on both clients", settled)
    contact_x = idle.box[0] - (box["scale"][0] + pusher["scale"][0]) / 2
    require(abs(pushed.contact - contact_x) < .01 and pushed.pusher > contact_x > idle.pusher
            and pushed.impulse_speed * (pushed.box[0] - idle.box[0]) > 0
            and abs(pushed.box[2] - idle.box[2]) < .04 and abs(pushed.box[1] - rest) < .025,
            f"Incorrect contact or push: {pushed}")
    final = [pushed.pusher, *pusher["location"][1:]]
    wait_for("replicated pusher", lambda: aligned(players, BLUE, final))
    require(all(math.isinf(entry(eye, p.scene(BOX))) for p in players), "Crate still occludes the ray")
    hit = fire(players, 1, "Hit")
    require(hit.sampled > blocked.sampled and math.dist(hit.eye, eye) < .003
            and abs(hit.distance - target_distance) < .005, f"Wrong target distance: {hit}")
    for pos in (closed, lock):
        pos[1] += lift
    wait_for("door and key lifted", lambda: aligned(players, "Vault door", closed) and aligned(players, "Amber key", lock))
    require(aligned(players, BOX, pushed.box), "Rewind changed the live body")

    blue.click("Reset [R]")
    wait_for("new round", lambda: all((f := p.hud()) and f.round == r + 1 and not f.shots for p in players))
    wait_for("second real fall", lambda: "Push [D]" in blue.labels() and aligned(players, BOX, idle.box))
    red.reject(SHOOTER, f"{r},2,fire,{hit.sampled}", "Stale round.")
    closed[1] -= lift
    wait_for("restored level", lambda: aligned(players, BLUE, pusher["location"]) and aligned(players, "Vault door", closed))
    require(all(p.hud().shots == 0 for p in players), "Previous shot survived reset")
    print(f"PASS range {'host' if args.listen else 'dedicated'}, {args.emulate or 'direct'}, "
          f"fall={initial.fall:.3f} m/s, contact={pushed.contact:.3f} m, "
          f"dx={pushed.box[0] - idle.box[0]:.3f} m, cover={blocked.distance:.3f} m, "
          f"target={hit.distance:.3f} m, ages={blocked.age}/{hit.age} steps", flush=True)
    return peers


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--project", type=Path, help="Existing generated range project")
    parser.add_argument("--listen", action="store_true", help="Use a playable Runtime host")
    parser.add_argument("--packaged", action="store_true")
    parser.add_argument("--emulate", choices=("typical", "poor"))
    args = parser.parse_args()
    args.runtime, args.server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldRange-") as tmp:
        directory = Path(tmp)
        project = directory / "projects/default"
        if args.project:
            shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        else:
            subprocess.run([sys.executable, "-B", ROOT / "tools/network/CreateExample.py", "--language", "luau",
                            "--mode", "range", "--output", project], check=True)
        geometry = fixture(project)
        packages = {}
        if args.packaged:
            for role in ("host" if args.listen else "server", "client"):
                packages[role] = directory / role
                subprocess.run([sys.executable, "-B", ROOT / "tools/network/PackageRole.py", "--module", "skeleton",
                                "--server", args.server, "--runtime", args.runtime, "--role", role,
                                "--scene", SCENE, "--project", project, "--output", packages[role]],
                               check=True, creationflags=subprocess.CREATE_NO_WINDOW)
            project.rename(directory / "source-unmounted")
        with ExitStack() as stack:
            peers = play(args, directory, project, packages, stack, geometry)
        for p in peers:
            require("[Net] callback" not in p.text(), f"Failed network callback on {p.name}")


if __name__ == "__main__":
    main()
