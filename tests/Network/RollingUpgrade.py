"""Rehearse a NetworkCoop upgrade and rollback on one loopback port."""

import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import free_port, require, wait_for
from RunMultiplayer import Peer, ROOT, SCENE
from ServerOnline import hidden, visible_window

sys.path.insert(0, str(ROOT / "tools/network"))
from PackageRole import digest, package_entries


HOST = "127.0.0.1"
EXES = {"server": "WorldServer.exe", "client": "Runtime.exe", "host": "Runtime.exe"}


def stage(source, target):
    """Only launch files whose staged bytes match the publisher's inventory."""
    shared = {}
    for role, exe in EXES.items():
        folder = (source / role).resolve(strict=True)
        require(folder.parent == source, f"External package path: {folder}")
        output = target / role
        output.mkdir(parents=True)
        manifest = output / "network.files.json"
        shutil.copyfile(folder / manifest.name, manifest)
        inventory = json.loads(manifest.read_bytes())
        require(inventory["version"] == 1 and inventory["role"] == role and
                inventory["executable"] == exe and inventory["module"] == "skeleton",
                f"Expected a NetworkCoop skeleton {role} inventory in {folder}")
        files = inventory["files"]
        required = {exe, "WorldRuntime.dll", "bin/Game.dll", "bin/Game.crc32", "network.role",
                    "project.we.yaml", "network.wpak", "assets/" + SCENE, "assets/scripts/network.index"}
        require(required <= files.keys(), f"{folder} missing {required - files.keys()}")
        # Enumerate names from disk, never use an untrusted manifest key as a destination path.
        actual = {p.relative_to(folder).as_posix(): p for p in folder.rglob("*")
                  if p.is_file() and p != folder / manifest.name}
        extras = actual.keys() - files.keys()
        require(all(name.startswith("build/") and name.endswith(".log") for name in extras),
                f"Unlisted package files in {folder}: {extras}")
        require(files.keys() <= actual.keys(), f"{folder} missing {files.keys() - actual.keys()}")
        for name, info in files.items():
            path = actual[name]
            require(path.resolve(strict=True).is_relative_to(folder), f"External file: {path}")
            copy = output / path.relative_to(folder)
            copy.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, copy)
            require(info == {"bytes": copy.stat().st_size, "sha256": digest(copy)}, f"Damaged file: {path}")
        require((output / "network.role").read_text(encoding="utf-8").strip() == role, f"Wrong role: {folder}")
        entries = package_entries(output / "network.wpak")
        require(entries == inventory["archive"] and
                {"network.role", "network/protocol.index", "network/levels.index", "scripts/network.index",
                 "scripts/levels/NetworkCoop.luau"} <= entries.keys(), f"Invalid WPAK inventory: {folder}")
        for name in ("WorldRuntime.dll", "bin/Game.dll", "project.we.yaml", exe):
            require(shared.setdefault(name, files[name]) == files[name], f"Mixed builds: {folder / name}")
        print(f"Verified {folder} files={len(files)} entries={len(entries)} manifestSHA256={digest(manifest)}",
              flush=True)
    return shared["WorldRuntime.dll"]["sha256"]


class Instance(Peer):
    """Use Peer commands and shutdown, allowing a specific handshake rejection as an outcome."""

    def __init__(self, stack, work, package, name, wire, port, rejection=None):
        self.name = work / name
        self.log = self.name.with_suffix(".log")
        self.stop = self.name.with_suffix(".stop")
        self.report = self.name.with_suffix(".json")
        self.connection = self.stream = None
        self.seq = 0
        self.wire = wire
        self.game_port = port
        self.role = "server" if name == "server" else "client"
        project = package / self.role
        args = [project / EXES[self.role], "--project", project, "--net-scene", SCENE,
                "--net-status", self.report, "--net-stop", self.stop, "--net-ready"]
        if self.role == "server":
            self.drain = work / "server.drain"
            args += ["--net-host", str(port), "--net-bind", HOST, "--net-max", "4", "--net-drain", self.drain]
        else:
            args += ["--net-join", HOST, str(port)]
            if not rejection:
                self.port = free_port()
                args.append(f"--ai-control={self.port}")
        env = {k: v for k, v in os.environ.items() if not k.startswith(("WE_", "WLD_"))}
        env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="800x600", WLD_RESTORE_WINDOWS="none",
                   WLD_LOG_FILE=str(self.name.with_suffix(".engine.log")))
        with self.log.open("wb") as out:
            self.proc = subprocess.Popen(args, cwd=work, env=env, stdout=out, stderr=subprocess.STDOUT, **hidden())
        stack.callback(self.close)
        if rejection:
            self.wait(rejection, lambda s: s["state"] == "failed", rejection)
        elif self.role == "client":
            self.wait("ready", lambda s: s["state"] == "playing" and s["local"] and s["ready"] == 1)

            def connect():
                self.check()
                try:
                    return socket.create_connection((HOST, self.port), 1)
                except OSError:
                    return None
            self.connection = wait_for(name + " control", connect)
            self.connection.settimeout(10)
            self.stream = self.connection.makefile("rb")
        else:
            self.wait("listening", lambda s: s["state"] == "waiting" and not s["draining"] and s["tick"] > 0)

    def wait(self, event, predicate, rejection=None):
        def probe():
            self.check()
            require(not visible_window(self.proc.pid), f"{self.name} showed a window")
            try:
                s = json.loads(self.report.read_bytes())
            except (OSError, ValueError):
                return None
            if s["state"] == "offline":
                return None
            # Only the historical v1 build uses "version" for both status and handshake.
            version = s.get("wireVersion")
            if self.wire == 1 and "wireVersion" not in s:
                version = s["version"]
            require(version == self.wire and s["port"] == self.game_port,
                    f"{self.name}: unexpected build or endpoint: {s}")
            if s["state"] == "failed":
                require(rejection and s["error"] == rejection and not s["local"] and not s["players"],
                        f"{self.name}: expected {rejection or event}, got {s}")
            else:
                require(s["role"] == self.role and (not rejection or s["state"] == "connecting"),
                        f"{self.name}: unexpected admission: {s}")
            return s if predicate(s) else None
        return wait_for(f"{self.name} {event}", probe, 35)


def released(port):
    try:
        with socket.socket() as probe:
            probe.bind((HOST, port))
            return True
    except OSError:
        return False


def round_trip(work, packages, port, wire, incompatible=None):
    work.mkdir()
    print(f"{work.name}: wire={wire} endpoint={HOST}:{port}", flush=True)
    with ExitStack() as servers:
        server = Instance(servers, work, packages[wire], "server", wire, port)

        def refuse(name, version, reason):
            before = server.wait("before " + name, lambda s: True)
            with ExitStack() as clients:
                Instance(clients, work, packages[version], name, version, port, reason)
                after = server.wait("refusal", lambda s: s["rejected"] > before["rejected"])
                require(before["members"] == after["members"] and before["players"] == after["players"],
                        f"{name} displaced an active player")
            print(f"  refused wire={version} error={reason} players={after['players']}", flush=True)

        if incompatible:
            refuse("incompatible", incompatible, "version mismatch")
        with ExitStack() as clients:
            player = Instance(clients, work, packages[wire], "player", wire, port)
            identity = player.wait("identity", lambda s: s["players"] == 1)["local"]

            def active(s):
                return (s["state"] == "playing" and s["players"] == s["ready"] == 1 and
                        s["members"][0]["player"] == identity and s["route"] == "direct")

            server.wait("active player", active)
            require(abs(player.height("Amber key") - 1) < .001 and abs(player.height("Vault door") - 1.5) < .001,
                    "New game did not start at the authored NetworkCoop transforms")
            player.send("take", 11)
            wait_for("key pickup", lambda: abs(player.height("Amber key") + 10) < .001)
            server.drain.touch()
            drained = server.wait("drain", lambda s: s["draining"] and active(s))
            refuse("late", wire, "server draining")
            player.send("open", 12)
            wait_for("door opened during drain", lambda: abs(player.height("Vault door") - 4.7) < .001)
            player.wait("continued gameplay", lambda s: active(s) and s["local"] == identity)
            end = server.wait("active drain", lambda s: s["draining"] and active(s) and s["tick"] > drained["tick"])
            print(f"  player={identity} key=1->-10 door=1.5->4.7 drainTicks={drained['tick']}->{end['tick']}",
                  flush=True)
        server.wait("empty", lambda s: s["draining"] and s["state"] == "waiting" and
                    not s["players"] and not s["members"] and not s["ready"])
    for peer in (server, player):
        require("source=network.wpak" in peer.text(), f"{peer.name} did not load packaged scripts")
    log = server.text()
    require(log.count("granted once to") == log.count("opened once") == 1 and "script_errors=0" in log,
            f"{work.name}: unexpected authority result\n{log[-1500:]}")
    wait_for("game port released", lambda: released(port), 10)
    print("  drained players=0 exits=0 port released", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--previous", type=Path, required=True, help="Previous NetworkCoop release root")
    parser.add_argument("--current", type=Path, required=True, help="New NetworkCoop release root")
    parser.add_argument("--previous-wire", type=int, default=1)
    parser.add_argument("--current-wire", type=int, default=3)
    args = parser.parse_args()
    a,b = args.previous_wire, args.current_wire
    require(0 < a < b, "Expected two increasing protocol versions")
    with tempfile.TemporaryDirectory(prefix="NetworkUpgrade-") as tmp:
        root = Path(tmp)
        packages = {a: root / "previous", b: root / "current"}
        previous = stage(args.previous.resolve(strict=True), packages[a])
        current = stage(args.current.resolve(strict=True), packages[b])
        require(previous != current, "Both releases use the same WorldRuntime.dll")
        print(f"WorldRuntime.dll SHA256 previous={previous} current={current}", flush=True)
        port = free_port()
        for name, wire, incompatible in (("baseline", a, None), ("upgrade", b, a), ("rollback", a, b)):
            work = root / name
            try:
                round_trip(work, packages, port, wire, incompatible)
            except Exception:
                # The temporary directory is removed even on failure. Preserve the final
                # status and log tail in the caller's transcript before re-raising.
                for path in sorted(work.glob("*")):
                    if path.suffix in (".json", ".log"):
                        tail = path.read_text(encoding="utf-8", errors="replace")[-1200:]
                        print(f"{name}/{path.name}\n{tail}", file=sys.stderr)
                raise
    print(f"PASS NetworkCoop {a} -> {b} -> {a}, active drains, incompatible joins refused, clean exit")


if __name__ == "__main__":
    main()
