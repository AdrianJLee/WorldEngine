"""Play the turn-based NetworkCoop project with two players and a late spectator."""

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


KEY = "996000000000000005"
SEATS = ("Cobalt", "Coral")
PAWNS = dict(zip(SEATS, ("996000000000000006", "996000000000000007")))
ROLES = (*SEATS, "Spectator")


@dataclass(frozen=True)
class Frame:
    deal: int
    version: int
    active: str
    seconds: int
    moves: int
    role: str
    player: int
    cards: tuple
    labels: list


class Player(Peer):
    def labels(self):
        self.check()
        return json.loads(self.command("ui.text"))

    def frame(self):
        labels = self.labels()
        text = "\n".join(labels)
        turn = re.search(r"^Deal (\d+) +Turn (\d+) +(Cobalt|Coral|Complete) +(\d+) s$", text, re.M)
        if not turn:
            return None
        role = re.search(r"^(Cobalt|Coral|Spectator) +Player (\d+)$", text, re.M)
        locks = re.search(r"^Locks (\d+) / 4 +", text, re.M)
        require(role and locks, "Incomplete public turn HUD")
        cards = tuple(re.findall(r"^(?:Play|Card) (\d{8})$", text, re.M))
        return Frame(int(turn[1]), int(turn[2]), turn[3], int(turn[4]), int(locks[1]),
                     role[1], int(role[2]), cards, labels)

    def click(self, card):
        f = self.frame()
        require(f and f.role == f.active and f"Play {card}" in f.labels, "Expected a playable private card")
        self.command("ui.click", x=str(120 + 184 * f.cards.index(card)), y="182")

    def reject(self, payload, reason):
        # Use a new transport sequence every time. Duplicates must reach
        # NetTurn's command cache, not disappear in transport deduplication.
        self.command("net.send", message="4301", object=KEY, data=payload)
        wait_for(reason, lambda: reason in self.labels())

    def scene(self, name):
        return json.loads(self.command("scene.get", name=name))


def ready(peer, count):
    state = peer.status()
    return state and state["state"] == "playing" and state["players"] == state["ready"] == count


def synchronized(players, moves, version=None):
    frames = [p.frame() for p in players]
    if not all(frames):
        return None
    lead = frames[0]
    if version is not None and lead.version != version:
        return None
    if not all(f.moves == moves and (f.deal, f.version, f.active) == (lead.deal, lead.version, lead.active)
               for f in frames):
        return None
    if sum(len(f.cards) for f in frames[:2]) != 4 - moves:
        return None
    for role, peer, f in zip(ROLES, players, frames):
        require(f.role == role and f.player == peer.status()["local"], "Incorrect local identity or seat")
        require(not any(label.startswith("Play ") for label in f.labels) or f.active == role,
                "Inactive seat has a play button")
        if role == "Spectator":
            require(not f.cards and "Watching the puzzle. Both hands are private." in f.labels,
                    "Spectator received a hand")
    return frames


def check_private(players, frames, original):
    # Check every visible string, and independently inspect the actual inbound
    # field object ids. A hidden widget alone cannot prove owner-only delivery.
    for peer, f in zip(players, frames):
        others = set().union(*(cards for role, cards in original.items() if role != f.role))
        require(not any(card in label for label in f.labels for card in others), "A foreign card reached the HUD")
        status = json.loads(peer.command("net.status"))
        require(not status["truncated"], "Cannot prove routing with truncated network diagnostics")
        received = {row["object"] for row in status["traffic"] if row["id"] == 4304 and row["in"]}
        expected = {PAWNS[f.role]} if f.role in PAWNS and status["role"] != "host" else set()
        require(received == expected, "Unexpected private field routing")


def geometry(players, key, door, lift, moves):
    start = key["location"]
    lock = door["location"].copy()
    lock[2] += (key["scale"][2] + door["scale"][2]) / 2
    target = [a + (b - a) * moves / 4 for a, b in zip(start, lock)]
    slab = door["location"].copy()
    if moves == 4:
        slab[1] += lift
        target[1] += lift
    # The authored meshes are axis aligned. Their nearest faces must touch
    # once the key is docked, including after the configured lift.
    def aligned():
        return all(math.dist(p.scene("Amber key")["location"], target) < .002 and
                   math.dist(p.scene("Vault door")["location"], slab) < .002 for p in players)
    wait_for(f"replicated key and door at lock {moves}", aligned)


def play(args, directory, project, packages, stack, lift):
    port = free_port()
    extra = ["--net-emulate", args.emulate] if args.emulate else []

    def start(name):
        role = name if name in ("server", "host") else "client"
        binary = args.server if role == "server" else args.runtime
        if packages:
            binary = packages[role] / binary.name
        peer = Peer if role == "server" else Player
        return peer(stack, directory, binary, packages.get(role, project), name, port, extra,
                    {"WLD_UI_SCALE": "1"}, capacity=3)

    authority = start("host" if args.listen else "server")
    if not args.listen:
        wait_for("dedicated listener", lambda: authority.status()["state"] == "waiting")
    blue = authority if args.listen else start("one")
    wait_for("first ready seat", lambda: ready(blue, 1) and "Waiting for two ready players." in blue.labels(), 40)
    key, door = blue.scene("Amber key"), blue.scene("Vault door")
    require(key["location"][2] > door["location"][2] + (key["scale"][2] + door["scale"][2]) / 2,
            "Authored key must start in front of the lock")
    red = start("two")
    initial = wait_for("both private hands", lambda: synchronized((blue, red), 0), 40)
    original = {f.role: f.cards for f in initial}
    require(all(len(hand) == 2 for hand in original.values()) and len(set().union(*original.values())) == 4,
            "Deal did not issue two distinct cards to each seat")
    viewer = start("watch")
    players = (blue, red, viewer)
    peers = players if args.listen else (authority, *players)
    wait_for("late observer ready", lambda: all(ready(p, 3) for p in peers), 40)
    if args.emulate:
        require(all(p.status()["emulation"] == args.emulate and p.status()["delayed"] for p in peers),
                "Traffic was not impaired on every peer")
    if packages:
        require(all("source=network.wpak" in p.text() for p in peers), "A process ran from loose assets")
    require(not any(visible_window(p.proc.pid) for p in peers), "Visible process window")

    def counting():
        frames = synchronized(players, 0)
        if frames and min(f.seconds for f in frames) >= 4:
            return frames

    baseline = wait_for("active countdown on all peers", counting, 40)
    check_private(players, baseline, original)
    require(all(f.deal == initial[0].deal and f.cards == original.get(f.role, ()) for f in baseline),
            "Late join replaced the deal")
    require(all(any(re.fullmatch(rf"{args.emulate or 'off'} +RTT \d+ ms", line) for line in f.labels)
                for f in baseline), "Missing transport readings")
    old = baseline[0]
    wait_for("countdown advanced", lambda: 0 < blue.frame().seconds < old.seconds)
    expired = wait_for("real turn timeout", lambda: synchronized(players, 0, old.version + 1), 45)
    require(expired[0].active != old.active and all("Time expired. Turn passed." in f.labels for f in expired),
            "Timeout did not rotate the active seat")
    require(all(f.cards == original.get(f.role, ()) for f in expired), "Timeout consumed a card")
    v, deal = expired[0].version, old.deal
    active = SEATS.index(expired[0].active)
    current, other = players[active], players[1 - active]
    card = expired[active].cards[0]
    viewer.reject(f"{deal},1,{v},1", "Spectators cannot play.")
    other.reject(f"{deal},1,{v},{expired[1 - active].cards[0]}", "Wait for your turn.")
    current.reject(f"{deal},1,{old.version},{card}", "Turn expired.")
    current.reject(f"{deal},2,{v},{card}", "Action out of sequence.")
    current.reject(f"{deal},1,{v},1", "Card not in your hand.")
    current.reject(f"{deal},1,{v},4294967296", "Invalid action.")
    wrong = (max if v % 2 else min)(expired[active].cards)
    current.click(wrong)
    wait_for("wrong clue", lambda: "Check the higher / lower clue." in current.labels())
    before = synchronized(players, 0, v)
    require(before and all(f.cards == original.get(f.role, ()) for f in before), "Rejected action changed the deal")
    require("Spectators cannot play." in before[2].labels and "Wait for your turn." in before[1 - active].labels,
            "A targeted response reached another peer")
    geometry(players, key, door, lift, 0)

    remaining = {role: list(cards) for role, cards in original.items()}
    for moves in range(1, 5):
        actor = players[active]
        role = SEATS[active]
        hand = remaining[role]
        command = 3 - len(hand)
        choice = (min if v % 2 else max)(hand)
        clue = "Play your last card." if len(hand) == 1 else (
            "Play the lower card." if v % 2 else "Play the higher card.")
        require(clue in actor.labels(), "Active player's clue disagrees with the turn")
        actor.click(choice)
        hand.remove(choice)
        wait_for("targeted success", lambda: "Card accepted." in actor.labels())
        after = wait_for("synchronized lock advance", lambda: synchronized(players, moves, v + 1))
        require(all(list(f.cards) == remaining.get(f.role, []) for f in after),
                "Wrong card removed or teammate's hand changed")
        require(all("Card accepted." not in f.labels for f in after if f.role != role),
                "Success leaked to another player")
        require(after[0].active == (SEATS[1 - active] if moves < 4 else "Complete"), "Incorrect rotation")
        actor.reject(f"{deal},{command},{v},{choice}", "Already played.")
        repeated = synchronized(players, moves, v + 1)
        require(repeated and [f.cards for f in repeated] == [f.cards for f in after], "Duplicate changed the hand")
        check_private(players, repeated, original)
        geometry(players, key, door, lift, moves)
        active, v = 1 - active, v + 1
    require(all(f.seconds == 0 and any("Vault open!" in label for label in f.labels) for f in repeated),
            "Victory did not reach both players and spectator")
    viewer.reject(f"{deal},1,{v},1", "Spectators cannot play.")
    blue.reject(f"{deal},3,{v},1", "Deal closed.")
    geometry(players, key, door, lift, 4)
    return peers, set().union(*original.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--project", type=Path, help="Existing generated turn project")
    parser.add_argument("--listen", action="store_true", help="Use a playable Runtime host instead of WorldServer")
    parser.add_argument("--packaged", action="store_true")
    parser.add_argument("--emulate", choices=("typical", "poor"))
    args = parser.parse_args()
    args.runtime, args.server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldTurn-") as tmp:
        directory = Path(tmp)
        project = directory / "projects/default"
        if args.project:
            shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        else:
            subprocess.run([sys.executable, "-B", ROOT / "tools/network/CreateExample.py", "--language", "luau",
                            "--mode", "turn", "--output", project], check=True)
        source = project / "assets/levels/NetworkCoop/entities" / f"{KEY}.entity"
        lift = float(re.search(r"^    Lift: ([0-9.]+)", source.read_text(encoding="utf-8-sig"), re.M)[1])
        require(lift > 0, "The authored door must lift")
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
            peers, cards = play(args, directory, project, packages, stack, lift)
        for peer in peers:
            for path in (peer.log, peer.name.with_suffix(".engine.log"), peer.report):
                if path.exists():
                    text = path.read_text(encoding="utf-8", errors="replace")
                    require("Private hand delivered" not in text and "[Net] callback" not in text,
                            "Network handler error or private baseline leak")
                    require(not any(re.search(rf"(?<!\d){card}(?!\d)", text) for card in cards),
                            "Card appeared in logs or diagnostics")
    print(f"PASS turn {'listen host' if args.listen else 'dedicated'}, {args.emulate or 'direct'}, "
          "private hands, spectator, timeout, rejection, duplicate, four synchronized plays and vault lift")


if __name__ == "__main__":
    main()
