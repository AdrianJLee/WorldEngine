"""Exercise File > New Project and reload every generated NetworkCoop level.

python -B tests/Network/EditorTemplates.py --editor build/x64-Debug/Editor/Debug/Editor.exe
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import Editor, ROOT, require, save_json, wait_for, widget_id
import EditorRules


EXAMPLES = ("luau-vault", "luau-motion", "luau-turn", "luau-range", "cpp-vault", "mixed-vault", "luau-fields")
TINT = dict(id=4180, name="Vault.Tint", kind="field", limit=16, realtime=False,
            bind="World::MeshRendererComponent.Color", valueType="vec4", visibility="relevant")
EMPTY = ROOT / "templates/project-empty"
SOURCE = ROOT / "templates/project-example/assets"
NETWORK = ROOT / "templates/network"
SCENE = "scenes/NetworkCoop.wlevel"
ENTITIES = "levels/NetworkCoop/entities"
SCRIPT = "scripts/levels/NetworkCoop.luau"
UI = "project.new."


def read(path):
    return path.read_text(encoding="utf-8-sig")


def field(text, key):
    values = re.findall(rf"(?m)^ *{key}: *([^\r\n]+)$", text)
    require(len(values) == 1, (key, values))
    return values[0].strip('"')


def inspect(project, variant, evidence):
    language, mode = variant.split("-")
    manifest = read(project / "project.we.yaml")
    expected_id = "com." + project.name.lower().replace(" ", ".")
    require(field(manifest, "id") == expected_id, manifest)
    require(field(manifest, "start_scene") == SCENE and field(manifest, "content_root") == "assets", manifest)
    require(Path(read(project / ".we/engine-root.txt").strip()).samefile(ROOT), project)
    for launcher in ("Edit", "Play"):
        require(any(project.glob(f"*-{launcher}.exe")) or any((project / ".we").glob(f"*-{launcher}.cmd")), project)
    for name in ("build.cmd", "CMakePresets.json", "CMakeLists.txt", ".vs/launch.vs.json"):
        require((project / name).is_file(), name)
    require(not (project / "build").exists() and not (project / "generator.log").exists(), project)
    assets = project / "assets"
    level = read(assets / SCENE)
    require(field(level, "Id") == "NetworkCoop", level)
    require(field(level, "level_script") == ("" if language == "cpp" else SCRIPT), level)
    require([p.name for p in (assets / "scenes").glob("*.wlevel")] == ["NetworkCoop.wlevel"], project)
    if language == "cpp":
        require(field(manifest, "hot_reload") == field(manifest, "generate_lua_stubs") == "false", manifest)
        require(not list(assets.rglob("*.luau")), project)
        require(read(assets / "ui/Vault.wui") == read(NETWORK / "cpp/assets/ui/Vault.wui"), project)
    elif variant == "luau-fields":
        protocol = json.loads(read(project / "network.protocol.json"))
        require(protocol == dict(version=1, rules=[TINT], retired=[]), protocol)
        extension = read(NETWORK / "bound/DoorTint.luau")
        require(f"Net:OnRequired({TINT['id']}," in extension, "Door tint listener does not match the protocol")
        require(read(assets / SCRIPT) == read(SOURCE / SCRIPT) + "\n" + extension, variant)
    else:
        script_root = SOURCE if variant == "luau-vault" else NETWORK / (mode if language == "luau" else language) / "assets"
        require(read(assets / SCRIPT) == read(script_root / SCRIPT), variant)
        if language == "luau":
            require(not (project / "network.protocol.json").exists(), variant)
    source = EMPTY if language == "luau" else NETWORK / language
    require(read(project / "src/GameProject.cpp") == read(source / "src/GameProject.cpp"), project)
    if language == "luau":
        component = "scripts/components/CoopKey.luau"
        require(read(assets / component) == read(SOURCE / component), variant)
    else:
        for name in ("network.protocol.json", "src/Components/CoopKeyComponent.h", "src/Systems/VaultAuthority.h"):
            require(read(project / name) == read(NETWORK / "native" / name), name)

    originals = list((SOURCE / ENTITIES).glob("*.entity"))
    if mode == "range":
        originals.extend((NETWORK / "range/assets" / ENTITIES).glob("*.entity"))
    require({p.name for p in (assets / ENTITIES).glob("*.entity")} == {p.name for p in originals}, variant)
    expected = {}
    for source in originals:
        data = read(source)
        if language != "luau":
            data = data.replace("  Script::CoopKey:", "  Game::CoopKeyComponent:")
        require(read(assets / ENTITIES / source.name) == data and field(data, "m_UUID") == source.stem, source)
        expected[field(data, "Tag")] = data
    require("Amber key" in expected and ("Range crate" in expected) == (mode == "range"), variant)
    evidence.mkdir()
    files = ["project.we.yaml", "assets/" + SCENE]
    if variant == "luau-fields":
        files.extend(("network.protocol.json", "assets/" + SCRIPT))
    for path in files:
        shutil.copyfile(project / path, evidence / Path(path).name)
    save_json(evidence / "entities.json", expected)
    return expected


def create(editor, parent, variant):
    name = "Net " + variant.replace("-", " ").title()
    project = parent / name
    if variant == "luau-vault":
        project.mkdir()  # The normal wizard also accepts an existing empty directory.
    editor.command("project.new", name=name, location=parent.as_posix(), template="empty")
    editor.node(UI + "target", lambda n: Path(n["value"]) == project)
    template = "network-" + variant
    button = UI + "template." + template
    label = editor.node(button)["label"]
    editor.click(button)
    editor.node(UI + "template", lambda n: n["value"] == template)
    description = editor.node(UI + "template.description", lambda n: n["tooltip"] == template)
    require("NetworkCoop" in description["value"], description)
    starter = editor.node(UI + "starter_scene")
    require(not starter["enabled"] and SCENE in starter["tooltip"], starter)
    if variant in ("luau-range", "mixed-vault", "luau-fields"):
        editor.capture(variant)
    editor.click(UI + "ok")

    def result():
        tree = editor.tree()
        error = tree.get(widget_id(UI + "error"))
        require(not error, error)
        return tree.get(widget_id(UI + "created.template"))

    created = wait_for(f"{variant} creation", result)
    require(created["value"] == label, created)
    require(editor.node(UI + "created.scene")["value"] == SCENE, created)
    editor.node(UI + "open")
    if variant == "luau-vault":
        summary = editor.node(UI + "summary")
        require(summary["interactive"] and summary["enabled"], summary)
        if widget_id(UI + "file.1") not in editor.tree():
            editor.click(UI + "summary")
        first_file = editor.node(UI + "file.1")
        require((project / first_file["value"]).is_file(), first_file)
        editor.capture("created")
    editor.click(UI + "close")
    wait_for("closed wizard", lambda: widget_id(UI + "close") not in editor.tree())
    require(not list(parent.glob("*.tmp-*")), "Wizard left staging directories")
    return project


def review_build_entries(editor):
    # Only the disposable host copied from project-empty is modified here.
    root = editor.project
    vs = root / ".vs/launch.vs.json"
    legacy = root / "launch.vs.json"
    script = root / "build.cmd"
    vs.parent.mkdir(exist_ok=True)
    custom = {"name": "Local Debug", "args": ["--project", "my local project"], "customId": 18446744073709551537}
    save_json(vs, {"version": "0.2.1", "configurations": [custom]})
    save_json(legacy, {"version": "0.2.1", "configurations": [dict(custom, name="Legacy Debug")]})
    original_vs, original_root = vs.read_bytes(), legacy.read_bytes()
    script.unlink()
    key = "modal.build_entry."

    def preview(action):
        editor.click("menu.file")
        editor.click("menu.file.cat.scripting")
        editor.click("menu.file." + action)
        editor.node(key + "review")
        editor.node(key + "merged", lambda n: ".vs/launch.vs.json" in n["value"])
        editor.node(key + "safe", lambda n: n["enabled"])
        require(not script.exists() and vs.read_bytes() == original_vs and legacy.read_bytes() == original_root,
                "Build preview changed the project")

    preview("build_reload_cpp_module")
    editor.node(key + "warnings", lambda n: "build.cmd" in n["value"])
    editor.click(key + "cancel")
    wait_for("cancelled build preview", lambda: widget_id(key + "cancel") not in editor.tree())
    preview("generate_build_entry")
    editor.click(key + "safe")
    editor.node(key + "close")
    require(script.read_bytes() == (EMPTY / "build.cmd").read_bytes(), "Missing or invalid script")
    require(legacy.read_bytes() == original_root, "Root launch configuration was modified")
    targets = json.loads(read(vs))["configurations"]
    require(custom in targets and any(item.get("projectTarget", "").startswith("ProjectRun.exe") for item in targets),
            targets)
    require(any(backup.read_bytes() == original_vs for backup in vs.parent.glob(vs.name + ".bak-*")),
            "Original Visual Studio launch file was not backed up")
    editor.click(key + "close")
    wait_for("closed build result", lambda: widget_id(key + "close") not in editor.tree())


def author(editor, parent, args):
    editor.connect()
    editor.click("menu.file")
    editor.click("menu.file.new_project")
    editor.node(UI + "template", lambda n: n["value"] == "empty")
    for name in ("empty", "example"):
        require(editor.node(UI + "template." + name)["enabled"], name)
    for variant in EXAMPLES:
        button = editor.node(UI + "template.network-" + variant)
        require(button["enabled"] != args.expect_unavailable and button["tooltip"], button)
        if args.language == "zh-CN":
            require(button["label"].startswith("联机"), button)
        if variant == "luau-fields" and not args.expect_unavailable:
            terms = ("钥匙", "门", "自动同步") if args.language == "zh-CN" else ("key", "door", "automatically syncs")
            require(all(term in button["tooltip"] for term in terms), button)
    editor.capture("options")
    if args.expect_unavailable:
        editor.command("project.new", name="Blocked", location=parent.as_posix(), template="network-luau-vault")
        editor.node(UI + "error", lambda n: bool(n["value"]))
        editor.node(UI + "ok", lambda n: not n["enabled"])
        editor.capture("unavailable")
        editor.click(UI + "cancel")
        require(not list(parent.iterdir()), "Unavailable generator changed the destination")
        return {}

    # Non-empty user destinations must remain untouched.
    occupied = parent / "Occupied"
    occupied.mkdir()
    marker = occupied / "keep.txt"
    marker.write_text("keep", encoding="utf-8")
    editor.command("project.new", name=occupied.name, location=parent.as_posix())
    editor.click(UI + "template.network-luau-vault")
    editor.node(UI + "ok", lambda n: not n["enabled"])
    editor.click(UI + "cancel")
    wait_for("cancelled wizard", lambda: widget_id(UI + "cancel") not in editor.tree())
    require(list(occupied.iterdir()) == [marker] and read(marker) == "keep", occupied)
    projects = {v: create(editor, parent, v) for v in EXAMPLES}
    # Switching back must use the ordinary file-copy path and its own start scene.
    editor.command("project.new", name="Standard", location=parent.as_posix(), template="empty")
    editor.node(UI + "template", lambda n: n["value"] == "empty")
    editor.click(UI + "ok")
    require(editor.node(UI + "created.scene")["value"] == "scenes/Main.wlevel", "Wrong plain template")
    plain = parent / "Standard"
    require(field(read(plain / "project.we.yaml"), "start_scene") == "scenes/Main.wlevel", plain)
    require((plain / "assets/scenes/Main.wlevel").is_file() and not (plain / "assets" / SCENE).exists(), plain)
    editor.click(UI + "close")
    wait_for("closed project wizard", lambda: widget_id(UI + "close") not in editor.tree())
    review_build_entries(editor)
    return projects


def reload_project(editor, expected):
    editor.connect()
    state = json.loads(editor.command("state.dump"))
    save_json(editor.folder / "state.json", state)
    require(Path(state["scene"]).samefile(editor.project / "assets" / SCENE), state["scene"])
    require(sorted(e["name"] for e in state["entities"]) == sorted(expected), state["entities"])
    actual = {}
    for name, data in expected.items():
        replicated = "World::NetworkIdentityComponent:" in data
        params = {"component": "NetworkIdentityComponent"} if replicated else {}
        entity = json.loads(editor.command("scene.get", name=name, **params))
        for key in ("Location", "Scale"):
            require(entity[key.lower()] == json.loads(field(data, key)), (name, key, entity))
        if replicated:
            fields = entity["component"]["fields"]
            require(fields["Enabled"] and fields["RateHz"] == int(field(data, "RateHz")), entity)
        actual[name] = entity
    save_json(editor.folder / "memory.json", actual)


def check_tint_binding(editor):
    editor.open_from_menu()
    EditorRules.page(editor, 1)
    EditorRules.check_rule(editor, TINT)
    editor.node("network.rule.bind", lambda n: TINT["bind"] in n["value"] and TINT["valueType"] in n["value"])
    EditorRules.value(editor, "network.rule.owner", False)
    (editor.project / "local").mkdir(exist_ok=True)
    editor.capture("binding")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", required=True, type=Path)
    parser.add_argument("--artifacts", type=Path, default=ROOT / "build")
    parser.add_argument("--language", choices=("en", "zh-CN"), default="en")
    parser.add_argument("--size", default="1280x720")
    parser.add_argument("--scale", default=1.0, type=float)
    parser.add_argument("--expect-unavailable", action="store_true", help="Use a build without a configured generator")
    args = parser.parse_args()
    args.editor = args.editor.resolve(strict=True)
    args.artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="editor-templates-", dir=args.artifacts)).resolve()
    print(f"Wizard artifacts: {output}", flush=True)
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="wizard & games ", dir=build) as temp:
        host, parent = Path(temp) / "host", Path(temp) / "new projects"
        parent.mkdir()
        shutil.copytree(EMPTY, host)
        (host / "local").mkdir(exist_ok=True)
        trap = "from pathlib import Path\nPath(__file__).with_name('executed').touch()\nraise RuntimeError('unexpected hook')\n"
        for name in ("CreateExample.py", "tools/network/CreateExample.py", "sitecustomize.py"):
            (host / name).parent.mkdir(parents=True, exist_ok=True)
            (host / name).write_text(trap, encoding="utf-8")
        editor = Editor(args, host, output, "author", extra_env={"PYTHONPATH": str(host)})
        try:
            projects = author(editor, parent, args)
        except Exception:
            if editor.stream and editor.process.poll() is None:
                save_json(editor.folder / "failed.tree.json", list(editor.tree().values()))
            raise
        finally:
            editor.close()
        require(not list(host.rglob("executed")), "Executed Python supplied by the current project")
        for variant, project in projects.items():
            expected = inspect(project, variant, output / variant)
            editor = Editor(args, project, output, "reload-" + variant)
            try:
                reload_project(editor, expected)
                if variant == "luau-fields":
                    check_tint_binding(editor)
            finally:
                editor.close()
            print(f"PASS {variant}: {len(expected)} entities", flush=True)
        if args.expect_unavailable:
            print("PASS NetworkCoop disabled, ordinary templates available")


if __name__ == "__main__":
    main()
