"""Check the user's restore setting across real hidden Editor restarts."""
import argparse
import json
import time
from pathlib import Path

from ContentBrowserMenuSmoke import editor, wait, widget, check
from EditorDraftAudioSmoke import pointer
from EditorLocalizationSmoke import stage
from EditorRecoverySmoke import visible
from GameUiSmoke import project_copy


def exercise(exe, project, out, decision):
    directory = out / decision
    directory.mkdir()
    source = directory / "initial.json"
    saved = directory / "open.layout.json"
    preference = directory / "open.layout.json.workspaces/editor-prefs.json"
    panel = "script:scripts/levels/ScriptingShowcase.luau"
    source.write_text(json.dumps({"version": 2, "root": {"type": "tabs", "panels": ["view"], "active": 0},
                                  "floating": [{"panel": panel, "group": panel, "group_active": True,
                                                "rect": [220, 150, 900, 620]}]}), encoding="utf-8")

    def launch():
        return editor(exe, project, directory, "open", language="en", restore_layout=source,
                      use_saved_restore_mode=True)

    prompt = lambda send: visible(send, "shell.restore.prompt")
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
    source.write_bytes(saved.read_bytes())
    mode = json.loads(preference.read_text(encoding="utf-8")).get("restore_windows", "ask") if preference.exists() else "ask"
    expected = decision if decision not in ("escape", "dismiss") else "ask"
    check(mode == expected, (mode, expected))
    with launch() as send:
        if expected == "ask":
            wait("offer retained after dismissal", lambda: prompt(send))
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
    for action in ("escape", "dismiss", "tabs", "layout", "none"):
        exercise(exe, project, out, action)


if __name__ == "__main__":
    main()
