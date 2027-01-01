"""Open dynamic documents in a real Editor, move them, close twice and restore after restart."""
import argparse
import json
from pathlib import Path

from ContentBrowserMenuSmoke import check, editor, project_copy, stage, wait

PANELS = (
    "script:ui/showcase_actions.ui.luau",
    "prefab:prefabs/ExampleAreaEffector2D.wprefab",
    "atlas:textures/characters/dungeon_atlas.watlas",
    "anim:textures/characters/hero_walk.wanim",
    "tilemap:textures/characters/dungeon_room.wtilemap",
    "ruletile:textures/characters/dungeon_autotile.wruletile",
    "cloth:cloth/flag.wcloth",
    "model:models/cloth/copper_load.wmodel",
    "material:materials/pbr_gold_mirror.wmat",
    "script:scripts/levels/ScriptingShowcase.luau",
    "prefab:prefabs/ExampleBuoyancyWater2D.wprefab",
    "material:materials/pbr_chrome_rough.wmat",
)


def layout(send):
    value = send("state.dump")
    return (json.loads(value) if isinstance(value, str) else value)["panels"]


def state(send, panel):
    return next((item["state"] for item in layout(send)["attach"] if item["panel"] == panel), "hidden")


def top_pages(layout, key):
    pages = layout.get("floating", [])
    check(all(p.get("attached") and p["group"] == key for p in pages), (key, pages))
    ids = [p["panel"] for p in pages]
    check(len(set(ids)) == len(ids), (key, ids))
    return ids


def inspect(send, panel, mode, evidence):
    def read():
        nodes = [n for n in send("ui.tree") if n["panel"] == panel and n["visible"] and n["interactive"]
                 and n["enabled"] and n["kind"] not in ("panel", "tab", "tab-close", "title", "attach-tag", "attach-close")
                 and (n["window"] == "main") == (mode == "attached")]
        return nodes if nodes and state(send, panel) == mode else None

    actual = wait(panel + " " + mode, read, 12)
    evidence.append(dict(panel=panel, mode=mode, controls=len(actual), example=actual[0]))
    print(panel, mode, len(actual), actual[0]["kind"], flush=True)


def exercise(send, evidence):
    for invalid in ("script:", "material:", "no_such_panel", "plugin.panel.missing"):
        try:
            send("ui.open", panel=invalid)
        except AssertionError as error:
            check("unavailable" in str(error), error)
        else:
            raise AssertionError("Reported success without a panel: " + invalid)
    for i, panel in enumerate(PANELS):
        command = ("ui.activate", "ui.open", "ui.attach", "ui.detach")[i % 4]
        send(command, panel=panel)
        if command == "ui.detach":
            inspect(send, panel, "floating", evidence)
            send("ui.attach", panel=panel)
        inspect(send, panel, "attached", evidence)
        if i < 2:
            send("ui.detach", panel=panel)
            inspect(send, panel, "floating", evidence)
            send("ui.attach", panel=panel)
            inspect(send, panel, "attached", evidence)
        send("ui.close", panel=panel)
        wait("first close", lambda: state(send, panel) == "hidden")
        send("ui.close", panel=panel)
        check(state(send, panel) == "hidden", panel)
        send("ui.toggle", panel=panel)
        inspect(send, panel, "attached", evidence)
    # Closing an inactive dock tab must not activate it.
    send("ui.close", panel="memory")
    send("ui.close", panel="memory")
    check("memory" not in layout(send)["docked"], "memory")
    send("ui.detach", panel=PANELS[0])
    inspect(send, PANELS[0], "floating", evidence)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    evidence = []
    try:
        legacy = out / "windows.layout.json"
        with editor(exe, project, out, "windows") as send:
            initial = legacy.read_bytes()
            exercise(send, evidence)
        # The shared fixture copies the read-only v2 input to the new label.
        # Transfer the actual saved session alongside it for the new process.
        check(legacy.read_bytes() == initial, "Editor overwrote the v2 fixture")
        session = (out / "windows.layout.json.v4").read_bytes()
        saved = json.loads(session)
        check(saved["version"] == 4 and not saved["main_closed"], saved)
        check(top_pages(saved["main"], "main") == list(PANELS[1:]), saved)
        window, = saved["windows"]
        check(window["active"] == PANELS[0] and window["layout"]["root"]["panels"] == [PANELS[0]], window)
        check(not top_pages(window["layout"], window["key"]), window)
        (out / "restart.layout.json.v4").write_bytes(session)
        with editor(exe, project, out, "restart", restore_layout=legacy) as send:
            check("memory" not in layout(send)["docked"], "Inactive tab reopened after restart")
            for panel in PANELS:
                expected = "floating" if panel == PANELS[0] else "attached"
                check(state(send, panel) == expected, (panel, layout(send)))
                send("ui.activate", panel=panel)
                inspect(send, panel, expected, evidence)
        check((out / "restart.layout.json").read_bytes() == initial, "Restart overwrote the v2 fixture")
        check(not list(out.glob("*.layout.json.v3")), "Unexpected v3 session write")
    finally:
        (out / "windows.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: dynamic windows, multiple assets, idempotent close, detach, attach and independent restart")


if __name__ == "__main__":
    main()
