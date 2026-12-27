"""Render native template pages in an isolated project and check the actual accessibility stream."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

ROOT = Path(__file__).resolve().parents[2]


def stage(build, out, host="Runtime"):
    target = out / "host"
    target.mkdir(parents=True, exist_ok=True)
    (target / "bin").mkdir(exist_ok=True)
    for name in (host + ".exe", "WorldRuntime.dll"):
        shutil.copy2(build / host / "Debug" / name, target / name)
    game = build / "bin/Debug/Game/Debug/Game.dll"
    if not game.is_file():
        game = build / "bin/Game/Debug/Game.dll"
    shutil.copy2(game, target / "bin/Game.dll")
    return target / (host + ".exe")


def project_copy(out):
    project = out / "project"
    shutil.copytree(ROOT / "templates/project-example", project, ignore=shutil.ignore_patterns("build", ".we", ".cache"))
    return project


def run(exe, project, out, name, scene, backend, keys="", click="", document="", frame=42):
    manifest = project / "project.we.yaml"
    text = re.sub(r"(?m)^start_scene:.*", "start_scene: scenes/" + scene + ".wlevel", manifest.read_text(encoding="utf-8"))
    text = re.sub(r"(?m)^renderer:.*", "renderer: " + backend, text)
    manifest.write_text(text, encoding="utf-8")
    capture = out / (name + ".ppm")
    tree = out / (name + ".json")
    env = os.environ.copy()
    for key in ("WLD_INPUT_SCRIPT", "WLD_UI_CLICK", "WLD_UI_DOC", "WLD_UI_PAGES", "WLD_UI_MODALS"):
        env.pop(key, None)
    env.update(WLD_WINDOW_HIDDEN="1", WLD_CAPTURE_PRESENT=str(capture), WLD_CAPTURE_PRESENT_FRAME=str(frame),
               WLD_CAPTURE_PRESENT_QUIT="2", WLD_UI_A11Y_DUMP=str(tree), WLD_VULKAN_VALIDATION="1")
    if click:
        env.update(WLD_UI_CLICK=click, WLD_UI_CLICK_FRAME="12", WLD_UI_CLICK_QUIT=str(frame+6))
    if keys:
        env["WLD_INPUT_SCRIPT"] = keys
    if document:
        env["WLD_UI_DOC"] = "ui/" + document
    started = time.time()
    proc = subprocess.Popen([str(exe), "--project", str(project)], cwd=ROOT, env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    try:
        data = proc.communicate(timeout=100)[0]
    except subprocess.TimeoutExpired:
        proc.kill()
        data = proc.communicate()[0]
    (out / (name + ".log")).write_bytes(data)
    log = data.decode("utf-8", "replace")
    if proc.returncode or not capture.exists() or not tree.exists():
        raise RuntimeError(f"{name}: return={proc.returncode}, capture={capture.exists()}, tree={tree.exists()}")
    if "RHI backend initialized: " + backend not in log or scene not in log:
        raise RuntimeError("Unexpected renderer or scene, inspect " + name + ".log")
    if any(token in log for token in ("VUID-", "DEVICE_LOST", "failed to load font", "unresolved image id=", "stack traceback:")):
        raise RuntimeError("Runtime diagnostic in " + name + ".log")
    nodes = json.loads(tree.read_text(encoding="utf-8"))
    if not nodes:
        raise RuntimeError(name + " has no visible document")
    return dict(name=name, scene=scene, project=str(project), executable=str(exe), pid=proc.pid, start=started,
                elapsed=time.time()-started, renderer=backend, pages=sorted(set(n["page"] for n in nodes)),
                nodes=len(nodes), captureBytes=capture.stat().st_size)


def read_node(out, name, suffix):
    nodes = json.loads((out / (name + ".json")).read_text(encoding="utf-8"))
    return next(n for n in nodes if n["path"].split(".")[-1] == suffix)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backend", default="opengl", choices=["opengl", "vulkan"])
    parser.add_argument("--case", choices=["hud", "attack", "inventory", "menu", "world", "showcase", "switch", "luau", "skins", "all"], default="all")
    parser.add_argument("--moved-wui", type=Path, help="Designer-saved variant of showcase_actions.wui")
    parser.add_argument("--moved-luau", type=Path, help="Designer-saved variant of showcase_actions.ui.luau")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out)
    project = project_copy(out)
    summary = []
    scene = "InputAndUiShowcase"

    def capture(name, level=scene, **options):
        item = run(exe, project, out, name, level, args.backend, **options)
        summary.append(item)
        print(item["name"], item["renderer"], item["pages"], item["nodes"], flush=True)
        (out / "smoke.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    def duel(level, prefix, case):
        if case in ("hud", "all", "attack"):
            capture(prefix + "hud", level)
            read_node(out, prefix + "hud", "hp_bar")
        if case in ("attack", "all"):
            x, y, w, h = read_node(out, prefix + "hud", "attack_button")["rect"]
            capture(prefix + "attack", level, click=f"{x+w/2},{y+h/2}")
            before = float(read_node(out, prefix + "hud", "hp_bar")["value"])
            after = float(read_node(out, prefix + "attack", "hp_bar")["value"])
            enemy = read_node(out, prefix + "attack", "enemy_value")["value"]
            if before != 1 or abs(after - .79) > .001 or enemy != "96 / 120":
                raise RuntimeError(f"{level}: unexpected strike result {before} -> {after}, enemy {enemy}")
        for name, key, suffix in [("inventory", "I", "capacity_bar"), ("menu", "M", "continue_button"), ("world", "U", "bossHp")]:
            if case in (name, "all"):
                capture(prefix + name, level, keys="12:" + key + ":3")
                read_node(out, prefix + name, suffix)

    duel(scene, "", args.case)
    if args.case in ("showcase", "all"):
        duel("GameUiShowcase", "showcase-", "all")
    for name, suffix in (("switch", ".wui"), ("luau", ".ui.luau")):
        if args.case not in (name, "all"):
            continue
        layout = "showcase_actions" + suffix
        capture(name + "-before", "ScriptingShowcase", document=layout)
        node = read_node(out, name + "-before", "showcase_activate")
        if not node["enabled"]:
            raise RuntimeError("Switch did not start enabled")
        x, y, w, h = node["rect"]
        capture(name, "ScriptingShowcase", document=layout, click=f"{x+w/2},{y+h/2}", frame=85)
        if read_node(out, name, "showcase_activate")["enabled"]:
            raise RuntimeError("Switch did not activate in " + layout)
        moved = args.moved_luau if name == "luau" else args.moved_wui
        if moved:
            # Keep both controls in independent runs under the same renderer,
            # logical viewport and input path. A hidden OS window has no focus.
            shutil.copy2(moved, project / "assets/ui" / layout)
            old = name + "-old-position"
            capture(old, "ScriptingShowcase", document=layout, click=f"{x+w/2},{y+h/2}", frame=85)
            at_old = read_node(out, old, "showcase_activate")
            left, top, width, height = at_old["rect"]
            if (left <= x+w/2 < left+width and top <= y+h/2 < top+height) or not at_old["enabled"]:
                raise RuntimeError("Original center is still active in the designer-edited layout")
            new = name + "-moved"
            capture(new, "ScriptingShowcase", document=layout, click=f"{left+width/2},{top+height/2}", frame=85)
            if read_node(out, new, "showcase_activate")["enabled"]:
                raise RuntimeError("New center failed to activate in " + layout)
    if args.case in ("skins", "all"):
        path = project / "assets/ui/main_menu.wui"
        original = path.read_text(encoding="utf-8")
        for theme in ("Ember", "Orbit", "Plain", "Pop"):
            path.write_text(re.sub(r"(?m)^Theme:.*", "Theme: "+theme, original), encoding="utf-8")
            capture("menu-" + theme, document="main_menu.wui")
            read_node(out, "menu-" + theme, "continue_button")


if __name__ == "__main__":
    main()
