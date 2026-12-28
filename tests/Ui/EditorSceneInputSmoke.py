"""Exercise Transform X, numeric focus, scene history and reverse binding in a private Editor."""
import argparse
import ctypes
from ctypes import wintypes
import json
import math
from pathlib import Path
import re

from ContentBrowserMenuSmoke import check, editor, wait, widget
from GameUiSmoke import project_copy, stage


def private_keyboard(pid):
    # ui.type only accepts text-field/editor. A Vec3 axis stays a vec3-axis
    # during editing. Address the private GLFW window without changing desktop focus.
    user = ctypes.WinDLL("user32", use_last_error=True)
    windows = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def collect(handle, _):
        hwnd = wintypes.HWND(handle)
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            name = ctypes.create_unicode_buffer(64)
            area = wintypes.RECT()
            if (user.GetClassNameW(hwnd, name, len(name)) and name.value.startswith("GLFW")
                    and user.GetClientRect(hwnd, ctypes.byref(area)) and area.right and area.bottom):
                windows.append((area.right * area.bottom, handle))
        return True

    check(user.EnumWindows(collect, 0) and windows, ("Missing private GLFW window", pid))
    hwnd = wintypes.HWND(max(windows)[1])

    def post(message, key, data):
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        check(owner.value == pid and user.PostMessageW(hwnd, message, key, wintypes.LPARAM(data)),
              ("Private Editor input failed", pid, message, key))

    return post


def exercise(send, project, evidence):
    # Use the exact serialized cube in the scene loaded by ContentBrowserMenuSmoke.editor.
    source = project / "assets/levels/ScriptingShowcase/entities/995000000000000005.entity"
    raw = source.read_text(encoding="utf-8-sig")
    check("Tag: Switch_Alpha" in raw and "World::TransformComponent:" in raw, source)
    original = json.loads(re.search(r"(?m)^    Location: (\[[^\n]+\])", raw).group(1))

    def scene(cmd, **args):
        data = send(cmd, **args)
        return json.loads(data) if isinstance(data, str) else data

    entities = wait("ScriptingShowcase entities", lambda: [item for item in scene("scene.list")
                    if item["name"] == "Switch_Alpha"], 30)
    check(len(entities) == 1, entities)
    handle = entities[0]["handle"]
    send("scene.select", handle=handle)
    send("ui.open", panel="properties")
    section = widget("properties.section.TransformComponent")
    header = wait("selected entity Transform section", lambda: next((
        n for n in send("ui.tree") if n["window"] == "main" and n["panel"] == "properties"
        and n["id"] == section and n["visible"] and n["enabled"]), None))
    if header["value"] == "closed":
        send("ui.invoke", window="main", panel="properties", kind="button", id=section)
    location = widget("properties.TransformComponent.Location")
    axes = [widget(f"{location}.axis.{axis}") for axis in range(3)]
    camera = widget("viewport.camera.mode")
    post = private_keyboard(send.pid)

    def controls():
        nodes = {n["id"]: n for n in send("ui.tree") if n["visible"] and n["window"] == "main"
                 and ((n["panel"] == "properties" and n["id"] in [location, *axes]) or n["id"] == camera)}
        return nodes if all(key in nodes for key in (location, *axes, camera)) else None

    def frame(after=None):
        def updated():
            tree = controls()
            return tree if tree and (after is None or tree[location]["frame"] >= after) else None
        return wait("visible Location axes and viewport camera", updated, 15)

    def advance():
        # Let the native message pump and both scripted press/release phases finish.
        return frame(frame()[location]["frame"] + 3)

    def key(name, **args):
        send("ui.key", window="main", panel="properties", id=axes[0], kind="vec3-axis", key=name, **args)
        return advance()

    def native_key(vk, scan):
        down = 1 | (scan << 16)
        post(0x0100, vk, down)
        post(0x0101, vk, down | 0xC0000000)
        return advance()

    def enter_field():
        send("ui.invoke", window="main", panel="properties", kind="vec3-axis", id=axes[0])
        focused = advance()
        check(focused[location]["focused"], focused[location])

    def observe(stage_name, expected):
        def sample():
            tree = frame()
            entity = scene("scene.get", handle=handle)
            ui = [float(tree[axis]["value"]) for axis in axes]
            record = {"stage": stage_name, "component": entity, "axes": [tree[axis] for axis in axes],
                      "vector": tree[location], "camera": tree[camera]}
            evidence["last"] = record
            if all(math.isclose(a, b, abs_tol=1e-5) and math.isclose(c, b, abs_tol=0.005)
                   for a, b, c in zip(entity["location"], expected, ui)):
                return record
            return None

        record = wait(stage_name, sample)
        check(record["component"]["name"] == "Switch_Alpha" and record["component"]["primitive"] == "Cube",
              record["component"])
        check([e["handle"] for e in scene("scene.list") if e["selected"]] == [handle], stage_name)
        evidence["steps"].append(record)
        return record

    start = observe("loaded", original)
    check(start["axes"][0]["kind"] == "vec3-axis" and start["axes"][0]["interactive"], start)
    projection = start["camera"]["value"]
    check(projection in ("2d", "3d"), start["camera"])
    enter_field()
    protected = native_key(0x65, 0x4C)  # VK_NUMPAD5, the global projection toggle.
    check(protected[camera]["value"] == projection and protected[location]["focused"], protected)
    key("Escape")  # Discard any digit produced by the machine's Num Lock state.
    enter_field()
    changed = [original[0] + 0.75, *original[1:]]
    # Delete must consume the leading sentinel in the numeric buffer, not the entity.
    for char in f"9{changed[0]:.2f}":
        post(0x0102, ord(char), 1)  # WM_CHAR
    advance()
    key("Home")
    native_key(0x2E, 0x153)  # Extended VK_DELETE.
    observe("editing", original)
    key("Enter")
    observe("numeric input committed", changed)
    key("Z", ctrl="1")
    observe("one scene undo", original)
    history = send("ops.tail", count=80)
    evidence["history"] = history
    check(history.count("undo/undo Inspect Transform") == 1, history)

    def set_location(xyz):
        send("scene.set", handle=handle, property="Location", value=",".join(map(str, xyz)))

    reverse = [original[0] - 0.5, *original[1:]]
    set_location(reverse)
    observe("scene.set reflected in inspector", reverse)
    set_location(original)
    observe("original restored", original)
    # Positive control for the identical native keypad event outside text focus.
    toggled = native_key(0x65, 0x4C)
    check(toggled[camera]["value"] == ("2d" if projection == "3d" else "3d"), toggled[camera])
    evidence["unfocusedCamera"] = toggled[camera]
    check(native_key(0x65, 0x4C)[camera]["value"] == projection, "Could not restore camera projection")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    layout = out / "scene-input.initial.json"
    layout.write_text(json.dumps({"version": 2, "root": {
        "type": "split", "direction": "row", "ratio": .68, "children": [
            {"type": "tabs", "panels": ["view"], "active": 0},
            {"type": "tabs", "panels": ["properties"], "active": 0}]}}), encoding="utf-8")
    evidence = {"steps": []}
    try:
        with editor(exe, project, out, "scene-input", restore_layout=layout) as send:
            try:
                exercise(send, project, evidence)
            except Exception:
                evidence["failureTree"] = send("ui.tree")
                evidence["failureOps"] = send("ops.tail", count=80)
                raise
    finally:
        (out / "scene-input.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: Switch_Alpha Transform X, Delete and KP5 focus, one undo and reverse scene binding")


if __name__ == "__main__":
    main()
