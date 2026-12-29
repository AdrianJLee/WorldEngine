"""Check the dedicated Lua workspace in an isolated, hidden native editor."""
import argparse
import json
from pathlib import Path
import shutil

from ContentBrowserMenuSmoke import check, editor, project_copy, wait, widget
from EditorLocalizationSmoke import stage
from EditorSceneInputSmoke import private_keyboard
from EditorWorkspaceSmoke import click, find, mouse, node, center
from UiThemeEditorSmoke import Native


FIRST = "scripts/levels/ScriptingShowcase.luau"
SECOND = "scripts/levels/ClothShowcase.luau"
MENU = ["menu." + part for part in ("file", "edit", "window", "audio", "tools", "run")]


def exercise(send, assets, out):
    native = Native(send, out)
    original = (assets / FIRST).read_bytes()
    initial = [node(send, key)["rect"] for key in MENU]
    send("asset.open", path=FIRST)
    editor_node = node(send, "script.editor", value=FIRST)
    first_key = "script.tree.file:" + FIRST
    second_key = "script.tree.file:" + SECOND
    current = node(send, first_key)
    check(current["value"] == FIRST and "selected" in current["states"], current)
    check(not any(find(send, key) for key in MENU), "scene menu leaked into script workspace")
    save = node(send, "script.save")
    check(save["rect"][1] < initial[0][1] + initial[0][3], ("empty menu strip", save))
    check(editor_node["rect"][0] > current["rect"][2], "tree overlaps code")
    _, tree = native.capture("workspace")
    for entry in (n for n in tree if n["kind"] == "tree-item" and n["panel"] == "script:" + FIRST):
        target = assets / entry["value"]
        check(target.is_dir() or (target.is_file() and target.suffix in (".lua", ".luau")
              and not target.name.endswith(".ui.luau")), ("unrelated file", entry))
    folder = "script.tree.folder:scripts/levels"
    click(send, folder)
    wait("collapse script folder", lambda: not find(send, first_key))
    click(send, "script.tree.reveal")
    node(send, first_key)
    click(send, "script.tree.hide")
    node(send, "script.tree.show")
    check(node(send, "script.editor")["rect"][0] < current["rect"][0] + 16, "empty sidebar")
    click(send, "script.tree.show")
    node(send, first_key)
    before = node(send, "script.editor")["rect"]
    grip = center(node(send, "script.tree.split"))
    mouse(send, "press", grip)
    end = (grip[0] + 48, grip[1])
    mouse(send, "move", end)
    mouse(send, "release", end)
    resized = node(send, "script.editor")["rect"]
    check(resized[0] > before[0] and resized[2] < before[2], (before, resized))
    click(send, "script.editor")
    target = node(send, "script.editor", focused=True)
    send("ui.key", **{k: target[k] for k in ("window", "panel", "kind", "id")}, key="Enter")
    wait("edited script", lambda: "*" in node(send, "script.status")["value"])
    click(send, "script.tree.search")
    node(send, "script.tree.search", focused=True)
    post = private_keyboard(send.pid)
    for char in "scripts/levels/":
        post(0x102, ord(char), 1)
    node(send, "script.tree.search", value="scripts/levels/", focused=True)
    node(send, second_key)
    filtered = [n["value"] for n in native.nodes() if n["kind"] == "tree-item" and n["value"].endswith(".luau")]
    check(FIRST in filtered and SECOND in filtered and all(p.startswith("scripts/levels/") for p in filtered), filtered)
    click(send, second_key)
    second = node(send, "script.editor", value=SECOND, focused=True)
    check(second["rect"] == resized and "*" not in node(send, "script.status")["value"], second)
    check("selected" in node(send, second_key)["states"], "wrong selection")
    node(send, "script.tree.search", value="scripts/levels/")
    click(send, first_key)
    node(send, "script.editor", value=FIRST, focused=True)
    check("*" in node(send, "script.status")["value"], "navigation lost unsaved text")
    check((assets / FIRST).read_bytes() == original, "navigation saved a draft")
    click(send, "script.tree.reveal")
    node(send, "script.tree.folder:scripts/components")
    native.capture("draft")
    native.resize_width(544)
    wait("auto-hide on narrow client", lambda: not find(send, "script.tree.search"))
    check(node(send, "script.editor")["rect"][0] < 24, "narrow tree left empty space")
    native.resize_width(1440)
    node(send, first_key)
    check(node(send, "script.editor")["rect"] == resized, "width lost after resize")
    send("ui.detach", panel="script:" + FIRST)
    def floating():
        return [n for n in send("ui.tree") if n["visible"] and n["window"] != "main"
                and n["panel"] == "script:" + FIRST]
    wait("floating script", lambda: any(int(n["id"]) == widget("script.editor") for n in floating()))
    check(not any(int(n["id"]) in {widget(k) for k in MENU} for n in floating()), "floating menu")
    send("ui.attach", panel="script:" + FIRST)
    send("ui.activate", panel="script:" + FIRST)
    node(send, "script.editor", value=FIRST)
    check("*" in node(send, "script.status")["value"], "moving windows lost the draft")
    click(send, "script.revert")
    wait("discard private draft", lambda: "*" not in node(send, "script.status")["value"])
    check((assets / FIRST).read_bytes() == original, "revert wrote the script")
    send("ui.activate", panel="view")
    check([node(send, key)["rect"] for key in MENU] == initial, "main menu not restored")
    return dict(pid=send.pid, original=before, resized=resized, scripts=filtered, save=save["rect"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=["Debug", "Release"], default="Debug")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    game = project / f"build/x64-{args.config}/bin/{args.config}/Game/{args.config}/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    with editor(exe, project, out, "scripts", language="zh-CN", width=1440, height=900) as send:
        result = exercise(send, project / "assets", out)
    (out / "result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print("PASS: script workspace, navigation, filter, resizing, draft and focus")


if __name__ == "__main__":
    main()
