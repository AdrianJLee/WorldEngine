"""Exercise real close, partial failure and abnormal-exit recovery in a staged example project."""
import argparse
import json
from pathlib import Path
import time

from ContentBrowserMenuSmoke import editor, check, wait, widget
from EditorLocalizationSmoke import stage
from EditorDraftAudioSmoke import open_asset, pointer, value
from EditorPanelInputSmoke import ui_node
from GameUiSmoke import project_copy

PANEL = "physics_material_editor"
FILES = tuple("materials/Recovery" + letter + ".wphysmat" for letter in "ABC")


def visible(send, name):
    return next((n for n in send("ui.tree") if n["visible"] and n["id"] == widget(name)), None)


def click(send, name):
    pointer(send, wait(name, lambda: visible(send, name), 12))
    time.sleep(.12)


def close(send):
    try:
        send("ui.close", panel=PANEL)
    except AssertionError as err:
        if "waiting for confirmation" not in str(err):
            raise
    wait("close confirmation", lambda: visible(send, "draft.cancel"))


def friction(send):
    return float(ui_node(send, PANEL, "pmat.slider.f")["value"])


def capture(send, out, name):
    path = out / "host" / (name + ".ppm")
    send("capture.screen", path=path.as_posix())
    wait(name, lambda: path.exists() and path.stat().st_size > 1024)
    (out / (name + ".json")).write_text(json.dumps(send("ui.tree"), ensure_ascii=False), encoding="utf-8")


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
    files = [project / "assets" / name for name in FILES]
    copies = lambda: list(out.glob("recovery.layout.json.workspaces/recovery/*/session-*/*.wedraft"))
    session = lambda **kwargs: editor(exe, project, out, "recovery", language="zh-CN", **kwargs)
    readings = []
    with session(interrupt_for_recovery=True) as send:
        first = send.pid
        for i, name in enumerate(FILES):
            send("asset.create_physmat", path=name, friction=.5, restitution=.1)
            open_asset(send, PANEL, name)
            pointer(send, ui_node(send, PANEL, "pmat.slider.f"), .61 + i * .1)
            readings.append(friction(send))
            check(readings[-1] > 1 and value(files[i], "Friction") == .5, (i, readings))
        originals = [f.read_bytes() for f in files]
        wait("three durable snapshots", lambda: len(copies()) == 3, 15)
        close(send)
        capture(send, out, "close-confirm")
        click(send, "draft.cancel")
        check(friction(send) == readings[2], "cancel lost current input")
        send("ui.detach", panel=PANEL)
        wait("detached draft", lambda: ui_node(send, PANEL, "pmat.slider.f")["window"] != "main")
        check(friction(send) == readings[2], "detach lost the draft")
        send("ui.attach", panel=PANEL)
        wait("reattached draft", lambda: ui_node(send, PANEL, "pmat.slider.f")["window"] == "main")
        check(friction(send) == readings[2], "reattach lost the draft")
        external = originals[1] + b"\n# independent edit\n"
        files[1].write_bytes(external)
        close(send)
        click(send, "draft.save")
        wait("first saved", lambda: abs(value(files[0], "Friction") - readings[0]) < .001)
        check(visible(send, "draft.cancel") and not visible(send, "draft.item.2"), "failure removed entire queue")
        capture(send, out, "partial-failure")
        click(send, "draft.cancel")
        for i in (1, 2):
            open_asset(send, PANEL, FILES[i])
            check(friction(send) == readings[i], ("pending edit lost", i))
        check(files[1].read_bytes() == external and files[2].read_bytes() == originals[2], "unselected write")
        wait("saved copy retired", lambda: len(copies()) == 2, 15)
        print("PASS: cancel, window transfer, partial save and external modification protection", flush=True)
    check(len(copies()) == 2, "interrupt lost recovery files")
    with session() as send:
        second = send.pid
        wait("offer after restart", lambda: visible(send, "draft.restore"), 15)
        capture(send, out, "recovery-offer")
        results = []
        for i in (0, 1):
            click(send, "draft.compare." + str(i))
            result = wait("comparison", lambda: visible(send, "draft.comparison"))
            results.append(result["label"])
            check("Friction" in result["value"], result)
            capture(send, out, "compare-" + str(i))
        check(sum("已变化" in label for label in results) == 1, results)
        check(files[1].read_bytes() == external and files[2].read_bytes() == originals[2], "compare wrote source")
        click(send, "draft.later")
        check(len(copies()) == 2 and files[1].read_bytes() == external, "later discarded user data")
    with session() as send:
        third = send.pid
        wait("offer after deferral", lambda: visible(send, "draft.restore"), 15)
        click(send, "draft.restore")
        wait("one copy remaining", lambda: visible(send, "draft.restore") and not visible(send, "draft.item.1"))
        click(send, "draft.restore")
        wait("no offers", lambda: not visible(send, "draft.restore"))
        for i in (1, 2):
            open_asset(send, PANEL, FILES[i])
            check(friction(send) == readings[i], ("restored value", i, readings))
        check(files[1].read_bytes() == external and files[2].read_bytes() == originals[2], "recovery wrote source")
        close(send)
        click(send, "draft.save")
        check(visible(send, "draft.cancel") and files[1].read_bytes() == external, "conflict lost on restart")
        click(send, "draft.discard")
        click(send, "draft.discard")
        wait("explicit discard", lambda: not visible(send, "draft.cancel"))
    check(not copies(), "discard left stale recovery files")
    check(files[1].read_bytes() == external and files[2].read_bytes() == originals[2], "discard rewrote a file")
    (out / "result.json").write_text(json.dumps(dict(pids=[first, second, third], values=readings)), encoding="utf-8")
    print("PASS: abnormal exit, defer, recover twice, disk version conflict and explicit discard")


if __name__ == "__main__":
    main()
