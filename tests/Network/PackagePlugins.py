"""Publish and run the Vault with a real online provider and its dependency."""

import argparse
from contextlib import ExitStack
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import free_port, require, wait_for
from PackageRoots import TOOLS, environment, launch
from RunMultiplayer import Peer


PROBE = """
local request = Online.Guest('{"name":"packaged-guest"}', function(event)
    if event.done then
        assert(event.ok and event.json.name == "packaged-guest")
        print("[package-provider] reply " .. event.json.name)
    end
end, "platform:pluginDirectory")
assert(request and request ~= 0, Online.LastError())
"""


def tool(work, script, *args, errors=()):
    result = subprocess.run([sys.executable, "-B", TOOLS / script, *args], cwd=work,
                            env=environment(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            creationflags=subprocess.CREATE_NO_WINDOW, timeout=180)
    log = result.stdout.decode("utf-8", errors="replace")
    require((result.returncode != 0) == bool(errors) and all(e in log for e in errors),
            f"{script} {args}: expected {errors or 'success'}, got {result.returncode}\n{log}")


def publish(work, args):
    project = work / "Vault source"
    tool(work, "CreateExample.py", "--language", "luau", "--output", project)
    manifest = project / "project.we.yaml"
    base = manifest.read_text(encoding="utf-8-sig")

    def select(*ids):
        # Stale output and development exceptions must not override the release policy.
        manifest.write_text(base + f"\nplugins:\n  enabled: {json.dumps(ids)}\n"
                            "  shipped: [test.unselected]\n  tolerate_missing: [test.absent, test.alpha]\n",
                            encoding="utf-8")

    def package(role, name, *errors):
        destination = work / name
        tool(work, "PackageRole.py", "--runtime", args.runtime, "--server", args.server,
             "--project", project, "--module", "skeleton", "--role", role, "--output", destination,
             errors=errors)
        require(destination.is_dir() != bool(errors), f"Unexpected output state for {name}")
        return destination

    def install(name, library, declaration):
        directory = project / "plugins" / name
        (directory / "bin").mkdir(parents=True)
        shutil.copyfile(library, directory / "bin" / f"{name}.dll")
        path = directory / "plugin.we.yaml"
        path.write_text(declaration, encoding="utf-8")
        return path

    # Alphabetical discovery order is deliberately the reverse of dependency order.
    alpha = args.plugin.with_name("WePluginTestAlpha.dll")
    online = install("Online", args.plugin, "id: test.online\ndepends: [test.alpha]\n")
    dependency = install("ZBase", alpha, "id: test.alpha\n")
    install("Spare", alpha, "id: test.unselected\nship: always\ncontributes:\n  script_namespaces: [SpareApi]\n")
    install("Private", alpha, "id: test.server.tools\n")
    select()
    disabled = package("server", "disabled")
    require(not (disabled / "bin/plugins").exists() and
            "test.unselected" not in (disabled / "project.we.yaml").read_text(encoding="utf-8"),
            "A project plugin shipped without selection")

    select("test.absent")
    package("server", "absent", "test.absent", "no plugin package")
    select("test.online")
    online.write_text("id: test.online\ndepends: [test.absent]\n", encoding="utf-8")
    package("server", "missing-dependency", "test.online", "depends", "test.absent")
    online.write_text("id: test.online\nship: never\n", encoding="utf-8")
    package("server", "disabled-root", "test.online", "ship: never")
    online.write_text("id: test.online\ndepends: [test.server.tools]\n", encoding="utf-8")
    package("client", "private-dependency", "test.server.tools", "role-specific")
    online.write_text("id: test.online\nscope: project\ndepends: [test.alpha]\n", encoding="utf-8")
    dependency.write_text("id: test.alpha\nship: never\n", encoding="utf-8")
    package("server", "disabled-dependency", "test.alpha", "ship: never")
    dependency.write_text("id: test.alpha\nprovides: [editor.panel]\n", encoding="utf-8")
    package("host", "editor-dependency", "test.alpha", "editor extensions")
    dependency.write_text("id: test.alpha\n", encoding="utf-8")
    binary = dependency.parent / "bin/ZBase.dll"
    binary.unlink()
    package("server", "no-library", "test.alpha", "has no library")
    shutil.copyfile(alpha, binary)

    reference = project / "assets/scripts/lib/Spare.luau"
    reference.parent.mkdir(parents=True, exist_ok=True)
    reference.write_text("return SpareApi.call()\n", encoding="utf-8")
    package("server", "missing-reference", "SpareApi", "test.unselected")
    reference.rename(reference.with_name("Spare.private.luau"))
    script = project / "assets/scripts/levels/NetworkCoop.luau"
    script.write_text(PROBE + script.read_text(encoding="utf-8-sig"), encoding="utf-8")
    expected = {"Online.dll": args.plugin, "ZBase.dll": alpha}
    for role in ("server", "client", "host"):
        root = package(role, role)
        inventory = json.loads((root / "network.files.json").read_bytes())
        files = {f"bin/plugins/{name}" for name in expected}
        require({name for name in inventory["files"] if name.startswith("bin/plugins/")} == files and
                {p.name for p in (root / "bin/plugins").iterdir()} == set(expected), inventory["files"])
        for name, source in expected.items():
            key = f"bin/plugins/{name}"
            digest = hashlib.sha256(source.read_bytes()).hexdigest()
            require(digest == inventory["files"][key]["sha256"] ==
                    hashlib.sha256((root / key).read_bytes()).hexdigest(), key)
        release = (root / "project.we.yaml").read_text(encoding="utf-8-sig")
        require(re.search(r"shipped:\s*- test\.alpha\s*- test\.online\b", release) and
                "test.unselected" not in release and "test.absent" not in release, release)
    project.rename(work / "offline")


def check_log(role, text):
    loaded = re.findall(r"\[plugin\] loaded id=(\S+)", text)
    require(loaded == ["test.alpha", "test.online"] and "[plugin] loaded 2 plugin(s) from " in text and
            "(release manifest order)" in text and "[package-provider] reply packaged-guest" in text,
            f"{role} did not load the dependency and call its provider\n{text}")


def run_packages(work):
    server = work / "server/WorldServer.exe"
    bind = ["--net-bind", "127.0.0.1"]
    case = work / "dedicated"
    with launch(case, work, [server, "--net-host", str(free_port()), *bind, "--net-ready", "--ticks", "30"]) as proc:
        require(proc.wait(timeout=45) == 0, f"Server exited {proc.returncode}")
    check_log("server", (case / "engine.log").read_text(encoding="utf-8-sig", errors="replace"))
    with ExitStack() as stack:
        port = free_port()
        host = Peer(stack, work, work / "host/Runtime.exe", work / "host", "host", port, bind)
        wait_for("listening host", lambda: host.status()["state"] in ("waiting", "playing"))
        client = Peer(stack, work, work / "client/Runtime.exe", work / "client", "client", port)
        wait_for("packaged pair", lambda: host.status()["ready"] == 2 and client.status()["ready"] == 2)
    for role, peer in (("client", client), ("host", host)):
        check_log(role, peer.text())

    for role in ("client", "host", "server"):
        case = work / f"{role}-missing"
        (work / role / "bin/plugins/Online.dll").unlink()
        exe = server if role == "server" else work / role / "Runtime.exe"
        status = case / "status.json"
        with launch(case, work, [exe, "--net-status", status]) as proc:
            code = proc.wait(timeout=30)
        # Runtime reports early startup rejection on stderr, WorldServer via its logger.
        errors = "\n".join((case / log).read_text(encoding="utf-8", errors="replace")
                           for log in ("stdout.log", "stderr.log"))
        require(code != 0 and "Missing required packaged plugin" in errors and "test.online" in errors
                and not status.exists(), f"{role} missing provider: exit {code}\n{errors}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("runtime", "server", "plugin"):
        parser.add_argument(f"--{name}", type=lambda path: Path(path).resolve(strict=True), required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="WorldPackagePlugins-") as temporary:
        work = Path(temporary)
        try:
            publish(work, args)
            run_packages(work)
        except Exception:
            for log in sorted(work.rglob("*.log")):
                if log.stat().st_size:
                    print(log.relative_to(work), log.read_text(encoding="utf-8", errors="replace")[-3000:],
                          file=sys.stderr)
            raise
        print("PASS: explicit plugin selection, dependencies, provider reply and missing DLL rejection on all roles")


if __name__ == "__main__":
    main()
