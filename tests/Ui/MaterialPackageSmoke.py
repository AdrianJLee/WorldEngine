"""Cook an isolated showcase with a sparse prefab, then exercise both published RHIs.

python -B tests/Ui/MaterialPackageSmoke.py --build build/x64-Debug --out build/material-packages
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[2]
SCENE = "scenes/MaterialPackage.wlevel"
SHADER = "shaders/examples/ShowcaseMaterial.slang"
SLOT = "textures/ui/MaterialPackage"
SURFACE = "shaders/surface/" + SHADER.removesuffix(".slang")


def require(ok, reason):
    if not ok:
        raise RuntimeError(str(reason))


def run(command, cwd, log, **env):
    environment = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    environment.update(WLD_WINDOW_HIDDEN="1", **env)
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    with log.open("wb") as stream:
        result = subprocess.run([str(arg) for arg in command], cwd=cwd, env=environment, startupinfo=startup,
                                stdout=stream, stderr=subprocess.STDOUT, timeout=900)
    text = log.read_text(encoding="utf-8", errors="replace")
    require(result.returncode == 0, f"{command[0]} exited {result.returncode}. See {log}\n{text[-1400:]}")
    return text


def check_package(pak, stripped, report):
    with pak.open("rb") as data:
        magic, version, size, crc = struct.unpack("<4sIII", data.read(16))
        require((magic, version) == (b"WPAK", 2) and size <= pak.stat().st_size - 16, "Bad WPAK header")
        raw = data.read(size)
        require(zlib.crc32(raw) == crc, "WPAK index CRC mismatch")
        entries = json.loads(raw)["entries"]
        index = {item["path"]: item for item in entries}
        require(len(entries) == len(index), "Duplicate package paths")
        checked = {}

        def read(name):
            require(name in index, f"Missing package entry {name}")
            item = index[name]
            offset, length = int(item["offset"]), int(item["size"])
            require(offset >= 16 + size and length > 0 and offset + length <= pak.stat().st_size, name)
            data.seek(offset)
            payload = data.read(length)
            require(len(payload) == length and zlib.crc32(payload) == int(item["crc32"]), f"CRC mismatch for {name}")
            checked[name] = {"bytes": length, "crc32": int(item["crc32"])}
            return payload

        read(SCENE)
        read("prefabs/MaterialPackage.wprefab")
        read("levels/MaterialPackage/cooked/index.yaml")
        require(b"materials/examples/ShowcaseMaterial.wmat" in read("materials/MaterialPackage.wmat"), "Missing parent")
        require(SHADER.encode() in read("materials/examples/ShowcaseMaterial.wmat"), "Missing shader path")
        require(b"//! param Texture2D" in read(SHADER), "Missing parameter declarations")
        documents = [read(path) for path in index
                     if path.startswith("levels/MaterialPackage/entities/") and path.endswith(".entity")]
        require(sum(b"PropertyOverrides:" in doc and SLOT.encode() in doc for doc in documents) == 1,
                "Expected one sparse placement with a texture parameter")
        chunks = [read(path) for path in index
                  if path.startswith("levels/MaterialPackage/cooked/") and path.endswith(".wchunk")]
        require(sum(SLOT.encode() in chunk for chunk in chunks) == 1, "Slot override did not reach the chunk")
        for texture in (SLOT, "textures/Icon", "textures/flat_normal"):
            require(read(texture + ".wtexc").startswith(b"WLTX"), f"Bad texture artifact {texture}")
            if stripped:
                require(texture + ".wtex" not in index, f"Found stripped texture {texture}")
            else:
                read(texture + ".wtex")
        for suffix in ("", ".gl"):
            for stage in ("VSMain", "VSMainInstanced", "VSMainSkinned", "PSMain", "PSShadow"):
                name = f"{SURFACE}.{stage}{suffix}.spv"
                code = read(name)
                require(code.startswith(b"\x03\x02\x23\x07") and len(code) >= 20 and len(code) % 4 == 0, name)
            reflection = json.loads(read(f"{SURFACE}.PSMain{suffix}.reflection.json"))
            require(isinstance(reflection, dict) and reflection.get("entryPoints"), "Empty shader reflection")
        report.write_text(json.dumps(checked, indent=2), encoding="utf-8")


def check_runtime(publish, backend, evidence):
    manifest = publish / "project.we.yaml"
    original = manifest.read_bytes()
    ppm = evidence / (backend + ".ppm")
    try:
        text, count = re.subn(r"(?m)^renderer:.*$", f"renderer: {backend}", original.decode("utf-8"))
        require(count == 1 and SCENE in text, "Missing renderer or wrong start scene")
        manifest.write_bytes(text.encode("utf-8"))
        log = run([publish / "Runtime.exe", "--project", publish], publish, evidence / (backend + ".log"),
                  WLD_CAPTURE_PRESENT=str(ppm), WLD_WINDOW_SIZE="1280x720", WLD_CAPTURE_PRESENT_FRAME="75",
                  WLD_CAPTURE_PRESENT_QUIT="3", WLD_SURFACE_COOKED="1")
    finally:
        manifest.write_bytes(original)
    require("Mounted package '" in log, f"{backend} did not mount the package")
    require(re.findall(r"RHI backend initialized: (\w+)", log.lower(), re.I) == [backend],
            f"Incorrect actual RHI or fallback on {backend}")
    require(not re.search(r"VUID-|VK_ERROR_DEVICE_LOST|validation (error|warning)|cooked pipeline install failed|"
                          r"falling back to OpenGL|materialSurfaceToolInvocations=[1-9]", log, re.I), "RHI or surface error")
    require(any("cooked install ok" in line and SHADER in line and f"backend={backend}-spirv" in line and
                "vertexStages=3" in line and "materialSurfaceToolInvocations=0" in line for line in log.splitlines()),
            f"Missing cooked pipeline or runtime compiler invoked on {backend}")
    require(any(SLOT in line and "artifact format=" in line for line in log.splitlines()),
            f"Runtime did not upload the package-only slot texture on {backend}")
    header, dimensions, maximum, pixels = ppm.read_bytes().split(b"\n", 3)
    width, height = map(int, dimensions.split())
    require(header.strip() == b"P6" and maximum.strip() == b"255" and len(pixels) == width * height * 3, "Bad present capture")
    sample = [pixels[i:i + 3] for i in range(0, len(pixels), 51)]
    brightness = [sum(pixel) for pixel in sample]
    require(len(set(sample)) > 64 and max(brightness) - min(brightness) > 60, "Blank present capture")
    print(f"PASS {evidence.name}/{backend} {width}x{height}, {len(set(sample))} sampled colors", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=ROOT / "build/x64-Debug")
    parser.add_argument("--out", type=Path)
    parser.add_argument("--config", default="Debug")
    args = parser.parse_args()
    build = args.build.resolve()
    editor = build / "Editor" / args.config / "Editor.exe"
    probe = build / "tests" / args.config / "WorldMaterialCookTests.exe"
    require(editor.is_file() and probe.is_file(), f"Build the Editor, Runtime and WorldMaterialCookTests in {build}")
    out = (args.out or build / "material-packages").resolve()
    out.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="run-", dir=out))
    print(f"Material package evidence: {evidence}", flush=True)
    with tempfile.TemporaryDirectory(prefix="we-material-input-") as temporary:
        project = Path(temporary) / "project"
        overlay = Path(temporary) / "overlay"
        source = ROOT / "templates/project-example"
        shutil.copytree(source / "assets", project / "assets")
        shutil.copyfile(source / "project.we.yaml", project / "project.we.yaml")
        run([probe, "--prepare", overlay], ROOT, evidence / "prepare.log")
        shutil.copytree(overlay, project / "assets", dirs_exist_ok=True)
        for variant in ("normal", "stripped"):
            directory = evidence / variant
            directory.mkdir()
            publish = directory / "publish"
            command = [editor, "--project", project, "--cook", publish, "--scene", SCENE]
            if variant == "stripped":
                command.append("--strip-source-textures")
            log = run(command, ROOT, directory / "cook.log")
            require("release package CRC and byte checks passed" in log, "Editor did not verify the archive")
            print(f"PASS {variant} cook", flush=True)
    # The source copy and generated overlay are gone before either release is read.
    failures = []
    for variant in ("normal", "stripped"):
        directory = evidence / variant
        publish = directory / "publish"
        packages = list(publish.rglob("*.wpak"))
        require(len(packages) == 1, f"Unexpected packages {packages}")
        require(not any(file.suffix.lower() in (".wmat", ".wprefab", ".wtex", ".wtexc", ".slang", ".spv")
                        for file in (publish / "assets").rglob("*")), "Found loose material inputs in release")
        check_package(packages[0], variant == "stripped", directory / "verified-entries.json")
        run([probe, "--verify", publish / "assets", packages[0]], publish, directory / "reload.log")
        for backend in ("opengl", "vulkan"):
            try:
                check_runtime(publish, backend, directory)
            except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
                failures.append(f"{variant}/{backend}: {error}")
    require(not failures, "\n".join(failures))


if __name__ == "__main__":
    main()
