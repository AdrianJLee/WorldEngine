"""Asset draft regressions in an isolated example project and two fresh Editor processes.

python -B tests/Ui/EditorDraftAudioSmoke.py --build build/x64-Debug --out build/draft-smoke
"""
import argparse
import json
from pathlib import Path
import re
import time
import uuid

from AssetPreviewSmoke import crop, loaded, pixel_changes, ppm, write
from ContentBrowserMenuSmoke import check, editor, wait
from EditorLocalizationSmoke import click, stage
from EditorPanelInputSmoke import ui_node
from GameUiSmoke import project_copy


SOUND = "audio/events/footstep_player.wsound"
PHYS = "materials/AuditSurface.wphysmat"
OTHER = "materials/AuditSurfaceB.wphysmat"
VFX = "vfx/explosion.wvfx"
CURVE = "curves/ease_in_out.wcurve"
SEQ = "sequences/showcase_cinematic.wseq"


def evidence(send, root, name, panel):
    out = root.parent / "draft-evidence"
    out.mkdir(exist_ok=True)
    path = out / (name + ".ppm")
    send("capture.screen", path=path.as_posix())
    size = wait(name + " full screenshot", lambda: ppm(path), 15)[:2]
    tree = [n for n in send("ui.tree") if n["visible"] and n["panel"] == panel]
    check(tree, name)
    write(out / (name + ".json"), dict(pid=send.pid, size=size, panel=panel, nodes=tree))


def open_asset(send, panel, path):
    send("asset.open", path=path)
    send("ui.activate" if panel == "sequencer_panel" else "ui.attach", panel=panel)
    wait(panel, lambda: any(n["panel"] == panel and n["interactive"] and n["visible"]
                            for n in send("ui.tree")), 15)
    time.sleep(.2)


def pointer(send, node, fraction=.5, drag=0):
    x, y, w, h = node["hitRect"]
    check(node["enabled"] and w > 0 and h > 0, node)
    moves = [("move", 0), ("press", 0)]
    if drag:
        moves.extend([("move", drag / 2), ("move", drag)])
    for event, delta in moves + [("release", drag)]:
        send("ui.mouse." + event, window=node["window"], x=round(x + w * fraction + delta),
             y=round(y + h / 2), button="left")
        time.sleep(.09)


def key(send, node, code, ctrl=False):
    send("ui.key", id=node["id"], panel=node["panel"], window=node["window"],
         kind=node["kind"], key=code, ctrl=int(ctrl))
    time.sleep(.13)


def button(send, panel, label):
    return wait(label, lambda: next((n for n in send("ui.tree")
                if n["visible"] and n["panel"] == panel and n["label"] == label and n["interactive"]), None))


def value(path, field):
    return float(re.search(r"(?m)^\s*" + field + r":\s*([\d.eE+-]+)", path.read_text(encoding="utf-8"))[1])


def scene_dirty(send):
    return loaded(send("state.dump"))["dirty"]


def asset_copy(source, field):
    # Preserve the real authoring payload while giving a second test asset its own identity.
    number = uuid.uuid4().int & ((1 << 64) - 1)
    identifier = hex(number) if field == "AssetId" else str(number)
    data, matches = re.subn(rb"(?m)^" + field.encode() + rb":\s*[^\r\n]+",
                            f"{field}: {identifier}".encode(), source, count=1)
    check(matches == 1, field)
    return data


def event_bus(send):
    events = loaded(send("audio.list_events"))["events"]
    return next(event["bus"] for event in events if event["id"] == "footstep_player")


def sound(send, root, reload=False):
    panel = "sound_event_editor"
    source = root / SOUND
    original = source.read_bytes()
    open_asset(send, panel, SOUND)
    get = lambda name: ui_node(send, panel, "se." + name)
    if reload:
        check(value(source, "BusId") == event_bus(send) == 5, "saved event did not reload independently")
        check(get("prop.bus")["value"] == "Ambience", get("prop.bus"))
        return
    check(event_bus(send) == value(source, "BusId") == 2, "wrong audio fixture")
    pointer(send, button(send, panel, "Ambience"))
    wait("bus edit", lambda: get("prop.bus")["value"] == "Ambience")
    voices = {}

    def audition(action, name):
        pointer(send, get(action))
        stats = loaded(send("audio.get_stats"))
        check(stats["initialized"] and stats["physical_voices"] > 0, (name, stats))
        check(source.read_bytes() == original and event_bus(send) == 2, name)
        voices[name] = dict(bus=event_bus(send), disk=value(source, "BusId"), stats=stats)

    audition("top.play", "inspector")
    audition("v.play.0", "slice")
    evidence(send, root, "audition", panel)
    pointer(send, button(send, panel, "YAML"))
    code = get("code.editor_state")
    audition("top.play", "yaml")
    write(root.parent / "draft-evidence" / "voices.json", voices)
    pointer(send, code)
    key(send, code, "A", True)
    key(send, code, "Backspace")
    wait("empty code buffer", lambda: get("code.editor_state")["value"].startswith("1 lines"))
    pointer(send, get("top.save"))
    pointer(send, get("top.play"))
    check(source.read_bytes() == original and event_bus(send) == 2, "invalid source overwrote event")
    evidence(send, root, "invalid-yaml", panel)
    pointer(send, button(send, panel, "Inspector"))
    check(get("code.editor_state")["value"].startswith("1 lines"), "invalid YAML was discarded")
    open_asset(send, panel, "audio/events/ui_click.wsound")
    wait("other audio event", lambda: get("prop.bus")["value"] == "UI")
    open_asset(send, panel, SOUND)
    check(get("code.editor_state")["value"].startswith("1 lines"), "switch discarded invalid YAML")
    pointer(send, get("code.editor_state"))
    key(send, code, "Z", True)
    wait("undo invalid source", lambda: not get("code.editor_state")["value"].startswith("1 lines"))
    pointer(send, get("top.save"))
    wait("explicit event save", lambda: value(source, "BusId") == 5 and event_bus(send) == 5)
    check("*" not in get("top.save")["label"], "saved event still dirty")


def physics(send, root, expected=None):
    panel = "physics_material_editor"
    if expected is None:
        send("asset.create_physmat", path=PHYS, friction=.5, restitution=.1)
        send("asset.create_physmat", path=OTHER, friction=.25, restitution=.2)
    open_asset(send, panel, PHYS)
    get = lambda name: ui_node(send, panel, "pmat." + name)
    read = lambda: float(get("slider.f")["value"])
    if expected is not None:
        check(read() == expected, "physics material reload")
        return expected
    original = (root / PHYS).read_bytes()
    untouched = (root / OTHER).read_bytes()
    pointer(send, get("sw.rescan"))
    check(read() == .5, "wrong material")
    pointer(send, get("slider.f"), .82)
    changed = read()
    check(abs(changed - 1.64) < .01, changed)
    for name, expected_value in (("AuditSurface", changed), ("AuditSurfaceB", .25), ("AuditSurface", changed)):
        pointer(send, button(send, panel, name))
        wait("material " + name, lambda: read() == expected_value)
    evidence(send, root, "material-return", panel)
    pointer(send, get("undo"))
    check(read() == .5, "missing per-material undo")
    pointer(send, get("redo"))
    check(read() == changed and (root / PHYS).read_bytes() == original, "redo or write isolation")
    pointer(send, get("reset"))
    check(read() == .5 and float(get("slider.r")["value"]) == 0, "wrong material defaults")
    pointer(send, get("undo"))
    check(read() == changed and float(get("slider.r")["value"]) == .1, "cannot undo material reset")
    # Simulate a separate author updating the same asset before the save.
    external = original + b"\n# external edit\n"
    (root / PHYS).write_bytes(external)
    pointer(send, get("btn.save"))
    check(read() == changed and "*" in get("btn.save")["label"], "failed save cleared draft")
    check((root / PHYS).read_bytes() == external, "failed save replaced external revision")
    (root / PHYS).write_bytes(original)
    pointer(send, get("btn.save"))
    wait("material write", lambda: abs(value(root / PHYS, "Friction") - changed) < .001)
    check((root / OTHER).read_bytes() == untouched, "saved wrong material")
    return changed


def check_preview(send, root):
    # The offscreen texture contains the effect and static grid, without toolbar or clock labels.
    out = root.parent / "draft-evidence"
    frames = []
    for i in range(2):
        time.sleep(.35)
        file = out / f"particle-frame-{i}.ppm"
        send("capture.texture", kind="vfx-preview", panel="particle_editor", path=file.as_posix())
        frame = wait("particle preview texture", lambda: ppm(file), 15)
        frames.append(crop(frame, (0, 0, *frame[:2])))
    changed = pixel_changes(*frames)
    check(changed > 0, "newly saved emission produced no motion in the rendered effect")
    write(out / "particle-motion.json", dict(pid=send.pid, changedPixels=changed))


def particles(send, root, expected=None):
    panel = "particle_editor"
    get = lambda name: ui_node(send, panel, "vfx." + name)
    if expected:
        path, rate = expected
        open_asset(send, panel, path)
        check(float(get("mod.val_0")["value"]) == rate, "reloaded emission rate")
        evidence(send, root, "reloaded-effect", panel)
        check_preview(send, root)
        return
    open_asset(send, panel, VFX)
    original = (root / VFX).read_bytes()
    old_duration = float(get("tl.duration")["value"])
    pointer(send, get("tl.duration"), drag=12)
    edited_duration = float(get("tl.duration")["value"])
    check(old_duration != edited_duration, "duration edit")
    existing = (root / VFX).with_name("new_particle.wvfx")
    if not existing.exists():
        existing.write_bytes(asset_copy(original, "Guid"))
    existing_before = existing.read_bytes()
    before = set(root.rglob("*.wvfx"))
    pointer(send, get("bar.new"))
    original_rate = float(get("mod.val_0")["value"])
    pointer(send, get("mod.val_0"), drag=17)
    rate = float(get("mod.val_0")["value"])
    check(rate > original_rate, "emission rate edit")
    pointer(send, get("bar.save"))
    evidence(send, root, "effect-dialog", panel)
    pointer(send, get("save.cancel"))
    check(set(root.rglob("*.wvfx")) == before, "cancel created an effect")
    pointer(send, get("bar.save"))
    pointer(send, get("save.confirm"))
    new_files = wait("first particle save", lambda: set(root.rglob("*.wvfx")) - before)
    check(len(new_files) == 1 and existing.read_bytes() == existing_before, new_files)
    target = next(iter(new_files))
    check(value(target, "Guid") > 0 and value(target, "FormatVersion") == 1, target)
    check(value(target, "EmissionRate") == rate, "emission rate not persisted")
    open_asset(send, panel, VFX)
    check(float(get("tl.duration")["value"]) == edited_duration, "old effect draft lost")
    pointer(send, get("bar.undo"))
    check(float(get("tl.duration")["value"]) == old_duration, "old effect undo lost")
    check("*" not in get("bar.save")["label"], "particle undo changed unrelated serialized fields")
    check((root / VFX).read_bytes() == original, "preview wrote the old effect")
    evidence(send, root, "effect-after-undo", panel)
    return target.relative_to(root).as_posix(), rate


def curve(send, root, reload=False):
    panel = "curve_editor"
    source = root / CURVE
    sibling = source.with_name("audit-other.wcurve")
    if not reload:
        sibling.write_bytes(source.read_bytes())
    open_asset(send, panel, CURVE)
    count = lambda: sum(n["visible"] and n["panel"] == panel and n["kind"] == "drag"
                        and n["label"].startswith("Keyframe ") for n in send("ui.tree"))
    if reload:
        check(count() == 3, "new curve key not loaded")
        return
    check(count() == 2, "curve fixture")
    check(not scene_dirty(send), "scene already dirty before curve edit")
    pointer(send, button(send, panel, "Add Key at Sample Time"))
    wait("new curve key", lambda: count() == 3)
    check(not scene_dirty(send), "standalone key insertion dirtied the scene")
    open_asset(send, panel, sibling.relative_to(root).as_posix())
    check(count() == 2, "curve B")
    open_asset(send, panel, CURVE)
    check(count() == 3 and source.read_bytes() == sibling.read_bytes(), "curve switch")
    evidence(send, root, "curve-return", panel)
    for action, expected in (("undo", 2), ("redo", 3)):
        pointer(send, ui_node(send, panel, "curve." + action))
        wait("curve " + action + " through toolbar", lambda: count() == expected)
        check(not scene_dirty(send), "curve history routed to the scene")
    pointer(send, button(send, panel, "Save"))
    wait("saved curve", lambda: source.read_text(encoding="utf-8").count("Time:") == 3)
    check(not scene_dirty(send), "standalone curve save dirtied the scene")
    evidence(send, root, "curve-after-history", panel)


def sequence(send, root):
    panel = "sequencer_panel"
    source = root / SEQ
    other = source.with_name("audit-other.wseq")
    broken = source.with_name("audit-broken.wseq")
    original = source.read_bytes()
    other.write_bytes(asset_copy(original, "AssetId").replace(b"ShowcaseCinematic", b"OtherCinematic"))
    broken.write_bytes(asset_copy(original[:original.index(b"Location: [") + len(b"Location: [")], "AssetId"))
    get = lambda name: ui_node(send, panel, "seq." + name)
    open_asset(send, panel, SEQ)
    pointer(send, get("scrub.bar"), .28)
    playhead = float(get("scrub.bar")["value"])
    check(playhead > 0, "sequence playhead did not move")
    pointer(send, get("row.addk.1.0.0"))
    wait("sequence keyframe insertion", lambda: get("btn.save")["enabled"])
    marker = get("key.1.0.1")["label"]
    check(abs(float(re.search(r"@ ([.\d]+)s", marker)[1]) - playhead) < .01, (marker, playhead))
    open_asset(send, panel, other.relative_to(root).as_posix())
    check(not get("btn.save")["enabled"], "sequence B inherited dirty state")
    open_asset(send, panel, SEQ)
    check(get("btn.save")["enabled"], "sequence A lost draft")
    check(float(get("scrub.bar")["value"]) == playhead, "lost sequence playhead")
    pointer(send, get("btn.more"))
    evidence(send, root, "sequence-before-undo", panel)
    pointer(send, get("more.undo"))
    evidence(send, root, "sequence-after-undo", panel)
    wait("sequence undo", lambda: not get("btn.save")["enabled"])
    pointer(send, get("btn.more"))
    pointer(send, get("more.redo"))
    wait("sequence redo", lambda: get("btn.save")["enabled"])
    check(get("key.1.0.1")["label"] == marker, "redo did not restore transform key")
    for action, dirty in (("undo", False), ("redo", True)):
        click(send, "menu.edit")
        click(send, "menu.edit." + action)
        wait("sequence " + action + " through Edit", lambda: get("btn.save")["enabled"] == dirty)
    check(get("key.1.0.1")["label"] == marker, "shell redo did not restore transform key")
    pointer(send, get("btn.addtrack"))
    pointer(send, get("menu.ev"))
    open_asset(send, panel, broken.relative_to(root).as_posix())
    check(get("btn.save")["enabled"] and source.read_bytes() == original, "bad open discarded draft")
    check(float(get("scrub.bar")["value"]) == playhead, "bad open moved playhead")
    check(get("key.1.0.1")["label"] == marker, "bad open changed transform track")
    evidence(send, root, "after-failed-sequence", panel)
    pointer(send, get("btn.save"))
    wait("sequence write", lambda: b"TriggerAudio" in source.read_bytes())
    for field in (b"PlayHeadTurnAudio", b"ResetAimBlend", b"TransformTracks", b"CameraTracks", b"MorphTracks"):
        check(field in source.read_bytes(), field)
    check(source.read_bytes().count(b"Location:") == original.count(b"Location:") + 1, "keyframe not saved")
    return marker


def invalid_keys(send, root, marker):
    # Syntactically valid YAML must not silently replace malformed transforms with defaults.
    source = root / SEQ
    data = source.read_bytes()
    panel = "sequencer_panel"
    for case, vector in (("short", b"[0, 1]"), ("non-finite", b"[.nan, 0, 1]")):
        broken = source.with_name(f"audit-{case}.wseq")
        payload, count = re.subn(rb"Location: \[[^\]]+\]", b"Location: " + vector, data, count=1)
        check(count == 1, case)
        broken.write_bytes(asset_copy(payload, "AssetId"))
        pointer(send, ui_node(send, panel, "seq.scrub.bar"), .24)
        before = float(ui_node(send, panel, "seq.scrub.bar")["value"])
        check(before > 0, case)
        open_asset(send, panel, broken.relative_to(root).as_posix())
        check(float(ui_node(send, panel, "seq.scrub.bar")["value"]) == before, case)
        check(ui_node(send, panel, "seq.key.1.0.1")["label"] == marker, case)
        check(source.read_bytes() == data, case)


def main():
    parser = argparse.ArgumentParser()
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--build", type=Path)
    group.add_argument("--exe", type=Path)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    cases = ("sound", "physics", "particles", "curve", "sequence")
    parser.add_argument("--cases", choices=cases, nargs="+", default=cases)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = args.exe.resolve() if args.exe else stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    root = project / "assets"
    results = dict(cases=list(args.cases))
    with editor(exe, project, out, "drafts", language="en-US") as send:
        if "sound" in args.cases:
            sound(send, root)
        if "physics" in args.cases:
            results["friction"] = physics(send, root)
        if "particles" in args.cases:
            results["effect"] = particles(send, root)
        if "curve" in args.cases:
            curve(send, root)
        if "sequence" in args.cases:
            results["key"] = sequence(send, root)
        results["first"] = send.pid
    with editor(exe, project, out, "reload", language="en-US") as send:
        if "sound" in args.cases:
            sound(send, root, True)
            results["bus"] = event_bus(send)
        if "physics" in args.cases:
            physics(send, root, results["friction"])
        if "particles" in args.cases:
            particles(send, root, results["effect"])
        if "curve" in args.cases:
            curve(send, root, True)
        if "sequence" in args.cases:
            open_asset(send, "sequencer_panel", SEQ)
            check(not ui_node(send, "sequencer_panel", "seq.btn.save")["enabled"], "sequence reload")
            check(ui_node(send, "sequencer_panel", "seq.key.1.0.1")["label"] == results["key"], "keyframe not reloaded")
            invalid_keys(send, root, results["key"])
        results["reload"] = send.pid
    (out / "result.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print("PASS: independent asset editing and reload: " + ", ".join(args.cases))


if __name__ == "__main__":
    main()
