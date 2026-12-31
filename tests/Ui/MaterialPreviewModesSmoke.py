"""GPU and UI checks run by MaterialPreviewSmoke on its isolated project copy."""
import hashlib
import math
import re

from AssetPreviewSmoke import crop, ppm
from ContentBrowserMenuSmoke import check, wait
from EditorPanelInputSmoke import CHROME, at, button, click, lookup, material_tab, target, ui_node
from MaterialFieldSmoke import SHOWCASE, press_release, search, type_number
from MaterialInheritanceSmoke import create, disk, memory, opened, panel


BLADE = "materials/char_energy_blade.wmat"
GLASS = "materials/glass_red.wmat"
DISPLAY = {"lit": 0, "base_color": 1, "emissive": 2}


def camera(send, owner, side=""):
    text = ui_node(send, owner, "material.preview" + side + ".camera")["value"]
    return {k: float(v) for k, v in re.findall(r"(\w+)=(-?[\d.]+)", text)}


def preview_command(send, owner, tool, command):
    key = "material.preview." + tool
    anchor = ui_node(send, owner, key)
    check(anchor["label"] and anchor["interactive"] and anchor["enabled"], anchor)
    click(send, anchor)
    entry = key + "." + command
    item = ui_node(send, owner, entry)
    check(item["label"] and item["window"] == anchor["window"] and min(item["hitRect"][2:]) > 0, item)
    click(send, item)
    wait("closed " + entry, lambda: not lookup(send, owner, entry))
    if tool == "display":
        wait("display " + command, lambda: camera(send, owner)["display"] == DISPLAY[command])
    if tool == "lighting" and command != "tune":
        wait("lighting " + command, lambda: camera(send, owner)["light"] == int(command == "single"))
    return item


def set_light(send, owner, prop, value, side=""):
    key = ("material.base." if side else "material.") + "preview.light." + prop
    edit = type_number(send, owner, str(value), key)
    send("ui.key", **target(edit), key="Enter")

    def committed():
        control = ui_node(send, owner, key)
        return (control["kind"] == "slider" and float(control["value"].rstrip("° ")) == value
                and camera(send, owner, side)[prop] == value)
    wait(key + " = " + str(value), committed)


def rgb(image, u, v):
    w, h, data = image
    i = 3 * (min(w-1, int(u*w)) + w*min(h-1, int(v*h)))
    return tuple(data[i:i+3])


def inside(image):
    # The middle 40% square lies inside the sphere's measured silhouette.
    return [rgb(image, .30 + .4*x/40, .30 + .4*y/40) for y in range(41) for x in range(41)]


def difference(a, b):
    check(a[:2] == b[:2], ("preview resized", a[:2], b[:2]))
    return sum(max(abs(i-j) for i, j in zip(p, q)) > 8 for p, q in zip(inside(a), inside(b)))


def brightness(image):
    return sum(sum(p) for p in inside(image)) / (3 * 41 * 41)


class Studio:
    def __init__(self, send, out, path):
        self.send, self.out, self.path = send, out, path
        self.owner = panel(path)
        opened(send, path)
        wait("ready " + path, lambda: self.node()["enabled"], 30)

    def node(self, suffix=""):
        return ui_node(self.send, self.owner, "material.preview" + suffix)

    def mode(self, name):
        preview_command(self.send, self.owner, "display", name)
        check(self.node(".lighting")["enabled"] == (name == "lit"), "Incorrect light availability in " + name)

    def capture(self, name, screen=False):
        file = self.out / "host" / ("mode-" + name + ".ppm")
        check(not file.exists(), ("Duplicate preview capture", file))
        args = {} if screen else {"kind": "material-preview", "panel": self.owner}
        if screen:
            button(self.send, "move", ("main", 2, 2))
        first = self.node()["frame"]
        wait("presented " + name, lambda: self.node()["frame"] >= first + 4)
        self.send("capture.screen" if screen else "capture.texture", path=file.as_posix(), **args)
        image = wait(name + " PPM", lambda: ppm(file), 30)
        if screen:
            rect = tuple(map(round, self.node()["rect"]))
            return rect[2], rect[3], b"".join(crop(image, rect, 0))
        return image


def lighting(send, out):
    studio = Studio(send, out, CHROME)
    owner = studio.owner
    draft = memory(send, CHROME)
    original = camera(send, owner)
    check((original["light"], original["intensity"], original["azimuth"], original["elevation"],
           original["display"]) == (0, 1, 35, 45, 0), original)
    three = studio.capture("three")

    def submission(node):
        return int(re.search(r"\bsubmitted=(\d+)", node["value"])[1])

    # capture.texture intentionally submits a fresh frame. Observe idle frames
    # without making any more capture requests, then hover a different rig.
    first = studio.node(".target")
    idle = wait("idle frames", lambda: (n if (n := studio.node(".target"))["frame"] >= first["frame"] + 8 else None))
    check(submission(first) == submission(idle), ("Static preview resubmitted", first, idle))
    anchor = studio.node(".lighting")
    click(send, anchor)
    single = studio.node(".lighting.single")
    window, x, y = at(studio.node(), .5, .8)
    send("ui.wheel", window=window, x=x, y=y, delta=3)
    button(send, "move", at(single))
    wait("trial light", lambda: camera(send, owner)["light"] == 1)
    trial_target = wait("redraw trial light", lambda:
                        (n if submission(n := studio.node(".target")) > submission(idle) else None))
    trial = studio.capture("single-trial")
    check(camera(send, owner)["dist"] == original["dist"] and difference(three, trial) > 0,
          "Open menu leaked a zoom or failed to preview the light")
    send("ui.key", **target(single), key="Escape")
    wait("cancel trial", lambda: not lookup(send, owner, "material.preview.lighting.single")
         and camera(send, owner) == original)
    check(three == studio.capture("cancelled"), "Cancelled light left stale pixels")
    click(send, anchor)
    # A stationary cursor over a different row must not undo keyboard focus
    # on the following frame. Enter always commits what the user just saw.
    button(send, "move", at(studio.node(".lighting.three")))
    for name in ("three", "single"):
        send("ui.key", **target(anchor), key="Down")
        wait("focused " + name, lambda: studio.node(".lighting." + name)["focused"])
    keyboard_frame = studio.node(".lighting")["frame"]
    wait("stable keyboard trial", lambda: studio.node(".lighting")["frame"] >= keyboard_frame + 4)
    check(camera(send, owner)["light"] == 1 and studio.node(".lighting")["value"] == anchor["value"],
          "Keyboard trial replaced the committed preset")
    send("ui.key", **target(single), key="Enter")
    wait("committed keyboard preset", lambda: not lookup(send, owner, "material.preview.lighting.single")
         and studio.node(".lighting")["value"] == single["label"] and camera(send, owner)["light"] == 1)
    check(ui_node(send, owner, "material.search")["enabled"] and trial == studio.capture("single"),
          "Committed preset differed from the trial or left the properties page")
    preview_command(send, owner, "lighting", "tune")
    check(not lookup(send, owner, "material.search"), "Tune did not open settings")
    partial = type_number(send, owner, "-", "material.preview.light.intensity")
    window, x, y = at(studio.node())
    send("ui.wheel", window=window, x=x, y=y, delta=3)
    wheel_frame = studio.node()["frame"]
    wait("wheel delivered during numeric input", lambda: studio.node()["frame"] >= wheel_frame + 3)
    check(studio.node(".light.intensity")["focused"] and studio.node(".light.intensity")["value"] == "-"
          and camera(send, owner)["dist"] == original["dist"], "Wheel stole focus or zoomed while typing")
    # The document heading is a background target outside the numeric binding.
    heading = ui_node(send, owner, "material.path")
    hx, hy, hw, hh = heading["rect"]
    press_release(send, (heading["window"], round(hx + hw * .55), round(hy + hh * .5)))
    wait("release transient focus", lambda: not studio.node(".light.intensity")["focused"])
    check(studio.node(".light.intensity")["value"] == "-" and partial["focused"],
          "Background click lost the partial light input")
    press_release(send, at(studio.node(".light.intensity"), .94))
    send("ui.key", **target(partial), key="Escape")
    wait("discard transient input", lambda: studio.node(".light.intensity")["kind"] == "slider")
    set_light(send, owner, "intensity", 0)
    dark = studio.capture("zero")
    set_light(send, owner, "intensity", 1)
    bright = studio.capture("unit")
    check(bright == trial and brightness(bright) > brightness(dark) and difference(dark, bright) > 0,
          ("Intensity did not affect the subject", brightness(dark), brightness(bright)))
    set_light(send, owner, "azimuth", -35)
    turned = studio.capture("turned")

    def highlight(image):
        # Compare the centers of the brightest regions, ignoring the clear color.
        samples = [(sum(rgb(image, x/100, y/100)), x, y) for x in range(10, 91) for y in range(10, 91)
                   if (x - 50)**2 + (y - 50)**2 <= 38**2]
        peak = sorted(samples, reverse=True)[:32]
        return [sum(row[i] for row in peak)/len(peak) for i in (1, 2)]

    start, end = highlight(bright), highlight(turned)
    check(math.dist(start, end) > 2 and difference(bright, turned) > 0, ("Stationary highlight", start, end))
    aim = studio.node(".light.aim")
    button(send, "press", at(aim, .5, .5))
    button(send, "move", at(aim, .7, .3))
    button(send, "release", at(aim, .7, .3))
    wait("light pad moved up and right", lambda: camera(send, owner)["azimuth"] > 0
         and camera(send, owner)["elevation"] > 0)
    aimed = camera(send, owner)
    for axis in ("azimuth", "elevation"):
        reading = studio.node(".light." + axis)["value"]
        check(reading.endswith("°") and abs(float(reading[:-1]) - aimed[axis]) <= .06, (reading, aimed))
    send("ui.key", **target(aim), key="Right", ctrl=1)
    wait("aim pad keyboard step", lambda: math.isclose(camera(send, owner)["azimuth"],
                                                       aimed["azimuth"] + 10, abs_tol=.02))
    click(send, studio.node(".light.reset"))
    wait("default light values", lambda: camera(send, owner) == original)
    check(studio.capture("lights-restored") == three, "Default rig did not restore the original image")
    zoom = studio.node(".camera.zoom")
    press_release(send, at(zoom, .36))
    wait("camera zoom from settings", lambda: camera(send, owner)["dist"] != original["dist"])
    observed = camera(send, owner)
    ratio = 100 * observed["focusDist"] / observed["dist"]
    check(abs(float(studio.node(".camera.zoom")["value"].rstrip("%")) - ratio) < .1,
          ("Zoom must follow the framing distance", observed, ratio))
    click(send, studio.node(".camera.reset"))
    wait("camera reset", lambda: camera(send, owner) == original)
    material_tab(send, owner, 0)
    studio.mode("emissive")
    black = studio.capture("chrome-emission")
    check(max(max(pixel) for pixel in inside(black)) <= 2 and rgb(black, .02, .02) == rgb(three, .02, .02),
          "Unlit chrome must be dark only inside its non-emissive silhouette")
    material_tab(send, owner, 1)
    check(not lookup(send, owner, "material.preview.light.intensity"), "Diagnostic mode left lighting active")
    click(send, studio.node(".settings.lit"))
    wait("leave channel from settings", lambda: camera(send, owner) == original)
    material_tab(send, owner, 0)
    check(memory(send, CHROME) == draft and not ui_node(send, owner, "material.undo")["enabled"],
          "Lighting or display controls changed the draft history")
    return dict(threeVsSingle=difference(three, trial), dark=brightness(dark), bright=brightness(bright),
                highlight=[start, end], aimed=aimed, zoom=ratio,
                submitted=[submission(n) for n in (first, idle, trial_target)])


def channels(send, out, path):
    studio = Studio(send, out, path)
    owner = studio.owner
    custom = path == SHOWCASE
    label = "custom" if custom else "blade"
    if custom:
        wait("Showcase Evaluate installed", lambda: (n := lookup(send, owner, "material.preview.status"))
             and re.search(r"Installed v[1-9]", n["value"]), 120)
    state = memory(send, path)
    studio.mode("base_color")
    base = studio.capture(label + "-base")
    studio.mode("emissive")
    emission = studio.capture(label + "-emission")
    check(brightness(emission) > 8 and difference(base, emission) > 0,
          ("Missing or mixed emission", path, brightness(base), brightness(emission)))
    studio.mode("lit")
    preview_command(send, owner, "lighting", "single")
    studio.mode("base_color")
    check(studio.capture(label + "-base-single") == base, ("Light affected base color", path))
    studio.mode("emissive")
    check(studio.capture(label + "-emission-single") == emission, ("Light affected emission", path))
    check(memory(send, path) == state, ("Preview controls edited the material", path))

    def edit_parameter(name, position):
        search(send, owner, name)
        value = "material.param." + name + ".value"
        before = ui_node(send, owner, value)["value"]
        press_release(send, at(ui_node(send, owner, "material.shader.params." + name), position))
        wait("edited " + name, lambda: ui_node(send, owner, value)["value"] != before)

    def undo():
        click(send, ui_node(send, owner, "material.undo"))
        wait("clean " + path, lambda: not memory(send, path)["dirty"])

    if custom:
        edit_parameter("patternAmount", .56)
    else:
        send("material.set", path=path, source="draft", baseColor="1,0,0,1")
        wait("blade draft color", lambda: memory(send, path)["baseColor"] == [1, 0, 0, 1])
    check(studio.capture(label + "-emission-after-color") == emission, "Changing color leaked into emission")
    studio.mode("base_color")
    edited = studio.capture(label + "-edited-base")
    check(difference(edited, base) > 0, ("Base color failed to follow the draft", path))
    undo()
    check(studio.capture(label + "-base-undo") == base, "Undo left stale base-color pixels")
    if custom:
        # Evaluate() generates its own emission. The .wmat has no built-in emissive color.
        edit_parameter("emissivePower", .005)
        check(studio.capture("custom-base-after-emission") == base, "Emissive parameter contaminated albedo")
        studio.mode("emissive")
        dim = studio.capture("custom-emission-reduced")
        check(brightness(dim) < brightness(emission) and difference(dim, emission) > 0,
              ("Custom emission ignored its power", brightness(dim), brightness(emission)))
        undo()
        check(studio.capture("custom-emission-undo") == emission, "Undo did not restore custom emission")
        click(send, ui_node(send, owner, "material.search.clear"))
    else:
        # Unlit normally combines both contributions. Diagnostics must still separate them.
        send("material.set", path=path, source="draft", shadingModel=4)
        wait("unlit draft", lambda: memory(send, path)["shadingModel"] == 4)
        check(studio.capture("unlit-base") == base, "Unlit base retained emissive output")
        studio.mode("emissive")
        check(studio.capture("unlit-emission") == emission, "Unlit emission retained base color")
        undo()
    studio.mode("lit")
    check(camera(send, owner)["light"] == 1, "Returning to lit lost the selected rig")
    return dict(base=brightness(base), emission=brightness(emission), changed=difference(base, edited))


def compare_composite(studio, name):
    # Read ordinary presentation first, before capture.texture can force another render.
    image = studio.capture(name + "-screen", screen=True)
    raw = studio.capture(name)
    center = rgb(raw, .5, .5)
    displayed = rgb(image, .5, .5)
    check(max(abs(i-j) for i, j in zip(center, displayed)) <= 4,
          ("Second alpha blend or incorrect display transfer", name, center, displayed))
    # A horizontal diameter avoids the axis gizmo and is invariant to vertical
    # texture-origin conventions. Compare coverage in the ordinary window too.
    def span(source):
        clear = rgb(source, .02, .5)
        line = [x for x in range(2, 199) if max(abs(a-b) for a, b in zip(
            rgb(source, x/200, .5), clear)) > 8]
        if name == "masked-culled":
            check(not line, ("Discarded fragments visible", name, line))
            return 0, 0
        check(len(line) > 90 and line[0] > 2 and line[-1] < 198, ("Missing or clipped silhouette", name, line))
        return line[0], line[-1]

    a, b = span(raw), span(image)
    check(max(abs(i-j) for i, j in zip(a, b)) <= 1, ("Window and HDR silhouettes differ", name, a, b))
    return raw


def blend_cases(send, project, out):
    def linked_observations(copy):
        def zoom(side, delta):
            before = camera(send, copy.owner, side)["dist"]
            window, x, y = at(copy.node(side))
            send("ui.wheel", window=window, x=x, y=y, delta=delta)
            return wait("zoom " + side, lambda:
                        (c if (c := camera(send, copy.owner, side))["dist"] != before else None))

        click(send, copy.node(".compare"))
        wait("saved reference", lambda: copy.node(".base")["enabled"])
        click(send, copy.node(".link"))
        saved = zoom(".base", -3)
        current = zoom("", 2)
        check(camera(send, copy.owner, ".base") == saved, "Independent reference moved")
        click(send, copy.node(".link"))
        wait("link before changing reference", lambda: camera(send, copy.owner, ".base") == current)
        shared = zoom("", -1)
        wait("shared zoom", lambda: camera(send, copy.owner, ".base") == shared)
        check(len({c["dist"] for c in (saved, current, shared)}) == 3, (saved, current, shared))
        return dict(saved=saved, current=current, shared=shared)

    def copy_mode(studio, mode):
        name, created = create(send, project / "assets", studio.path, copy=True)
        copy = Studio(send, out, name)
        search(send, copy.owner, "alpha_cutoff")
        combo = ui_node(send, copy.owner, "material.blend")
        click(send, combo)
        click(send, ui_node(send, copy.owner, f"{combo['id']}.option.{mode}"))
        wait("edited blend", lambda: memory(send, name)["blendMode"] == mode)
        click(send, ui_node(send, copy.owner, "material.search.clear"))
        observations = linked_observations(copy) if mode == 3 else None
        click(send, ui_node(send, copy.owner, "material.save"))
        wait("published blend", lambda: memory(send, name, "library")["blendMode"] == mode
             and not memory(send, name)["dirty"])
        saved = disk(project / "assets", name)
        check(saved["fields"]["AssetId"] == created["fields"]["AssetId"]
              and saved["fields"]["BlendMode"] == {2: "Masked", 3: "Additive"}[mode], saved)
        if observations:
            click(send, copy.node(".link"))
            wait("preserve only the valid independent observation", lambda:
                 camera(send, copy.owner, ".base") == observations["shared"]
                 and camera(send, copy.owner) == observations["current"])
            click(send, copy.node(".compare"))
            wait("return to single view", lambda: not lookup(send, copy.owner, "material.preview.base"))
            click(send, copy.node(".frame"))
            wait("refit copied model", lambda: (c := camera(send, copy.owner))["dist"] == c["focusDist"])
        return copy, dict(disk=saved, draft=memory(send, name), comparison=observations)

    glass = Studio(send, out, GLASS)
    glass.mode("base_color")
    alpha = memory(send, GLASS)["baseColor"][3]
    check(0 < alpha < .5, ("Expected glass below the default cutoff", alpha))
    solid = compare_composite(glass, "glass-solid")
    preview_command(send, glass.owner, "background", "gradient")
    gradient = compare_composite(glass, "glass-gradient")
    check(rgb(solid, .02, .12) != rgb(gradient, .02, .12)
          and rgb(gradient, .02, .12) != rgb(gradient, .02, .88), "Backdrop did not change")
    preview_command(send, glass.owner, "background", "solid")
    masked, mask_record = copy_mode(glass, 2)
    masked.mode("base_color")
    clipped = compare_composite(masked, "masked-culled")
    background = rgb(clipped, .02, .02)
    check(all(p == background for p in inside(clipped)), "Below-threshold fragments survived masking")
    search(send, masked.owner, "alpha_cutoff")
    field = ui_node(send, masked.owner, "material.alpha_cutoff")
    check(float(field["value"]) > alpha, field)
    press_release(send, at(field, .12))
    wait("below glass alpha", lambda: float(ui_node(send, masked.owner, "material.alpha_cutoff")["value"]) < alpha)
    surviving = compare_composite(masked, "masked-visible")
    check(difference(surviving, clipped) > 0, "Lowering the cutoff left an empty sphere")
    # Use the fully covered and fully rejected observations as references for the
    # same authored glass. An extra multiplication by opacity fails this check.
    expected = tuple(round(a*alpha + b*(1-alpha)) for a, b in zip(rgb(surviving, .5, .5), background))
    actual = rgb(solid, .5, .5)
    check(max(abs(a-b) for a, b in zip(actual, expected)) <= 4, ("Transparent coverage", actual, expected))
    click(send, ui_node(send, masked.owner, "material.undo"))
    wait("masked draft clean", lambda: not memory(send, masked.path)["dirty"])

    additive, add_record = copy_mode(Studio(send, out, BLADE), 3)
    additive.mode("emissive")
    for backdrop in ("solid", "gradient"):
        if backdrop != "solid":
            preview_command(send, additive.owner, "background", backdrop)
        glow = compare_composite(additive, "additive-" + backdrop)
        check(brightness(glow) > max(rgb(glow, .02, .5)) + 8, ("Missing additive emission", backdrop))
    return [mask_record, add_record]


def exercise_modes(send, project, out, result, requested_msaa):
    assets = project / "assets"
    paths = [assets / path for path in (CHROME, GLASS, BLADE, SHOWCASE, "shaders/examples/ShowcaseMaterial.slang")]
    original = {path: hashlib.sha256(path.read_bytes()).hexdigest() for path in paths}
    result["lighting"] = lighting(send, out)
    target_info = ui_node(send, panel(CHROME), "material.preview.target")
    result["actualMsaa"] = int(re.search(r"\bmsaa=(\d+)", target_info["value"])[1])
    check(result["actualMsaa"] == requested_msaa, ("Unexpected channel MSAA", requested_msaa, target_info))
    result["blade"] = channels(send, out, BLADE)
    result["custom"] = channels(send, out, SHOWCASE)
    result["copies"] = blend_cases(send, project, out)
    for path, before in original.items():
        check(hashlib.sha256(path.read_bytes()).hexdigest() == before, ("Changed source asset", path))


def reload_modes(send, project, records):
    for record in records:
        path = record["disk"]["path"]
        opened(send, path)
        loaded = memory(send, path)
        check(disk(project / "assets", path) == record["disk"], ("Reload rewrote the copy", path))
        for key, expected in record["draft"].items():
            if key != "revision":  # The new material object owns a new runtime revision.
                check(loaded[key] == expected, ("Independent blend reload", path, key, expected, loaded[key]))
