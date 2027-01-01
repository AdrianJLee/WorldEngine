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
from EditorWindowLifecycleSmoke import state, top_pages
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
    data = json.loads((directory / "open.layout.json.v4").read_bytes())
    check(data["version"] == 4 and not data["main_closed"], data)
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
    # independently published .v4 session for the next process.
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
    # Generate the split tree with real tool instances, documents and monitor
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
        check(main["attached"] == main["top_tabs"] == [ATTACHED] and not floating["top_tabs"], main)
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
    session = directory / "open.layout.json.v4"
    legacy = directory / "open.layout.json.v3"
    window, = saved["windows"]
    key = window["key"]
    manual = decision == "manual"
    if decision == "skip":
        # This seed uses only the v3 subset: one main strip, a detached
        # split with no strip, and two group (not top-bar) browser targets.
        check(not top_pages(window["layout"], key) and window["layout"]["root"]["type"] == "split", window)
        fixture = json.dumps(dict(saved, version=3), ensure_ascii=False).encode("utf-8")
        legacy.write_bytes(fixture)
    else:
        shutil.copyfile(source.parent / session.name, session)

    def launch():
        return editor(exe, project, directory, "open", language="en", restore_layout=source,
                      use_saved_restore_mode=True)

    with launch() as send:
        first = send.pid
        wait("restore offer", lambda: prompt(send), 12)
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
        check(list(live) == ["main"] and not live["main"]["attached"] and not live["main"]["top_tabs"], live)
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
    check(top_pages(skipped["main"], "main") == [ATTACHED], skipped)
    targets = {"content_browser": saved["targets"]["content_browser"]} if manual else saved["targets"]
    check(skipped["targets"] == targets, skipped)
    original = json.loads(saved["displays"])["windows"]
    previous, = [w for w in original if w["key"] == key]
    check(previous in json.loads(skipped["displays"])["windows"], skipped)
    with launch() as send:
        wait("v4 restore offered again", lambda: prompt(send), 12)
        pointer(send, visible(send, "restore.prompt.layout"))
        wait("restore deferred workspace", lambda: key in windows(send), 15)
        restored = windows(send)
        check(set(restored) == {"main", key} and restored["main"]["attached"] ==
              restored["main"]["top_tabs"] == [ATTACHED] and not restored[key]["top_tabs"], restored)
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
    if decision == "skip":
        check(legacy.read_bytes() == fixture and not legacy.with_suffix(".v3.bak").exists(),
              "v3 import or its backup was written during migration")
    else:
        check(not legacy.exists(), "Unexpected v3 session write")


def deferred_top(exe, project, out, source):
    """A skipped window with no dock groups must still own both of its pages."""
    directory = out / "top"
    directory.mkdir()
    with editor(exe, project, directory, "open", restore_layout=source, language="en") as send:
        send("ui.detach", panel=SCRIPT)
        key, = [key for key in windows(send) if key != "main"]
        send("ui.attach", panel=ATTACHED)
        for panel in (ATTACHED, SCRIPT):
            send("ui.workspace", op="top", panel=panel, target=key)
        send("ui.workspace", op="target", panel="content_browser", target="top:" + key)
        send("ui.activate", panel=ATTACHED)
        live = windows(send)[key]
        check(live["top_tabs"] == [ATTACHED, SCRIPT] and live["active"] == ATTACHED and not live["groups"], live)
    initial = read_session(directory)
    window, = initial["windows"]
    check(window["key"] == key and window["active"] == ATTACHED and
          window["layout"]["root"]["panels"] == [] and top_pages(window["layout"], key) == [ATTACHED, SCRIPT], window)
    check(initial["targets"] == {"content_browser": "top:" + key}, initial)

    for action in ("none", "layout", "tabs"):
        with editor(exe, project, directory, "open", restore_layout=source, language="en",
                    use_saved_restore_mode=True) as send:
            wait("top-only restore prompt", lambda: prompt(send), 12)
            pointer(send, visible(send, "restore.prompt." + action))
            wait("top-only restore decision", lambda: not prompt(send))
            if action == "none":
                check(list(windows(send)) == ["main"] and not windows(send)["main"]["top_tabs"], windows(send))
                send("ui.close", panel="memory")
            else:
                owner = key if action == "layout" else "main"
                restored = wait("top-only restore " + action, lambda: w if owner in (w := windows(send))
                                and w[owner]["top_tabs"] == [ATTACHED, SCRIPT] else None, 15)
                check(set(restored) == {"main", owner}, restored)
                if action == "layout":
                    check(not restored[key]["groups"] and restored[key]["active"] == ATTACHED, restored)
                for page in (SCRIPT, ATTACHED):
                    send("ui.activate", panel=page)
                    wait("editor restored " + page, lambda: any(n["window"] == owner and n["panel"] == page
                         and n["visible"] and n["interactive"] and n["kind"] == "editor"
                         and n["value"] == page.split(":", 1)[1] for n in send("ui.tree")), 15)
            print("PASS top-only", action, send.pid, key, flush=True)
        saved = read_session(directory)
        check("memory" not in saved["main"]["root"]["panels"], saved)
        if action == "tabs":
            check(not saved["windows"] and top_pages(saved["main"], "main") == [ATTACHED, SCRIPT], saved)
        else:
            item, = saved["windows"]
            check(item["key"] == key and item["active"] == ATTACHED and item["layout"] == window["layout"]
                  and saved["targets"] == initial["targets"], saved)
        shutil.copyfile(directory / "open.layout.json.v4", directory / (action + ".json"))
        shutil.copyfile(directory / "open.log", directory / (action + ".log"))


def locked_session(exe, project, out):
    """A Windows reader without FILE_SHARE_DELETE blocks atomic replacement."""
    directory = out / "locked"
    directory.mkdir()
    path = directory / "open.layout.json.v4"
    with editor(exe, project, directory, "open", language="en") as send:
        send("ui.detach", panel=SCRIPT)
        key, = [name for name in windows(send) if name != "main"]
        send("ui.workspace", op="close-window", panel="main")
        wait("initial window parked", lambda: list(windows(send)) == [key])
        original = path.read_bytes()
        check(json.loads(original)["main_closed"], original)
        with path.open("rb") as reader:
            send("ui.workspace", op="top", panel=SCRIPT, target=key)
            check(windows(send)[key]["top_tabs"] == [SCRIPT], windows(send))
            check(reader.read() == original == path.read_bytes(), "locked session was replaced")
            notice = wait("unsaved layout on remaining window", lambda: next((
                n for n in send("ui.tree") if n["window"] == key and n["kind"] == "notice"
                and n["visible"] and "retry" in n["value"].lower()), None))
            (directory / "notice.json").write_text(json.dumps(notice, ensure_ascii=False), encoding="utf-8")
        # The next change retries the complete current workspace, including
        # the earlier successful in-memory placement, without reopening main.
        browser = send("ui.workspace", op="tool", panel="content_browser", target="top:" + key)
        saved = json.loads(path.read_bytes())
        window, = saved["windows"]
        check(saved["main_closed"] and window["active"] == browser and
              top_pages(window["layout"], key) == [SCRIPT], saved)
    # The only remaining browser is a clone. Wait for the restored UI,
    # not for the canonical content_browser panel in the retired window.
    legacy = directory / "legacy.json"
    shutil.copyfile(directory / "open.layout.json", legacy)
    with editor(exe, project, directory, "open", language="en", restore_layout=legacy) as send:
        restored, = windows(send).values()
        check(restored["window"] == key and restored["active"] == browser and
              restored["top_tabs"] == [SCRIPT], restored)
    print("PASS locked layout, remaining-window notice, save retry and restart", flush=True)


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
    locked_session(exe, project, out)
    seed = seed_split(exe, project, out)
    for action in ("skip", "manual", "timeout"):
        deferred(exe, project, out, seed, action)
    deferred_top(exe, project, out, seed[0])
    for action in ("escape", "dismiss", "tabs", "layout", "none"):
        exercise(exe, project, out, action)


if __name__ == "__main__":
    main()
