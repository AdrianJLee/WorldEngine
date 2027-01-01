"""Check the user's restore setting across real hidden Editor restarts."""
import argparse
import json
import shutil
import time
from pathlib import Path

from ContentBrowserMenuSmoke import editor, wait, widget, check
from EditorDraftAudioSmoke import pointer
from EditorLocalizationSmoke import stage
from EditorRecoverySmoke import visible
from EditorWindowLifecycleSmoke import state
from GameUiSmoke import project_copy


SCRIPT = "script:scripts/levels/ScriptingShowcase.luau"
ATTACHED = "script:ui/showcase_actions.ui.luau"


def windows(send):
    result = send("ui.windows")
    rows = json.loads(result) if isinstance(result, str) else result
    active = {w["window"]: w for w in rows if w["visible"]}
    check(len(active) == len(rows), rows)
    return active


def read_session(directory):
    data = json.loads((directory / "open.layout.json.v3").read_bytes())
    check(data["version"] == 3 and not data["main_closed"], data)
    return data


def prompt(send):
    return visible(send, "shell.restore.prompt")


def exercise(exe, project, out, decision):
    directory = out / decision
    directory.mkdir()
    source = directory / "initial.json"
    saved = directory / "open.layout.json"
    preference = directory / "open.layout.json.workspaces/editor-prefs.json"
    panel = SCRIPT
    source.write_text(json.dumps({"version": 2, "root": {"type": "tabs", "panels": ["view"], "active": 0},
                                  "floating": [{"panel": panel, "group": panel, "group_active": True,
                                                "rect": [220, 150, 900, 620]}]}), encoding="utf-8")

    def launch():
        return editor(exe, project, directory, "open", language="en", restore_layout=source,
                      use_saved_restore_mode=True)

    with launch() as send:
        first = send.pid
        box = wait("initial restore prompt", lambda: prompt(send), 12)
        remember = wait("remember", lambda: visible(send, "restore.prompt.remember"))
        pointer(send, remember)
        if decision == "escape":
            send("ui.key", id=widget("restore.prompt.remember"), key="Escape", window="main")
        elif decision == "dismiss":
            x, y, w, _ = box["rect"]
            for event in ("move", "press", "release"):
                send("ui.mouse." + event, window="main", x=round(x+w-13), y=round(y+13), button="left")
                time.sleep(.1)
        else:
            pointer(send, visible(send, "restore.prompt." + decision))
        wait("restore prompt closed", lambda: not prompt(send))
    # The old file is an import fixture. The same label keeps the Editor's
    # independently published .v3 session for the next process.
    check(source.read_bytes() == saved.read_bytes(), "The v2 import was overwritten")
    shutil.copyfile(directory / "open.log", directory / "initial.log")
    mode = json.loads(preference.read_text(encoding="utf-8")).get("restore_windows", "ask") if preference.exists() else "ask"
    expected = decision if decision not in ("escape", "dismiss") else "ask"
    check(mode == expected, (mode, expected))
    if expected == "ask":
        migrated = read_session(directory)
        check(len(migrated["windows"]) == 1 and
              migrated["windows"][0]["layout"]["root"]["panels"] == [panel], migrated)
    with launch() as send:
        if expected == "ask":
            wait("offer retained after dismissal", lambda: prompt(send))
            pointer(send, visible(send, "restore.prompt.layout"))
            wait("retained script mounted", lambda: state(send, panel) == "floating", 15)
        else:
            time.sleep(.5)
            check(not prompt(send), "remembered choice was ignored")
            def mounted():
                return next((n for n in send("ui.tree") if n["visible"] and n["panel"] == panel), None)
            if expected == "none":
                check(not mounted(), "discarded window reappeared")
            else:
                node = wait("restored document", mounted, 15)
                check((node["window"] == "main") == (expected == "tabs"), node)
        print("PASS", decision, first, send.pid, mode, flush=True)
    check(source.read_bytes() == saved.read_bytes(), "Restart overwrote the v2 import")


def seed_split(exe, project, out):
    # Generate the v3 tree with real tool instances, documents and monitor
    # records. A clone browser and its destination are in different groups.
    directory = out / "seed"
    directory.mkdir()
    source = directory / "initial.json"
    root = {"type": "tabs", "active": 0, "panels": ["view", "content_browser", "memory"]}
    source.write_text(json.dumps({"version": 2, "root": root}), encoding="utf-8")
    with editor(exe, project, directory, "open", restore_layout=source, language="en") as send:
        send("ui.attach", panel=ATTACHED)
        send("ui.detach", panel=SCRIPT)
        browser = send("ui.workspace", op="tool", panel="content_browser", target="view")
        check(browser.startswith("content_browser#"), browser)
        send("ui.workspace", op="right", panel=browser, target=SCRIPT)
        main, floating = sorted(windows(send).values(), key=lambda w: w["window"] != "main")
        check(main["attached"] == [ATTACHED], main)
        left, right = floating["groups"]
        check(left["pages"] == [SCRIPT] and right["pages"] == [browser], floating)
        send("ui.workspace", op="target", panel="content_browser", target=right["id"])
        send("ui.workspace", op="target", panel=browser, target=left["id"])
        send("ui.activate", panel="view")
    saved = read_session(directory)
    window, = saved["windows"]
    check(window["key"] == floating["window"] and window["layout"]["root"]["type"] == "split", saved)
    check(saved["targets"] == {"content_browser": right["id"], browser: left["id"]}, saved)
    return source, saved, floating


def deferred(exe, project, out, seed, decision):
    source, saved, floating = seed
    directory = out / decision
    directory.mkdir()
    session = directory / "open.layout.json.v3"
    shutil.copyfile(source.parent / session.name, session)
    window, = saved["windows"]
    key = window["key"]
    manual = decision == "manual"

    def launch():
        return editor(exe, project, directory, "open", language="en", restore_layout=source,
                      use_saved_restore_mode=True)

    with launch() as send:
        first = send.pid
        wait("v3 restore offer", lambda: prompt(send), 12)
        if decision == "timeout":
            send("ui.mouse.move", window="main", x=2, y=2, button="left")
            started = time.monotonic()
            wait("restore prompt timeout", lambda: not prompt(send), 25)
            check(time.monotonic() - started >= 14, "15-second restore prompt disappeared early")
        else:
            # Skip once. Do not select Remember.
            pointer(send, visible(send, "restore.prompt.none"))
            wait("skip without changing preference", lambda: not prompt(send))
        live = windows(send)
        check(list(live) == ["main"] and not live["main"]["attached"], live)
        if manual:
            send("ui.open", panel=SCRIPT)
            wait("manually opened skipped document", lambda: state(send, SCRIPT) == "attached")
            send("ui.close", panel=SCRIPT)
            wait("manual close", lambda: state(send, SCRIPT) == "hidden")
        # Deferred pages must survive real new saves. Freezing the old session
        # would also undo this deliberate change to the live main dock.
        send("ui.close", panel="memory")
        wait("closed main tab", lambda: all("memory" not in g["pages"] for g in windows(send)["main"]["groups"]))
    shutil.copyfile(directory / "open.log", directory / "skipped.log")
    shutil.copyfile(session, directory / "skipped.json")
    skipped = read_session(directory)
    check("memory" not in skipped["main"]["root"]["panels"], skipped)
    expected = window["layout"]["root"]
    if manual:
        expected = expected["children"][1]
    check(len(skipped["windows"]) == 1, ("Lost deferred split window", skipped))
    remaining, = skipped["windows"]
    check(all(remaining[k] == window[k] for k in ("key", "active", "rect"))
          and remaining["layout"]["root"] == expected, skipped)
    check([p["panel"] for p in skipped["main"]["floating"]] == [ATTACHED], skipped)
    targets = {"content_browser": saved["targets"]["content_browser"]} if manual else saved["targets"]
    check(skipped["targets"] == targets, skipped)
    original = json.loads(saved["displays"])["windows"]
    previous, = [w for w in original if w["key"] == key]
    check(previous in json.loads(skipped["displays"])["windows"], skipped)
    with launch() as send:
        wait("v3 restore offered again", lambda: prompt(send), 12)
        pointer(send, visible(send, "restore.prompt.layout"))
        wait("restore deferred workspace", lambda: key in windows(send), 15)
        restored = windows(send)
        check(set(restored) == {"main", key} and restored["main"]["attached"] == [ATTACHED], restored)
        groups = floating["groups"][1:] if manual else floating["groups"]
        check(restored[key]["groups"] == groups, restored)
        check(state(send, SCRIPT) == ("hidden" if manual else "floating"), restored)
        check(all("memory" not in g["pages"] for g in restored["main"]["groups"]), restored)
        active = {g["active"] for g in groups}
        wait("interactive content in each restored group", lambda: active.issubset(
            {n["panel"] for n in send("ui.tree") if n["window"] == key and n["visible"] and n["interactive"]
             and n["kind"] not in ("tab", "tab-close", "panel", "title")}), 15)
        print("PASS", decision, first, send.pid, key, groups, flush=True)
    final = read_session(directory)
    check(final["targets"] == targets and final["windows"][0]["layout"]["root"] == expected, final)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", default="Release")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    seed = seed_split(exe, project, out)
    for action in ("skip", "manual", "timeout"):
        deferred(exe, project, out, seed, action)
    for action in ("escape", "dismiss", "tabs", "layout", "none"):
        exercise(exe, project, out, action)


if __name__ == "__main__":
    main()
