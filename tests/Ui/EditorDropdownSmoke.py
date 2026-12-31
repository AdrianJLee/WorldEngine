"""Exercise real dropdown anchors over the viewport and content browser input surfaces."""
import argparse
import json
from pathlib import Path
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import at, button, click, target
from GameUiSmoke import project_copy


def exercise(send):
    def find(key):
        return next((n for n in send("ui.tree") if n["visible"] and int(n["id"]) == widget(key)), None)

    def get(key):
        return wait(key, lambda: find(key))

    result = {}
    for trigger, command in (("browser.filter.type", "browser.filter.type.material"),
                             ("browser.filter.lod", "browser.filter.lod.hide"),
                             ("viewport.view", "viewport.combo.proj")):
        anchor = get(trigger)
        check(not find(command), ("unexpected popup", command))
        window, x, y = at(anchor)
        button(send, "press", (window, x, y))
        check(not find(command), ("opened before release", command))
        button(send, "release", (window, x, y + round(anchor["rect"][3] * 2)))
        check(not find(command), ("opened outside", command))
        for attempt in range(2):
            click(send, get(trigger))
            row = get(command)
            check(row["window"] == window and row["enabled"], row)
            if trigger == "browser.filter.type":
                click(send, row)
                expect = "checked" if attempt == 0 else "unchecked"
                wait("changed filter", lambda: get(command)["value"] == expect)
            if attempt == 0:
                click(send, get(trigger))
            else:
                send("ui.key", **target(row), key="Escape")
            wait("closed " + command, lambda: not find(command))
        result[trigger] = dict(anchor=anchor, command=row)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    with editor(exe, project, out, "dropdown", language="zh-CN") as send:
        (out / "dropdown.json").write_text(json.dumps(exercise(send), ensure_ascii=False, indent=2),
                                           encoding="utf-8")
    print("PASS: type, LOD and viewport dropdowns, release, repeat, dismissal and filter state")
