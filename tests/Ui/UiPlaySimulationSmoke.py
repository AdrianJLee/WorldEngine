"""Check Play and the UI designer simulation together in both startup orders."""
import argparse
import json
from pathlib import Path
import re

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait, widget


HUD = "ui/hud.wui"
DESIGNER = "ui_designer"
LEVEL = "GameUiShowcase"
ACTORS = ("Wayfarer", "Target Cube")
FIELDS = ("hp_value", "hp_bar", "enemy_value", "heal_count", "attack_button", "heal_button")
FLOAT_SIZE = (1440, 900)


def exercise(send, project, out, order, evidence):
    assets = project / "assets"
    scene = assets / "scenes" / (LEVEL + ".wlevel")
    send("scene.open", path=scene.as_posix())

    def read(command, **args):
        reply = send(command, **args)
        return json.loads(reply) if isinstance(reply, str) else reply

    wait("duel actors", lambda: set(ACTORS) <= {e["name"] for e in read("scene.list")}, 30)

    def health():
        return {name: read("scene.get", name=name, component="HealthComponent")["component"]["fields"]
                for name in ACTORS}

    baseline = health()
    check(all(e["CurrentHealth"] == e["MaxHealth"] > 0 for e in baseline.values()), baseline)
    initial = read("ui.authoring.snapshot", path=HUD)
    check(not initial["dirty"], "expected an unmodified HUD")

    def nodes():
        return [n for n in send("ui.tree") if n["visible"]]

    def toolbar(action, enabled=True):
        key = widget("ui_designer.sim." + action)
        return next((n for n in nodes() if n["panel"] == DESIGNER and n["id"] == key
                     and n["enabled"] == enabled), None)

    def invoke(node):
        check(node["enabled"] and node["interactive"], node)
        send("ui.invoke", window=node["window"], panel=node["panel"], kind=node["kind"], id=node["id"])

    def press(action):
        invoke(wait("designer " + action, lambda: toolbar(action), 15))

    def hud(tree, simulation, window=None):
        page = {}
        for n in tree:
            if n["page"] != "HUD" or (window is not None and n["window"] != window):
                continue
            if not (n["panel"].startswith("UiSimulation/") if simulation else n["panel"] == "HUD"):
                continue
            alias = n["path"].rsplit(".", 1)[-1]
            if alias in FIELDS:
                check(alias not in page, ("duplicate HUD control", alias, n))
                page[alias] = n
        return page if len(page) == len(FIELDS) else None

    def display(page):
        return {name: page[name]["value"] for name in FIELDS[:4]}

    def matches(page, actors):
        for actor, field in zip(ACTORS, ("hp_value", "enemy_value")):
            hp = actors[actor]
            if page[field]["value"] != f'{hp["CurrentHealth"]:.0f} / {hp["MaxHealth"]:.0f}':
                return False
        hero = actors[ACTORS[0]]
        return abs(float(page["hp_bar"]["value"]) - hero["CurrentHealth"] / hero["MaxHealth"]) < .001

    def both():
        tree = nodes()
        game = hud(tree, False, "main")
        sim = hud(tree, True, "float:" + DESIGNER)
        if not game or not sim:
            return None
        check(game["heal_button"]["mount"] != sim["heal_button"]["mount"], "shared window mount")
        check(all(game[key]["id"] != sim[key]["id"] for key in FIELDS), "shared page instance")
        return game, sim

    def observe(label, actors, expected_sim):
        def probe():
            pages = both()
            if pages and matches(pages[0], actors) and display(pages[1]) == expected_sim:
                return pages
            return None

        game, sim = wait(label, probe, 15)
        check(health() == actors, ("unexpected live component change", label))
        evidence["steps"].append(dict(stage=label, actors=actors, play=game, simulation=sim))
        print(order, label, display(game), display(sim), flush=True)
        return game, sim

    def detach():
        send("ui.detach", panel=DESIGNER)
        send("ui.resize", panel=DESIGNER, width=FLOAT_SIZE[0], height=FLOAT_SIZE[1])
        wait("floating simulation", lambda: hud(nodes(), True, "float:" + DESIGNER), 15)

    def simulate():
        send("asset.open", path=HUD)
        press("run")
        page = wait("simulation in designer", lambda: hud(nodes(), True, "main"), 15)
        evidence["simulationId"] = page["heal_button"]["id"]
        if order == "simulation-first":
            wait("capture disabled outside Play", lambda: toolbar("capture", False))
        detach()
        return display(page)

    def play():
        send("play.enter")
        wait("real Play HUD", lambda: hud(nodes(), False, "main"), 30)
        check(health() == baseline, "Play did not start from the authored actors")

    if order == "simulation-first":
        authored = simulate()
        play()
    else:
        play()
        authored = simulate()
    game, sim = observe("coexisting", baseline, authored)
    check(sim["heal_button"]["id"] == evidence["simulationId"], "starting Play replaced the simulation")
    check(not game["heal_button"]["enabled"] and sim["heal_button"]["enabled"], "live disable leaked")
    flasks = int(game["heal_count"]["value"].split()[-1])
    check(flasks > 0, "the real duel needs at least one flask")
    invoke(game["attack_button"])

    def wounded():
        actors = health()
        return actors if all(0 < hp["CurrentHealth"] < hp["MaxHealth"] for hp in actors.values()) else None

    injury = wait("real Strike changes both Health components", wounded, 15)
    game, _ = observe("wounded", injury, authored)
    check(game["heal_button"]["enabled"], "live healing is not available")
    captured = display(game)
    check(captured != authored, "no distinct Play values to capture")
    press("capture")
    observe("captured", injury, captured)
    for name, command in (("play", "capture.screen"), ("simulation", "capture.float")):
        target = out / "host" / f"{order}-{name}.ppm"
        send(command, panel=DESIGNER, path=target.as_posix())
        def complete_frame():
            if not target.is_file():
                return None
            with target.open("rb") as stream:
                magic, dimensions, maximum = (stream.readline() for _ in range(3))
                if not maximum.endswith(b"\n"):
                    return None
                check(magic == b"P6\n" and maximum == b"255\n", target)
                width, height = map(int, dimensions.split())
                check(width > 0 and height > 0, dimensions)
                return (width, height) if target.stat().st_size == stream.tell() + 3 * width * height else None

        size = wait(name + " screenshot", complete_frame, 15)
        if name == "simulation":
            check(size == FLOAT_SIZE, ("Capture used the wrong window", size, FLOAT_SIZE))
        evidence.setdefault("captures", {})[name] = size

    # ops.tail belongs to the main WUI context. Attach the same simulation
    # there to verify the exact recorded request, then restore both surfaces.
    send("ui.attach", panel=DESIGNER)
    attached = wait("attached simulation", lambda: hud(nodes(), True, "main"), 15)
    check(attached["heal_button"]["id"] == evidence["simulationId"], "attaching replaced the simulation")
    check(display(attached) == captured and not toolbar("locate"), "lost capture or unexpected prior request")
    invoke(attached["heal_button"])
    wait("local request history", lambda: toolbar("locate"))
    record = " simulation/record heal_button duel.heal"
    evidence["ops"] = send("ops.tail", count=100).splitlines()
    check(sum(line.endswith(record) for line in evidence["ops"]) == 1, evidence["ops"])
    check(health() == injury, "simulated Heal mutated gameplay")
    detach()
    game, _ = observe("recorded-only", injury, captured)
    check(display(game) == captured, "simulation consumed a Play flask")

    # The same action in Play must restore health and consume one live flask.
    # The captured presentation is a snapshot, not a live data binding.
    def restored():
        actors = health()
        return actors if actors[ACTORS[0]]["CurrentHealth"] == baseline[ACTORS[0]]["MaxHealth"] else None

    invoke(game["heal_button"])
    healed = wait("real Heal restores health", restored, 15)
    check(healed[ACTORS[1]] == injury[ACTORS[1]], "Heal affected the target")
    game, _ = observe("healed", healed, captured)
    check(int(game["heal_count"]["value"].split()[-1]) == flasks - 1, display(game))
    press("capture")
    observe("cleared", healed, authored)
    press("stop")
    wait("simulation stopped", lambda: not hud(nodes(), True) and not toolbar("stop"))
    live = wait("live HUD after simulation shutdown", lambda: hud(nodes(), False, "main"))
    check(display(live) == display(game) and health() == healed, "stopping simulation changed Play")
    invoke(live["attack_button"])
    wait("Play still accepts input", lambda: health()[ACTORS[1]]["CurrentHealth"]
         < healed[ACTORS[1]]["CurrentHealth"], 15)
    send("play.exit")
    wait("editor scene restored", lambda: not hud(nodes(), False) and health() == baseline, 20)
    final = read("ui.authoring.snapshot", path=HUD)
    check(not final["dirty"] and initial["layout"] == final["layout"], "Play values entered the UI draft")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    for order in ("play-first", "simulation-first"):
        case = out / order
        case.mkdir()
        project = project_copy(case)
        manifest = project / "project.we.yaml"
        config, count = re.subn(r"(?m)^renderer:.*$", "renderer: " + args.backend,
                                manifest.read_text(encoding="utf-8"))
        check(count == 1, "No unique renderer in example manifest")
        manifest.write_text(config, encoding="utf-8")
        assets = project / "assets"
        sources = [assets / HUD, assets / "scenes" / (LEVEL + ".wlevel"),
                   *(assets / "levels" / LEVEL / "entities").glob("*.entity")]
        original = {path: path.read_bytes() for path in sources}
        evidence = dict(order=order, scene=LEVEL, backend=args.backend, steps=[])
        try:
            with editor(exe, project, case, order) as send:
                try:
                    exercise(send, project, out, order, evidence)
                except Exception as error:
                    evidence["error"] = str(error)
                    try:
                        evidence["failureTree"] = send("ui.tree")
                        evidence["failureOps"] = send("ops.tail", count=100)
                    except Exception as diagnostic:
                        evidence["diagnosticError"] = str(diagnostic)
                    raise
            log = (case / (order + ".log")).read_text(encoding="utf-8", errors="replace")
            check("RHI backend initialized: " + args.backend in log, "Unexpected editor backend")
            check("VUID-" not in log and "DEVICE_LOST" not in log, "Rendering diagnostics in " + order)
            check(all(path.read_bytes() == data for path, data in original.items()), "source assets changed")
            evidence["passed"] = True
        finally:
            (case / "evidence.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: both Play/simulation orders, snapshot, isolated request, live healing and shutdown")


if __name__ == "__main__":
    main()
