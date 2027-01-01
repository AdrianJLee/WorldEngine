"""Run a clean Windows server package against the real Physics3DTest and Luau showcase."""

import argparse
import ctypes
import json
import math
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parents[2]
HIDDEN = getattr(subprocess, "CREATE_NO_WINDOW", 0)
PHYSICS = "scenes/Physics3DTest.wlevel"
SCRIPTING = "scenes/ScriptingShowcase.wlevel"


def require(value, message):
    if not value:
        raise RuntimeError(message)


def port():
    # PeerHub::Listen binds a TCP signaling socket. A free UDP port can
    # already belong to another TCP listener on the same loopback address.
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def windows(pid):
    """A truly headless game must not even create a hidden GLFW or CRT window."""
    user = ctypes.windll.user32
    matches = []

    @ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_ssize_t)
    def visit(hwnd, _):
        owner = ctypes.c_ulong()
        user.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
        if owner.value == pid:
            name = ctypes.create_unicode_buffer(256)
            user.GetClassNameW(ctypes.c_void_p(hwnd), name, len(name))
            matches.append(name.value)
        return 1

    require(user.EnumWindows(visit, 0), "Could not enumerate server windows")
    return matches


def run(package, work, *arguments, failure=None, stop=False):
    status, control = work / "status.json", work / "stop"
    status.unlink(missing_ok=True)
    control.unlink(missing_ok=True)
    server_port = port()
    command = [package / "WorldServer.exe", "--net-host", str(server_port), "--net-bind", "127.0.0.1",
               "--net-max", "8", "--net-ready", "--net-status", status, "--net-stop", control, *arguments]
    env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
    env["WLD_LOG_FILE"] = "0"
    env["PATH"] = os.pathsep.join([str(package), str(Path(os.environ["SystemRoot"]) / "System32")])
    with (work / "stdout").open("wb") as out, (work / "stderr").open("wb") as err:
        process = subprocess.Popen(command, cwd=work, env=env, creationflags=HIDDEN, stdout=out, stderr=err)
        try:
            deadline = time.monotonic() + 30
            while process.poll() is None:
                require(time.monotonic() < deadline, f"Server timed out: {arguments}")
                owned = windows(process.pid)
                require(not owned, f"Unexpected server window(s): {owned}")
                if stop and not control.exists() and status.is_file():
                    try:
                        current = json.loads(status.read_bytes())
                    except (OSError, ValueError):
                        continue
                    if current.get("role") == "server" and current.get("tick", 0) > 0:
                        require(current["port"] == server_port and not current["error"], str(current))
                        control.touch()
                time.sleep(0.025)
        finally:
            if process.poll() is None:
                process.kill()
            process.wait(timeout=5)
    output = (work / "stdout").read_text(encoding="utf-8", errors="replace")
    errors = (work / "stderr").read_text(encoding="utf-8", errors="replace")
    if failure:
        require(process.returncode != 0 and failure.lower() in (output + errors).lower(),
                f"Expected rejection '{failure}', got {process.returncode}\n{output}\n{errors}")
        return
    require(process.returncode == 0 and not errors, f"Server exited {process.returncode}\n{output}\n{errors}")
    require(not stop or control.exists(), "Server exited before the stop request")
    require("[package] validated scripts=" in output and "source=network.wpak" in output, output)
    require("[server] module=" in output and str(package / "bin/Game.dll").lower() in output.lower(), output)
    require(re.search(r"\[Luau System Loader\].+ -> [1-9]\d* system", output), output)
    require("script_errors=0" in output and "Module 'game' unloaded" in output, output)
    require(not re.search(r"\[RHI-(?:GL|VK)\]|GLFW initialized|WASAPI initialized", output, re.I), output)
    return output


def physics_fixture(assets):
    bodies = {}
    for path in (assets / "levels/Physics3DTest/entities").glob("*.entity"):
        text = path.read_text(encoding="utf-8")
        if "World::RigidBody3DComponent:" not in text:
            continue

        def vector(name):
            return json.loads(re.search(rf"\b{name}: (\[.*?\])", text)[1])

        motion = int(re.search(r"World::RigidBody3DComponent:\s+Type: (\d+)", text)[1])
        uuid = re.search(r"m_UUID: (\d+)", text)[1]
        position, scale = vector("Location"), vector("Scale")
        extent = vector("HalfExtents")[1] * abs(scale[1])
        bodies[motion] = uuid, position, extent
    uuid, start, box = bodies[2]
    _, floor, ground = bodies[0]
    resting = floor[1] + ground + box
    require(start[1] > resting, "Physics fixture must start with the dynamic box above the floor")
    return uuid, start, resting


def publish(args, project, temporary, role):
    destination = temporary / role
    command = [sys.executable, "-B", ROOT / "tools/network/PackageRole.py", "--server", args.server,
               "--project", project, "--module", "skeleton", "--role", role, "--output", destination,
               "--scene", PHYSICS]
    if role != "server":
        command.extend(["--runtime", args.runtime])
    subprocess.run(command, check=True, creationflags=HIDDEN, timeout=240)
    report = json.loads((destination / "network.files.json").read_bytes())
    for dependency in ("libdatachannel", "libjuice", "usrsctp", "plog", "mbedtls", "mbedtls-framework"):
        notice = f"licenses/network/{dependency}-LICENSE.txt"
        require(notice in report["files"] and (destination / notice).stat().st_size > 0, notice)
    scripts = set(report["archive"])
    for label, roles in {"server": {"server"}, "authority": {"server", "host"},
                         "client": {"client", "host"}, "host": {"host"}, "secret": set()}.items():
        key = f"scripts/lib/isolation.{label}.luau"
        require((key in scripts) == (role in roles), f"Incorrect role filter {role}: {key}")
    require("network/levels.index" in scripts and "network/protocol.index" in scripts, "Missing indexes")
    require(not (destination / "src").exists() and not (destination / "build").exists(), "Leaked build files")
    require(not list((destination / "assets/scripts").rglob("*.lua*")), "Loose executable scripts leaked")
    return destination


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, required=True)
    parser.add_argument("--runtime", type=Path, help="Also cook and audit client and host content")
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="WorldServerSmoke-") as scratch:
        temporary = Path(scratch)
        project, work = temporary / "source", temporary / "run"
        work.mkdir()
        shutil.copytree(args.project / "assets", project / "assets")
        shutil.copyfile(args.project / "project.we.yaml", project / "project.we.yaml")
        (project / "src").mkdir()
        (project / "src/ServerRules.h").write_text("// @net 5161 request Physics.Drop 8 reliable\n", encoding="utf-8")
        (project / "assets/scripts/lib/PhysicsRules.luau").write_text(
            "-- @net 5162 field Physics.Landed 1 reliable\nreturn {}\n", encoding="utf-8")
        subprocess.run([sys.executable, "-B", ROOT / "tools/network/CompileProtocol.py",
                        "--project", project], check=True)
        uuid, start, resting = physics_fixture(project / "assets")
        for label in ("server", "client", "host", "authority", "secret"):
            path = project / f"assets/scripts/lib/isolation.{label}.luau"
            path.write_text(f'return {{ role = "{label}" }}\n', encoding="utf-8")
        package = publish(args, project, temporary, "server")
        if args.runtime:
            for role in ("host", "client"):
                publish(args, project, temporary, role)
        project.rename(temporary / "unavailable")
        output = run(package, work, "--ticks", "120", "--probe-entity", uuid)
        probes = re.findall(rf"step=(\d+) uuid={uuid} position=([^\s]+)", output)
        require([int(step) for step, _ in probes] == [0, 120], output)
        before, after = ([float(x) for x in position.split(",")] for _, position in probes)
        require(math.dist(before, start) < 0.001 and abs(after[1] - resting) < 0.05 and
                abs(after[0] - start[0]) < 0.05 and abs(after[2] - start[2]) < 0.05,
                f"Box did not land on the real floor: {before} -> {after}, expected y={resting}")
        output = run(package, work, "--net-scene", SCRIPTING, "--ticks", "15")
        require("[Luau Level Loader] 'scripts/levels/ScriptingShowcase.luau'" in output, output)
        run(package, work, stop=True)
        run(package, work, "--net-scene", "scenes/Missing.wlevel", "--ticks", "1", failure="expected an existing")
        for name, rejection in [("bin/Game.dll", "Game.dll"), ("assets/scripts/network.index", "network.index"),
                                ("network.wpak", "network.wpak"), ("network.role", "network.role"),
                                ("network.generated.json", "changed network settings")]:
            file = package / name
            hidden = file.with_name(file.name + ".missing")
            file.rename(hidden)
            try:
                run(package, work, "--ticks", "1", failure=rejection)
            finally:
                hidden.rename(file)
        shadow = package / "assets/scripts/systems/Unexpected.luau"
        shadow.parent.mkdir()
        shadow.write_text('error("source fallback")', encoding="utf-8")
        run(package, work, "--ticks", "1", failure="unexpected loose script")
        print(f"Headless server package passed. Box {uuid}: y={before[1]} -> {after[1]}; floor contact y={resting}")


if __name__ == "__main__":
    main()
