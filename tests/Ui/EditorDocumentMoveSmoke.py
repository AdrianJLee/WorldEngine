"""Rename a dirty script and material while each has two native editor views.

python -B tests/Ui/EditorDocumentMoveSmoke.py --build build/x64-Release --config Release \
    --backend opengl --out build/document-move
"""
import argparse
from pathlib import Path
import re
import shutil
import traceback

from AssetFavoritesSmoke import Session
from EditorMultiWindowSmoke import (
    BINARIES, CHROME, ROOT, SLIDER, button, capture, check, checked_window, checkout_state, click,
    digest, drag, editor, focus, groups, lookup, private_desktop, project_copy, snapshot, stage,
    target, ui_node, user, visible, wait, wait_frames, windows, write,
)


SCRIPT = "scripts/lib/showcase_input.luau"
MARKER = " move-smoke"


def edit_script(send, main, pid, panel):
    focus(main, pid)
    field = ui_node(send, panel, "script.editor")
    x, y, w, h = field["hitRect"]
    check(w > 120 and h > 24 and field["window"] == "main", field)
    # Append to the first line, a comment in the actual showcase library.
    for event in ("move", "press", "release"):
        button(send, event, ("main", round(x + 108), round(y + 10)))
    wait("script editor focus", lambda: ui_node(send, panel, "script.editor")["focused"])
    send("ui.key", **target(field), key="End")
    wait_frames(send, panel, "script.editor", 4)
    for char in MARKER:
        check(user.PostMessageW(checked_window(main, pid), 0x0102, ord(char), 1), "WM_CHAR")


def rename(send, project, out, source, destination):
    ui = Session(send, project, out)
    ui.text("browser.search", Path(source).stem)
    send("ui.key", **ui.target("browser.search"), key="Enter")
    item = "browser.slice." + source
    ui.need(item, value=source)
    ui.click(item, "right")
    ui.click("browser.item.rename")
    ui.need("browser.rename", value=Path(source).stem, focused=True)
    ui.text("browser.rename", Path(destination).stem, replace=True)
    send("ui.key", **ui.target("browser.rename"), key="Enter")
    wait("disk rename", lambda: (ui.assets / destination).is_file() and not (ui.assets / source).exists(), 20)
    # The new stem retains the complete search term. Let the live index
    # publish the new entry before sending a real double-click to that tile.
    ui.need("browser.slice." + destination, value=destination)
    return ui


def run_case(args, kind):
    out = args.out / kind
    out.mkdir(exist_ok=False)
    if args.build:
        exe = stage(args.build.resolve(), out, args.config)
    else:
        exe = out / "host/Editor.exe"
        (exe.parent / "bin").mkdir(parents=True)
        for file in BINARIES:
            shutil.copy2(args.staged_host.resolve() / file, exe.parent / file)
    project = project_copy(out)
    manifest = project / "project.we.yaml"
    text, count = re.subn(r"(?m)^renderer:.*", "renderer: " + args.backend, manifest.read_text("utf-8"))
    check(count == 1, manifest)
    manifest.write_text(text, "utf-8")
    script = kind == "script"
    source = SCRIPT if script else CHROME
    old = project / "assets" / source
    new = old.with_name(old.stem + "_renamed" + old.suffix)
    destination = new.relative_to(project / "assets").as_posix()
    original = old.read_bytes()
    check(original and not new.exists(), (old, new))
    old_panel, new_panel = (kind + ":" + path for path in (source, destination))
    key = "script.editor" if script else "material.path"
    result = dict(kind=kind, config=args.config, source=source, destination=destination,
                  original=digest(old), binaryHashes={f: digest(exe.parent / f) for f in BINARIES})
    if script:
        first = original.splitlines()[0]
        check(first.startswith(b"--") and MARKER.encode() not in original, first)
        expected = original.replace(first, first + MARKER.encode(), 1)
    else:
        identity = re.search(rb"(?m)^AssetId:\s*(\S+)", original)[1]

    def inspect(label, owner, path, dirty):
        def ready():
            readouts = []
            for panel, window in ((owner, "main"), (clone, "float:" + clone)):
                node = lookup(send, panel, key)
                if not node or node["value"] != path or node["window"] != window:
                    return
                if script:
                    detail = ui_node(send, panel, "script.status")
                    status = detail["value"]
                    if ("  *" in status) != dirty:
                        return
                    check(status.startswith(path + "  ") and "Cannot read" not in status, detail)
                else:
                    detail = ui_node(send, panel, SLIDER)
                    if abs(float(detail["value"]) - metallic) > .0051:
                        return
                readouts.append(dict(path=node, field=detail))
            return readouts

        fields = wait(label + " both views", ready, 15)
        layout = snapshot(out)
        pages = groups(layout)
        check(layout["sources"] == {clone: owner} and pages[owner] == ("main", "top:main")
              and pages[clone] == (clone_key, "top:" + clone_key), (label, pages, layout["sources"]))
        check(set(pages) == (initial_pages - {old_panel}) | {owner}, ("unexpected new page", pages))
        if path == destination:
            check(old_panel not in pages and not old.exists(), ("old source returned", label))
        live = windows(send)
        check(live["main"]["top_tabs"] == [owner] and live[clone_key]["top_tabs"] == [clone]
              and not live[clone_key]["groups"], live)
        record = result[label] = dict(fields=fields, windows=live, pages=pages, sources=layout["sources"])
        if not script:
            draft = send("material.get", path=path, source="draft")
            check(draft["path"] == path and draft["dirty"] == dirty
                  and abs(draft["metallic"] - metallic) < .0011, draft)
            record["draft"] = draft
        write(out / (label + "-layout.json"), layout)
        write(out / (label + "-tree.json"), send("ui.tree"))
        print(kind, label, path, "dirty", dirty, flush=True)

    try:
        with private_desktop() as (desk, desktop):
            rec = result["edit"] = {}
            with editor(exe, project, out, desk, rec, args, "edit") as send:
                main, = [w["hwnd"] for w in visible(desktop, rec["pid"])]
                send("asset.open", path=source)
                wait_frames(send, old_panel, key)
                clone = send("ui.workspace", op="view-window", panel=old_panel)
                check(re.fullmatch(r"docview#\d+", clone), clone)
                clone_key = "float:" + clone
                send("ui.workspace", op="top", panel=clone, target=clone_key)
                send("ui.resize", panel=clone, width=1400, height=900)
                wait_frames(send, clone, key)
                initial_pages = set(groups(snapshot(out)))
                check(len(visible(desktop, rec["pid"])) == 2 and {old_panel, clone} <= initial_pages, initial_pages)
                if not script:
                    metallic = send("material.get", path=source, source="draft")["metallic"]
                inspect("opened", old_panel, source, False)
                send("ui.activate", panel=old_panel)
                if script:
                    edit_script(send, main, rec["pid"], old_panel)
                else:
                    metallic = drag(send, old_panel)
                inspect("edited", old_panel, source, True)
                check(old.read_bytes() == original, "draft was saved before the rename")
                send("ui.activate", panel="content_browser")
                focus(main, rec["pid"])
                ui = rename(send, project, out, source, destination)
                check(new.read_bytes() == original, "rename wrote the unsaved draft or changed asset contents")
                result["afterMove"] = dict(clone=wait_frames(send, clone, key), windows=windows(send))
                write(out / "after-move-layout.json", snapshot(out))
                write(out / "after-move-tree.json", send("ui.tree"))
                # Hide the secondary document behind another top tab so a double-click
                # must actually activate a view. Either existing view is valid.
                cover = "script:ui/showcase_actions.ui.luau"
                send("ui.attach", panel=cover)
                send("ui.workspace", op="top", panel=cover, target=clone_key)
                send("ui.activate", panel="content_browser")
                wait("secondary tab hidden", lambda: windows(send)[clone_key]["active"] == cover)
                focus(main, rec["pid"])
                tile = ui.point("browser.slice." + destination)
                ui.click_at(tile)
                ui.click_at(tile)

                def activated():
                    live = windows(send)
                    if live["main"]["active"] == new_panel or live[clone_key]["active"] == clone:
                        return live

                live = result["doubleClick"] = wait("activate existing renamed document", activated, 15)
                check(set(live) == {"main", clone_key} and live["main"]["attached"] == [new_panel]
                      and live[clone_key]["top_tabs"] == [clone, cover],
                      ("rename forked the document", live))
                check(result["afterMove"]["clone"]["value"] == destination, result["afterMove"])
                send("ui.workspace", op="close", panel=cover)
                send("ui.activate", panel=new_panel)
                send("ui.activate", panel=clone)
                inspect("renamed", new_panel, destination, True)
                check(new.read_bytes() == original, "reopen wrote the draft")
                click(send, ui_node(send, clone, kind + ".save"))
                wait("save to renamed file", lambda: new.is_file() and new.read_bytes() != original, 15)
                inspect("saved", new_panel, destination, False)
                saved = new.read_bytes()
                result["savedHash"] = digest(new)
                if script:
                    check(saved == expected, ("lost script edits or overwrote other text", saved[:140]))
                else:
                    check(re.search(rb"(?m)^AssetId:\s*(\S+)", saved)[1] == identity, "material identity changed")
                    check(abs(float(re.search(rb"(?m)^Metallic:\s*(\S+)", saved)[1]) - metallic) < .0011,
                          "missing material edit")
                capture(send, clone, out, "saved-secondary", rec, key)
                capture(send, new_panel, out, "saved-original", rec, key)

            check(not old.exists() and new.read_bytes() == saved, "shutdown changed the renamed files")
            rec = result["restart"] = {}
            with editor(exe, project, out, desk, rec, args, "restart") as send:
                wait_frames(send, clone, key)
                check(len(visible(desktop, rec["pid"])) == 2, "lost the second native window on restart")
                check(new_panel in groups(snapshot(out)), "lost the original renamed view on restart")
                send("ui.activate", panel=new_panel)
                inspect("reloaded", new_panel, destination, False)
                if not script:
                    lib = result["library"] = send("material.get", path=destination, source="library")
                    for field in ("path", "metallic", "roughness", "baseColor", "normal", "albedo", "blendMode",
                                  "shadingModel", "doubleSided"):
                        check(lib[field] == result["saved"]["draft"][field], (field, lib))
                capture(send, clone, out, "reloaded-secondary", rec, key)
            if script:
                log = (out / "restart.log").read_text("utf-8", errors="replace")
                check(f"[script-editor] loaded '{destination}'" in log, "new process did not load the renamed script")
            check(not old.exists() and new.read_bytes() == saved, "restoring the workspace changed asset files")
            result["ok"] = True
    except Exception:
        result["failure"] = traceback.format_exc()
        raise
    finally:
        result["oldExists"] = old.exists()
        write(out / "result.json", result)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--build", type=Path)
    source.add_argument("--staged-host", type=Path)
    parser.add_argument("--config", choices=("Release", "Debug"), default="Release")
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--validate-vulkan", action="store_true")
    parser.add_argument("--case", choices=("script", "material", "both"), default="both")
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    args.width, args.height, args.lang = 2000, 1120, "en"
    args.out = args.out.resolve()
    check(ROOT / "build" in args.out.parents, "use a new directory under build/")
    check(not args.validate_vulkan or args.backend == "vulkan", "--validate-vulkan requires Vulkan")
    args.out.mkdir(parents=True, exist_ok=False)
    before = checkout_state()
    failures = {}
    try:
        for kind in (("script", "material") if args.case == "both" else (args.case,)):
            try:
                run_case(args, kind)
            except Exception:
                failures[kind] = traceback.format_exc()
                print(failures[kind], flush=True)
    finally:
        check(before == checkout_state(), "changed checkout-local preferences")
    check(not failures, ("failed document rename scenarios", list(failures)))
    print("PASS: rename, shared edits and independent reload", args.case, args.backend, flush=True)


if __name__ == "__main__":
    main()
