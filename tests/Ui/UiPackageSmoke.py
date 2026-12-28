"""Verify the ordinary InputAndUiShowcase release without a project or engine-content overlay.

Use --package on a disposable package. The first launch has no --project and
starts in an unrelated cwd. Use --editor separately to exercise publish guards
on private template copies, with exclusive access to the selected cook cache.
Use --server to exercise the native client, host and dedicated cook paths.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import uuid
import zlib


def check(condition, detail):
    if not condition:
        raise RuntimeError(detail)


UI_COMPONENT = "parts/health-button.wui"
UI_MODULE = "scripts/ui/duel/Health.luau"


def add_ui_dependencies(content):
    """Keep the real HUD anchor, instance identity, click command and label."""
    repo = Path(__file__).resolve().parents[2]
    page = content / "ui/hud.wui"
    text = page.read_text(encoding="utf-8")
    source = re.search(r"(?ms)^      - Id: heal_button\n.*?(?=^      - Id: heal_count\n)", text)
    check(source, "Template HUD must contain the health button")
    instance = source[0]
    click = re.search(r"(?m)^        On: \{ Click: ([\w.]+) \}\n", instance)
    label = re.search(r'(?m)^        Props: \{ label: "([^"]+)", fontSize: (\d+) \}\n', instance)
    check(click and label, "Unexpected health button contract")
    key, node, effect = [uuid.uuid4().hex for _ in range(3)]
    props = {"componentDefinition": "1", "label": label[1], "fontSize": label[2], "uiScript": UI_MODULE,
             "uiFx.version": "1", "uiFx.order": effect}
    function = ("float4 UiEffect(float4 color, float2 uv, float4 tint, float4 p)\n"
                "{ return float4(color.rgb * tint.rgb, color.a); }")
    for field, value in dict(kind="custom", layer="content", enabled="true", strength="0.65", radius="8",
                             speed="0.7", angle="24", width="0.2", tint="#FF9050FF", source=function).items():
        props["uiFx." + effect + "." + field] = value
    definition = dict(FormatVersion=2, DocumentKey=key, Screen="HealthButton", Theme="Ember",
                      Nodes=[dict(Id="health", NodeKey=node, Type="Button", Props=props, On={"Click": click[1]})])
    component = content / UI_COMPONENT
    component.parent.mkdir(parents=True, exist_ok=True)
    component.write_text(json.dumps(definition, indent=2), encoding="utf-8")
    linked = dict(componentSource=UI_COMPONENT, componentKey=key, componentRoot=node)
    instance = instance.replace(label[0], "        Props: " + json.dumps(linked) + "\n").replace(click[0], "")
    page.write_text(text.replace(source[0], instance), encoding="utf-8")
    module = content / UI_MODULE
    module.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(repo / "tests/fixtures/content/ui/InventoryBehavior.luau", module)


def check_ui_dependencies(read):
    check(UI_COMPONENT.encode() in read("ui/hud.wui"), "Lost the HUD component link")
    component = read(UI_COMPONENT)
    check(UI_MODULE.encode() in component and b"float4 UiEffect" not in component and b".source" not in component,
          "The component must retain its module but omit authoring shader source")
    key = re.search(rb'\.artifact["\x27]?\s*:\s*["\x27]?([0-9a-f]{32})', component)
    check(key, "Compiled material identifier missing from the component")
    for stage in ("VSMain", "PSMain"):
        for suffix in (".gl.spv", ".spv"):
            path = "shaders/ui_fx_" + key[1].decode() + "." + stage + suffix
            check(read(path).startswith(b"\x03\x02\x23\x07"), "Invalid UI shader stage " + path)
    check(read(UI_MODULE).startswith(b"WSL1"), "UI behavior was not shipped as bytecode")


def inspect_package(root, strip, *, private=None, component=None):
    marker = (root / "runtime.package").read_text(encoding="utf-8").splitlines()
    check(marker[0] == "WorldRuntime/1", "Missing ordinary package marker")
    loose = {p.relative_to(root / "assets").as_posix() for p in (root / "assets").rglob("*") if p.is_file()}
    check(loose == set(marker[1:]), "Unmanaged or missing loose files")
    for path in loose:
        check(re.fullmatch(r"scenes/[^/]+\.wlevel|levels/[^/]+/entities/[^/]+\.entity|input\.weinput", path),
              "Unexpected loose asset: " + path)
    check({"input.weinput", "scenes/InputAndUiShowcase.wlevel",
           "levels/InputAndUiShowcase/entities/984000000000000006.entity",
           "levels/InputAndUiShowcase/entities/984000000000000007.entity"} <= loose,
          "The native level or input boot set is incomplete")
    check(not (root / "Engine/content").exists(), "Remove loose engine content before testing")
    archives = list(root.rglob("*.wpak"))
    check(len(archives) == 1, "Expected one ordinary release archive")
    with archives[0].open("rb") as archive:
        magic, version, length, crc = struct.unpack("<4sIII", archive.read(16))
        check(magic == b"WPAK" and version == 2 and length <= 64 << 20, "Unexpected archive header")
        raw = archive.read(length)
        check(zlib.crc32(raw) == crc, "Archive index checksum mismatch")
        index = json.loads(raw)["entries"]
        entries = {entry["path"]: entry for entry in index}
        check(len(entries) == len(index), "Duplicate archive names")

        def read(path):
            check(path in entries, "Missing package asset: " + path)
            entry = entries[path]
            archive.seek(int(entry["offset"]))
            data = archive.read(int(entry["size"]))
            check(data and len(data) == int(entry["size"]) and zlib.crc32(data) == int(entry["crc32"]),
                  "Invalid archived bytes: " + path)
            return data

        for name in entries:
            check(not name.lower().endswith((".tmp", ".bak", ".orig", ".cpp", ".h", ".hpp")),
                  "Unexpected source or backup in archive: " + name)
            check(not re.search(r"\.(?:lua|luau|wui)\.", name, re.I), "Authoring scratch file shipped: " + name)
            if name.lower().endswith(".ui.luau"):
                check(read(name).startswith(b"# WLD-UI-COOKED-1\n"), "Uncompiled UI module: " + name)
            elif name.lower().endswith((".lua", ".luau")) and not name.startswith("metadata/scripts/components/"):
                check(read(name).startswith(b"WSL1"), "Uncompiled script: " + name)
            if strip:
                check(not name.lower().endswith(".wtex"), "Stripped package retained " + name)
        if private is not None:
            names = {p for p in entries if p.startswith("ui/previous_project.")}
            if private:
                check_ui_dependencies(read)
                check({"ui/previous_project.json", "ui/previous_project.wuitheme", "ui/previous_project.watlas",
                       "ui/previous_project.wtexc"} <= names, "First cook did not seed the expected assets")
            else:
                check(not names, f"Previous project assets leaked through the shared cache: {names}")
                check(UI_COMPONENT not in entries and UI_MODULE not in entries
                      and not any(name.startswith("shaders/ui_fx_") for name in entries),
                      "A previous UI component, module or private program leaked from the cache")
        if component:
            data = read("metadata/scripts/components/SwitchMechanism.luau").decode().splitlines()
            check(data == component, "BOM, whitespace or case handling lost a component annotation")
        check(read("ui/.wui-default") == b"hud.wui", "Default page did not come from the release index")
        for name in ("hud", "inventory", "world_hud", "main_menu", "showcase_actions"):
            check(b"DocumentKey:" in read(f"ui/{name}.wui"), "Missing UI identity: " + name)
        check(read("ui/showcase_actions.ui.luau").startswith(b"# WLD-UI-COOKED-1\n"),
              "The Luau layout was not published as declarative data")
        # All example pages use Ember. The first isolated project explicitly
        # retains Orbit for dynamic selection; neither needs Pop or Plain.
        for theme in ("Ember", "Orbit", "Pop", "Plain"):
            base = "engine/ui/themes/" + theme
            if theme != "Ember" and not (private and theme == "Orbit"):
                check(not any(path.startswith(base + ".") for path in entries),
                      "Unused optional theme escaped into the archive: " + theme)
                continue
            check(b"FormatVersion:" in read(base + ".wuitheme"), "Invalid theme: " + theme)
            check((theme + ".wtex").encode() in read(base + ".watlas"), "Unlinked atlas: " + theme)
            check(read(base + ".wtexc").startswith(b"WLTX"), "Missing baked texture: " + theme)
        for font in ("CjkRegular", "CjkBold", "UiRegular", "UiBold", "MonoRegular", "MonoBold"):
            check(read("engine/ui/fonts/" + font + ".ttf")[:4] in (b"\0\1\0\0", b"OTTO"), "Invalid packaged font")
        scripts = read("scripts/runtime.index").decode().splitlines()
        if private is not None:
            module = "scripts/ui/smoke/standalone.luau"
            check(module in scripts and read(module).startswith(b"WSL1"), "Missing compiled UI script module")
        check(scripts == sorted(set(scripts)) and "scripts/systems/GameUiStartupSystem.luau" in scripts
              and "scripts/systems/EnhancedInputExample.luau" in scripts, "Incomplete runtime script index")
        for script in scripts:
            check(read(script).startswith(b"WSL1"), "Source was shipped instead of bytecode: " + script)
            if script.startswith("scripts/components/"):
                lines = read("metadata/" + script).splitlines()
                check(all(line.startswith((b"---@field", b"---@component")) for line in lines),
                      "Component metadata contains executable source: " + script)
    return dict(archive=archives[0].relative_to(root).as_posix(), entries=len(entries),
                scripts=len(scripts), levels=sum(name.endswith(".wlevel") for name in loose))


def inventory(root):
    result = {}
    if not root.exists():
        return None
    for path in sorted(root.rglob("*")):
        key = path.relative_to(root).as_posix()
        if path.is_dir():
            result[key] = None
            continue
        digest = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        result[key] = digest.hexdigest()
    return result


def verify_component_runtime(package, out, info, backend):
    probe = out / ("component-run-" + backend)
    probe.mkdir()
    hud = run(package, probe, "hud", info)
    check(hud["hp_value"]["value"] == "100 / 100" and hud["heal_count"]["value"] == "x 3"
          and not hud["heal_button"]["enabled"] and not hud["heal_button"]["interactive"],
          "The packaged component must reject healing at full health")
    x, y, w, h = hud["attack_button"]["rect"]
    injured = run(package, probe, "injured", info, click=f"{x + w / 2},{y + h / 2}")
    check(injured["hp_value"]["value"] == "79 / 100" and injured["heal_count"]["value"] == "x 3"
          and injured["heal_button"]["enabled"] and injured["heal_button"]["interactive"],
          "The packaged component must allow healing after taking damage")
    log = (probe / "hud/runtime.log").read_text(encoding="utf-8", errors="replace")
    for item in (UI_COMPONENT, UI_MODULE, "shaders/ui_fx_"):
        check(any(item in line and "source=pak:" in line for line in log.splitlines()),
              "Missing VFS-only UI load evidence for " + item)
    check("RHI backend initialized: " + backend in log, "Wrong runtime backend for " + backend)
    suffix = ".gl.spv" if backend == "opengl" else ".spv"
    for stage in ("VSMain", "PSMain"):
        check(any("resource=shaders/ui_fx_" in line and ("." + stage + suffix + " source=pak:") in line
                  for line in log.splitlines()), "Missing packaged " + backend + " material stage " + stage)
    print(json.dumps(dict(result="pass", backend=backend, scenario="packaged-ui-material")), flush=True)


def exercise_publish(editor, out, strip):
    repo = Path(__file__).resolve().parents[2]
    template = repo / "templates/project-example"
    out.mkdir(parents=True, exist_ok=False)
    work = out / "working"
    work.mkdir()
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env["WLD_WINDOW_HIDDEN"] = "1"

    def cook(label, project, target, reject="", scene="InputAndUiShowcase"):
        before = inventory(target) if reject else None
        args = [str(editor), "--project", str(project), "--cook", str(target),
                "--scene", f"scenes/{scene}.wlevel"]
        if strip:
            args.append("--strip-source-textures")
        log = out / (label + ".log")
        with log.open("wb") as stream:
            process = subprocess.run(args, cwd=work, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                     timeout=600, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        text = log.read_text(encoding="utf-8", errors="replace")
        if reject:
            check(before == inventory(target), f"{label}: rejected cook modified its destination")
            check(process.returncode != 0 and reject in text, f"{label}: unexpected result, inspect {log}")
        else:
            check(process.returncode == 0 and "[cook] OK:" in text, f"{label}: cook failed, inspect {log}")
        print(json.dumps(dict(case=label, rejected=bool(reject), target=str(target))), flush=True)

    def project_copy(name):
        project = out / name
        project.mkdir()
        manifest = (template / "project.we.yaml").read_text(encoding="utf-8")
        manifest, count = re.subn(r"(?m)^content_root:.*$", "content_root: content", manifest)
        check(count == 1, "Missing content root in template")
        (project / "project.we.yaml").write_text(manifest, encoding="utf-8")
        shutil.copytree(template / "assets", project / "content")
        module = project / "content/scripts/ui/smoke/standalone.luau"
        module.parent.mkdir(parents=True, exist_ok=True)
        module.write_text('error("UI_MODULE_MUST_NOT_AUTO_RUN")\n', encoding="utf-8")
        return project

    project = project_copy("with-private-assets")
    content = project / "content"
    first = project / "build/publish"
    (project / "com.example.game.wpak").write_bytes(b"preserve existing user archive")
    cook("reject-project-root", project, project, "Unsafe publish directory")
    cook("reject-content-root", project, content, "Unsafe publish directory")
    cook("reject-content-child", project, content / "nested-output", "Unsafe publish directory")
    unrelated = out / "unmanaged"
    unrelated.mkdir()
    shutil.copy2(template / "project.we.yaml", unrelated / "project.we.yaml")
    (unrelated / "com.example.game.wpak").write_bytes(b"must not be replaced")
    cook("reject-unmanaged", project, unrelated, "Unmanaged publish directory")
    ui = content / "ui"
    (ui / "theme.keep.yaml").write_text(
        "FormatVersion: 1\nKeep: [Orbit, ui/previous_project.wuitheme]\n", encoding="utf-8")
    for suffix in (".wuitheme", ".watlas"):
        shutil.copy2(repo / "Engine/content/ui/themes" / ("Ember" + suffix), ui / ("previous_project" + suffix))
    shutil.copy2(content / "textures/char_skin_wrinkle_nrm.png", ui / "previous_project.png")
    shutil.copy2(content / "localization/en/player_ui.json", ui / "previous_project.json")
    script = content / "scripts/systems/EnhancedInputExample.luau"
    for name in ("a.luau.tmp-12345", "b.LUA.tmp-write", "c.LuAu.BAK", "d.UI.Luau.recover", "e.WUI.pending"):
        shutil.copy2(script, ui / name)
    component = content / "scripts/components/SwitchMechanism.luau"
    lines = component.read_text(encoding="utf-8-sig").splitlines()
    expected = [line.rstrip() for line in lines if line.startswith(("---@component", "---@field"))]
    check(len(expected) > 1, "Fixture is missing component fields")
    # Put the BOM immediately before the declaration so ignoring the BOM
    # would hide the component rather than just skipping a strict-mode comment.
    declaration = next(i for i, line in enumerate(lines) if line.startswith("---@component"))
    modified = "\n".join(lines[declaration:]).replace("---@component", "--- @CoMpOnEnT").replace("---@field", "---\t@FiELD")
    component.write_text(modified, encoding="utf-8-sig")
    add_ui_dependencies(content)
    cook("publish-private", project, first)
    info = inspect_package(first, strip, private=True, component=expected)
    # Keep the managed release intact for the subsequent rollback checks.
    # Only the disposable copy changes backend, with the identical cooked archive.
    for backend in ("opengl", "vulkan"):
        runtime = out / ("component-package-" + backend)
        shutil.copytree(first, runtime)
        manifest = runtime / "project.we.yaml"
        config, changed = re.subn(r"(?m)^renderer:.*$", "renderer: " + backend, manifest.read_text(encoding="utf-8"))
        check(changed == 1, "Expected one renderer in the published project manifest")
        manifest.write_text(config, encoding="utf-8")
        verify_component_runtime(runtime, out, info, backend)
    for asset in (UI_COMPONENT, UI_MODULE):
        file = content / asset
        original = file.read_bytes()
        file.unlink()
        try:
            cook("missing-" + file.stem, project, first, asset)
        finally:
            file.write_bytes(original)
    linked = content / UI_COMPONENT
    original = linked.read_bytes()
    check(b"color.rgb * tint.rgb" in original, "Missing editable custom effect")
    linked.write_bytes(original.replace(b"color.rgb * tint.rgb", b"missingSmokeColor"))
    try:
        cook("broken-effect", project, first, "missingSmokeColor")
    finally:
        linked.write_bytes(original)
    for locale in ("en", "zh-CN"):
        relative = Path("localization") / locale / "player_ui.json"
        shipped = first / "localization/project" / locale / "player_ui.json"
        check(shipped.is_file() and shipped.read_bytes() == (content / relative).read_bytes(),
              f"Project localization was not copied from the declared content root: {relative}")
    check((first / "runtime.files").is_file(), "Missing release ownership inventory")
    cook("fail-late", project, first, "Missing published start level", scene="MissingStartLevel")
    second = project_copy("without-private-assets")
    # Reuse both the cook cache and the prior package. The previous project's
    # direct assets and generated texture must disappear together.
    cook("publish-clean", second, first)
    inspect_package(first, strip, private=False)
    untouched = first / "assets" / "unmanaged.txt"
    untouched.write_bytes(b"preserve this file across a failed publication")
    cook("reject-loose-file", second, first, "Modified or unmanaged files")
    # The sentinel belongs to this isolated test. Leave the checked release runnable.
    check(untouched.read_bytes() == b"preserve this file across a failed publication", "Sentinel changed")
    untouched.unlink()
    print(json.dumps(dict(result="pass", scenario="publish-guards")), flush=True)

    # Make a project-owned icon override. Change only its underlying texture
    # between two real releases, then compare every other texture payload.
    themes = repo / "Engine/content/ui/themes"
    ui = second / "content/ui"
    page = ui / "hud.wui"
    text = page.read_text(encoding="utf-8")
    label = 'sprite: "heart", label: "@player.health'
    check(text.count(label) == 1, "Expected exactly one fixture health icon")
    page.write_text(text.replace(label, 'atlas: "ui/dependency.watlas", ' + label), encoding="utf-8")
    atlas = (themes / "Ember.watlas").read_text(encoding="utf-8")
    (ui / "dependency.watlas").write_text(atlas.replace("engine/ui/themes/Ember.wtex", "ui/dependency.wtex"),
                                         encoding="utf-8")
    results = []
    for theme in ("Ember", "Orbit"):
        shutil.copyfile(themes / (theme + ".wtex"), ui / "dependency.wtex")
        label = "icon-" + theme
        package = out / "recooked"
        cook(label, second, package)
        info = inspect_package(package, strip)
        with (package / info["archive"]).open("rb") as f:
            length = struct.unpack("<4sIII", f.read(16))[2]
            textures = {e["path"]: e["crc32"] for e in json.loads(f.read(length))["entries"]
                        if e["path"].endswith(".wtexc")}
        probe = out / (label + "-run")
        probe.mkdir()
        hud = run(package, probe, "hud", info)
        check(hud["hp_icon"]["value"] == "ui/dependency.watlas", "The override did not reach the HUD")
        pixels = (probe / "hud/present.ppm").read_bytes()
        magic, dimensions, maximum, rgb = pixels.split(b"\n", 3)
        width, height = map(int, dimensions.split())
        check(magic == b"P6" and maximum == b"255" and len(rgb) == width * height * 3, "Invalid capture")
        # Fit the Shrink-mode design surface and recover the logical-to-pixel
        # scale from this fixture's own authored and observed icon widths.
        design = re.search(r"Resolution: \[(\d+),\s*(\d+)\]", text)
        icon = re.search(r"Id: hp_icon\b.*?Size: \[(\d+),", text, re.S)
        check(design and icon and "ScaleMode: Shrink" in text, "Unknown HUD geometry")
        x, y, w, h = hud["hp_icon"]["rect"]
        scale = int(icon[1]) / w * min(width / int(design[1]), height / int(design[2]))
        region = b"".join(rgb[(row * width + round(x * scale)) * 3:(row * width + round((x+w) * scale)) * 3]
                          for row in range(round(y * scale), round((y+h) * scale)))
        check(region, "The icon had no covered pixels")
        results.append((textures, region))
    before, after = results
    check(set(before[0]) == set(after[0]), "Texture dependencies unexpectedly changed")
    changed = {k for k in before[0] if before[0][k] != after[0][k]}
    check(changed == {"ui/dependency.wtexc"} and before[1] != after[1],
          f"Changed icon did not reach the frame or unrelated texture changed: {changed}")
    print(json.dumps(dict(result="pass", scenario="texture-only", textures=len(after[0]), changed=sorted(changed))),
          flush=True)


def run(root, out, name, package, click=None, keys=None, layout=None):
    work = out / name
    work.mkdir()
    tree = work / "tree.json"
    capture = work / "present.ppm"
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_LANG="en", WLD_UI_A11Y_DUMP=str(tree),
               WLD_CAPTURE_PRESENT=str(capture), WLD_CAPTURE_PRESENT_FRAME="55", WLD_CAPTURE_PRESENT_QUIT="2")
    if out.name.startswith("component-run-"):
        env["WLD_LOG_LEVEL"] = "trace"
    if click:
        env.update(WLD_UI_CLICK=click, WLD_UI_CLICK_FRAME="16", WLD_UI_CLICK_QUIT="75")
    if keys:
        env["WLD_INPUT_SCRIPT"] = keys
    if layout:
        env["WLD_UI_DOC"] = layout
    arguments = [str(root / "Runtime.exe")]
    if name != "hud":
        arguments.extend(["--project", str(root)])
    with (work / "runtime.log").open("wb") as log:
        completed = subprocess.run(arguments, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT,
                                   timeout=100, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    check(completed.returncode == 0, f"{name} exited with {completed.returncode}")
    log_text = (work / "runtime.log").read_text(encoding="utf-8", errors="replace")
    check("UI_MODULE_MUST_NOT_AUTO_RUN" not in log_text, "UI module was loaded as a system")
    for needle in ("Mounted package", "[runtime] published project=", "[runtime] packaged module=",
                   "[package] script index source=pak:" + package["archive"],
                   "LevelService: Found " + str(package["levels"]) + " levels",
                   "LevelService: level 'InputAndUiShowcase' active", "[input] input map loaded",
                   "[INPUT-DEMO] PlayerInputSystem registered", "scripts/systems/GameUiStartupSystem.luau",
                   "index=scripts/runtime.index source=pak:" + package["archive"]):
        check(needle in log_text, f"{name} missing {needle}, see {work / 'runtime.log'}")
    for problem in ("GameHost::LoadLevel failed", "Unsupported scene format", "stack traceback:",
                    "[GameUI] Failed to open", "failed to load font", "unresolved image id=",
                    "read script failed", "WLD_UI_DOC='", "[runtime] development language layers"):
        check(problem not in log_text, f"{problem} in {work / 'runtime.log'}")
    check(capture.is_file() and capture.stat().st_size > 16, "Missing present capture")
    nodes = json.loads(tree.read_text(encoding="utf-8"))
    check(nodes, "Empty runtime accessibility stream")
    print(json.dumps(dict(case=name, pages=sorted({n["page"] for n in nodes}), nodes=len(nodes))), flush=True)
    return {n["path"].split(".")[-1]: n for n in nodes if n["visible"]}


def exercise_roles(server, out):
    """Publish from a private project and inspect actual role-local archive bytes."""
    repo = Path(__file__).resolve().parents[2]
    template = repo / "templates/project-example"
    out.mkdir(parents=True, exist_ok=False)
    project = out / "private-project"
    content = project / "assets"
    scene = "scenes/InputAndUiShowcase.wlevel"
    files = ("ui/hud.wui", "ui/inventory.wui", "ui/showcase_actions.ui.luau", "ui/world_hud.wui", scene)
    for path in files:
        target = content / path
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(template / "assets" / path, target)
    entities = "levels/InputAndUiShowcase/entities"
    shutil.copytree(template / "assets" / entities, content / entities)
    manifest = (template / "project.we.yaml").read_text(encoding="utf-8")
    manifest = re.sub(r"(?m)^start_scene:.*$", "start_scene: " + scene, manifest)
    (project / "project.we.yaml").write_text(manifest.rstrip() + "\nui_entry: ui/hud.wui\n", encoding="utf-8")
    level = (content / scene).read_text(encoding="utf-8")
    check(not re.search(r"(?m)^World:", level), "Unexpected template world override")
    (content / scene).write_text(level + "\nWorld:\n  ui_entry: ui/showcase_actions.ui.luau\n", encoding="utf-8")
    (content / "ui/theme.keep.yaml").write_text(
        "FormatVersion: 1\nKeep: []\nDynamic: [ui/inventory.wui]\n", encoding="utf-8")
    add_ui_dependencies(content)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    protocol = None
    for role in ("server", "client", "host"):
        target = out / role
        with (out / (role + ".log")).open("wb") as log:
            result = subprocess.run([str(server), "--project", str(project), "--cook-role", role,
                                     "--output", str(target)], cwd=out, env=env, stdout=log,
                                    stderr=subprocess.STDOUT, timeout=600,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        check(result.returncode == 0, f"Failed {role} cook, see {role}.log")
        dedicated = role == "server"
        data = (target / "assets" / scene).read_bytes()
        check((b"ui_entry" in data) != dedicated, "Wrong level entry for " + role)
        check((b"ui/hud.wui" in (target / "project.we.yaml").read_bytes()) != dedicated,
              "Wrong project entry for " + role)
        with (target / "network.wpak").open("rb") as archive:
            magic, version, length, crc = struct.unpack("<4sIII", archive.read(16))
            check((magic, version) == (b"WPAK", 2) and length <= 64 << 20, "Invalid network archive")
            index = archive.read(length)
            check(zlib.crc32(index) == crc, "Invalid network index CRC")
            entries = {e["path"]: e for e in json.loads(index)["entries"]}

            def read(name):
                check(name in entries, role + " missing dependency " + name)
                entry = entries[name]
                archive.seek(int(entry["offset"]))
                payload = archive.read(int(entry["size"]))
                check(zlib.crc32(payload) == int(entry["crc32"]), role + " bad payload " + name)
                return payload

            levels = read("network/levels.index").decode().splitlines()
            check(f"{zlib.crc32(data)}\t{scene}" in levels, role + " level CRC did not use released bytes")
            version = read("network/protocol.index")
            if protocol is None:
                protocol = version
            check(version == protocol, "Protocol compatibility changed with role")
            check("ui/world_hud.wui" not in entries, "Unreferenced UI page escaped pruning")
            check(("network/ui.index" in entries) != dedicated, "Unexpected UI index for " + role)
            if not dedicated:
                ui_index = read("network/ui.index").decode().splitlines()
                check(ui_index[:2] == ["WorldUI/1", "ui/hud.wui"] and
                      {UI_MODULE, UI_COMPONENT, "ui/showcase_actions.ui.luau"} <= set(ui_index[2:]) <= set(entries),
                      "UI index does not cover the actual package closure")
            scripts = read("scripts/network.index").decode().splitlines()
            check((UI_MODULE in scripts) != dedicated and not any(s.endswith(".ui.luau") for s in scripts),
                  "Incorrect role-specific UI module registration")
            for path in ("ui/hud.wui", "ui/showcase_actions.ui.luau", "ui/inventory.wui", UI_COMPONENT, UI_MODULE):
                check((path in entries) != dedicated and not (target / "assets" / path).exists(),
                      f"{role} misplaced {path}")
            if dedicated:
                check(not any(p.startswith(("engine/ui/", "shaders/ui_fx_")) for p in entries),
                      "Dedicated server contains UI-only resources")
            else:
                check_ui_dependencies(read)
                check(read("ui/showcase_actions.ui.luau").startswith(b"# WLD-UI-COOKED-1\n"),
                      "Network role shipped an executable layout")
        print(json.dumps(dict(result="pass", role=role, scenario="network-ui-closure")), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--package", type=Path)
    source.add_argument("--server", type=Path, help="Inspect network role cooks made by the dedicated server tool")
    source.add_argument("--editor", type=Path, help="Run isolated publishing tests with a designated Editor executable")
    parser.add_argument("--out", type=Path, help="New evidence directory outside the published package")
    parser.add_argument("--archive-only", action="store_true")
    parser.add_argument("--strip-source-textures", action="store_true")
    options = parser.parse_args()
    if options.server:
        check(options.out and not options.archive_only, "Use --server with --out for role publication tests")
        exercise_roles(options.server.resolve(strict=True), options.out.resolve())
        return
    if options.editor:
        check(options.out and not options.archive_only, "Use --editor with --out for publishing tests")
        exercise_publish(options.editor.resolve(strict=True), options.out.resolve(), options.strip_source_textures)
        return
    root = options.package.resolve(strict=True)
    package = inspect_package(root, options.strip_source_textures)
    print(json.dumps(package), flush=True)
    if options.archive_only:
        return
    check(options.out, "Specify --out for runtime verification")
    out = options.out.resolve()
    check(out != root and root not in out.parents, "Keep evidence outside the release")
    out.mkdir(parents=True, exist_ok=False)
    hud = run(root, out, "hud", package)
    button = hud["attack_button"]
    check(button["enabled"] and button["interactive"] and hud["hp_value"]["value"] == "100 / 100"
          and hud["enemy_value"]["value"] == "120 / 120", "Unexpected initial duel state")
    x, y, w, h = button["rect"]
    after = run(root, out, "attack", package, click=f"{x + w/2},{y + h/2}")
    check(after["hp_value"]["value"] == "79 / 100" and after["enemy_value"]["value"] == "96 / 120"
          and abs(float(after["hp_bar"]["value"]) - 0.79) < 0.001,
          "One strike must inflict 24 damage and trigger exactly one 21 damage counterattack")
    bag = run(root, out, "inventory", package, keys="16:I:3")
    check(bag["capacity_bar"]["page"] == "Inventory", "I did not open the packaged inventory")
    luau = run(root, out, "luau", package, layout="ui/showcase_actions.ui.luau")
    check(luau["showcase_activate"]["enabled"], "Compiled Luau page did not load")
    print(json.dumps(dict(result="pass", player=after["hp_value"]["value"], enemy=after["enemy_value"]["value"])))


if __name__ == "__main__":
    main()
