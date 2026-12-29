"""Drive Network Play > Publish using an Editor/Runtime/WorldServer skeleton build.

python -B tests/Network/EditorPublish.py --editor build/x64-Debug/Editor/Debug/Editor.exe
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from EditorPlay import Editor, ROOT, require, save_json, wait_for, widget_id
from EditorRules import segment
from ServerSmoke import PHYSICS, run as run_server

sys.path.insert(0, str(ROOT / "tools/network"))
from PackageRole import digest, package_entries


PUBLISH = "network.publish."
ROLES = ("client", "host", "server")
FILTERS = {"client": {"client", "host"}, "host": {"host"}, "authority": {"host", "server"},
           "server": {"server"}, "dedicated": {"server"}, "secret": set()}
RULE = {"id": 5162, "kind": "field", "name": "Physics.Landed", "limit": 1, "realtime": False}


def status(editor, expected, *, previous=None, leaving_failure=False):
    def check():
        nonlocal leaving_failure
        tree = editor.tree()
        state = tree.get(widget_id(PUBLISH + "status"))
        if not state or not state["visible"]:
            return False
        # ui.invoke schedules a normal press/release. The first tree can still
        # describe the rejected publish before Generate receives that press.
        if leaving_failure and state["states"] == "failed":
            return False
        leaving_failure = False
        if state["states"] == "failed" and expected != "failed":
            raise AssertionError(tree.get(widget_id(PUBLISH + "error"), state))
        if state["states"] != expected:
            return False
        if previous is not None and tree[widget_id(PUBLISH + "output")]["value"] == previous:
            return False
        return state
    return wait_for(f"publish state {expected}", check, 300 if expected == "published" else 30)


def project_copy(source, project, renderer):
    (project / "local").mkdir(parents=True)
    shutil.copytree(source / "assets", project / "assets")
    manifest = (source / "project.we.yaml").read_text(encoding="utf-8")
    for key, value in (("renderer", renderer), ("start_scene", PHYSICS)):
        manifest, count = re.subn(rf"(?m)^{key}:.*$", f"{key}: {value}", manifest)
        require(count == 1, f"Expected one {key} in the example manifest")
    (project / "project.we.yaml").write_text(manifest, encoding="utf-8")
    lib = project / "assets/scripts/lib"
    for label in FILTERS:
        (lib / f"publish.{label}.luau").write_text(f'return {{ role = "{label}" }}\n', encoding="utf-8")
    (lib / "PublishRules.luau").write_text(
        "-- @net 5162 field Physics.Landed 1 reliable\nreturn {}\n", encoding="utf-8")
    # Neither a project-local script nor a PYTHONPATH startup hook may run.
    trap = "from pathlib import Path\nPath(__file__).with_name('executed').touch()\nraise RuntimeError('project code')\n"
    for name in ("PackageRole.py", "CompileProtocol.py", "sitecustomize.py"):
        (project / name).write_text(trap, encoding="utf-8")


def inspect(package, role, server, runtime, generated):
    """Reopen the published directory without referencing any in-editor state."""
    report = json.loads((package / "network.files.json").read_bytes())
    exe = "WorldServer.exe" if role == "server" else "Runtime.exe"
    require((report["version"], report["role"], report["module"], report["executable"]) ==
            (1, role, "skeleton", exe), f"Wrong role or provenance in {package}")
    require((package / "network.role").read_text(encoding="utf-8") == role + "\n", package)
    files = {path.relative_to(package).as_posix(): path for path in package.rglob("*") if path.is_file()}
    files.pop("network.files.json")
    require(files.keys() == report["files"].keys(), f"Unexpected or missing files in {package}")
    for name, path in files.items():
        require(report["files"][name] == {"bytes": path.stat().st_size, "sha256": digest(path)}, name)
    require(digest(package / exe) == digest(server if role == "server" else runtime), exe)
    require(digest(package / "bin/Game.dll") == digest(server.parent / "bin/Game.dll"), "Wrong Game.dll")
    require((package / "network.generated.json").read_bytes() == generated, "Protocol changed")
    require(not (package / ("Runtime.exe" if role == "server" else "WorldServer.exe")).exists(), "Wrong executable")
    require(not any(n.startswith(("src/", "local/", "build/")) or n.endswith((".py", ".lua", ".luau"))
                    for n in files), "Unexpected project source or local files")
    archive = package_entries(package / "network.wpak")
    require(report["archive"] == archive, f"Archive differs from inventory for {role}")
    scripts = {k for k in archive if k.startswith("scripts/") and k != "scripts/network.index"}
    require("scripts/lib/PublishRules.luau" in scripts and "network/network.generated.json" in archive,
            "Missing shared Luau or generated protocol")
    for label, allowed in FILTERS.items():
        require((f"scripts/lib/publish.{label}.luau" in scripts) == (role in allowed), f"{role}: {label}")
    return [len(files), len(archive), len(scripts)]


def check_stale(editor, package, case):
    state = status(editor, "stale")
    message = editor.node(PUBLISH + "error", lambda n: bool(n["value"]))
    require(Path(editor.node(PUBLISH + "output")["value"]).samefile(package), "Stale result lost its origin")
    counts = editor.tree().get(widget_id(PUBLISH + "counts"))
    require(not counts or not counts["visible"], "Outdated counts still presented as verified")
    save_json(editor.folder / f"stale-{case}.json", {"status": state, "message": message, "path": str(package)})


def change_file(editor, package, case, path, *, remove=False):
    # Exercise the complete file, including an interior byte of a large WPAK.
    # Put back the original timestamp so a size/mtime-only check cannot pass.
    before = path.stat()
    expected = digest(path)
    offset = before.st_size // 2
    with path.open("rb") as stream:
        stream.seek(offset)
        original = stream.read(1)
    require(original, path)
    saved = path.read_bytes() if remove else None

    def replace(value):
        with path.open("r+b") as stream:
            stream.seek(offset)
            stream.write(value)
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))

    try:
        if remove:
            path.unlink()
            require(not path.exists(), path)
        else:
            replace(bytes([original[0] ^ 1]))
            after = path.stat()
            require((before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns)
                    and digest(path) != expected, f"Expected same-size same-time edit: {path}")
        check_stale(editor, package, case)
    finally:
        if remove:
            path.write_bytes(saved)
            os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))
        else:
            replace(original)
    require(digest(path) == expected, f"Failed to restore {path}")


def author(editor, server, runtime):
    editor.connect()
    editor.open_from_menu()
    segment(editor, "network.page", 4)
    status(editor, "ready")
    project = editor.project
    editor.node(PUBLISH + "startup", lambda n: n["value"] == PHYSICS)
    parent = project / "local/network-publish"
    # An unrelated build and an out-of-date protocol must each be refused.
    source = editor.node(PUBLISH + "source")
    require(Path(source["value"]).samefile(server.parent / "bin/Game.dll"), source)
    for key in ("role", "module", "compile", "submit"):
        node = editor.node(PUBLISH + key)
        require(node["enabled"] and node["interactive"] and node["tooltip"], node)
    segment(editor, PUBLISH + "module", 1)
    editor.click(PUBLISH + "submit")
    status(editor, "failed")
    editor.node(PUBLISH + "error", lambda n: "Game.source" in n["value"])
    segment(editor, PUBLISH + "module", 0)
    status(editor, "ready")
    editor.click(PUBLISH + "submit")
    status(editor, "failed")
    editor.node(PUBLISH + "error", lambda n: "@net" in n["value"])
    require(not list(parent.glob("*")), "Refusal created an output package")
    editor.capture("protocol-required")
    editor.click(PUBLISH + "compile")
    status(editor, "compiled", leaving_failure=True)
    output = Path(editor.node(PUBLISH + "output")["value"])
    require(output.samefile(project / "network.generated.json"), output)
    generated = output.read_bytes()
    require(json.loads(generated) == {"version": 1, "rules": [RULE], "retired": []}, generated)
    editor.capture("protocol-compiled")
    destinations = []
    hints = set()
    # Stale is sticky until the next publish. Use an independent output per cause.
    cases = ("loose", "archive", "source", "removed", "manifest", "extra", "rules")
    for index, case in enumerate(cases):
        role = ROLES[min(index, len(ROLES) - 1)]
        if index < len(ROLES):
            segment(editor, PUBLISH + "role", index)
            hints.add(editor.node(PUBLISH + "contents")["value"])
        previous = editor.node(PUBLISH + "output")["value"]
        editor.click(PUBLISH + "submit")
        if index == 0:
            status(editor, "publishing")
            for key in ("submit", "compile"):
                editor.node(PUBLISH + key, lambda n: not n["enabled"] and bool(n["tooltip"]))
            for key in ("role", "module"):
                editor.node(PUBLISH + key, lambda n: not n["interactive"])
            editor.capture("publishing")
            segment(editor, "network.page", 0)
            editor.node("network.start")
            segment(editor, "network.page", 4)
        status(editor, "published", previous=previous)
        package = Path(editor.node(PUBLISH + "output")["value"])
        require(package.parent.samefile(parent) and package.name.startswith(role + "-"), package)
        require(package not in destinations, "Submit overwrote an earlier package")
        destinations.append(package)
        require(set(parent.iterdir()) == set(destinations), "Unexpected output or staging files")
        expected = inspect(package, role, server, runtime, generated)
        editor.node(PUBLISH + "executable", lambda n: n["value"] == ("WorldServer.exe" if role == "server" else "Runtime.exe"))
        counts = editor.node(PUBLISH + "counts")
        require([int(n) for n in re.findall(r"\d+", counts["value"])] == expected, (counts, expected))
        editor.node(PUBLISH + "copy", lambda n: n["interactive"] and n["enabled"])
        editor.capture(f"{index}-{role}")
        shutil.copyfile(package / "network.files.json", editor.folder / f"{index}-{role}.json")
        if case == "loose":
            # Negative control: an untouched package must survive the next scheduled check.
            deadline = time.monotonic() + 2.5
            while time.monotonic() < deadline:
                require(editor.node(PUBLISH + "status")["states"] == "published", "Unmodified output became stale")
                time.sleep(0.15)
            change_file(editor, package, case, package / "assets/input.weinput")
        elif case == "archive":
            change_file(editor, package, case, package / "network.wpak")
        elif case == "source":
            change_file(editor, package, case, project / "assets/input.weinput")
        elif case == "removed":
            change_file(editor, package, case, package / "assets/input.weinput", remove=True)
        elif case == "manifest":
            change_file(editor, package, case, package / "network.files.json")
        elif case == "extra":
            extra = package / "assets/unlisted.weinput"
            shutil.copyfile(project / "assets/input.weinput", extra)
            try:
                check_stale(editor, package, case)
            finally:
                extra.unlink()
    require(len(hints) == 3, "Role selection did not update the content description")
    rule_file = project / "network.protocol.json"
    previous = rule_file.read_bytes() if rule_file.exists() else None
    save_json(rule_file, {"version": 1, "rules": [], "retired": [61000]})
    check_stale(editor, destinations[-1], "rules")
    if previous is None:
        rule_file.unlink()
    else:
        rule_file.write_bytes(previous)
    require(not (project / "executed").exists(), "A project-provided Python module ran")
    editor.quit()
    return destinations, generated


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--artifacts", type=Path, default=ROOT / "build")
    parser.add_argument("--renderer", choices=["opengl", "vulkan"], default="opengl")
    parser.add_argument("--language", choices=["en", "zh-CN"], default="en")
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--size", default="1280x720")
    args = parser.parse_args()
    args.editor = args.editor.resolve(strict=True)
    build, config = args.editor.parents[2], args.editor.parent.name
    server = (build / "Server" / config / "WorldServer.exe").resolve(strict=True)
    runtime = (build / "Runtime" / config / "Runtime.exe").resolve(strict=True)
    require((server.parent / "Game.source").read_text(encoding="utf-8").splitlines()[0] == "skeleton",
            "EditorPublish requires a skeleton build without WLD_GAME_PROJECT_DIR")
    args.artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="editor-publish-", dir=args.artifacts)).resolve()
    print(f"Publish artifacts: {output}", flush=True)
    with tempfile.TemporaryDirectory(prefix="network publish & ", dir=ROOT / "build") as temp:
        project = Path(temp) / "projects/default"
        project_copy(args.project, project, args.renderer)
        editor = Editor(args, project, output, "author", extra_env={"PYTHONPATH": str(project)})
        try:
            packages, generated = author(editor, server, runtime)
        except Exception:
            if editor.stream and editor.process.poll() is None:
                save_json(editor.folder / "failed.tree.json", list(editor.tree().values()))
            raise
        finally:
            editor.close()
        # Only the first server publication is moved into the clean launch directory.
        # It must remain usable after the second publication and with no source tree.
        package = packages[2].rename(Path(temp) / "published")
        project.rename(Path(temp) / "unavailable")
        inspect(package, "server", server, runtime, generated)
        work = Path(temp) / "run"
        work.mkdir()
        run_server(package, work, "--ticks", "15")
        shutil.copyfile(work / "stdout", output / "server.log")
    print("PASS: isolated protocol generation, refusal, three verified roles, repeat publish, "
          "loose/archive/source/removal/manifest/addition/rules stale checks and clean server reload")


if __name__ == "__main__":
    main()
