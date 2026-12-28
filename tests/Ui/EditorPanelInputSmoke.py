"""Exercise material, rule-tile and cloth targets in a disposable native Editor.

python -B tests/Ui/EditorPanelInputSmoke.py --build build/x64-Debug --out build/panel-smoke
"""
import argparse
import json
import math
import re
from pathlib import Path
import time

from ContentBrowserMenuSmoke import check, editor, wait, widget
from GameUiSmoke import project_copy, stage


CHROME = "materials/pbr_chrome_rough.wmat"
GOLD = "materials/pbr_gold_mirror.wmat"
SECTION = "material.section.base"
SLIDER = "material.metallic"


def exercise(send, out):
    observations = []

    def material(path):
        value = send("material.get", path=path)
        return json.loads(value) if isinstance(value, str) else value

    def find(path, key):
        matches = [n for n in send("ui.tree") if n["panel"] == "material:" + path
                   and int(n["id"]) == widget(key) and n["visible"]]
        check(len(matches) <= 1, (path, key, matches))
        return matches[0] if matches else None

    def node(path, key):
        return wait(path + " " + key, lambda: find(path, key), 15)

    def point(n, fraction=.5):
        x, y, w, h = n["rect"]
        check(n["enabled"] and n["interactive"] and w > 1 and h > 1, n)
        return n["window"], round(x + w * fraction), round(y + h / 2)

    def mouse(event, pos, button="left"):
        window, x, y = pos
        send("ui.mouse." + event, window=window, button=button, x=x, y=y)
        time.sleep(.09)

    def open_panel(path):
        send("asset.open_material", path=path)
        header = node(path, SECTION)
        observations.append({"opened": path, "header": header})
        return point(header)

    def read(path):
        return float(node(path, SLIDER)["value"])

    def require_value(path, expected):
        wait(path + " UI value " + str(expected), lambda: math.isclose(read(path), expected, abs_tol=.0051))
        actual = material(path)
        check(math.isclose(actual["metallic"], expected, abs_tol=.0011), (path, actual, expected))
        observations.append({"path": path, "memory": actual, "ui": read(path)})

    try:
        header = open_panel(CHROME)
        chrome = material(CHROME)["metallic"]
        gold = material(GOLD)["metallic"]
        check(chrome > 0 and gold > 0 and chrome != gold, (chrome, gold))
        require_value(CHROME, chrome)
        slider = point(node(CHROME, SLIDER), .2)

        # Release over another child must not collapse the group or edit the slider.
        mouse("press", header)
        require_value(CHROME, chrome)
        mouse("move", slider)
        mouse("release", slider)
        require_value(CHROME, chrome)
        mouse("press", header)
        mouse("release", header)
        wait("base group collapsed", lambda: find(CHROME, SLIDER) is None)
        header = point(node(CHROME, SECTION))
        mouse("press", header)
        mouse("release", header)
        require_value(CHROME, chrome)

        # The two documents intentionally expose identical widget IDs.
        mouse("press", point(node(CHROME, SECTION)))
        other_header = open_panel(GOLD)
        mouse("release", other_header)
        require_value(GOLD, gold)
        open_panel(CHROME)
        require_value(CHROME, chrome)

        # A right press reverts the row immediately. Its release must not
        # reapply the revert after an independent edit of the backing object.
        slider = point(node(CHROME, SLIDER), .2)
        mouse("press", slider, "right")
        wait("metallic reset on press", lambda: material(CHROME)["metallic"] == 0)
        require_value(CHROME, 0)
        send("material.set", path=CHROME, metallic=chrome)
        require_value(CHROME, chrome)
        mouse("release", slider, "right")
        require_value(CHROME, chrome)

        # Drag the numeric bar and compare its accessibility readout with
        # the shared MaterialLibrary object. Then drive that object directly.
        mouse("press", slider)
        mouse("move", point(node(CHROME, SLIDER), .34))
        mouse("release", point(node(CHROME, SLIDER), .34))
        changed = wait("metallic change", lambda: (v if 0 < (v := material(CHROME)["metallic"]) < chrome else None))
        require_value(CHROME, changed)
        check(material(GOLD)["metallic"] == gold, "Chrome edit changed Gold")
        send("material.set", path=CHROME, metallic=chrome)
        require_value(CHROME, chrome)

        # Check that the preview keeps capture outside its image, then
        # releases it without activating the section under the pointer.
        image = node(CHROME, "material.preview")
        before = node(CHROME, "material.preview.camera")["value"]
        mouse("press", point(image))
        mouse("move", point(image, .65))
        wait("camera orbit", lambda: node(CHROME, "material.preview.camera")["value"] != before)
        inside = node(CHROME, "material.preview.camera")["value"]
        mouse("move", header)
        wait("orbit outside image", lambda: node(CHROME, "material.preview.camera")["value"] != inside)
        mouse("release", header)
        after = node(CHROME, "material.preview.camera")["value"]
        mouse("move", point(image))
        check(node(CHROME, "material.preview.camera")["value"] == after, "Preview capture stuck after release")
        observations.append({"camera": [before, inside, after]})
        require_value(CHROME, chrome)
        open_panel(GOLD)
        require_value(GOLD, gold)
    finally:
        (out / "panel-input.json").write_text(json.dumps(observations, ensure_ascii=False, indent=2), encoding="utf-8")
        (out / "panel-tree.json").write_text(json.dumps(send("ui.tree"), ensure_ascii=False, indent=2), encoding="utf-8")


RULE = "textures/characters/dungeon_autotile.wruletile"
FLAG = "cloth/flag.wcloth"


def button(send, event, pos, name="left"):
    window, x, y = pos
    send("ui.mouse." + event, window=window, button=name, x=x, y=y)
    time.sleep(.09)


def at(node, x=.5, y=.5):
    px, py, w, h = node["rect"]
    check(node["enabled"] and node["interactive"] and w > 1 and h > 1, node)
    return node["window"], round(px + w * x), round(py + h * y)


def click(send, node):
    pos = at(node)
    button(send, "press", pos)
    button(send, "release", pos)


def lookup(send, panel, key):
    matches = [n for n in send("ui.tree") if n["panel"] == panel
               and int(n["id"]) == widget(key) and n["visible"]]
    check(len(matches) <= 1, (panel, key, matches))
    return matches[0] if matches else None


def ui_node(send, panel, key):
    return wait(panel + " " + key, lambda: lookup(send, panel, key), 15)


def rule_values(file):
    rows = re.findall(r"Neighbors:\s*\[([0-9, ]+)\]", file.read_text(encoding="utf-8"))
    check(rows, file)
    return [[int(n) for n in row.split(",")] for row in rows]


def exercise_rule(send, project, out, reload=False):
    panel = "ruletile:" + RULE
    source = project / "assets" / RULE
    original = rule_values(source)
    send("asset.open", path=RULE)

    def get(key):
        return ui_node(send, panel, key)

    def neighbors():
        nodes = {n["id"]: n["value"] for n in send("ui.tree") if n["panel"] == panel and n["visible"]}
        return [int(nodes[widget("ruletile.rule.0.neighbor." + str(i))]) for i in range(8)]

    first = get("ruletile.rule.0.neighbor.0")
    second = get("ruletile.rule.0.neighbor.1")
    check(neighbors() == original[0], ("initial row", original[0], neighbors()))
    if reload:
        saved = json.loads((out / "rules.json").read_text(encoding="utf-8"))
        check(saved == original and saved[0] == neighbors(), ("independent reload", saved, original))
        return

    button(send, "press", at(first))
    for _ in range(4):
        check(neighbors() == original[0], "Rule advanced before release")
        time.sleep(.04)
    button(send, "move", at(second))
    button(send, "release", at(second))
    check(neighbors() == original[0], "Drag-in must not advance a neighbor")
    button(send, "press", at(first))
    time.sleep(.26)
    check(neighbors() == original[0], "Held press advanced a neighbor")
    button(send, "release", at(first))
    expected = [row.copy() for row in original]
    expected[0][0] = (expected[0][0] + 1) % 3
    wait("single rule change", lambda: neighbors() == expected[0])
    send("ui.invoke", window=second["window"], panel=panel, kind=second["kind"], id=second["id"])
    expected[0][1] = (expected[0][1] + 1) % 3
    wait("independent neighbor", lambda: neighbors() == expected[0])
    click(send, get("ruletile.save"))
    wait("rule document write", lambda: rule_values(source) == expected)
    (out / "rules.json").write_text(json.dumps(expected), encoding="utf-8")

    cells = ["ruletile.sandbox." + str(i) for i in range(3)]
    check(all(get(key)["value"] == "0" for key in cells), "Expected empty top edge")
    for name, value in (("left", "1"), ("right", "0")):
        button(send, "press", at(get(cells[0])), name)
        for key in cells[1:]:
            button(send, "move", at(get(key)), name)
        button(send, "release", at(get(cells[-1])), name)
        wait("sandbox stroke " + name, lambda: all(get(key)["value"] == value for key in cells))
    button(send, "press", at(first))
    button(send, "move", at(get(cells[0])))
    button(send, "release", at(get(cells[0])))
    check(get(cells[0])["value"] == "0" and neighbors() == expected[0], "Stroke leaked between controls")


def exercise_cloth(send, project, out):
    panel = "cloth:" + FLAG
    lines = (project / "assets" / FLAG).read_text(encoding="utf-8").splitlines()
    index = next(i for i, line in enumerate(lines) if line.startswith("Vertices:"))
    count = int(lines[index].split()[1])
    vertices = [tuple(map(float, line.split()[3:6])) for line in lines[index+1:index+1+count]]
    send("asset.open", path=FLAG)

    def get(key):
        return ui_node(send, panel, "cloth." + key)

    def status(key):
        return dict(v.split("=", 1) for v in get(key)["value"].split() if "=" in v)

    def camera():
        state = status("preview")
        return [float(state["center" + axis]) for axis in "XYZ"]

    preview = get("preview")
    wait("live cloth frames", lambda: int(status("timeline.status")["count"]) >= 8, 30)
    before = camera()
    button(send, "press", at(preview), "middle")
    wait("captured middle pan", lambda: status("preview")["gesture"] == "pan")
    button(send, "move", at(preview, .60), "middle")
    wait("cloth camera moved", lambda: math.dist(camera(), before) > 1e-5)
    first = camera()
    button(send, "move", at(preview, .70), "middle")
    wait("cloth camera stayed captured", lambda: math.dist(camera(), first) > 1e-5)
    button(send, "release", at(preview, .70), "middle")
    wait("cloth camera released", lambda: status("preview")["gesture"] == "none")
    after = camera()
    button(send, "move", at(preview))
    check(camera() == after, "Camera continued panning")

    chart = get("timeline.scrub")
    button(send, "press", at(chart, .15))
    wait("cloth review began", lambda: status("timeline.status")["mode"] == "review")
    start = int(status("timeline.status")["index"])
    button(send, "move", at(chart, .75))
    wait("cloth recording scrubbed", lambda: int(status("timeline.status")["index"]) > start)
    button(send, "release", at(chart, .75))
    wait("cloth review released", lambda: status("timeline.status")["dragging"] == "0")
    review = status("timeline.status")
    check(abs(int(review["index"]) - .75 * (int(review["count"]) - 1)) <= 1, review)
    click(send, get("timeline.live"))
    wait("cloth returned to live", lambda: status("timeline.status")["mode"] == "live")
    click(send, get("layout2d"))
    wait("2D layout", lambda: not lookup(send, panel, "cloth.preview"))
    pattern = get("pattern")
    check(int(status("pattern")["vertices"]) == count, "Wrong rest mesh")
    button(send, "press", at(pattern, .005, .005))
    button(send, "move", at(pattern, .5, .5))
    wait("UV selection still held", lambda: status("pattern")["gesture"] == "box")
    button(send, "move", at(pattern, .995, .995))
    button(send, "release", at(pattern, .995, .995))
    wait("UV selection equals the real rest mesh", lambda: int(status("pattern")["selected"]) == count)

    # Project the actual fixture UVs with the same normalized fit as ClothPattern.
    x, y, w, h = pattern["rect"]
    u, v, pin = zip(*vertices)
    scale = .96 * min(w, h) / max(max(u) - min(u), max(v) - min(v))
    samples = [u.index(min(u)), u.index(max(u))]
    check(pin[samples[0]] != pin[samples[1]], "Flag fixture needs a pinned and an unpinned edge")

    def read_pin(i):
        px = x + w/2 + scale * (u[i] - (min(u) + max(u))/2)
        py = y + h/2 + scale * (v[i] - (min(v) + max(v))/2)
        button(send, "move", (pattern["window"], round(px), round(py)))
        wait("hover real vertex " + str(i), lambda: int(status("pattern")["hover"]) == i)
        state = status("pattern")
        check(state["channel"] == "0", state)
        return float(state["weight"])

    original = [pin[i] for i in samples]
    check([read_pin(i) for i in samples] == original, "UV weights differ from the fixture")
    ramp = lookup(send, panel, "cloth.ramp")
    if not ramp:
        window, sx, sy = at(get("weights"))
        send("ui.wheel", window=window, x=sx, y=sy+90, delta=-20)
        ramp = get("ramp")
    click(send, ramp)
    wait("gradient armed", lambda: status("pattern")["armed"] == "1")
    distance = .3 * min(w, h) / w
    button(send, "press", at(pattern, .5 - distance))
    button(send, "move", at(pattern))
    wait("UV gradient still held", lambda: status("pattern")["gesture"] == "ramp")
    button(send, "release", at(pattern, .5 + distance))
    wait("gradient committed", lambda: status("pattern")["armed"] == "0" and get("undo")["enabled"])
    painted = [read_pin(i) for i in samples]
    check(painted == [0., 1.] and painted != original, ("gradient endpoints", painted, original))
    click(send, get("undo"))
    wait("gradient undo", lambda: get("redo")["enabled"])
    restored = [read_pin(i) for i in samples]
    check(restored == original, ("weight undo", restored, original))
    (out / "cloth.json").write_text(json.dumps(dict(camera=[before, first, after], review=review,
        vertices=count, sampled=samples, weights=[original, painted, restored]), indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), output, "Editor")
    project = project_copy(output)
    with editor(exe, project, output, "panel-input") as control:
        exercise(control, output)
        try:
            exercise_rule(control, project, output)
            exercise_cloth(control, project, output)
        finally:
            (output / "canvas-tree.json").write_text(json.dumps(control("ui.tree"), ensure_ascii=False, indent=2),
                                                     encoding="utf-8")
    with editor(exe, project, output, "panel-reload") as control:
        exercise_rule(control, project, output, reload=True)
    print("PASS: material round trip, rule activation and reload, sandbox, cloth pan, timeline, box and gradient undo")
