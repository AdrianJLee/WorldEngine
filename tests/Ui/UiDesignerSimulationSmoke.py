"""Exercise actual designer drafts, independent simulation and both layout formats on a private Editor."""
import argparse
import json
from pathlib import Path
import time

from ContentBrowserMenuSmoke import editor, stage, project_copy, check, wait, widget


def exercise(send, project, out, path):
    file = project / "assets" / path
    original = file.read_bytes()
    send("asset.open", path=path)

    def nodes():
        return [n for n in send("ui.tree") if n["visible"]]

    def button(key):
        return next((n for n in nodes() if n["id"] == widget("ui_designer." + key)
                     and n["panel"] == "ui_designer" and n["enabled"]), None)

    def invoke(node, cmd="ui.invoke", **kwargs):
        send(cmd, panel=node["panel"], window=node["window"], id=node["id"], kind=node["kind"], **kwargs)

    def press(key):
        invoke(wait(key, lambda: button(key)))

    def simulated():
        return next((n for n in nodes() if n["panel"].startswith("UiSimulation/")
                     and n["page"] == "ShowcaseActions" and n["kind"] == "button"), None)

    def field():
        return next((n for n in nodes() if n["panel"] == "ui_designer" and n["kind"] == "text-field"
                     and n["value"] == "Activate Switches"), None)

    def snapshot():
        return send("ui.authoring.snapshot", path=path)

    def capture(label):
        target = out / "host" / (file.name + "." + label + ".ppm")
        send("capture.screen", path=target.as_posix())
        wait("screenshot", lambda: target.exists() and target.stat().st_size > 1024)
        (out / (file.name + "." + label + ".json")).write_text(
            json.dumps(nodes(), ensure_ascii=False, indent=2), encoding="utf-8")

    wait("designer properties", field, 20)
    before = snapshot()
    check(not before["dirty"], before["revision"])
    capture("design")
    press("sim.run")
    control = wait("simulated button", simulated, 10)
    print("simulating", path, control["label"], control["hitRect"], flush=True)
    invoke(control)
    wait("local request and source action", lambda: button("sim.locate"))
    check(snapshot()["revision"] == before["revision"], "UI request changed the draft")
    press("sim.design")
    wait("design page", lambda: not simulated())
    invoke(wait("label", field), "ui.type", text="测试")
    changed = wait("label edit in document", lambda: (s if (s := snapshot())["dirty"] and "测试" in s["layout"] else None))
    check(file.read_bytes() == original, "typing wrote the source")
    press("sim.run")
    live = wait("hot replacement in simulation", lambda: (s if (s := simulated()) and "测试" in s["label"] else None))
    check(live["panel"] == control["panel"] and live["id"] == control["id"], "simple edit restarted simulation")
    check(button("sim.locate"), "local request history was lost")
    capture("simulate")
    press("sim.stop")
    wait("stop", lambda: not simulated() and not button("sim.stop"))
    press("undo")
    wait("undo in document and inspector", lambda: field() and "测试" not in snapshot()["layout"])
    press("redo")
    wait("redo in document", lambda: "测试" in snapshot()["layout"])
    press("save")
    wait("explicit save", lambda: not snapshot()["dirty"] and file.read_bytes() != original)
    print("saved", path, changed["revision"], flush=True)
    return snapshot()["layout"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    saved = {}
    with editor(exe, project, out, "designer") as send:
        for path in ("ui/showcase_actions.wui", "ui/showcase_actions.ui.luau"):
            saved[path] = exercise(send, project, out, path)
    with editor(exe, project, out, "reload") as send:
        for path, layout in saved.items():
            doc = send("ui.authoring.snapshot", path=path)
            check(not doc["dirty"] and doc["layout"] == layout, path)
    print("PASS: both formats, simulation, recorded request, Chinese text, hot update, history, explicit save and independent reload")


if __name__ == "__main__":
    main()
