"""Verify translated native asset editors, measured layouts, and atlas editing in a template copy."""
import argparse
from itertools import combinations
from pathlib import Path
import re
import shutil
import time

from AssetPreviewSmoke import ppm, write
from ContentBrowserMenuSmoke import check, editor, project_copy, wait, widget

ATLAS = "atlas:textures/characters/dungeon_atlas.watlas"
POP = "atlas:engine/ui/themes/Pop.watlas"
CASES = [
    (ATLAS, "图集", "atlas.btn.auto_grid", "按网格切片"),
    (POP, "图集", "atlas.btn.save", "只读"),
    ("anim:textures/characters/hero_walk.wanim", "动画", "anim.btn.next_frame", "下一帧"),
    ("tilemap:textures/characters/dungeon_room.wtilemap", "瓦片地图", "tilemap.tool.rect", "矩形填充"),
    ("ruletile:textures/characters/dungeon_autotile.wruletile", "规则瓦片", "ruletile.save", "保存"),
    ("prefab:prefabs/ExampleAreaEffector2D.wprefab", "预制", "prefab.save", None),
    ("model:models/cloth/copper_load.wmodel", "模型", "model.frame", "取景"),
    ("material:materials/pbr_gold_mirror.wmat", "材质", None, None),
    ("cloth:cloth/flag.wcloth", "布料", None, None),
]
PIVOTS = ("center", "bottom", "topleft", "topright", "bottomleft", "bottomright")
PANELS = [
    ("physics_material_editor", None, "保存材质"),
    ("sound_event_editor", "audio/events/footstep_player.wsound", "试听"),
    ("curve_editor", "curves/ease_in_out.wcurve", "线性"),
    ("animgraph", None, "重新加载"),
    ("particle_editor", "vfx/explosion.wvfx", "发射器"),
    ("ui_designer", "ui/showcase_actions.wui", "模拟运行"),
    ("input", None, "保存输入映射"),
    ("settings", None, "碰撞矩阵"),
    ("scripts", None, "新建系统脚本"),
    ("prefs", None, "外观"),
    ("texture_settings", "textures/environment_tiles_normal.wtex", "重新导入"),
    ("behaviortree", "ai/SmartObjectDemo.wbt", "节点结构大纲"),
    ("network", None, "启动联机"),
    ("plugins", None, "新建插件…"),
    ("script:ui/showcase_actions.ui.luau", None, "格式化"),
]


def stage(build, out, config):
    host = out / "host"
    (host / "bin").mkdir(parents=True)
    for name in ("Editor.exe", "WorldRuntime.dll"):
        shutil.copy2(build / "Editor" / config / name, host / name)
    game = build / "bin" / config / "Game" / config / "Game.dll"
    if not game.is_file():
        game = build / "bin" / "Game" / config / "Game.dll"
    shutil.copy2(game, host / "bin/Game.dll")
    return host / "Editor.exe"


def find(tree, key):
    return next((n for n in tree if n["id"] == widget(key) and n["visible"]), None)


def click(send, key):
    target = wait(key, lambda: find(send("ui.tree"), key))
    click_target(send, target)


def click_target(send, target):
    x, y, w, h = target["hitRect"]
    check(target["enabled"] and target["interactive"] and w > 0 and h > 0, target)
    for event in ("move", "press", "release"):
        send("ui.mouse." + event, window="main", x=round(x + w/2), y=round(y + h/2), button="left")
        time.sleep(.07)


def inspect(send, panel, out, name, width, scale, *, attach=True):
    if attach:
        send("ui.attach", panel=panel)

    def controls():
        tree = [n for n in send("ui.tree") if n["visible"] and n["window"] == "main"]
        if any(n["panel"] == panel and n["kind"] not in ("panel", "attach-tag", "tab", "title")
               and n["interactive"] for n in tree):
            return tree

    wait(panel, controls, 20)
    send("ui.mouse.move", window="main", x=1, y=2, button="left")
    time.sleep(.24)
    tree = wait(panel, controls)
    path = out / "host" / (name + ".ppm")
    send("capture.screen", path=path.as_posix())
    pixels = wait(name + " capture", lambda: ppm(path), 20)[:2]
    write(out / (name + ".json"), dict(tree=tree, pixels=pixels, scale=scale, panel=panel, pid=send.pid))
    check(abs(pixels[0] - width) <= 1, pixels)
    buttons = [n for n in tree if n["kind"] == "button" and n["panel"] == panel]
    for n in buttons:
        check(not re.search(r"[\U0001f000-\U0001ffff⚡✂✖]", n["label"]), n)
    if panel.split(":")[0] in ("atlas", "anim", "tilemap", "ruletile"):
        for n in buttons:
            x, y, w, h = n["rect"]
            check(w > 0 and h > 0 and x >= -1 and x+w <= width/scale + 1, ("horizontal overflow", n))
        for a, b in combinations(buttons, 2):
            x, y, w, h = a["hitRect"]
            u, v, r, s = b["hitRect"]
            check(min(x+w, u+r) - max(x, u) <= 0.5 or min(y+h, v+s) - max(y, v) <= 0.5,
                  ("overlapping controls", a, b))
    print(name, pixels, len(buttons), "buttons", flush=True)
    return tree


def narrow_panels(exe, project, out):
    width, height, scale = 900, 840, 1.5
    with editor(exe, project, out, "narrow", width=width, height=height, ui_scale=scale, language="zh-CN") as send:
        for panel, asset, expected in PANELS:
            if asset:
                send("asset.open", path=asset)
            tree = inspect(send, panel, out, "narrow-" + panel.split(":")[0], width, scale)
            nodes = [n for n in tree if n["panel"] == panel]
            check(any(n["label"] == expected for n in nodes), (panel, expected, [n["label"] for n in nodes]))
            for n in nodes:
                if n["kind"] in ("button", "checkbox", "combo", "segmented-option", "text-field", "tab"):
                    x, _, w, _ = n["rect"]
                    check(w > 0 and x >= -1 and x + w <= width/scale + 1, ("horizontal overflow", n))
            if panel == "texture_settings":
                usage = find(nodes, "texture.field.usage")
                check(usage and "法线" in usage["value"] and "R/G" in usage["value"], usage)
            if panel in ("particle_editor", "sound_event_editor", "settings"):
                tab, action = {"particle_editor": ("发射器", "克隆"),
                               "sound_event_editor": ("声效事件资产", "刷新"),
                               "settings": ("碰撞矩阵", None)}[panel]
                target = next(n for n in nodes if n["label"] == tab and n["kind"] in ("segmented-option", "tab"))
                click_target(send, target)
                wait(panel + " " + tab, lambda: any(
                    n["panel"] == panel and n["visible"] and
                    (n["label"] == action if action else n["id"] == target["id"] and n["value"] == "true")
                    for n in send("ui.tree")))
            send("ui.close", panel=panel)


def short_panels(exe, project, out):
    # A real skinned model exercises the transport bar and the compact detail tabs.
    fixture = Path(__file__).resolve().parents[1] / "fixtures/content/models/tests"
    shutil.copytree(fixture, project / "assets/models/tests", dirs_exist_ok=True)
    width, height, scale = 780, 435, 1.5
    with editor(exe, project, out, "short", width=width, height=height, ui_scale=scale, language="zh-CN") as send:
        def select(label):
            def target():
                return next((n for n in send("ui.tree") if n["visible"] and n["panel"] == panel
                             and n["interactive"] and n["label"] == label), None)
            click_target(send, wait(panel + " " + label, target))

        def capture(name):
            return inspect(send, panel, out, name, width, scale, attach=False)

        panel = "material:materials/pbr_gold_mirror.wmat"
        send("ui.attach", panel=panel)
        tabs = wait("short material tabs", lambda: find(send("ui.tree"), "material.narrow.tabs"))
        preview_tab = f"{tabs['id']}.tab.1"
        check(find(send("ui.tree"), preview_tab)["label"] == "预览", tabs)
        click(send, preview_tab)
        preview = capture("short-material")
        image = find(preview, "material.preview")
        zone = find(preview, "material.preview.zone")
        check(image and zone and image["hitRect"][3] > 0, (image, zone))
        click(send, "material.preview.mesh" if find(preview, "material.preview.mesh") else "material.preview.more")
        options = capture("short-material-options")
        cube = find(options, "material.preview.mesh.cube")
        check(cube and cube["panel"] == panel and "立方" in cube["label"], ("Cube command unreachable", cube))
        click_target(send, cube)
        wait("localized cube selection", lambda: "mesh=1 " in find(send("ui.tree"), "material.preview.camera")["value"])
        check(not find(send("ui.tree"), "material.preview.mesh.cube"), "Mesh menu remained open")
        send("ui.close", panel=panel)

        panel = "sound_event_editor"
        send("asset.open", path="audio/events/footstep_player.wsound")
        send("ui.attach", panel=panel)
        select("声效事件资产")
        sound = capture("short-sound")
        check(any(n["panel"] == panel and n["label"] == "刷新" and n["hitRect"][3] > 0 for n in sound),
              "sound actions unreachable")
        send("ui.close", panel=panel)

        panel = "model:models/tests/D5SkinFixture.wmodel"
        send("ui.attach", panel=panel)
        select("详情")
        select("骨骼动画")
        select("动画片段 (1)")
        clips = capture("short-clips")
        fields = [find(clips, "model.active_clip." + suffix) for suffix in ("name", "dur", "loop")]
        check(all(n and n["hitRect"][3] > 0 for n in fields), fields)
        check(fields[0]["label"] == "当前片段名称", fields[0])
        send("ui.close", panel=panel)


def pivot(send, value):
    def matches():
        nodes = send("ui.tree")
        x, y = (find(nodes, "atlas.field.pivot_" + axis) for axis in "xy")
        return x and y and float(x["value"]) == .5 and float(y["value"]) == value
    wait("anchor readback " + str(value), matches, 10)


def exercise(exe, project, out, label, width, height, scale, language, check_save):
    cn = language == "zh-CN"
    with editor(exe, project, out, label, width=width, height=height, ui_scale=scale, language=language) as send:
        for panel, title, key, text in CASES:
            kind = "pop" if panel == POP else panel.split(":")[0]
            tree = inspect(send, panel, out, label + "-" + kind, width, scale)
            tab = find(tree, "shell.attach." + panel)
            check(tab and (title in tab["label"] if cn else title not in tab["label"]), (panel, tab))
            check(find(tree, "shell.attach.main")["label"] == ("主界面" if cn else "Main"), tab)
            if text:
                n = find(tree, key)
                check(n and (text == n["label"] if cn else text != n["label"]), (key, n))
            if kind == "material":
                bar = find(tree, "material.inspector.tabs")
                image = find(tree, "material.preview")
                check(bar and image and find(tree, "material.splitter"), ("Missing split studio", width, scale))
                parameters, settings = (find(tree, f"{bar['id']}.tab.{i}") for i in range(2))
                check(parameters["value"] == "true" and settings["value"] == "false"
                      and ("属性" in parameters["label"]) == cn and ("预览" in settings["label"]) == cn,
                      (parameters, settings))
                click_target(send, settings)
                intensity = wait("translated preview settings", lambda:
                                 find(send("ui.tree"), "material.preview.light.intensity"))
                check(intensity["label"] and intensity["tooltip"] and float(intensity["value"]) == 1
                      and find(send("ui.tree"), "material.preview")["rect"] == image["rect"], (scale, intensity))
                click_target(send, parameters)
                wait("properties after preview", lambda: find(send("ui.tree"), "material.search"))
            if panel == POP:
                check(not n["enabled"] and not find(tree, "atlas.btn.auto_grid"), "protected theme asset")
            if panel == ATLAS:
                for key in PIVOTS:
                    n = find(tree, "atlas.btn.pivot_" + key)
                    check(n and n["tooltip"] and n["rect"][2] >= 44, (key, n))
                if check_save:
                    path = project / "assets" / ATLAS.split(":")[1]
                    pivot(send, .5)
                    click(send, "atlas.btn.pivot_bottom")
                    pivot(send, 0)
                    click(send, "atlas.btn.save")
                    wait("saved anchor", lambda: re.search(r"Pivot:\s*\[0\.5(?:0*),\s*0(?:\.0*)?\]",
                                                            path.read_text(encoding="utf-8")))
            if kind == "anim":
                click(send, "anim.btn.play")
                wait("animation playing", lambda: find(send("ui.tree"), "anim.btn.play")["label"]
                     == ("暂停" if cn else "Pause"))
                click(send, "anim.btn.play")
            send("ui.close", panel=panel)
    if check_save:
        with editor(exe, project, out, label + "-reload", width=width, ui_scale=scale, language=language) as send:
            send("ui.attach", panel=ATLAS)
            pivot(send, 0)
            click(send, "atlas.btn.pivot_center")
            pivot(send, .5)
            click(send, "atlas.btn.save")
            wait("restored anchor", lambda: "0.5, 0.5" in path.read_text(encoding="utf-8").split("Border:")[0])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config", default="Debug", choices=("Debug", "Release"))
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    exercise(exe, project, out, "standard", 1920, 1080, 1, "zh-CN", True)
    exercise(exe, project, out, "intermediate", 1440, 960, 1.25, "zh-CN", False)
    exercise(exe, project, out, "docked", 1440, 960, 1.5, "zh-CN", False)
    exercise(exe, project, out, "scaled", 2560, 1400, 1.5, "zh-CN", False)
    exercise(exe, project, out, "compact", 1120, 900, 1.5, "zh-CN", False)
    exercise(exe, project, out, "english", 1280, 900, 1, "en", False)
    narrow_panels(exe, project, out)
    short_panels(exe, project, out)
    print("PASS: native localized labels, non-overlapping buttons, protected atlas, save and reload")


if __name__ == "__main__":
    main()
