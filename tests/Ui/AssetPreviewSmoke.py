"""Read-only interactive asset previews in an isolated copy of the real example project.

python -B tests/Ui/AssetPreviewSmoke.py --build build/x64-Debug --out build/asset-preview-smoke
"""
import argparse
import json
import re
import shutil
import struct
import time
from collections import Counter
from pathlib import Path

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget

# IDs are taken from the serialized entities. Derive their actual tag at runtime.
CASES = {
    "model": ("ScriptingShowcase", "995000000000000005", "MeshRendererComponent", "Mesh",
              "models/cloth/copper_load.wmodel"),
    "material": ("ScriptingShowcase", "995000000000000005", "MeshRendererComponent", "Material",
                 "materials/pbr_gold_mirror.wmat"),
    "audio": ("AudioShowcase", "920000000000000005", "AudioSourceComponent", "Sound",
              "audio/sfx/footstep_grass.waudio"),
    "animation": ("2DTest", "210000000000000021", "SpriteAnimatorComponent", "Animation",
                  "textures/characters/dungeon_walk.wanim"),
}
PANEL = "properties"


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def loaded(value):
    return json.loads(value) if isinstance(value, str) else value


def ppm(path):
    if not path.is_file():
        return
    with path.open("rb") as stream:
        if stream.readline().strip() != b"P6":
            return
        size = stream.readline().split()
        if len(size) != 2 or stream.readline().strip() != b"255":
            return
        w, h = map(int, size)
        data = stream.read()
        if len(data) == 3*w*h:
            return w, h, data


def crop(image, rect, margin=6):
    w, h, data = image
    x, y, rw, rh = rect
    left, top = round(x) + margin, round(y) + margin
    right, bottom = round(x+rw) - margin, round(y+rh) - margin
    check(0 <= left < right <= w and 0 <= top < bottom <= h, ("invalid screenshot region", rect, w, h))
    return [data[3*(row*w+left):3*(row*w+right)] for row in range(top, bottom)]


def pixel_changes(a, b):
    check(len(a) == len(b) and len(a[0]) == len(b[0]), "3D preview changed size")
    # Exclude color rounding and the 1px focus outline.
    return sum(max(abs(r-s) for r, s in zip(row[i:i+3], other[i:i+3])) > 8
               for row, other in zip(a, b) for i in range(0, len(row), 3))


def exercise(send, project, out, name, evidence):
    level, uuid, component, prop, candidate = CASES[name]
    assets = project / "assets"
    source = assets / "levels" / level / "entities" / (uuid + ".entity")
    scene_file = assets / "scenes" / (level + ".wlevel")
    asset = assets / candidate
    original = {path: (path.read_bytes(), path.stat().st_mtime_ns) for path in (source, asset, scene_file)}
    raw = original[source][0].decode("utf-8-sig")
    entity = re.search(r'(?m)^    Tag: (.+)$', raw)[1].strip().strip('"')
    check("World::" + component + ":" in raw and uuid in raw, source)
    evidence.update(case=name, scene=level, entity=entity, uuid=uuid, asset=candidate, pid=send.pid)
    print("Starting", name, entity, component + "." + prop, candidate, flush=True)
    if level != "ScriptingShowcase":
        send("scene.open", path=scene_file.as_posix())
    def entities():
        return [e for e in loaded(send("scene.list")) if e["name"] == entity]
    selected = wait(level + " real entity", entities, 40)
    check(len(selected) == 1, selected)
    handle = selected[0]["handle"]
    send("scene.select", handle=handle)
    send("ui.open", panel=PANEL)
    wait("scene selection", lambda: any(e["handle"] == handle and e["selected"] for e in entities()), 15)

    def nodes():
        return [n for n in send("ui.tree") if n["panel"] == PANEL and n["visible"]]

    def find(key, tree=None):
        return next((n for n in (nodes() if tree is None else tree) if int(n["id"]) == key), None)

    def need(key, hint, timeout=15):
        return wait(name + " " + hint, lambda: find(key), timeout)

    def use(n, command="ui.invoke", **args):
        check(n and n["enabled"] and n["interactive"], ("inactive control", n))
        send(command, window=n["window"], panel=PANEL, id=n["id"], kind=n["kind"], **args)

    def press(key, hint):
        use(need(key, hint))

    section_id = widget("properties.section." + component)
    section = need(section_id, "component section")
    if section["value"] == "closed":
        use(section)
    field_id = widget("World::" + component + "/" + str(len(prop)) + "/" + prop)
    field = need(field_id, "asset field " + prop)
    check(field["kind"] == "asset-reference", field)
    window = field["window"]
    check(window == "main", ("expected attached inspector", window))
    def memory():
        item = loaded(send("scene.get", handle=handle, component=component, property=prop))
        check(item["name"] == entity and item["component"]["field"] == prop, item)
        return item["component"]
    before = memory()
    check(before["value"] == field["value"] and candidate != field["value"], ("initial field/scene", field, before))
    evidence.update(field=field, before=before, section=section)
    def unchanged(stage_name):
        actual = memory()
        current = need(field_id, "original field " + stage_name)
        check(actual == before and current["value"] == field["value"], ("preview wrote a reference", before, actual, current))
        check(any(e["selected"] and e["handle"] == handle for e in entities()), "preview changed editor selection")
        for path, (data, stamp) in original.items():
            check(path.read_bytes() == data and path.stat().st_mtime_ns == stamp, ("preview wrote file", path))
        evidence[stage_name] = {"field": current, "component": actual}

    def capture(tag):
        label = name + "-" + tag
        target = out / "host" / (label + ".ppm")
        send("capture.screen", path=target.as_posix())
        image = wait(label + " complete PPM", lambda: ppm(target), 15)
        write(out / (label + ".json"), {"field": memory(), "tree": nodes(), "pixels": image[:2]})
        print("Captured", label, flush=True)
        return image

    def mouse(action, xy, button="left"):
        send("ui.mouse." + action, window=window, x=round(xy[0]), y=round(xy[1]), button=button)
        time.sleep(.08)

    def part(tag):
        return field_id ^ widget(tag)

    started = time.perf_counter()
    use(field)
    search = need(part("asset.search"), "search field")
    evidence["openToTreeMs"] = round((time.perf_counter() - started) * 1000, 1)
    query = asset.stem
    use(search, "ui.type", text=query)
    wait("search text", lambda: (n := find(part("asset.search"))) and n["value"] == query, 12)
    option = wait("indexed candidate " + candidate, lambda: next((n for n in nodes()
                  if n["kind"] == "asset-option" and n["value"] == candidate), None), 40)
    check(int(option["id"]) == part("choice:" + candidate), option)
    evidence["candidate"] = option
    x, y, w, h = option["hitRect"]
    check(w > 0 and h > 0, option)
    if name == "material":
        # The preview appears outside the list after a dwell, without a selection.
        mouse("move", (x + w/2, y + h/2))
        time.sleep(.55)
        capture("hover")
        unchanged("hover")
    for event in ("press", "release"):
        mouse(event, (x + w/2, y + h/2), "right")
    press(part("inspect"), "candidate menu Preview")
    need(part("back"), "preview open")
    inspector = part("inspection")
    def media(key):
        return inspector ^ widget("media." + key)
    def armed(key):
        return wait("enabled " + str(key), lambda: (n if (n := find(key)) and n["enabled"] else None), 12)
    def park():
        mouse("move", (8, 8))
        time.sleep(.15)

    if name in ("model", "material"):
        scene_id = inspector ^ widget(candidate)
        viewport = scene_id ^ widget("scene.canvas")
        def view():
            n = find(viewport)
            if not n:
                return
            check(n["kind"] == "viewport" and n["value"].startswith(candidate + " "), n)
            attrs = {key: float(value) for key, value in re.findall(r"(\w+)=([-+0-9.]+)", n["value"])}
            check(attrs.get("meshes", 0) > 0 and attrs.get("zoom", 0) > 0, n)
            return attrs
        start = wait("real rendered meshes", view, 40)
        box = need(viewport, "3D viewport")["rect"]
        park()
        initial_pixels = crop(capture("initial"), box)
        evidence["initialView"] = start
        if name == "model":
            x, y, w, h = box
            a, b = (x + .35*w, y + .40*h), (x + .61*w, y + .62*h)
            mouse("move", a)
            mouse("press", a)
            mouse("move", b)
            mouse("release", b)
            def rotated():
                current = view()
                return current if current and current["yaw"] < start["yaw"] - .02 and current["pitch"] > start["pitch"] + .02 else None
            after = wait("drag rotates camera on both axes", rotated, 12)
            restore = "reset"
        else:
            press(scene_id ^ widget("lighting"), "switch studio lighting")
            def relit():
                current = view()
                return current if current and current["rim"] != start["rim"] else None
            after = wait("light rig changed", relit, 12)
            restore = "lighting"
        park()
        changed_pixels = crop(capture("changed"), box)
        differences = pixel_changes(initial_pixels, changed_pixels)
        evidence.update(changedView=after, changedPixels=differences)
        check(differences > 16, ("static preview pixels", differences, start, after))
        press(scene_id ^ widget(restore), "restore camera or lighting")
        wait("3D preview restored", lambda: view() == start, 15)
        park()
        restored_pixels = crop(capture("restored"), box)
        evidence["restoredPixelsDifferent"] = pixel_changes(initial_pixels, restored_pixels)
        check(evidence["restoredPixelsDifferent"] < differences, ("restored view did not recover", evidence))
        preview_key = viewport

    elif name == "audio":
        # WAUD v1 is a real cooked source. Do not invoke Listen or acquire an audio device.
        magic, version, rate, channels, frames = struct.unpack_from("<4s4I", original[asset][0])
        check(magic == b"WAUD" and version == 1 and frames and rate and channels, asset)
        preview_key = media("format")
        fmt = need(preview_key, "decoded audio format", 35)
        clock = need(media("clock"), "audio clock")
        check(str(rate) + " Hz" in fmt["label"] and re.search(r"\b" + str(channels) + r"\s", fmt["label"]), fmt)
        check(clock["label"] == f"0.00 / {frames/rate:.2f} s", (clock, rate, frames))
        timeline = need(media("timeline"), "waveform time ruler")
        x, y, w, h = fmt["rect"]
        wave_rect = (x, y + h, w, timeline["rect"][1] - y - h)
        park()
        rows = crop(capture("waveform"), wave_rect, 10)
        # Verify visible waveform columns outside the central baseline, border and playhead.
        counts = []
        for i, row in enumerate(rows):
            if abs(i - len(rows)/2) <= 3:
                continue
            colors = Counter(row[j:j+3] for j in range(0, len(row), 3))
            counts.append(len(row)//3 - colors.most_common(1)[0][1])
        check(sum(n > 4 for n in counts) > 3 and max(counts) > 10, ("empty waveform", counts))
        check(need(media("clock"), "idle audio clock")["label"] == clock["label"], "audio unexpectedly playing")
        evidence.update(format=fmt["label"], clock=clock["label"], waveformRect=wave_rect, waveformRows=counts)

    else:
        data = original[asset][0].decode("utf-8-sig")
        frames = re.findall(r"(?m)^\s*-\s*SubTexture:\s*(\w+)", data)
        durations = [float(v) for v in re.findall(r"(?m)^\s*Duration:\s*([\d.]+)", data)]
        check(len(frames) > 1 and len(frames) == len(durations), "invalid template animation")
        preview_key = media("frame")
        def frame():
            n = find(preview_key)
            if not n:
                return
            match = re.search(r"(\d+)\s*/\s*(\d+)", n["label"])
            check(match and int(match[2]) == len(frames), n)
            index = int(match[1])
            check(1 <= index <= len(frames) and n["label"].endswith(frames[index-1]), n)
            return index
        check(wait("loaded atlas frame", frame, 35) == 1, "expected first frame")
        total = sum(durations)
        check(need(media("clock"), "animation duration")["label"] == f"0.00 / {total:.2f} s", total)
        capture("first")
        press(media("play"), "play sprite animation")
        samples = []
        def advancing():
            index = frame()
            if index and (not samples or samples[-1] != index):
                samples.append(index)
            return len(set(samples)) >= 3
        wait("three distinct real frame labels", advancing, 12)
        press(media("play"), "pause sprite animation")
        time.sleep(.2)
        paused = frame()
        time.sleep(.28)
        check(paused == frame(), "animation did not pause")
        capture("paused")
        use(armed(media("stop")))
        wait("animation rewinds", lambda: frame() == 1 and need(media("clock"), "clock")["label"].startswith("0.00 /"), 12)
        evidence.update(frames=samples, paused=paused, duration=total)

    unchanged("during")
    press(part("back"), "back to results")
    wait("restored query", lambda: (n := find(part("asset.search"))) and n["value"] == query and not find(preview_key), 15)
    press(part("cancel"), "cancel without committing")
    def closed():
        tree = nodes()
        return find(field_id, tree) and not any(find(key, tree) for key in (part("asset.search"), part("back"), preview_key))
    wait("picker closed", closed, 12)
    unchanged("cancelled")
    capture("cancelled")
    if name == "material":
        use(need(field_id, "reopen field"))
        use(need(part("asset.search"), "reopened search"), "ui.type", text=query)
        use(need(part("choice:" + candidate), "choose the inspected material"))

        def observe(expected, step):
            def consistent():
                current = find(field_id)
                return current and current["value"] == expected and memory()["value"] == expected
            wait(step, consistent, 8)
            evidence[step] = memory()

        def shortcut(key):
            use(need(field_id, "scene shortcut"), "ui.key", key=key, ctrl=1)

        observe(candidate, "selected")
        shortcut("Z")
        observe(before["value"], "undone")
        shortcut("Y")
        observe(candidate, "redone")
        send("scene.set", handle=handle, component=component, property=prop, value=before["value"])
        observe(before["value"], "reverse")
        unchanged("restoredComponent")
    print("PASS", name, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cases", nargs="+", choices=list(CASES), default=list(CASES))
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    game = project / "build/x64-Debug/bin/Debug/Game/Debug/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .64, "children": [
        {"type": "tabs", "panels": ["view"], "active": 0},
        {"type": "tabs", "panels": [PANEL], "active": 0}]}})
    results = {}
    for name in dict.fromkeys(args.cases):
        result = results[name] = {}
        try:
            with editor(exe, project, out, name, restore_layout=layout) as send:
                exercise(send, project, out, name, result)
            result["ok"] = True
        except Exception as error:
            result.update(ok=False, error=repr(error))
            print("FAIL", name, repr(error), flush=True)
        finally:
            write(out / "preview.json", results)
    failures = [case for case, value in results.items() if not value["ok"]]
    check(not failures, ("Preview failures", failures, out / "preview.json"))
    print("PASS all requested preview cases", list(results), flush=True)


if __name__ == "__main__":
    main()