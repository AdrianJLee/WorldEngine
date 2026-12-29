"""Check merged operation history in a private native Editor and its detached material window."""
import argparse
import json
from pathlib import Path
import re
import stat

from AssetPreviewSmoke import crop, loaded, ppm, write
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorDraftAudioSmoke import key, open_asset, pointer
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import target, ui_node
from GameUiSmoke import project_copy


FLOAT_PANEL = "physics_material_editor"
SAVE = "pmat.btn.save"
EXPORT = "operations.export"
ALL = "All windows"


def operations(send, name):
    return ui_node(send, "operations", name)


def activate(send, panel, name, code, evidence):
    get = lambda: ui_node(send, panel, name)
    initial = get()
    send("ui.invoke", **target(initial))
    node = wait("keyboard focus on " + name, lambda: n if (n := get())["focused"]
                and n["frame"] >= initial["frame"] + 2 else None)
    check((node["window"] == "main") == (panel == "operations"), node)
    key(send, node, code)
    evidence["inputs"].append(dict(key=code, node=node))


def select(send, label):
    pointer(send, operations(send, "operations.window"))
    choice = wait(label, lambda: next((n for n in send("ui.tree") if n["panel"] == "operations"
                  and n["visible"] and n["kind"] == "combo-option" and n["label"] == label), None))
    pointer(send, choice)
    wait("selected " + label, lambda: operations(send, "operations.summary")["value"].startswith(label + " · "))


def capture(send, out, name, evidence):
    # Let collection process this frame's button release before reading the row count.
    get = lambda: operations(send, "operations.summary")
    frame = get()["frame"]
    summary = wait(name + " fresh summary", lambda: n if (n := get())["frame"] > frame else None)
    evidence[name] = summary
    screen = out / "host" / (name + ".ppm")
    send("capture.screen", path=screen.as_posix())
    wait(name + " full screenshot", lambda: ppm(screen), 15)
    return summary


def export(send, out, name, evidence, label=ALL):
    # The Editor also exports on shutdown. Preserve only the bytes produced by this button.
    pointer(send, operations(send, EXPORT))
    status = capture(send, out, name, evidence)
    match = re.fullmatch(re.escape(label) + r" · Exported (\d+) · (.+)", status["value"])
    check(match, status)
    path = Path(match[2])
    check(path.name == "wui-ops.json" and path.is_absolute() and path.resolve().is_relative_to(out / "host"), path)
    data = path.read_bytes()
    (out / (name + ".json")).write_bytes(data)
    rows = json.loads(data)
    check(len(rows) == int(match[1]) > 0, (status, rows))
    check(all(isinstance(r["time"], int) for r in rows), "expected integer milliseconds")
    check(all(a["seq"] < b["seq"] and a["time"] <= b["time"] for a, b in zip(rows, rows[1:])), rows)
    if label != ALL:
        check({r["window"] for r in rows} == {label}, rows)
    return rows, path


def keyboard(rows):
    return [r for r in rows if r["category"] == "input" and r["action"] == "key-activate"]


def rendered_keys(out, name, rows, evidence):
    # The read-only list paints text directly, newest first. The summary includes
    # the Export release collected on the frame after the file was written.
    summary = evidence[name]
    count = int(summary["label"].split()[0])
    x, y, width, height = summary["rect"]
    first = y + height + 4 + 40  # gap and two lines reserved for the export result
    image = ppm(out / "host" / (name + ".ppm"))
    result = {}
    for row in keyboard(rows):
        top = first + (count - 1 - rows.index(row)) * 24
        pixels = crop(image, (x, top, width, 20), margin=0)
        check(len(set(b"".join(pixels))) > 3, (name, "missing text", row))
        result[row["seq"]] = pixels
    return result


def exercise(send, out, evidence):
    asset = "materials/OperationsProbe.wphysmat"
    send("asset.create_physmat", path=asset, friction=.5, restitution=.1)
    open_asset(send, FLOAT_PANEL, asset)
    send("ui.detach", panel=FLOAT_PANEL)
    wait("independent material window", lambda: ui_node(send, FLOAT_PANEL, SAVE)["window"] != "main")
    evidence["windows"] = loaded(send("ui.windows"))
    activate(send, "operations", EXPORT, "Enter", evidence)
    activate(send, FLOAT_PANEL, SAVE, "Space", evidence)
    activate(send, "operations", EXPORT, "Enter", evidence)
    rows, path = export(send, out, "merged", evidence)
    keys = keyboard(rows)
    check(len(keys) == 3, keys)
    source = keys[1]["window"]
    check(re.fullmatch(r"float-\d+ / " + FLOAT_PANEL, source), keys)
    main = ("main", "operations", str(widget(EXPORT)))
    floating = (source, FLOAT_PANEL, str(widget(SAVE)))
    check([(r["window"], r["detail"], r["target"]) for r in keys] == [main, floating, main], keys)
    check(keys[0]["time"] < keys[1]["time"] < keys[2]["time"], keys)
    rendered = rendered_keys(out, "merged", rows, evidence)
    prefixes = [b"".join(line[:24 * 3] for line in pixels) for pixels in rendered.values()]
    check(prefixes[0] == prefixes[2] != prefixes[1], "missing or incorrect window prefixes on screen")
    evidence["keyboard"] = keys
    print("PASS: interleaved keyboard activations", keys, flush=True)

    select(send, source)
    detached, _ = export(send, out, "floating", evidence, source)
    check(detached == [r for r in rows if r["window"] == source], detached)
    check(evidence["floating"]["label"].startswith(f"{len(detached)} entries · "), evidence["floating"])
    select(send, "main")
    primary, _ = export(send, out, "main", evidence, "main")
    check(keyboard(primary) == [keys[0], keys[2]], primary)
    filtered = rendered_keys(out, "main", primary, evidence)
    filtered.update(rendered_keys(out, "floating", detached, evidence))
    check(filtered == rendered, "window filter changed or hid the displayed keyboard records")
    select(send, ALL)
    send("ui.attach", panel=FLOAT_PANEL)
    wait("reattached material editor", lambda: ui_node(send, FLOAT_PANEL, SAVE)["window"] == "main")
    evidence["reattached"] = loaded(send("ui.windows"))
    send("ui.activate", panel="operations")
    restored, _ = export(send, out, "docked", evidence)
    check(keyboard(restored) == keys, restored)
    check(rendered_keys(out, "docked", restored, evidence) == rendered, "reattaching changed visible records")
    print("PASS: per-window filtering and retained history after reattachment", flush=True)

    original, mode = path.read_bytes(), path.stat().st_mode
    try:
        path.chmod(stat.S_IREAD)
        pointer(send, operations(send, EXPORT))
        failed = capture(send, out, "failed", evidence)["value"]
        prefix = ALL + " · Export failed "
        failed_path, _, reason = failed.removeprefix(prefix).partition(" · ")
        check(failed.startswith(prefix) and Path(failed_path) == path and "read-only" in reason.lower(), failed)
        check(path.read_bytes() == original, "Failed export overwrote prior history")
    finally:
        path.chmod(mode)
    retry, _ = export(send, out, "retry", evidence)
    check(keyboard(retry) == keys and len(retry) > len(restored), retry)
    print("PASS: complete output path and reason on write failure, original preserved, retry succeeded")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", default="Release")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "row", "ratio": .35, "children": [
        {"type": "tabs", "panels": ["view"], "active": 0},
        {"type": "tabs", "panels": ["operations"], "active": 0}]}})
    with editor(exe, project, out, "operations", restore_layout=layout, language="en") as send:
        evidence = dict(pid=send.pid, inputs=[])
        try:
            exercise(send, out, evidence)
        finally:
            write(out / "evidence.json", evidence)


if __name__ == "__main__":
    main()
