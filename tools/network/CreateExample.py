"""Create a standalone NetworkCoop project from the engine's templates."""

import argparse
from pathlib import Path
import re
import shutil
import tempfile


ROOT = Path(__file__).resolve().parents[2]
EMPTY = ROOT / "templates/project-empty"
EXAMPLE = ROOT / "templates/project-example/assets"
NETWORK = ROOT / "templates/network"
SCENE = Path("scenes/NetworkCoop.wlevel")
SCRIPT = Path("scripts/levels/NetworkCoop.luau")
ENTITIES = Path("levels/NetworkCoop/entities")
KEY = "996000000000000005"


def copy(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Expected one occurrence of {old!r} in the source template")
    return text.replace(old, new)


def populate(project, language, mode="vault"):
    assets = project / "assets"
    for name in ("CMakeLists.txt", "CMakePresets.json", "build.cmd", "src/Tools/ProjectRun.cpp",
                 "assets/input.weinput", "assets/shaders/material_shader.slang", "assets/textures/flat_normal.wtex"):
        copy(EMPTY / name, project / name)
    for name in ("src/Components", "src/Generated", "src/Systems", ".we", "assets/scenes"):
        (project / name).mkdir(parents=True, exist_ok=True)
    (project / ".we/engine-root.txt").write_text(ROOT.as_posix() + "\n", encoding="utf-8")
    manifest = (EMPTY / "project.we.yaml").read_text(encoding="utf-8-sig")
    manifest = replace_once(manifest, "id: com.template.empty", "id: com.worldengine.networkcoop")
    manifest = replace_once(manifest, "start_scene: scenes/Main.wlevel", f"start_scene: {SCENE.as_posix()}")
    if language == "cpp":
        manifest += "\nscripting:\n  hot_reload: false\n  generate_lua_stubs: false\n"
    (project / "project.we.yaml").write_text(manifest, encoding="utf-8")

    # Copy only the authored level and its paired documents. Do not bring over
    # unrelated example systems, generated API files, binaries or local settings.
    level = (EXAMPLE / SCENE).read_text(encoding="utf-8-sig")
    if language == "cpp":
        level = replace_once(level, f"  level_script: {SCRIPT.as_posix()}", '  level_script: ""')
    (assets / SCENE).write_text(level, encoding="utf-8")
    entities = {}
    files = sorted((EXAMPLE / ENTITIES).glob("*.entity"))
    if mode == "range":
        extras = sorted((NETWORK / mode / "assets" / ENTITIES).glob("*.entity"))
        if not extras:
            raise ValueError("Missing the range level's physics entities")
        files.extend(extras)
    for file in files:
        text = file.read_text(encoding="utf-8-sig")
        if file.stem in entities:
            raise ValueError(f"Duplicate NetworkCoop entity: {file.stem}")
        if not re.search(rf"(?m)^      m_UUID: {re.escape(file.stem)}$", text):
            raise ValueError(f"UUID and entity filename disagree: {file}")
        entities[file.stem] = text
    if KEY not in entities:
        raise ValueError("Missing the NetworkCoop key entity")
    for field in ("Door", "PlayerOne", "PlayerTwo"):
        match = re.search(rf"(?m)^    {field}: ([0-9]+)$", entities[KEY])
        if not match or match[1] not in entities:
            raise ValueError(f"Unresolved NetworkCoop reference: {field}")

    if language == "luau":
        copy(EMPTY / "src/GameProject.cpp", project / "src/GameProject.cpp")
        level_source = EXAMPLE if mode == "vault" else NETWORK / mode / "assets"
        copy(level_source / SCRIPT, assets / SCRIPT)
        component = Path("scripts/components/CoopKey.luau")
        copy(EXAMPLE / component, assets / component)
    else:
        # Entity documents use the schema module ID, not the C++ namespace.
        entities[KEY] = replace_once(entities[KEY], "  Script::CoopKey:", "  Game::CoopKeyComponent:")
        for name in ("network.protocol.json", "src/Components/CoopKeyComponent.h", "src/Systems/VaultAuthority.h"):
            copy(NETWORK / "native" / name, project / name)
        copy(NETWORK / language / "src/GameProject.cpp", project / "src/GameProject.cpp")
        if language == "cpp":
            copy(NETWORK / "cpp/assets/ui/Vault.wui", assets / "ui/Vault.wui")
        else:
            copy(NETWORK / "mixed/assets" / SCRIPT, assets / SCRIPT)
    (assets / ENTITIES).mkdir(parents=True)
    for uuid, text in entities.items():
        (assets / ENTITIES / f"{uuid}.entity").write_text(text, encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--language", required=True, choices=("cpp", "luau", "mixed"))
    parser.add_argument("--mode", choices=("vault", "motion", "range", "turn"), default="vault")
    parser.add_argument("--bound-fields", action="store_true",
                        help="Show automatic color replication in the Luau vault")
    parser.add_argument("--output", required=True, type=Path, help="New project directory (must not exist)")
    args = parser.parse_args()
    if args.bound_fields and (args.mode != "vault" or args.language != "luau"):
        parser.error("--bound-fields is a Luau vault extension")
    if args.mode != "vault" and args.language != "luau":
        parser.error(f"The {args.mode} example uses Luau. Select --language luau.")
    destination = args.output.expanduser().absolute()
    if destination.exists() or destination.is_symlink():
        parser.error(f"Output already exists: {destination}")
    try:
        destination.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".network-example-", dir=destination.parent) as temp:
            project = Path(temp) / "project"
            populate(project, args.language, args.mode)
            if args.bound_fields:
                copy(NETWORK / "bound/network.protocol.json", project / "network.protocol.json")
                with (project / "assets" / SCRIPT).open("a", encoding="utf-8") as target:
                    target.write("\n" + (NETWORK / "bound/DoorTint.luau").read_text(encoding="utf-8"))
            project.rename(destination)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"Created NetworkCoop ({args.language}): {destination}")
    if args.language != "luau":
        print(f'Configure the engine with "-DWLD_GAME_PROJECT_DIR:PATH={destination.as_posix()}" before building WorldServer.')
    print(f"See {ROOT / 'docs/dev/network-examples.md'} for build, play and packaging instructions.")


if __name__ == "__main__":
    main()
