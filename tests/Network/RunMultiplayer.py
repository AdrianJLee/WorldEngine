"""Drive isolated WorldServer and Runtime processes through their actual fixed-step game handlers."""
import argparse
import ctypes
from ctypes import wintypes
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

from EditorPlay import free_port, require, wait_for

ROOT = Path(__file__).resolve().parents[2]
SCENE = "scenes/NetworkCoop.wlevel"


@contextmanager
def isolated_packages(directory):
    staged = tempfile.TemporaryDirectory(dir=directory)
    try:
        yield Path(staged.name)
    finally:
        # Windows may still have a just-exited process's DLL mapped. Retry
        # sharing/lock violations only. Persistent faults must still fail CI.
        deadline = time.monotonic() + 5
        while True:
            try:
                staged.cleanup()
                break
            except PermissionError as exc:
                if getattr(exc, "winerror", None) not in (32, 33) or time.monotonic() >= deadline:
                    raise
                time.sleep(.1)


class Peer:
    def __init__(self, stack, directory, exe, project, role, game_port, extra=(), environment=None, capacity=8):
        self.name = directory / role
        self.log = self.name.with_suffix(".log")
        self.report = self.name.with_suffix(".json")
        self.stop = self.name.with_suffix(".stop")
        self.port = free_port()
        self.seq = 0
        self.connection = None
        self.stream = None
        self.dedicated = role == "server"
        args = [exe, "--project", project, "--net-scene", SCENE, "--net-status", self.report,
                "--net-stop", self.stop, "--net-ready", *extra]
        if role in ("server", "host"):
            args += ["--net-host", str(game_port), "--net-max", str(capacity)]
        else:
            args += ["--net-join", "127.0.0.1", str(game_port)]
        if not self.dedicated:
            args.append(f"--ai-control={self.port}")
        env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
        env.update(WLD_LOG_FILE=str(self.name.with_suffix(".engine.log")),
                   WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="800x600", WLD_UI_SCALE="1", WLD_RESTORE_WINDOWS="none")
        env.update(environment or {})
        with self.log.open("wb") as out:
            self.proc = subprocess.Popen(args, stdout=out, stderr=subprocess.STDOUT, env=env,
                                         cwd=directory, creationflags=subprocess.CREATE_NO_WINDOW)
        stack.callback(self.close)
        wait_for(f"{role} start", self.status, 60)
        if not self.dedicated:
            def connect():
                self.check()
                try:
                    return socket.create_connection(("127.0.0.1", self.port), 1)
                except OSError:
                    return None
            self.connection = wait_for(role + " control", connect, 60)
            self.connection.settimeout(12)
            self.stream = self.connection.makefile("rb")

    def check(self):
        require(self.proc.poll() is None, f"process exited ({self.proc.returncode}), see {self.log}")

    def status(self):
        self.check()
        # Windows can transiently deny opening the file while the game
        # atomically replaces it. Never treat an invalid JSON sample as valid.
        for attempt in range(10):
            try:
                value = json.loads(self.report.read_bytes())
                break
            except FileNotFoundError:
                return None
            except PermissionError:
                if attempt == 9:
                    raise
                time.sleep(.01)
        if value["state"] == "failed":
            raise RuntimeError(f"{self.name} {value}")
        return value if value["state"] != "offline" else None

    def command(self, cmd, **kwargs):
        self.seq += 1
        req = json.dumps({"seq": self.seq, "cmd": cmd, **kwargs}) + "\n"
        self.connection.sendall(req.encode())
        response = json.loads(self.stream.readline())
        require(response.get("ok"), response)
        return response["result"]

    def send(self, action, seq):
        return self.command("net.send", message="4101", object="996000000000000005",
                            data=action, sequence=str(seq))

    def height(self, name):
        return json.loads(self.command("scene.get", name=name))["location"][1]

    def text(self):
        p = self.name.with_suffix(".engine.log")
        return max((file.read_text(encoding="utf-8", errors="replace") for file in (self.log, p) if file.exists()), key=lambda text: len(text.splitlines()))

    def close(self):
        if self.stream:
            self.stream.close()
            self.connection.close()
        self.stop.touch()
        try:
            self.proc.wait(15)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
            raise RuntimeError(f"{self.name} did not shut down")
        require(self.proc.returncode == 0, f"{self.name} exit {self.proc.returncode}")


def travel(host, guest, launch):
    def rejected(peer, name):
        try:
            peer.command("net.travel", level=name)
        except AssertionError as exc:
            require("level change not accepted" in str(exc), exc)
            return
        raise AssertionError("invalid catalog transition accepted")

    def activated(peer, level, epoch, count):
        state = peer.status()
        return (state and state["activeLevel"] == level and not state["loadingLevel"] and
                state["scene"] == epoch and state["state"] == "playing" and state["ready"] == count)

    physics = "Physics3DTest"
    player = guest.status()["local"]
    rejected(guest, physics)
    rejected(host, "../Physics3DTest")
    rejected(host, "MissingScene")
    guest.send("take", 9)
    wait_for("grant before travel", lambda: guest.height("Amber key") < 0 and
             "private inventory key" in guest.text())
    host.command("net.travel", level=physics)
    wait_for("physics activated on both sides", lambda:
             all(activated(p, physics, 2, 2) for p in (host, guest)))
    box = "Floating Box (dynamic 3D box)"
    wait_for("physics floor contact", lambda: all(abs(p.height(box) - .5) < .05 for p in (host, guest)))
    for peer in (host, guest):
        require(not any(e["name"] == "Amber key" for e in json.loads(peer.command("scene.list"))),
                "the previous scene survived travel")
    late = launch("late")
    wait_for("late player loaded current catalog level", lambda:
             all(activated(p, physics, 2, 3) for p in (host, guest, late)))
    wait_for("late scene physics", lambda: abs(late.height(box) - .5) < .05)
    rejected(host, physics)
    # Queue the return and disconnect one of the original clients during
    # loading. The other participant must still complete the level barrier.
    host.command("net.travel", level="NetworkCoop")
    guest.command("net.suspend")
    wait_for("survivors completed travel", lambda:
             all(activated(p, "NetworkCoop", 3, 2) for p in (host, late)))
    guest.command("net.resume")
    wait_for("reconnected inside the correct epoch", lambda:
             all(activated(p, "NetworkCoop", 3, 3) for p in (host, guest, late)))
    require(guest.status()["local"] == player, "seat changed after travel")
    for peer in (host, guest, late):
        require(abs(peer.height("Amber key") - 1) < .001 and abs(peer.height("Vault door") - 1.5) < .001,
                "old epoch altered the new vault")
    require("private inventory key" not in late.text(), "travel leaked the former private baseline")
    guest.send("take", 9)  # old command number is now valid in the new epoch
    wait_for("fresh authority handlers", lambda: all(p.height("Amber key") < 0 for p in (host, guest, late)))
    guest.send("open", 10)
    wait_for("new epoch door", lambda: all(abs(p.height("Vault door") - 4.7) < .001 for p in (host, guest, late)))
    require(host.text().count("granted once to") == 2, "wrong number of awards across epochs")
    # Skip the entire round trip while disconnected. Position restoration
    # alone would not clear the previous level's script-local HUD state.
    guest.command("net.suspend")
    wait_for("absent during both transitions", lambda: activated(host, "NetworkCoop", 3, 2))
    host.command("net.travel", level=physics)
    wait_for("second trip to physics", lambda: all(activated(p, physics, 4, 2) for p in (host, late)))
    host.command("net.travel", level="NetworkCoop")
    wait_for("second return", lambda: all(activated(p, "NetworkCoop", 5, 2) for p in (host, late)))
    loads = guest.text().count("level 'NetworkCoop' active")
    guest.command("net.resume")
    wait_for("same-name level was reloaded", lambda:
             activated(guest, "NetworkCoop", 5, 3) and guest.text().count("level 'NetworkCoop' active") > loads)
    require(guest.status()["local"] == player and abs(guest.height("Amber key") - 1) < .001,
            "same-name reconnect did not reset the prior scene")
    host.command("net.travel", level=physics)
    wait_for("last transition", lambda: all(activated(p, physics, 6, 3) for p in (host, guest, late)))
    host.command("net.rehostLocal")
    wait_for("host retained actual level", lambda: activated(host, physics, 1, 1))
    newcomer = launch("after-rehost")
    wait_for("new client followed the re-hosted level", lambda:
             activated(host, physics, 1, 2) and activated(newcomer, physics, 1, 2))
    wait_for("physics after re-host", lambda: abs(newcomer.height(box) - .5) < .05)
    print("PASS: catalog switching, physics, late join, disconnect during travel, fresh script scopes and ownership")


def turnover(host, guest, launch, ready, expire=False):
    """Release a held key, seat a fresh player and start over without unloading the scene."""
    old_id = guest.status()["local"]
    guest.send("take", 1)
    wait_for("departing player owns key", lambda: "private inventory key" in guest.text()
             and host.height("Amber key") < 0)
    start = time.monotonic()
    if expire:
        guest.command("net.suspend")
    else:
        # A headless launch can finish the handshake before its first UI frame.
        wait_for("runtime leave button", lambda: "Leave" in json.loads(guest.command("ui.text")))
        start = time.monotonic()
        guest.command("ui.click", x="712", y="86")  # Runtime's Leave button
    wait_for("guest left the session", lambda: guest.status() is None and ready(host, 1), 6)
    if expire:
        while time.monotonic() - start < 14:
            require(host.height("Amber key") < 0, "prematurely released the reserved inventory")
            time.sleep(.25)
    wait_for("unspent key returned to the level", lambda: abs(host.height("Amber key") - 1) < .001, 6)
    if expire:
        guest.command("net.resume")
        def expired():
            state = json.loads(guest.command("net.status"))
            return state["state"] == "failed" and state["error"] == "resume expired"
        wait_for("expired resume credential rejected", expired)
        require(ready(host, 1), "expired client was admitted")
    replacement = launch("replacement")
    wait_for("new player entered", lambda: ready(host, 2) and ready(replacement, 2))
    require(replacement.status()["local"] != old_id, "reused departed player's network identity")
    require("private inventory" not in replacement.text(), "inherited another player's private inventory")
    replacement.send("take", 1)
    wait_for("new player awarded key", lambda: "private inventory key" in replacement.text())
    replacement.send("open", 2)
    wait_for("new player spent key", lambda: all(abs(p.height("Vault door") - 4.7) < .001
                                                    for p in (host, replacement)))
    host.command("net.rehostLocal")
    wait_for("new room and fresh level state", lambda: ready(host, 1) and
             abs(host.height("Amber key") - 1) < .001 and abs(host.height("Vault door") - 1.5) < .001)
    fresh = launch("fresh")
    wait_for("fresh seat", lambda: ready(fresh, 2) and ready(host, 2))
    fresh.send("take", 1)
    wait_for("new room allows take", lambda: "private inventory key" in fresh.text())
    require(host.text().count("granted once to") == 3, "wrong award count across seat and room changes")
    cause = "reservation expired" if expire else "voluntary leave"
    print(f"PASS {cause} with unspent key, replacement player, fresh listen session and private inventory")


def run(args, directory, packages):
    dedicated = args.dedicated
    role = "server" if dedicated else "host"
    game_port = free_port()
    def peer(stack, name):
        folder = packages.get(name, packages["client"])
        exe = args.server if name == "server" else args.runtime
        if args.packaged:
            exe = folder / exe.name
        extra = ["--net-prefer-direct" if args.prefer_direct else "--net-relay"] if args.relay else []
        if args.emulate:
            extra.extend(["--net-emulate", args.emulate])
        return Peer(stack, directory, exe, folder, name, game_port, extra, args.environment, max(8, args.players))
    with ExitStack() as stack:
        authority = peer(stack, role)
        wait_for("listening", lambda: authority.status()["state"] in ("waiting", "playing"))
        first = peer(stack, "one") if dedicated else authority
        second = peer(stack, "two")
        players = [first, second]
        def ready(peer, size):
            s = peer.status()
            return s and s["state"] == "playing" and s["ready"] == size and s["players"] == size
        wait_for("ready", lambda: all(ready(p, 2) for p in [authority, *players]), 35)
        if args.travel:
            return travel(first, second, lambda name: peer(stack, name))
        if args.turnover or args.expiry:
            return turnover(first, second, lambda name: peer(stack, name), ready, args.expiry)
        if args.revoked:
            require(second.status()["local"] == 2, "revocation test requires the second seat")
            second.send("take", 1)
            wait_for("ownerless pawn denied", lambda: "Spectators cannot interact." in
                     json.loads(second.command("ui.text")))
            require(all(abs(p.height("Amber key") - 1) < .001 for p in players), "revoked player moved key")
            first.send("take", 1)
            wait_for("permitted pawn received key", lambda: "private inventory key" in first.text())
            require("private inventory" not in second.text(), "ownerless pawn received a private field")
            print("PASS ownerless seat denied, valid player retained access")
            return
        for p in players:
            require(abs(p.height("Amber key") - 1) < .001, "key started at wrong height")
            require(abs(p.height("Vault door") - 1.5) < .001, "door started at wrong height")
        expected = "prefer" if args.prefer_direct else "relay" if args.relay else "direct"
        route = "relay" if args.relay and not args.prefer_direct else "direct"
        wait_for("verified path", lambda: all(p.status()["pathPolicy"] == expected and
                 p.status()["route"] == route for p in [authority, *players]))
        if args.emulate:
            require(all(p.status()["emulation"] == args.emulate and p.status()["delayed"] > 0
                        for p in [authority, *players]), "impairment did not delay actual messages")
        sent = time.monotonic()
        with ThreadPoolExecutor(max_workers=2) as pool:
            list(pool.map(lambda p: p.send("take", 11), players))
        wait_for("key moved on both replicas", lambda: all(abs(p.height("Amber key") + 10) < .001 for p in players))
        if args.emulate and dedicated:
            lower_bound = 0.10 if args.emulate == "poor" else 0.06
            require(time.monotonic() - sent >= lower_bound, "pickup returned before two minimum one-way delays")
        wait_for("award", lambda: "granted once to" in authority.text())
        winner_id = int(re.search(r"granted once to (\d+)", authority.text()).group(1))
        winner, loser = sorted(players, key=lambda p: p.status()["local"] != winner_id)
        require(winner.status()["local"] == winner_id and loser.status()["local"] != winner_id, "bad winner")
        wait_for("private field", lambda: "private inventory key" in winner.text())
        if dedicated and not args.relay:
            # Reconnect the actual key holder before spending it. The host must
            # retain a single seat, forbid replay and restore its private field.
            winner.command("net.suspend")
            wait_for("released connection", lambda: ready(authority, 1))
            winner.command("net.resume")
            wait_for("resumed session", lambda: ready(authority, 2) and ready(winner, 2))
            require(winner.status()["local"] == winner_id, "new player id after resume")
            wait_for("restored private key", lambda: winner.text().count("private inventory key") == 2)
        loser.send("open", 12)
        second.send("take", 11)  # stale remote input
        wait_for("duplicate rejection", lambda: authority.status()["rejected"] > 0)
        require(all(abs(p.height("Vault door") - 1.5) < .001 for p in players), "unauthorized open")
        winner.send("open", 13)
        wait_for("door lifted exactly once", lambda: all(abs(p.height("Vault door") - 4.7) < .001 for p in players))
        late = peer(stack, "late")
        wait_for("late baseline", lambda: ready(late, 3) and abs(late.height("Vault door") - 4.7) < .001
                 and abs(late.height("Amber key") + 10) < .001)
        wait_for("inventory consumed", lambda: "private inventory empty" in winner.text())
        require(authority.text().count("granted once to") == 1 and authority.text().count("opened once") == 1,
                "authority committed twice")
        for p in [loser, late]:
            require("private inventory" not in p.text(), "private inventory escaped to another player")
        if args.packaged:
            for p in [authority, *players, late]:
                require("source=network.wpak" in p.text(), "not running from the package")
        if args.players > 3:
            load(args, directory, packages["client"], authority, game_port, [*players, late])
        print(f"PASS {role} winner={winner_id} private inventory, duplicate refusal, key 1 -> -10, "
              f"door 1.5 -> 4.7, late baseline, route={late.status()['route']}", flush=True)


def resources(proc):
    class Memory(ctypes.Structure):
        _fields_ = [("size", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (k, ctypes.c_size_t) for k in ("peakRss","rss","peakPaged","paged","peakNonPaged",
                                          "nonPaged","pagefile","peakPagefile","private")]
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    handle = wintypes.HANDLE(int(proc._handle))
    count, mem = wintypes.DWORD(), Memory()
    mem.size = ctypes.sizeof(mem)
    if not kernel.GetProcessHandleCount(handle, ctypes.byref(count)) or not kernel.K32GetProcessMemoryInfo(
            handle, ctypes.byref(mem), mem.size):
        raise ctypes.WinError(ctypes.get_last_error())
    return {"handles": count.value, "privateBytes": mem.private, "workingSetBytes": mem.rss}


def load(args, directory, project, authority, game_port, players):
    manifest = (project / "project.we.yaml").read_text(encoding="utf-8-sig")
    project_id = re.search(r"(?m)^id:\s*['\"]?([\w.-]+)", manifest)[1]
    stop = directory / "load.stop"
    rate = re.search(r"(?m)^\s+fixed_step_hz:\s*(\d+)", manifest)
    require(rate, "missing project physics rate")
    hz = int(rate[1])
    bots = []
    env = {k:v for k,v in os.environ.items() if not k.startswith(("WE_", "WLD_"))}
    env["WLD_LOG_FILE"] = "0"
    samples = []
    try:
        for i in range(3, args.players):
            with (directory / f"load-{i}.log").open("wb") as stream:
                bots.append(subprocess.Popen([args.load_client, project_id, str(hz), str(args.duration),
                    *(["--net-emulate", args.emulate] if args.emulate else []), "--net-scene", SCENE,
                    "--net-ready", "--net-join", "127.0.0.1", str(game_port), "--net-stop", stop],
                    cwd=directory, stdout=stream, stderr=subprocess.STDOUT, env=env,
                    creationflags=subprocess.CREATE_NO_WINDOW))
            time.sleep(.08)
        def joined():
            require(all(p.poll() is None for p in bots), "load peer exited before joining")
            return authority.status()["ready"] == args.players
        wait_for("load group", joined, 45)
        start = time.monotonic()
        end = start + args.duration
        while time.monotonic() < end:
            s = authority.status()
            require(s and s["ready"] == args.players and s["state"] == "playing", "dropped peer or missing report")
            require(all(p.poll() is None for p in bots), "load peer exited during soak")
            require(all(abs(p.height("Vault door") - 4.7) < .001 for p in players), "replica drift")
            samples.append({k:s[k] for k in ("tick","ready","sent","received","queued","dropped",
                                            "fixedSamples","fixedP95Us","fixedP99Us")})
            samples[-1].update(resources(authority.proc), elapsed=round(time.monotonic()-start,3), hz=hz)
            with (directory / "load.jsonl").open("a", encoding="utf-8") as output:
                output.write(json.dumps(samples[-1]) + "\n")
            time.sleep(1 if args.duration > 300 else .25)
    finally:
        stop.touch()
        for p in bots:
            try:
                p.wait(timeout=12)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
    (directory / "load.json").write_text(json.dumps(samples, indent=2))
    require(all(p.returncode==0 for p in bots), "load peer failed its message and privacy checks")
    require(samples[-1]["tick"] > samples[0]["tick"] and samples[-1]["fixedSamples"], "simulation stalled")
    print("Load", json.dumps(samples[-1]), flush=True)
    print("Worst rolling window", {k:max(x[k] for x in samples) for k in
          ("fixedP95Us","fixedP99Us","queued","privateBytes","handles")}, flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--dedicated", action="store_true")
    parser.add_argument("--travel", action="store_true")
    parser.add_argument("--turnover", action="store_true")
    parser.add_argument("--expiry", action="store_true")
    parser.add_argument("--revoked", action="store_true")
    parser.add_argument("--packaged", action="store_true")
    parser.add_argument("--module", choices=["native", "skeleton"], default="skeleton")
    parser.add_argument("--relay", type=Path)
    parser.add_argument("--prefer-direct", action="store_true")
    parser.add_argument("--emulate", choices=["typical","poor"])
    parser.add_argument("--load-client", type=Path)
    parser.add_argument("--players", type=int, choices=range(3,33), default=3)
    parser.add_argument("--duration", type=int, default=10)
    args = parser.parse_args()
    if sum((args.travel, args.turnover, args.expiry, args.revoked)) > 1:
        parser.error("select a single specialized fixture")
    if (args.travel or args.turnover or args.expiry or args.revoked) and (args.dedicated or args.players != 3):
        parser.error("this fixture requires a listen host and two clients")
    if not 3 <= args.duration <= 86400:
        parser.error("--duration must be between 3 seconds and 24 hours")
    if args.prefer_direct and not args.relay:
        parser.error("--prefer-direct requires a controlled --relay node")
    if args.players > 3:
        if not args.load_client or args.relay:
            parser.error("load sweeps require --load-client and direct signaling")
        args.load_client=args.load_client.resolve(strict=True)
    args.server, args.runtime, args.project = (p.resolve(strict=True) for p in (args.server, args.runtime, args.project))
    directory = Path(tempfile.mkdtemp(prefix="net-coop-", dir=ROOT / "build"))
    print(f"Artifacts: {directory}", flush=True)
    args.environment = {}
    with ExitStack() as stack:
        if args.relay:
            import secrets
            args.environment = dict(WE_TURN_USER=secrets.token_hex(6), WE_TURN_PASSWORD=secrets.token_hex(18),
                                    WE_TURN_HOST="127.0.0.2")
            relay = stack.enter_context(subprocess.Popen(
                [args.relay, "--bind", "127.0.0.2", "--external", "127.0.0.2", "--port", "0", "--quota", "8"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                env={**os.environ, **args.environment}, creationflags=subprocess.CREATE_NO_WINDOW))
            def shutdown():
                if relay.poll() is None:
                    try:
                        relay.communicate("stop\n", timeout=5)
                    except subprocess.TimeoutExpired:
                        relay.kill()
            stack.callback(shutdown)
            ready = relay.stdout.readline().split()
            require(ready and ready[0] == "READY", "relay unavailable")
            args.environment["WE_TURN_PORT"] = ready[1]
        temp = stack.enter_context(isolated_packages(directory))
        project = temp / "projects/default"
        shutil.copytree(args.project, project, ignore=shutil.ignore_patterns("local", "build", "intermediate"))
        if args.revoked:
            pawn = project / "assets/levels/NetworkCoop/entities/996000000000000007.entity"
            data = pawn.read_text(encoding="utf-8")
            if args.packaged and args.module == "native":
                require("    Owner: 0\n" in data, "set Owner=0 in the isolated native project before packaging")
            else:
                require(data.count("    Owner: 2\n") == 1, "expected the second authored player")
                pawn.write_text(data.replace("    Owner: 2\n", "    Owner: 0\n"), encoding="utf-8")
        packages = {}
        for role in ["client", "server" if args.dedicated else "host"]:
            if args.packaged:
                packages[role] = temp / role
                subprocess.run([sys.executable, "-B", ROOT / "tools/network/PackageRole.py", "--module", args.module,
                                "--server", args.server, "--runtime", args.runtime, "--role", role,
                                "--scene", SCENE, "--project", args.project if args.module == "native" else project,
                                "--output", packages[role]], check=True, creationflags=subprocess.CREATE_NO_WINDOW)
            else:
                packages[role] = project
        if args.packaged:
            project.rename(temp / "source-unmounted")
        run(args, directory, packages)


if __name__ == "__main__":
    main()
