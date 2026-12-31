"""Material preview interaction and actual GPU output in a private example project.

python -B tests/Ui/MaterialPreviewSmoke.py --build build/x64-Debug --out build/material-preview-gl
"""
import argparse
import hashlib
import math
import re
import time
from pathlib import Path

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, project_copy, wait, widget
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import MORE_MENU, at, button, click, lookup, material_menu, material_tab, target, ui_node
from MaterialFieldSmoke import press_release, type_number
from MaterialPreviewModesSmoke import exercise_modes, preview_command, reload_modes, set_light


CHROME = "materials/pbr_chrome_rough.wmat"
SHOWCASE = "materials/examples/ShowcaseMaterial.wmat"
ROOT = Path(__file__).resolve().parents[2]


def model_cases(project):
    entities = project / "assets/levels/ModelAnimationShowcase/entities"
    for entity, name, count, skin in [
            ("983000000000000005", "Plasma", 3, 0), ("983000000000000004", "Armor", 5, 1)]:
        source = (entities / (entity + ".entity")).read_text(encoding="utf-8")
        path = re.search(r'(?m)^\s*Mesh:\s*"([^"]+\.wmodel)"', source).group(1)
        check(("SkinnedMeshRendererComponent" in source) == bool(skin), source[:600])
        file = ROOT / "Engine/content" / path[7:] if path.startswith("engine/") else project / "assets" / path
        check(file.is_file(), file)
        yield entity, path, file, name, count, skin


def exercise_model_reimport(exe, project, out, backend):
    """Publish actual example meshes to one disposable project path."""
    cases = list(model_cases(project))
    blade, armor = (case[2].read_bytes() for case in cases)
    path = "models/PreviewReimport.wmodel"
    file = project / "assets" / path
    check(not file.exists(), file)
    file.write_bytes(blade)
    owner = "material:" + CHROME
    original = (project / "assets" / CHROME).read_bytes()
    evidence = {}
    with editor(exe, project, out, "material-reimport", width=1440, height=960, language="en") as send:
        send("asset.open_material", path=CHROME)
        send("ui.attach", panel=owner)
        node = lambda key: ui_node(send, owner, "material.preview." + key)

        def option(text):
            return wait("model option " + text, lambda: next((n for n in send("ui.tree")
                        if n["panel"] == owner and n["kind"] == "combo-option" and n["visible"]
                        and text.lower() in n["label"].lower()), None), 15)

        def info():
            item = lookup(send, owner, "material.preview.model")
            return item["value"] if item else ""

        def publish(data):
            staged = file.with_suffix(".pending")
            staged.write_bytes(data)
            staged.replace(file)

        def choose(name):
            click(send, node("slot"))
            row = option(name)
            index = int(row["label"].split()[0]) - 1
            click(send, row)
            wait("rebound " + name, lambda: f"selected={index} " in info() and "complete=1" in info())
            return info()

        click(send, node("source"))
        edit = wait("model source search", lambda: next((n for n in send("ui.tree")
                    if n["panel"] == owner and n["visible"]
                    and int(n["id"]) == (widget("material.preview.source") ^ 0x5A19)), None))
        send("ui.type", **target(edit), text=file.name)
        click(send, option(path))
        wait("project weapon", lambda: path in info() and "slots=3 " in info(), 20)
        material_tab(send, owner, 1)
        evidence["original"] = choose("Plasma")
        publish(armor)
        wait("slot invalidated by replacement", lambda: "slots=5 selected=-2 " in info(), 20)
        evidence["invalid"] = info()
        check("Choose a slot" in node("status")["value"], "Reimport did not require a new binding")
        evidence["rebound"] = choose("Armor")
        click(send, node("slot"))
        click(send, option("Entire model"))
        wait("whole skinned model", lambda: "slots=5 selected=-1 " in info())
        publish(blade)
        wait("preserve whole model on replacement", lambda:
             "slots=3 selected=-1 " in info() and "skinned=0 " in info(), 20)
        evidence["whole"] = info()
        check(file.read_bytes() == blade and (project / "assets" / CHROME).read_bytes() == original
              and not loaded(send("material.get", path=CHROME, source="draft"))["dirty"],
              "Reimport wrote the preview material or modified the model")
    log = (out / "material-reimport.log").read_text(encoding="utf-8", errors="replace")
    check("RHI backend initialized: " + backend in log, "Wrong backend for project model reimport")
    write(out / "reimport.json", evidence)


def sphere(image):
    w, h, rgb = image
    background = rgb[:3]
    check(w == h and w >= 128, ("unexpected preview dimensions", w, h))
    # The capture is the real HDR preview target, without UI, axes or labels.
    # Measure the silhouette on both central diameters, away from edge MSAA.
    def foreground(x, y):
        i = (x + y*w)*3
        return max(abs(a-b) for a, b in zip(rgb[i:i+3], background)) > 8

    spans = []
    for scan in ([(i, h//2) for i in range(w)], [(w//2, i) for i in range(h)]):
        visible = [i for i, pos in enumerate(scan) if foreground(*pos)]
        check(len(visible) > .45*w, ("empty or tiny material sphere", len(visible), w))
        left, right = min(visible), w-1-max(visible)
        check(.04*w < left < .18*w and .04*w < right < .18*w, ("sphere clipped or off center", left, right, w))
        spans.append([left, right])
    return spans


def compare_themes(exe, project, out, backend):
    """Compare the native composite as well as the offscreen render target."""
    panel = "material:" + CHROME
    samples = {}
    for theme in ("dark", "light"):
        label = "material-theme-" + theme
        with editor(exe, project, out, label, width=1280, height=800, language="zh-CN", ui_theme=theme) as send:
            send("asset.open_material", path=CHROME)
            wait("material preview ready", lambda: ui_node(send, panel, "material.preview")["enabled"], 20)
            send("ui.mouse.move", window="main", button="left", x=2, y=2)
            x, y, w, h = map(round, ui_node(send, panel, "material.preview")["rect"])
            file = out / "host" / (label + ".ppm")
            source = out / "host" / (label + "-texture.ppm")
            send("capture.texture", kind="material-preview", panel=panel, path=source.as_posix())
            raw = wait("render target", lambda: ppm(source), 30)
            check(raw[:2] == (w, h), (raw[:2], w, h))
            sphere(raw)
            send("capture.screen", path=file.as_posix())
            screen = wait("displayed preview", lambda: ppm(file), 30)
            # Exclude the orientation gizmo, silhouette and background. Read
            # actual displayed pixels, independent of the render target.
            side = min(w, h) // 2
            inner = (x + (w - side) // 2, y + (h - side) // 2, side, side)
            center = b"".join(crop(screen, inner, margin=0))
            check(max(center) - min(center) > 8, "Empty or flat composite")
            samples[theme] = (raw[2], center, crop(screen, ui_node(send, panel, "material.search")["rect"]))
        log = (out / (label + ".log")).read_text(encoding="utf-8", errors="replace")
        check("RHI backend initialized: " + backend in log, "Unexpected backend in theme check")
    dark, light = samples["dark"], samples["light"]
    check(pixel_changes(dark[2], light[2]) > 0, "The host did not change theme")
    check(dark[0] == light[0], "Theme altered the material render target")
    check(dark[1] == light[1], "Theme tinted the rendered material in the UI")
    return {"comparedPixels": len(dark[1]) // 3, "screenHash": hashlib.sha256(dark[1]).hexdigest()}


def exercise(send, project, out, result):
    panel = "material:" + CHROME
    cases = list(model_cases(project))
    original = {file: hashlib.sha256(file.read_bytes()).hexdigest()
                for file in [project / "assets" / CHROME, *(case[2] for case in cases)]}

    def node(key):
        return ui_node(send, panel, "material." + key)

    def preview(part=""):
        return node("preview" + part)

    def camera(side=""):
        return {k: float(v) for k, v in re.findall(r"(\w+)=(-?[\d.]+)", preview(side + ".camera")["value"])}

    def picture(name, screen=False):
        file = out / "host" / (name + ".ppm")
        if screen:
            send("ui.mouse.move", window="main", button="left", x=2, y=2)
            time.sleep(.18)
            send("capture.screen", path=file.as_posix())
        else:
            send("capture.texture", kind="material-preview", panel=panel, path=file.as_posix())
        return wait(name, lambda: ppm(file), 30)

    def wheel(side, delta):
        window, x, y = at(preview(side))
        send("ui.wheel", window=window, x=x, y=y, delta=delta)

    def option(match, description):
        def find():
            return next((n for n in send("ui.tree") if n["window"] == "main" and n["panel"] == panel
                         and n["visible"] and n["kind"] == "combo-option" and match(n["label"])), None)
        return wait(description, find, 15)

    def attach():
        send("ui.attach", panel=panel)
        wait("attached image", lambda: (image := preview())["window"] == "main" and image["enabled"], 20)

    def change_color(value):
        send("material.set", path=CHROME, source="draft", baseColor=",".join(map(str, value)), metallic=0)
        wait("preview draft changed", lambda: loaded(send("material.get", path=CHROME, source="draft"))["baseColor"] == value)

    attach()
    check(not lookup(send, panel, "material.preview.tabs") and not any(
          lookup(send, panel, "material.preview.tab." + key) for key in ("mesh", "bg", "light", "display")),
          "Legacy preview tabs remained clickable alongside the inspector")
    first = camera()
    sampled = int(re.search(r"msaa=(\d+)", preview(".target")["value"]).group(1))
    check(sampled == result["requestedMsaa"], ("Actual sample count", sampled, result))
    result["actualMsaa"] = sampled
    check(first["mesh"] == 0 and math.isclose(first["dist"], first["focusDist"]), first)
    result["initial"] = dict(camera=first, sphere=sphere(picture("initial")))
    wheel("", 3)
    wait("zoom applied", lambda: camera()["dist"] < first["dist"])
    zoom = camera()
    search = node("search")
    click(send, search)
    button(send, "move", at(preview()))
    send("ui.key", **target(search), key="F")
    time.sleep(.18)
    check(camera() == zoom, "F in a text field changed the preview")
    click(send, preview())
    send("ui.key", **target(preview()), key="F")
    wait("frame restores geometric fit", lambda: camera()["dist"] == first["dist"])
    wheel("", -3)
    wait("zoom before double click", lambda: camera()["dist"] > first["dist"])
    frame_target = at(preview(), .36)
    press_release(send, frame_target)
    press_release(send, frame_target)
    wait("double click restores geometric fit", lambda: camera()["dist"] == first["dist"])
    result["framed"] = dict(camera=camera(), sphere=sphere(picture("framed")))
    check(not loaded(send("material.get", path=CHROME, source="draft"))["dirty"], "Camera dirtied material")

    click(send, preview(".compare"))
    wait("two independent views", lambda: preview(".base")["enabled"])
    left, right = preview(".base")["rect"], preview()["rect"]
    check(left[0] + left[2] < right[0] and left[2:] == right[2:], ("comparison layout", left, right))
    targets = [int(re.search(r"texture=(\d+)", preview(k + ".target")["value"]).group(1)) for k in (".base", "")]
    check(all(targets) and len(set(targets)) == 2, ("render targets aliased", targets))
    before = picture("comparison-saved", True)
    change_color([1, 0, 0, 1])
    after = picture("comparison-edited", True)
    base_pixels = pixel_changes(crop(before, left), crop(after, left))
    draft_pixels = pixel_changes(crop(before, right), crop(after, right))
    check(base_pixels == 0 and draft_pixels > right[2]*right[3]*.12, ("draft leaked or invisible", base_pixels, draft_pixels))
    check(loaded(send("material.get", path=CHROME, source="library"))["metallic"] == .92, "Library was edited")
    click(send, preview(".link"))
    current, base = camera(), camera(".base")
    wheel(".base", -3)
    wait("base zoom", lambda: camera(".base")["dist"] > base["dist"])
    check(camera() == current, "Base zoom leaked into draft")
    preview_command(send, panel, "lighting", "tune")
    intensity = node("base.preview.light.intensity")
    button(send, "press", at(intensity, .18))
    button(send, "move", at(intensity, .42))
    button(send, "release", at(intensity, .42))
    wait("base light change", lambda: camera(".base")["intensity"] != base["intensity"])
    check(camera() == current, "Changing base lighting altered the draft view")
    set_light(send, panel, "intensity", .60, ".base")
    set_light(send, panel, "azimuth", -25, ".base")
    isolated = camera(".base")
    # An incomplete left-hand edit belongs to the left side, not to the material.
    left_key = "material.base.preview.light.intensity"
    type_number(send, panel, "-", left_key)
    click(send, preview())
    wait("current side setting", lambda: not lookup(send, panel, left_key) and preview(".light.intensity")["enabled"])
    check(not lookup(send, panel, "material.fields.pending") and camera(".base") == isolated,
          "Unfinished light input reached the asset or the other view")
    set_light(send, panel, "intensity", 1.40)
    current = camera()
    click(send, preview(".base"))
    pending = ui_node(send, panel, left_key)
    check(pending["kind"] == "text-field" and pending["value"] == "-", ("Lost side-specific input", pending))
    if not pending["focused"]:
        press_release(send, at(pending, .92))
    send("ui.key", **target(pending), key="Escape")
    wait("cancel left light input", lambda: ui_node(send, panel, left_key)["kind"] == "slider")
    material_tab(send, panel, 0)
    button(send, "press", at(preview()))
    button(send, "move", at(preview(".base")))
    button(send, "release", at(preview(".base")))
    wait("orbit across image boundary", lambda: camera()["yaw"] != current["yaw"])
    check(camera(".base") == isolated, "Cross-boundary orbit moved both cameras")
    independent = camera()
    independent_pixels = picture("independent-before", True)
    click(send, preview(".link"))
    wait("relinked from current view", lambda: camera(".base") == camera() == independent)
    preview_command(send, panel, "lighting", "tune")
    set_light(send, panel, "intensity", 1)
    wheel("", -2)
    wait("new shared camera and light", lambda: camera()["dist"] > independent["dist"]
         and camera(".base") == camera() and camera()["intensity"] == 1)
    linked = camera()
    material_tab(send, panel, 0)
    linked_pixels = picture("linked-edited", True)
    check(all(pixel_changes(crop(linked_pixels, rect), crop(independent_pixels, rect)) > 0 for rect in (left, right)),
          "One comparison target ignored the shared observation")
    send("ui.detach", panel=panel)
    wait("floating comparison", lambda: node("save")["window"] != "main", 20)
    send("ui.resize", panel=panel, width=640, height=840)
    wait("stacked comparison", lambda: lookup(send, panel, "material.inspector.tabs")
         and not lookup(send, panel, "material.splitter") and preview()["enabled"])
    send("ui.resize", panel=panel, width=640, height=420)
    tabs = node("narrow.tabs")
    if ui_node(send, panel, f"{tabs['id']}.tab.1")["value"] != "true":
        material_tab(send, panel, 1, "material.narrow.tabs")
    wait("single-page comparison", lambda: preview()["enabled"] and camera() == linked)
    send("ui.resize", panel=panel, width=320, height=420)
    wait("compact current side", lambda: not lookup(send, panel, "material.preview.base")
         and lookup(send, panel, "material.preview") and preview()["enabled"])
    click(send, preview(".side.base"))
    wait("compact saved side", lambda: not lookup(send, panel, "material.preview")
         and preview(".base")["enabled"] and camera(".base") == linked)
    click(send, preview(".side.current"))
    wait("compact current side restored", lambda: not lookup(send, panel, "material.preview.base")
         and preview()["enabled"] and camera() == linked)
    attach()
    wait("linked view after reattach", lambda: preview(".base")["enabled"] and camera(".base") == camera() == linked)
    click(send, preview(".link"))
    wait("restored independent cameras and lights", lambda: camera(".base") == isolated and camera() == independent)
    check(preview(".base")["rect"] == left and preview()["rect"] == right, "Reattachment moved comparison images")
    restored = picture("independent-restored", True)
    for rect in (left, right):
        check(pixel_changes(crop(restored, rect), crop(independent_pixels, rect)) == 0,
              ("Unlink did not restore previous pixels", rect))
    result["compare"] = dict(targets=targets, changed=[base_pixels, draft_pixels], isolated=isolated,
                              independent=independent, linked=linked, restored=[camera(".base"), camera()])
    click(send, preview(".compare"))
    wait("comparison closed", lambda: lookup(send, panel, "material.preview.base") is None)
    # The cross-boundary drag left the camera viewing the opposite side.
    # Orbit back by the same measured displacement before inspecting the slots.
    image = preview()
    window, x, y = at(image)
    button(send, "press", (window, x, y))
    button(send, "move", (window, x + round(right[0] - left[0]), y))
    button(send, "release", (window, x + round(right[0] - left[0]), y))
    for entity, path, file, name, count, skinned in cases:
        click(send, preview(".source"))
        edit = wait("model search", lambda: next((n for n in send("ui.tree") if n["panel"] == panel
                    and n["visible"] and int(n["id"]) == (widget("material.preview.source") ^ 0x5A19)), None))
        send("ui.type", **target(edit), text=Path(path).name)
        wait("model filter applied", lambda: any(n["visible"] and n["panel"] == panel
             and n["id"] == edit["id"] and n["value"] == Path(path).name for n in send("ui.tree")))
        click(send, option(lambda label: label == path, path))
        wait(path, lambda: path in preview(".model")["value"], 30)
        if not lookup(send, panel, "material.preview.slot"):
            material_tab(send, panel, 1)
        click(send, preview(".slot"))
        row = option(lambda label: name.lower() in label.lower(), name)
        index = int(row["label"].split()[0]) - 1
        click(send, row)
        wait("slot mapped", lambda: f"selected={index} " in preview(".model")["value"])
        info = preview(".model")["value"]
        check(f"slots={count} " in info and f"skinned={skinned} " in info and "complete=1" in info, info)
        change_color([1, 0, 0, 1])
        red = picture(name + "-red")
        change_color([0, 1, 0, 1])
        green = picture(name + "-green")
        rect = (0, 0, red[0], red[1])
        changed = pixel_changes(crop(red, rect), crop(green, rect))
        check(changed > 0, ("Selected part did not respond to material", info))
        preview_command(send, panel, "display", "base_color")
        plain = picture(name + "-base")
        preview_command(send, panel, "display", "emissive")
        emission = picture(name + "-emission")
        preview_command(send, panel, "display", "lit")
        lit = picture(name + "-relit")
        check(pixel_changes(crop(plain, rect), crop(emission, rect)) > 0
              and pixel_changes(crop(lit, rect), crop(green, rect)) == 0, ("Model display stale", info))
        click(send, preview(".slot"))
        click(send, option(lambda label: label == "Entire model", "whole model"))
        wait("whole mesh", lambda: "selected=-1 " in preview(".model")["value"])
        whole = picture(name + "-whole")
        others = pixel_changes(crop(green, rect), crop(whole, rect))
        check(others > 0, ("Other slots did not preserve their authored appearance", info))
        result[name] = dict(entity=entity, source=str(file), mesh=info, changed=changed, otherSlots=others)
        if skinned:
            click(send, preview(".clip"))
            click(send, option(lambda label: label.startswith("1  "), "first authored animation"))
            wait("animation selected", lambda: "clip=0 " in preview(".model")["value"])
            pose = picture("animated-start")
            time.sleep(.32)
            animated = picture("animated-end")
            moved = pixel_changes(crop(pose, rect), crop(animated, rect))
            check(moved > 0, "Skinned pose did not move")
            result[name]["animatedPixels"] = moved

    for file, digest in original.items():
        check(hashlib.sha256(file.read_bytes()).hexdigest() == digest, ("Preview changed asset", file))

    material_menu(send, panel, MORE_MENU, "material.revert")
    click(send, wait("discard preview edits", lambda: next((n for n in send("ui.tree")
                     if n["visible"] and int(n["id"]) == widget("material.reload.ok")), None)))
    wait("preview draft clean", lambda: not loaded(send("material.get", path=CHROME, source="draft"))["dirty"])
    check(hashlib.sha256((project / "assets" / CHROME).read_bytes()).hexdigest()
          == original[project / "assets" / CHROME], "Reload published the preview")
    panel = "material:" + SHOWCASE
    shader = project / "assets/shaders/examples/ShowcaseMaterial.slang"
    saved = shader.read_bytes()
    attach()

    def status():
        item = lookup(send, panel, "material.preview.status")
        return item["value"] if item else ""

    def installed():
        match = re.search(r"Installed v(\d+)", status())
        return int(match.group(1)) if match else 0

    version = wait("custom shader on initial material open", installed, 120)
    working = picture("shader-installed")
    try:
        shader.write_bytes(saved + b"\nthis is not valid Slang syntax !\n")
        wait("last-good fallback", lambda: "last good" in status(), 120)
        fallback = picture("shader-fallback")
        rect = (0, 0, working[0], working[1])
        check(pixel_changes(crop(working, rect), crop(fallback, rect)) == 0, "Compile failure replaced good pipeline")
    finally:
        shader.write_bytes(saved)
    wait("custom shader recovery", lambda: installed() > version, 120)
    result["shader"] = dict(first=version, recovered=installed())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--msaa", type=int, choices=(1, 2, 4, 8), default=1)
    parser.add_argument("--check-themes", action="store_true", help="Compare dark and light native preview pixels")
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), output, args.config)
    project = project_copy(output)
    manifest = project / "project.we.yaml"
    settings = re.sub(r"(?m)^renderer:.*", "renderer: " + args.backend, manifest.read_text(encoding="utf-8"))
    settings = re.sub(r"(?m)^  msaa:.*", f"  msaa: {args.msaa}", settings)
    manifest.write_text(settings, encoding="utf-8")
    evidence = {"backend": args.backend, "requestedMsaa": args.msaa}
    if args.check_themes:
        evidence["themes"] = compare_themes(exe, project, output, args.backend)
    modes = evidence["modes"] = {}
    with editor(exe, project, output, "material-modes", width=1280, height=800, language="en") as send:
        try:
            exercise_modes(send, project, output, modes, args.msaa)
        finally:
            write(output / "modes.json", modes)
            write(output / "modes-tree.json", send("ui.tree"))
    log = (output / "material-modes.log").read_text(encoding="utf-8", errors="replace")
    check("RHI backend initialized: " + args.backend in log, "Channel tests did not use the requested RHI")
    with editor(exe, project, output, "material-preview", width=1920, height=1440, language="en") as send:
        try:
            reload_modes(send, project, modes["copies"])
            exercise(send, project, output, evidence)
        finally:
            write(output / "preview.json", evidence)
            write(output / "preview-tree.json", send("ui.tree"))
    log = (output / "material-preview.log").read_text(encoding="utf-8", errors="replace")
    check("RHI backend initialized: " + args.backend in log, "Requested RHI was not exercised")
    exercise_model_reimport(exe, project, output, args.backend)
    for session in output.glob("material-*.log"):
        messages = session.read_text(encoding="utf-8", errors="replace")
        failure = re.search(r"VUID-|VK_ERROR_DEVICE_LOST|Validation Error:|GL_INVALID_(?:OPERATION|ENUM|VALUE)", messages)
        check(not failure, ("Renderer validation failure", session,
                            messages[failure.start():failure.start()+480] if failure else ""))
    print("PASS: lighting, channels, alpha, independent reload, framing, split views, slot isolation, skinning and surface recovery")
