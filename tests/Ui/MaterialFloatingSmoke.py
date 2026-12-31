"""Exercise in-scene material preview across native windows on a non-input Windows desktop.

python -B tests/Ui/MaterialFloatingSmoke.py --build build/x64-Debug --out build/material-floating
"""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
from pathlib import Path
import re
import shutil
from unittest.mock import patch

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, wait, widget
import EditorImeSmoke as private
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import (CHROME, GOLD, MORE_MENU, SAVE_MENU, TARGET_MENU, button, click,
                                   lookup, material_menu, target as ui_target, ui_node)
from GameUiSmoke import project_copy, ROOT
from MaterialSlotSmoke import LEVEL, PATHS, UUID, component, digest


PANEL = "material:" + CHROME
OTHER = "material:" + GOLD
ALPHA, BETA = "995000000000000005", "995000000000000006"
IMAGE, STOP, START = "material.level.image", "material.level.stop", "material.level.start"
RED, GREEN, BLUE = [1, 0, 0, 1], [0, 1, 0, 1], [0, 0, 1, 1]


def visible(desktop, pid):
    """Enumerate only this run's desktop and editor. Never switch the input desktop."""
    windows = []

    @ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def collect(handle, _):
        hwnd, owner = wt.HWND(handle), wt.DWORD()
        private.user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value != pid or not private.user.IsWindowVisible(hwnd):
            return True
        name = ct.create_unicode_buffer(80)
        private.user.GetClassNameW(hwnd, name, len(name))
        if name.value.startswith("GLFW") or name.value == "#32770":
            rect = wt.RECT()
            private.user.GetWindowRect(hwnd, ct.byref(rect))
            windows.append(dict(hwnd=handle, kind=name.value, rect=[rect.left, rect.top, rect.right, rect.bottom]))
        return True

    check(private.user.EnumDesktopWindows(desktop, collect, 0), ("private desktop", pid))
    check(all(w["kind"] != "#32770" for w in windows), ("native error dialog", windows))
    return windows


def wait_frames(send, panel, key, frames=6):
    first = ui_node(send, panel, key)

    def advanced():
        current = lookup(send, panel, key)
        if current and current["window"] == first["window"] and current["frame"] >= first["frame"] + frames:
            return current
    return wait("presented frames " + key, advanced, 20)


def exercise(send, desktop, out, assets, evidence):
    def get(key):
        return ui_node(send, PANEL, key)

    def material(source="draft"):
        return loaded(send("material.get", path=CHROME, source=source))

    def set_color(color):
        send("material.set", path=CHROME, source="draft", metallic=0,
             baseColor=",".join(map(str, color)))
        wait("draft color " + str(color), lambda: material()["baseColor"] == color and material()["dirty"])

    def read(label, which, key, center=False, floating=False):
        # Wait without any capture requests first. Request only the regular
        # presented window, never capture.scene or a forced texture render.
        node = wait_frames(send, which, key)
        file = out / "host" / (label + ".ppm")
        if floating:
            send("capture.float", panel=which, path=file.as_posix())
        else:
            send("capture.screen", path=file.as_posix())
        image = wait("present " + label, lambda: ppm(file), 25)
        x, y, w, h = node["rect"]
        if center:
            side = min(w, h) * .28
            x, y, w, h = x + (w - side) / 2, y + (h - side) / 2, side, side
        evidence["frames"][label] = dict(frame=node["frame"], window=node["window"], rect=node["rect"],
                                         capture=list(image[:2]), sample=[x, y, w, h])
        return crop(image, (x, y, w, h))

    def main(label):
        return read(label, "view", "viewport.surface", center=True)

    def change(label, before, after, changed=True):
        delta = pixel_changes(before, after)
        total = len(before) * len(before[0]) // 3
        evidence["deltas"][label] = dict(changed=delta, total=total)
        print(label, delta, "/", total, flush=True)
        check(delta > .05 * total if changed else delta < .01 * total, (label, delta, total, changed))

    def mark(label, count):
        print(label, flush=True)
        windows = wait("visible windows " + label, lambda:
                       (v if len(v := visible(desktop, evidence["pid"])) == count else None), 15)
        evidence["windows"][label] = dict(native=windows, wui=loaded(send("ui.windows")))

    def toolbar_hints(label):
        # The accessibility tooltip alone does not prove that the hint is
        # painted or that it survives past the frame that receives Tab.
        material_menu(send, PANEL, SAVE_MENU)
        arrow = get(SAVE_MENU)
        check(arrow["focused"], ("save menu did not return focus", arrow))
        window = arrow["window"]
        ax, ay, aw, ah = arrow["rect"]
        gap = (ax + aw + get("material.undo")["rect"][0]) / 2
        button(send, "move", (window, round(gap), round(ay + ah / 2)))
        x, y, w, h = get("material.save")["rect"]
        # Sample the first line below Save, away from the focus outline and
        # above the animated preview. No pointer is over a toolbar command.
        region = (x, y + h + h / 4, 3 * w, h)

        def sample(phase):
            wait_frames(send, PANEL, SAVE_MENU)
            file = out / "host" / (label + "-" + phase + ".ppm")
            if window == "main":
                send("capture.screen", path=file.as_posix())
            else:
                send("capture.float", panel=PANEL, path=file.as_posix())
            return crop(wait(phase, lambda: ppm(file), 25), region, margin=1)

        before = sample("idle")
        send("ui.key", **ui_target(arrow), key="Tab", shift=1)
        save = wait("Tab to Save", lambda: (n if (n := get("material.save"))["focused"] else None))
        check("Ctrl+S" in save["tooltip"], save)
        hinted = sample("keyboard")
        change(label + " keyboard hint", before, hinted)
        change(label + " persistent hint", hinted, sample("later"), False)
        button(send, "move", (window, round(gap), round(ay + ah / 4)))
        change(label + " pointer cleared hint", before, sample("cleared"), False)
        send("ui.key", **ui_target(save), key="Tab")
        wait("Tab to save options", lambda: get(SAVE_MENU)["focused"])
        send("ui.key", **ui_target(get(SAVE_MENU)), key="Down")
        first = wait("save menu first action", lambda:
                     (n if (n := get("material.copy"))["focused"] and n["enabled"] else None))
        send("ui.key", **ui_target(first), key="Escape")
        wait("Escape to save options", lambda: not lookup(send, PANEL, "material.copy")
             and get(SAVE_MENU)["focused"])

    def aim(entity):
        x, y, z = entity["location"]
        send("viewport.set_camera", target_x=x, target_y=y, target_z=z,
             dist=max(entity["scale"]) * 2.5, yaw=180, pitch=65)

    def stopped(label, enabled=True):
        node = wait(label, lambda: (n if (n := lookup(send, PANEL, START))
                    and n["enabled"] == enabled and not lookup(send, PANEL, STOP) else None), 20)
        check(not lookup(send, PANEL, IMAGE), (label, "stale attached view"))
        evidence.setdefault("stops", {})[label] = node
        return node

    def start():
        node = wait("enabled trial", lambda: (n if (n := lookup(send, PANEL, START)) and n["enabled"] else None))
        click(send, node)
        return wait_frames(send, PANEL, STOP)

    def detach():
        send("ui.detach", panel=PANEL)
        wait("floating material", lambda: (n if (n := lookup(send, PANEL, "material.save"))
                                         and n["window"] != "main" else None), 20)
        send("ui.activate", panel="view")
        wait_frames(send, "view", "viewport.surface")
        mark("detached", 2)
        check(get(STOP)["window"] != "main" and not lookup(send, PANEL, IMAGE),
              "Detached material must retain the trial and show studio geometry")
        check(get("material.preview")["window"] != "main", "Studio preview missing in float")

    def move_float():
        main_window, = evidence["windows"]["initial"]["native"]
        floating, = [w for w in visible(desktop, evidence["pid"]) if w["hwnd"] != main_window["hwnd"]]
        hwnd = wt.HWND(floating["hwnd"])
        owner = wt.DWORD()
        private.user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        check(owner.value == evidence["pid"], ("wrong owner", owner.value))
        left, top, right, bottom = floating["rect"]
        dx, dy = (right - left) // 4, -(bottom - top) // 4
        # Only this process's private desktop window. No Z-order changes,
        # global cursor movement, input injection or activation.
        check(private.user.SetWindowPos(hwnd, None, left + dx, top + dy, 0, 0, 0x0015), "SetWindowPos failed")
        wait_frames(send, PANEL, STOP)
        mark("moved", 2)
        after = evidence["windows"]["moved"]
        check(main_window in after["native"], "Moving float changed the main window")
        moved, = [w for w in after["native"] if w["hwnd"] == floating["hwnd"]]
        check(moved["rect"] == [left + dx, top + dy, right + dx, bottom + dy], ("float movement", moved))
        tracked, = [w for w in after["wui"] if w["window"] == "float:" + PANEL]
        check([tracked["x"], tracked["y"]] == moved["rect"][:2], ("stale float location", tracked, moved))

    mark("initial", 1)
    entity_dir = assets / "levels/ScriptingShowcase/entities"
    entities = loaded(send("scene.list"))
    targets = {}
    for uuid in (ALPHA, BETA):
        text = (entity_dir / (uuid + ".entity")).read_text(encoding="utf-8-sig")
        name = re.search(r"(?m)^\s*Tag:\s*(.+)$", text)[1].strip().strip('"')
        matches = [row for row in entities if row["name"] == name]
        check(uuid in text and len(matches) == 1, (uuid, name, matches))
        handle = matches[0]["handle"]
        target = loaded(send("scene.get", handle=handle))
        target["rendererBefore"] = component(send, handle, "MeshRendererComponent")
        check(not target["rendererBefore"]["Mesh"], target)
        targets[uuid] = target
    evidence["targets"] = targets
    send("scene.select", handle=targets[ALPHA]["handle"])
    send("viewport.set_2d_mode", enabled=0)
    send("viewport.set_gizmo_op", op="none")
    send("ui.activate", panel="view")
    aim(targets[ALPHA])
    baseline = main("00-original")
    send("asset.open_material", path=CHROME)
    check(get("material.save")["window"] == "main", "Expected attached material")
    toolbar_hints("attached")
    original = material("library")
    set_color(RED)
    draft = material()
    commands = material_menu(send, PANEL, TARGET_MENU)
    check(commands["material.assign"]["enabled"] and commands["material.save_apply"]["enabled"]
          and not commands["material.assign.undo"]["enabled"], commands)
    check(commands["material.assign"]["value"] == "", "Applying a saved file is not a checked setting")
    check(material() == draft and material("library") == original
          and component(send, targets[ALPHA]["handle"], "MeshRendererComponent") == targets[ALPHA]["rendererBefore"],
          "Closing the target menu applied or published the draft")
    evidence["targetMenu"] = commands
    click(send, get(START))
    node = get(IMAGE)
    check(node["window"] == "main" and f"/{ALPHA}/mesh/" in node["value"], node)
    evidence["slot"] = node["value"]
    attached = read("01-attached-red", PANEL, IMAGE)
    set_color(GREEN)
    change("attached response", attached, read("02-attached-green", PANEL, IMAGE))
    detach()
    toolbar_hints("floating")
    green = main("03-float-green")
    move_float()
    change("moving float preserves the main camera", green, main("03b-after-move"), False)
    sphere = read("04-sphere-green", PANEL, "material.preview", floating=True)
    set_color(BLUE)
    blue = main("05-float-blue")
    change("main follows floating draft", green, blue)
    change("floating studio follows draft", sphere,
           read("06-sphere-blue", PANEL, "material.preview", floating=True))
    # An attached document replaces the main viewport. The floating button
    # alone must not keep a hidden result active, even after returning.
    send("asset.open_material", path=GOLD)
    ui_node(send, OTHER, START)
    hidden = stopped("viewport hidden", enabled=False)
    check(hidden["tooltip"] and not lookup(send, "view", "viewport.surface"), hidden)
    send("ui.detach", panel=OTHER)
    send("ui.activate", panel="view")
    mark("two-floats", 3)
    stopped("viewport restored")
    change("restoring viewport does not restart trial", baseline, main("06a-after-hidden"), False)
    # Both native windows and the result are now visible. The second document
    # cannot steal ownership or draw its own attached view.
    start()
    wait("second float available", lambda: (n := lookup(send, OTHER, START))
         and n["enabled"] and n["window"] != "main")
    click(send, ui_node(send, OTHER, START))
    wait_frames(send, OTHER, "material.save")
    check(lookup(send, OTHER, START) and not lookup(send, OTHER, IMAGE) and get(STOP)["window"] != "main",
          "Competing preview replaced the active floating owner")
    send("ui.close", panel=OTHER)
    mark("competitor-closed", 2)
    change("competing document isolated", blue, main("06b-after-competing"), False)
    click(send, get(TARGET_MENU))
    evidence["oldAssignmentMenu"] = get("material.assign")
    send("scene.select", handle=targets[BETA]["handle"])
    wait("neighbor selected", lambda: any(row["selected"] and row["handle"] == targets[BETA]["handle"]
                                          for row in loaded(send("scene.list"))))
    wait("stale assignment dismissed", lambda: not lookup(send, PANEL, "material.assign"))
    check(get(STOP)["enabled"], "changing selection moved or stopped the active trial")
    aim(targets[BETA])
    neighbor = main("07-neighbor-blue")
    set_color(RED)
    change("neighbor isolated", neighbor, main("08-neighbor-red"), False)
    send("scene.select", handle=targets[ALPHA]["handle"])
    aim(targets[ALPHA])
    red = main("09-float-red")
    change("target still active", blue, red)
    click(send, get(STOP))
    get(START)
    restored = main("10-ended")
    change("stop removes floating preview", red, restored)
    change("original surface restored", baseline, restored, False)
    set_color(GREEN)
    change("stopped draft isolated", restored, main("11-stopped-green"), False)
    start()
    change("floating restart", restored, main("12-restarted"))
    check(not send("state.dump")["dirty"], "a temporary preview dirtied the level")
    # Assign the saved version while the unsaved draft is visible. Neither
    # stopping the trial nor starting another may insert a scene command.
    material_menu(send, PANEL, TARGET_MENU, "material.assign")
    stopped("same renderer reassigned")
    alpha = targets[ALPHA]["handle"]
    assigned = component(send, alpha, "MeshRendererComponent")
    check(assigned["Material"] == CHROME and material()["baseColor"] == GREEN and material()["dirty"],
          ("assignment lost draft or missed the renderer", assigned, material()))
    published = main("12a-assigned")
    set_color(RED)
    change("new assignment isolated from old draft", published, main("12b-assigned-red"), False)
    start()
    change("explicit restart uses draft over assignment", published, main("12c-assigned-trial"))
    material_menu(send, PANEL, TARGET_MENU, "material.assign.undo")
    stopped("undo assignment")
    check(component(send, alpha, "MeshRendererComponent") == targets[ALPHA]["rendererBefore"],
          "Undo did not restore the original renderer")
    change("undo reveals original surface", baseline, main("12d-undo"), False)
    set_color(GREEN)
    start()
    send("ui.attach", panel=PANEL)
    wait("reattached material", lambda: (n if (n := lookup(send, PANEL, "material.save"))
                                       and n["window"] == "main" else None), 20)
    mark("reattached", 1)
    check(get(IMAGE)["value"] == evidence["slot"] and get(STOP)["window"] == "main", "Slot changed after attach")
    reattached = read("13-reattached", PANEL, IMAGE)
    set_color(BLUE)
    change("reattached response", reattached, read("14-reattached-blue", PANEL, IMAGE))
    # Hiding a docked tab releases the trial. The same second document can
    # now acquire the slot without modifying either document or the object.
    send("asset.open_material", path=GOLD)
    wait_frames(send, OTHER, START)
    check(not lookup(send, PANEL, IMAGE), "Inactive panel kept the level image visible")
    click(send, ui_node(send, OTHER, START))
    check(ui_node(send, OTHER, IMAGE)["value"] == evidence["slot"], "New owner targeted a different object")
    click(send, ui_node(send, OTHER, STOP))
    wait_frames(send, OTHER, START)
    send("ui.activate", panel=PANEL)
    check(get(START)["window"] == "main" and not lookup(send, PANEL, IMAGE), "Hidden tab kept preview ownership")
    click(send, get(START))
    get(IMAGE)
    click(send, get(STOP))
    get(START)
    check(not lookup(send, PANEL, IMAGE) and get("material.preview")["window"] == "main", "Studio not restored")
    check(material()["dirty"] and material()["baseColor"] == BLUE, "Preview consumed or lost draft")
    check(material("library")["baseColor"] == original["baseColor"], "Preview published the draft")
    start()
    before_reload = read("14b-before-reload", PANEL, IMAGE)
    material_menu(send, PANEL, MORE_MENU, "material.revert")
    confirm = wait("reload confirmation", lambda: next((n for n in send("ui.tree")
                   if n["visible"] and int(n["id"]) == widget("material.reload.ok")), None), 12)
    click(send, confirm)
    wait("clean material", lambda: not material()["dirty"])
    check(material()["baseColor"] == original["baseColor"], "discard did not restore the saved material")
    change("trial follows discarded draft", before_reload, read("14c-after-reload", PANEL, IMAGE))
    click(send, get(STOP))
    stopped("discarded draft stopped")
    send("ui.activate", panel="view")
    change("final viewport isolated", baseline, main("15-final"), False)
    for target in targets.values():
        check(component(send, target["handle"], "MeshRendererComponent") == target["rendererBefore"],
              "Temporary preview changed a renderer")

    # Run mode replaces the edit scene, even when every UUID survives the copy.
    # Use the viewport Simulate command and the Play control channel so that the
    # game's pointer lock cannot swallow the stop action.
    send("ui.detach", panel=PANEL)
    send("ui.activate", panel="view")
    wait("visible float after re-detach", lambda: (n := lookup(send, PANEL, START))
         and n["window"] != "main" and n["enabled"])
    for mode, state in (("simulate", 2), ("play", 1)):
        send("scene.select", handle=alpha)
        start()
        control = "viewport.tool." + mode
        if mode == "play":
            send("play.enter")
        else:
            click(send, ui_node(send, "view", control))
        wait("entered " + mode, lambda: send("state.dump")["playState"] == state, 30)
        wait_frames(send, PANEL, "material.save")
        check(not lookup(send, PANEL, STOP) and not lookup(send, PANEL, IMAGE)
              and not get("material.save")["enabled"], ("trial survived " + mode))
        if mode == "play":
            send("play.exit")
        else:
            click(send, ui_node(send, "view", control))
        wait("edit after " + mode, lambda: send("state.dump")["playState"] == 0, 30)
        send("scene.select", handle=alpha)
        stopped("edit after " + mode)
        check(component(send, alpha, "MeshRendererComponent") == targets[ALPHA]["rendererBefore"],
              ("mode switch changed renderer", mode))

    # Load another real level while active, then replace the renderer under an
    # open three-slot menu. A row from the old menu must never start a trial.
    start()
    second = assets / "scenes" / (LEVEL + ".wlevel")
    send("scene.open", path=second.as_posix())
    wait("loaded " + LEVEL, lambda: Path(send("state.dump")["scene"]) == second, 45)
    wait_frames(send, PANEL, "material.save")
    check(not lookup(send, PANEL, STOP), "a trial crossed scenes")
    weapon, = [e for e in loaded(send("scene.list")) if e["name"] == "Energy Blade Prop"]
    handle = weapon["handle"]
    send("scene.select", handle=handle)
    selector = "material.level.select/" + PANEL

    def options():
        return [node for node in send("ui.tree") if node["visible"]
                and node["panel"] == PANEL and node["kind"] == "combo-option"]

    def open_choices():
        click(send, get(selector))
        rows = wait("three weapon parts", lambda: rows if len(rows := options()) == 3 else None)
        check({n["label"].split(" · ")[-1] for n in rows} == {Path(p).stem for p in PATHS.values()}, rows)
        return next(n for n in rows if n["label"].endswith(Path(PATHS["Plasma"]).stem))

    evidence["oldChoice"] = open_choices()
    send("scene.set", handle=handle, property="Material", value=GOLD)
    wait("retire stale slot choices", lambda: not options() and not lookup(send, PANEL, STOP))
    check(component(send, handle, "MeshRendererComponent")["Material"] == GOLD,
          "old menu changed the replacement renderer")
    click(send, open_choices())
    wait_frames(send, PANEL, STOP)
    send("ui.attach", panel=PANEL)
    blade = get(IMAGE)
    check(f"/{UUID}/mesh/0/2/" in blade["value"], ("wrong slot after reselect", blade))
    evidence["newChoice"] = blade
    send("scene.delete_entity", handle=handle)
    wait("deleted target", lambda: not any(e["handle"] == handle for e in loaded(send("scene.list"))))
    wait_frames(send, PANEL, "material.save")
    check(not lookup(send, PANEL, STOP) and not lookup(send, PANEL, IMAGE)
          and get("material.preview")["window"] == "main", "deleted target retained its trial")
    # These destructive probes are in memory only, on the disposable copy.
    original_scene = assets / "scenes/ScriptingShowcase.wlevel"
    send("scene.open", path=original_scene.as_posix())
    wait("reloaded original level", lambda: Path(send("state.dump")["scene"]) == original_scene, 45)
    restored_alpha, = [e for e in loaded(send("scene.list")) if e["name"] == targets[ALPHA]["name"]]
    send("scene.select", handle=restored_alpha["handle"])
    stopped("scene restored")
    check(not send("state.dump")["dirty"] and not material()["dirty"], "restore left pending changes")
    evidence["ops"] = send("ops.tail", count=48)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    input_group = parser.add_mutually_exclusive_group(required=True)
    input_group.add_argument("--build", type=Path)
    input_group.add_argument("--staged-host", type=Path)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--msaa", type=int, choices=(1, 2, 4, 8), default=1)
    parser.add_argument("--validate-vulkan", action="store_true",
                        help="Require the Khronos validation layer in this private Vulkan session")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    check(ROOT / "build" in out.parents, "Smoke outputs must be isolated under build/")
    out.mkdir(parents=True, exist_ok=False)
    if args.build:
        exe = stage(args.build.resolve(), out, args.config)
    else:
        exe = out / "host/Editor.exe"
        (exe.parent / "bin").mkdir(parents=True)
        for name in ("Editor.exe", "WorldRuntime.dll", "bin/Game.dll"):
            shutil.copy2(args.staged_host.resolve() / name, exe.parent / name)
    project = project_copy(out)
    manifest = project / "project.we.yaml"
    settings, changed = re.subn(r"(?m)^renderer:.*", "renderer: " + args.backend,
                                manifest.read_text(encoding="utf-8"))
    check(changed == 1, "Missing renderer entry")
    settings, changed = re.subn(r"(?m)^  msaa:.*", f"  msaa: {args.msaa}", settings)
    check(changed == 1, "Missing MSAA entry")
    manifest.write_text(settings, encoding="utf-8")
    assets = project / "assets"
    originals = {file: digest(file) for file in [assets / CHROME, assets / GOLD,
                 *(assets / "scenes" / (level + ".wlevel") for level in ("ScriptingShowcase", LEVEL)),
                 *(assets / "levels/ScriptingShowcase/entities").glob("*.entity"),
                 *(assets / "levels" / LEVEL / "entities").glob("*.entity")]}
    result = dict(backend=args.backend, msaa=args.msaa, windows={}, frames={}, deltas={}, exe=str(exe), headless=False)
    try:
        # EditorImeSmoke's private host creates a fresh process profile, routes
        # the window to a private desktop and never uses the input desktop.
        with private.private_desktop() as (name, desktop), patch.object(private, "SCALE", 1):
            with private.editor(exe, project, out, name, result,
                                vulkan_validation=args.validate_vulkan) as (send, _):
                try:
                    exercise(send, desktop, out, assets, result)
                except Exception:
                    write(out / "failure-tree.json", send("ui.tree"))
                    write(out / "failure-windows.json", loaded(send("ui.windows")))
                    raise
        log = (out / "ime.log").read_text(encoding="utf-8", errors="replace")
        check("RHI backend initialized: " + args.backend in log, "Unexpected renderer fallback")
        if args.validate_vulkan:
            check(args.backend == "vulkan" and "Validation layers enabled (VK_LAYER_KHRONOS_validation)" in log,
                  "Requested Vulkan validation is unavailable")
        check(not re.search(r"VUID-|VK_ERROR_DEVICE_LOST|Validation Error:|device lost in |vkQueueSubmit device lost",
                            log, re.IGNORECASE), "Renderer validation failed")
        if args.msaa > 1:
            check(f"HDR + overlay {args.msaa}x MSAA" in log, "Requested MSAA was not active")
        for file, expected in originals.items():
            check(digest(file) == expected, ("Preview changed file", file))
        result.update(filesUnchanged=len(originals), ok=True)
    finally:
        write(out / "floating.json", result)
    print("PASS: native private desktop, attached and floating material preview, isolation and restoration")


if __name__ == "__main__":
    main()
