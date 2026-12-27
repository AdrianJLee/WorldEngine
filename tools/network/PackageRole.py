"""Publish an isolated Windows game role using the matching WorldServer cook.

Example (PowerShell, from the engine root)
    python tools/network/PackageRole.py --project templates/project-example --role server --module skeleton --server build/network-engine-Debug/Server/Debug/WorldServer.exe --output build/net-package

For a client or listen host, also pass --runtime <matching Runtime.exe>. Use
--module native only with a server configured for the selected project using
WLD_GAME_PROJECT_DIR. A script-only publish always requires the engine skeleton.

Unlabelled runtime content is shared. Use directory or dotted filename segments
client, authority, host, server or dedicated to restrict content. Authority goes
to hosts and servers. Client goes to clients and hosts. Never embed credentials
in game assets. The engine applies one whitelist before compiling any scripts.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

# Editor launches with -I -S. Resolve helpers beside this tool, never in a game.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from CompileProtocol import generate


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def publish_notices(staging):
    """Keep the pinned network dependency notices with each independently shipped role."""
    root = Path(__file__).resolve().parents[2]
    folder = staging / "licenses" / "network"
    folder.mkdir(parents=True)
    for name, source in (
        ("libdatachannel", "libdatachannel/LICENSE"),
        ("libjuice", "libdatachannel/deps/libjuice/LICENSE"),
        ("usrsctp", "libdatachannel/deps/usrsctp/LICENSE.md"),
        ("plog", "libdatachannel/deps/plog/LICENSE"),
        ("mbedtls", "mbedtls/LICENSE"),
        ("mbedtls-framework", "mbedtls/framework/LICENSE"),
    ):
        shutil.copyfile(root / "third_party" / source, folder / f"{name}-LICENSE.txt")
    shutil.copyfile(root / "vendor/NetworkDependencies.md", folder / "NetworkDependencies.md")


def package_entries(archive):
    """Read back the native WPAK directory and validate every payload."""
    with archive.open("rb") as stream:
        magic, version, size, crc = struct.unpack("<4sIII", stream.read(16))
        require(magic == b"WPAK" and version == 2, "Invalid WPAK format")
        require(size <= archive.stat().st_size - 16, "Truncated WPAK index")
        raw = stream.read(size)
        require(zlib.crc32(raw) == crc, "WPAK index checksum mismatch")
        entries = {}
        for item in json.loads(raw)["entries"]:
            name = item["path"]
            require(name not in entries, f"Duplicate package entry: {name}")
            offset, length = int(item["offset"]), int(item["size"])
            require(offset >= 16 + size and length >= 0 and
                    offset + length <= archive.stat().st_size, f"Invalid entry bounds: {name}")
            stream.seek(offset)
            payload = stream.read(length)
            require(len(payload) == length and zlib.crc32(payload) == int(item["crc32"]),
                    f"Damaged package entry: {name}")
            if name.lower().endswith(".ui.luau"):
                require(payload.startswith(b"# WLD-UI-COOKED-1\n"), f"Uncooked UI declaration: {name}")
            elif name.startswith("scripts/") and name.lower().endswith((".luau", ".lua")):
                require(payload.startswith(b"WSL1"), f"Uncooked script: {name}")
            entries[name] = {"bytes": length, "sha256": hashlib.sha256(payload).hexdigest()}
        return entries


def module_from_build(server, project, mode):
    # No recursive Game.dll search and no fallback to a project-local binary.
    directory = server.parent
    receipt = (directory / "Game.source").read_text(encoding="utf-8").splitlines()
    requested = (directory / "Game.requested").read_text(encoding="utf-8").strip()
    require(len(receipt) == 2 and receipt[0] == requested,
            "Game.source does not match the configured project, rebuild WorldServer")
    origin, expected_hash = receipt
    if mode == "skeleton":
        require(origin == "skeleton", "The selected build contains project code, not the engine skeleton")
    else:
        require(origin and origin != "skeleton" and Path(origin).resolve() == project,
                "Native module was not built for the selected project")
    game = directory / "bin" / "Game.dll"
    require(game.is_file() and game.stat().st_size, "Missing staged Game.dll, rebuild WorldServer")
    require(digest(game) == expected_hash, "Staged Game.dll changed since build, rebuild WorldServer")
    if mode == "native":
        sources = [file for file in (project / "src").rglob("*")
                   if file.suffix.lower() in {".h", ".hpp", ".cpp", ".inl"} and file.is_file()]
        require(sources, "Native publish requires a project with C++ sources")
        require(all(file.stat().st_mtime_ns <= game.stat().st_mtime_ns for file in sources),
                "The project has changed since Game.dll was built, rebuild WorldServer")
    return game, expected_hash


def publish_platform_libraries(staging, executable, role):
    # SDK DLLs are dependency libraries, never WePluginQuery entry points.
    if role == "server":
        return
    providers = (("SteamOnline", "steam", "steam_api64.dll"),
                 ("EOSOnline", "eos", "EOSSDK-Win64-Shipping.dll"))
    for plugin, directory, filename in providers:
        entry = staging / "bin/plugins" / (plugin + ".dll")
        if not entry.is_file():
            continue
        relative = Path("bin/online") / directory / filename
        dependency = executable.parent / relative
        require(dependency.is_file() and not dependency.is_symlink() and
                dependency.resolve().is_relative_to(executable.parent) and dependency.stat().st_size,
                f"{plugin} needs its licensed runtime library at {dependency}. Rebuild the selected provider.")
        target = staging / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(dependency, target)
        require(digest(target) == digest(dependency), f"{filename} changed during packaging")


def publish(args):
    project = args.project.resolve(strict=True)
    generate(project, check=True)
    server = args.server.resolve(strict=True)
    destination = args.output.resolve()
    require(not destination.exists(), f"Output already exists: {destination}")
    require(project / "assets" not in (destination, *destination.parents), "Cannot publish inside assets")
    game, expected_hash = module_from_build(server, project, args.module)
    runtime_dll = server.parent / "WorldRuntime.dll"
    require(runtime_dll.is_file(), "Missing WorldRuntime.dll beside WorldServer")
    if args.role == "server":
        executable, name = server, "WorldServer.exe"
    else:
        require(args.runtime, "Client and host publishing require --runtime PATH")
        executable, name = args.runtime.resolve(strict=True), "Runtime.exe"
        require(digest(executable.parent / "WorldRuntime.dll") == digest(runtime_dll),
                "Runtime and WorldServer use different WorldRuntime builds")

    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=destination.parent, prefix=".network-publish-") as scratch:
        staging = Path(scratch) / "package"
        command = [server, "--cook-role", args.role, "--project", project, "--output", staging]
        if args.scene:
            command.extend(["--net-scene", args.scene])
        env = {key: value for key, value in os.environ.items() if not key.startswith("WLD_")}
        env["WLD_LOG_FILE"] = "0"
        cook = subprocess.run(command, cwd=server.parent, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if cook.returncode:
            detail = cook.stdout[-8192:].decode("utf-8", errors="replace").strip()
            raise RuntimeError(f"WorldServer cook failed ({cook.returncode}): {detail}")
        require((staging / "network.role").read_text(encoding="utf-8") == args.role + "\n",
                "Cooked role differs from requested role")
        entries = package_entries(staging / "network.wpak")
        required = {"scripts/network.index", "network/levels.index", "network/protocol.index", "network.role"}
        require(required <= entries.keys(), "Missing mandatory package index")
        index = (staging / "assets/scripts/network.index").read_text(encoding="utf-8").splitlines()
        scripts = {item for item in entries if item.startswith("scripts/") and
                   item != "scripts/network.index" and not item.lower().endswith(".ui.luau")}
        require(set(index) == scripts and len(index) == len(scripts), "Script index disagrees with WPAK")

        (staging / "bin").mkdir(exist_ok=True)
        shutil.copyfile(game, staging / "bin/Game.dll")
        require(digest(staging / "bin/Game.dll") == expected_hash,
                "Game.dll changed during the publish, rebuild WorldServer")
        checksum = zlib.crc32((staging / "bin/Game.dll").read_bytes())
        (staging / "bin/Game.crc32").write_bytes(f"{checksum}\n".encode("ascii"))
        shutil.copyfile(executable, staging / name)
        shutil.copyfile(runtime_dll, staging / "WorldRuntime.dll")
        publish_platform_libraries(staging, executable, args.role)
        publish_notices(staging)
        files = {}
        for path in sorted(staging.rglob("*")):
            if path.is_file():
                relative = path.relative_to(staging).as_posix()
                files[relative] = {"bytes": path.stat().st_size, "sha256": digest(path)}
        inventory = {"version": 1, "role": args.role, "module": args.module, "executable": name,
                     "files": files, "archive": entries}
        (staging / "network.files.json").write_text(
            json.dumps(inventory, ensure_ascii=False, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        staging.rename(destination)
    print(f"Published {args.role} ({args.module}): {destination} "
          f"({len(files)} files, {len(entries)} package entries, {len(scripts)} scripts)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--role", choices=("client", "host", "server"), required=True)
    parser.add_argument("--module", choices=("skeleton", "native"), required=True)
    parser.add_argument("--server", type=Path, required=True, help="WorldServer.exe from the matching build")
    parser.add_argument("--runtime", type=Path, help="Runtime.exe for a client or listen host")
    parser.add_argument("--output", type=Path, required=True, help="New destination directory")
    parser.add_argument("--scene", help="Override the manifest start scene, e.g. scenes/Physics3DTest.wlevel")
    args = parser.parse_args()
    try:
        publish(args)
    except (OSError, RuntimeError, ValueError, subprocess.CalledProcessError, struct.error, KeyError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
