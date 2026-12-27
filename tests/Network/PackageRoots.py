"""Keep a published Runtime, its Game.dll and its mounted Vault project together."""

import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import free_port, require, wait_for


TOOLS = Path(__file__).resolve().parents[2] / "tools/network"
REJECTION = "a published runtime must use its own project and Game.dll"


def environment():
    env = {k: v for k, v in os.environ.items() if not k.startswith(("WLD_", "WE_"))}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="800x600", WLD_RESTORE_WINDOWS="none")
    return env


def prepare(work, runtime, server):
    project = work / "Vault source"
    with (work / "publish.log").open("wb") as log:
        def tool(script, *args):
            subprocess.run([sys.executable, "-B", TOOLS / script, *args], check=True,
                           cwd=work, env=environment(), stdout=log, stderr=subprocess.STDOUT,
                           creationflags=subprocess.CREATE_NO_WINDOW)

        tool("CreateExample.py", "--language", "luau", "--mode", "vault", "--output", project)
        # A declaration is a layout, even under scripts/. It must never run as a system.
        fixtures = TOOLS.parents[1] / "templates/project-example/assets/ui"
        ui = project / "assets/ui"
        ui.mkdir(exist_ok=True)
        shutil.copy2(fixtures / "main_menu.wui", ui / "game_menu.wui")
        chinese = project / "assets/localization/zh-CN"
        chinese.mkdir(parents=True, exist_ok=True)
        for filename in ("player_ui.json", "inventory.json"):
            shutil.copy2(fixtures.parent / "localization/zh-CN" / filename, chinese / filename)
        declaration = project / "assets/scripts/lib/switch.ui.luau"
        declaration.parent.mkdir(exist_ok=True)
        shutil.copy2(fixtures / "showcase_actions.ui.luau", declaration)
        sys.path.insert(0, str(TOOLS))
        from PackageRole import package_entries
        for role in ("client", "host"):
            tool("PackageRole.py", "--server", server, "--runtime", runtime, "--module", "skeleton",
                 "--project", project, "--role", role, "--output", work / role)
            require((work / role / "network.role").read_text(encoding="utf-8").strip() == role, role)
            release = work / role
            entries = package_entries(release / "network.wpak")
            for path in ("ui/game_menu.wui", "scripts/lib/switch.ui.luau", "engine/ui/fonts/CjkBold.ttf",
                         "engine/ui/fonts/CjkRegular.ttf", "engine/ui/themes/Ember.wuitheme",
                         "engine/ui/themes/Ember.watlas", "engine/ui/themes/Ember.wtex"):
                require(path in entries and entries[path]["bytes"] > 0, f"Missing packaged {path}")
                require(not (release / "assets" / path).exists(), f"Unexpected loose override {path}")
            index = (release / "assets/scripts/network.index").read_text(encoding="utf-8")
            require("switch.ui.luau" not in index, "Declarative layout in executable script index")
    return project


@contextmanager
def launch(case, cwd, command, *, project_env=None):
    case.mkdir()
    env = environment()
    env["WLD_LOG_FILE"] = str(case / "engine.log")
    if project_env:
        env["WLD_PROJECT_DIR"] = str(project_env)
        env.update(WLD_UI_DOC="ui/game_menu.wui", WLD_UI_A11Y_DUMP=str(case / "ui.json"),
                   WLD_LANG="zh-CN", WLD_WUI_FONT_STATS="1")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    with (case / "stdout.log").open("wb") as out, (case / "stderr.log").open("wb") as err:
        proc = subprocess.Popen(command, cwd=cwd, env=env, stdout=out, stderr=err,
                                creationflags=subprocess.CREATE_NO_WINDOW, startupinfo=startup)
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=10)


def reject(case, exe, cwd, *args):
    status = case / "status.json"
    with launch(case, cwd, [exe, *args, "--net-status", status]) as proc:
        code = proc.wait(timeout=15)
    stderr = (case / "stderr.log").read_text(encoding="utf-8", errors="replace")
    require(code != 0 and REJECTION in stderr, f"{case.name}: exit {code}, stderr={stderr!r}")
    output = (case / "stdout.log").read_bytes()
    require(not status.exists() and b"Mounted package '" not in output and
            b"Module 'game' loaded" not in output and b"GLFW initialized" not in output,
            f"{case.name}: the invalid combination reached application startup")


def check_build_receipt(work, server, project):
    # Run the actual publisher's origin checks on a private copy of the staged DLL.
    sys.path.insert(0, str(TOOLS))
    from PackageRole import module_from_build
    stage = work / "staged"
    (stage / "bin").mkdir(parents=True)
    for name in ("Game.requested", "Game.source", "bin/Game.dll"):
        shutil.copyfile(server.parent / name, stage / name)
    exe = stage / server.name
    game, _ = module_from_build(exe, project, "skeleton")

    def must_reject(mode, message):
        try:
            module_from_build(exe, project, mode)
        except RuntimeError as exc:
            require(message in str(exc), str(exc))
        else:
            raise RuntimeError("Publisher accepted a mismatched module")

    (stage / "Game.requested").write_text(str(project), encoding="utf-8")
    must_reject("native", "configured project")
    shutil.copyfile(server.parent / "Game.requested", stage / "Game.requested")
    with game.open("ab") as stream:
        stream.write(b"changed after build")
    must_reject("skeleton", "changed since build")
    print("PASS: configure-only project change and substituted Game.dll refused")


def check_host_log(case, host):
    # The two archives share a filename and most Vault assets. Check the full
    # physical paths as well as validation of the bytecode through the VFS.
    scripts = (host / "assets/scripts/network.index").read_text(encoding="utf-8").splitlines()
    require("scripts/levels/NetworkCoop.luau" in scripts, "Missing cooked Vault script")
    log = (case / "engine.log").read_text(encoding="utf-8-sig", errors="replace")
    lines = log.replace("\\", "/").casefold().splitlines()
    for marker, expected in (
        ("Mounted package ", f"'{host / 'network.wpak'}'"),
        ("[runtime] packaged module=", str(host / "bin/Game.dll")),
        ("[runtime] manifest ", f"'{host / 'project.we.yaml'}' contentRoot '{host / 'assets'}' "
                                "startScene 'scenes/NetworkCoop.wlevel'"),
        ("[package] validated scripts=", f"{len(scripts)} source=network.wpak"),
        ("Module 'game' loaded", " and registered"),
    ):
        entry = (marker + expected).replace("\\", "/").casefold()
        matches = [line for line in lines if marker.casefold() in line]
        require(matches and all(line.endswith(entry) for line in matches),
                f"Expected only {entry}, observed {matches}")


def run_host(work, project):
    case, host, client = work / "shortcut", work / "host", work / "client"
    status, stop = case / "status.json", case / "stop"
    port = free_port()
    # No --project or --net-scene. Both competing roots are valid projects.
    command = [host / "Runtime.exe", "--net-host", str(port), "--net-bind", "127.0.0.1",
               "--net-ready", "--net-status", status, "--net-stop", stop]
    with launch(case, client, command, project_env=project) as proc:
        def sample(after=0):
            require(proc.poll() is None, f"Host exited before stop: {proc.returncode}")
            try:
                state = json.loads(status.read_bytes())
            except (FileNotFoundError, PermissionError):
                return None  # The writer atomically replaces the report on Windows.
            require(state["role"] == "host" and state["port"] == port and
                    state["state"] != "failed" and not state["error"], state)
            if state["state"] == "playing" and state["ready"] == 1 and state["tick"] > after:
                return state

        first = wait_for("packaged Vault host", sample, 60)
        (case / "first.json").write_text(json.dumps(first), encoding="utf-8")
        last = wait_for("advancing host ticks", lambda: sample(first["tick"]), 15)
        (case / "last.json").write_text(json.dumps(last), encoding="utf-8")
        stop.touch()
        require(proc.wait(timeout=15) == 0, f"Host exited {proc.returncode}")
    check_host_log(case, host)
    tree = json.loads((case / "ui.json").read_text(encoding="utf-8"))
    require(any(n["page"] == "MainMenu" and n["path"].endswith(".continue_button")
                and n["label"] == "返回战斗" for n in tree),
            "The packaged host did not render its own menu")
    log = (case / "engine.log").read_text(encoding="utf-8-sig", errors="replace")
    require(not any(x in log for x in ("failed to load font", "unresolved image id=", "missing U+")),
            "Invalid font or image in packaged host")
    print(f"PASS: three mixed roots rejected, packaged Vault host ticks {first['tick']}..{last['tick']}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    args = parser.parse_args()
    runtime, server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    work = Path(tempfile.mkdtemp(prefix="WorldPackageRoots-")).resolve()
    print(f"Package root test directory: {work}", flush=True)
    try:
        project = prepare(work, runtime, server)
        check_build_receipt(work, server, project)
        client, host = work / "client", work / "host"
        reject(work / "client-to-host", client / "Runtime.exe", client, "--project", host)
        reject(work / "host-to-source", host / "Runtime.exe", host, f"--project={project}")
        reject(work / "dev-to-client", runtime, project, "--project", client)
        run_host(work, project)
    except BaseException:
        print(f"Retained packages, reports and logs: {work}", file=sys.stderr)
        raise
    shutil.rmtree(work)


if __name__ == "__main__":
    main()
