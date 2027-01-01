"""Exercise native file drops, independent reloads and private secondary workspace routing.

python -B tests/Ui/EditorImportBatchSmoke.py --build build/x64-Release --config Release --out build/import-smoke
"""
import argparse
from contextlib import nullcontext
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import time
from types import SimpleNamespace

from AssetPreviewSmoke import ppm
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorAssetSafetySmoke import click_at, scene_json, write
from EditorLocalizationSmoke import stage
from EditorPanelInputSmoke import at, button, lookup, ui_node
from EditorSceneInputSmoke import private_keyboard
from GameUiSmoke import ROOT, project_copy


BROWSER = "content_browser"
MODELS = ["models/Same.wmodel", "models/Same_2/Same.wmodel"]
TEXTURES = ["textures/Same.wtex", "textures/Same-1.wtex"]
FIXTURES = ROOT / "tests/fixtures/content/models/tests"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def sources(out, assets):
    paths = []
    for name, image in (("D5Fixture", "quadrants"), ("D5SkinFixture", "characters/dungeon_tileset")):
        group = out / "incoming" / name
        group.mkdir(parents=True)
        model = group / "Same.gltf"
        shutil.copy2(FIXTURES / (name + ".gltf"), model)
        png = group / "Same.png"
        payload = (assets / "textures" / (image + ".wtex")).read_bytes().split(b"---payload\n", 1)[1]
        check(payload.startswith(b"\x89PNG\r\n\x1a\n"), image)
        png.write_bytes(payload)
        paths += [model, png]
    check(len(set(map(digest, paths))) == len(paths), paths)
    broken = out / "incoming" / "invalid"
    broken.mkdir()
    bad = []
    for original in paths[:2]:
        truncated = broken / ("Broken" + original.suffix)
        truncated.write_bytes(original.read_bytes()[:11])
        bad.append(truncated)
    return paths, bad


def post_drop(pid, paths, out, point, post):
    """Post a Unicode DROPFILES list through a PID-checked private window callback."""
    check(all(p.resolve().is_relative_to(out / "incoming") and p.is_file() for p in paths), paths)
    # DROPFILES is DWORD, POINT, BOOL, BOOL. A double NUL terminates the list.
    payload = struct.pack("<IiiII", 20, *point, 0, 1) + ("\0".join(map(str, paths)) + "\0\0").encode("utf-16-le")
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GlobalAlloc.argtypes = [wintypes.UINT, ctypes.c_size_t]
    kernel.GlobalAlloc.restype = wintypes.HGLOBAL
    kernel.GlobalLock.argtypes = [wintypes.HGLOBAL]
    kernel.GlobalLock.restype = wintypes.LPVOID
    kernel.GlobalUnlock.argtypes = [wintypes.HGLOBAL]
    kernel.GlobalFree.argtypes = [wintypes.HGLOBAL]
    kernel.GlobalFree.restype = wintypes.HGLOBAL
    handle = kernel.GlobalAlloc(0x42, len(payload))
    check(handle, ("DROPFILES allocation", ctypes.get_last_error()))
    try:
        ptr = kernel.GlobalLock(handle)
        check(ptr, ("DROPFILES lock", ctypes.get_last_error()))
        try:
            ctypes.memmove(ptr, payload, len(payload))
        finally:
            kernel.GlobalUnlock(handle)
        post(0x0233, wintypes.WPARAM(handle), 0)
    except BaseException:
        kernel.GlobalFree(handle)
        raise
    # Windows transfers ownership on a successful post. The receiver calls DragFinish.
    print("WM_DROPFILES", pid, point, [p.as_posix() for p in paths], flush=True)


def preview(send, paths, targets, out, label):
    send("ui.activate", panel=BROWSER)
    point = at(ui_node(send, BROWSER, "browser.search"))
    check(point[0] == "main", point)
    button(send, "move", point)
    post_drop(send.pid, paths, out, point[1:], private_keyboard(send.pid))
    wait("native import preview", lambda: lookup(send, BROWSER, "browser.import.confirm"), 10)
    details = [ui_node(send, BROWSER, f"browser.import.detail.{i}")["value"] for i in range(2 * len(paths))]
    write(out / (label + ".json"), dict(pid=send.pid, rows=details, tree=send("ui.tree")))
    check(details[::2] == [p.as_posix() for p in paths], details)
    check(details[1::2] == targets, details)
    image = out / "host" / (label + ".ppm")
    send("capture.screen", path=image.as_posix())
    wait("preview screenshot", lambda: ppm(image), 15)


def choose(send, action):
    click_at(send, ui_node(send, BROWSER, "browser.import." + action))
    wait("preview closed", lambda: not lookup(send, BROWSER, "browser.import.confirm"))


def inspect(assets, paths):
    models, images = {}, {}
    for i, logical in enumerate(MODELS):
        model = assets / logical
        directory = paths[2 * i].parent.name
        reference = (FIXTURES / (directory + ".wmodel")).read_bytes()
        data = model.read_bytes()
        check(data[:4] == b"WMDL" and data[20:28] == reference[20:28], (logical, data[:28], reference[:28]))
        models[logical] = dict(geometry=struct.unpack_from("<II", data, 20), sha256=digest(model))
    for i, logical in enumerate(TEXTURES):
        image = assets / logical
        metadata, payload = image.read_bytes().split(b"---payload\n", 1)
        check(payload == paths[2 * i + 1].read_bytes(), ("image payload changed", logical))
        identity = re.search(rb"(?m)^assetid: (.+)$", metadata)
        check(identity and int(identity[1].strip(), 0) != 0, metadata)
        images[logical] = dict(identity=identity[1].strip().decode(), size=struct.unpack_from(">II", payload, 16),
                               sha256=digest(image))
    check(len({p["geometry"] for p in models.values()}) == 2, models)
    check(len({p["identity"] for p in images.values()}) == len({p["size"] for p in images.values()}) == 2, images)
    return dict(models=models, images=images)


def check_remove_on_failure(send, folder, out):
    """Exercise the explicit remove-source command, which a normal drop never requests."""
    send("ui.activate", panel=BROWSER)
    click_at(send, ui_node(send, BROWSER, "browser.tree." + folder.name))
    failures = []
    for extension, target in (("png", "wtex"), ("gltf", "wmodel")):
        source = folder / f"Truncated.{extension}"
        before = digest(source)
        row = ui_node(send, BROWSER, "browser.slice." + folder.name + "/" + source.name)
        click_at(send, row, "right")
        item = ui_node(send, BROWSER, "browser.item.import-" + target + "-remove")
        check(item["enabled"] and "Remove Source" in item["label"], item)
        click_at(send, item)

        def rejection():
            log = (out / "reload.log").read_text(encoding="utf-8", errors="replace")
            prefix, name = (("[texture] import to .wtex failed", "Truncated.wtex") if extension == "png"
                            else ("[model] Model import failed", "Truncated.gltf"))
            return next((line for line in log.splitlines() if prefix in line and name in line), None)

        reason = wait("explicit conversion failure " + source.name, rejection, 20)
        check(source.is_file() and digest(source) == before and not source.with_suffix("." + target).exists(), reason)
        failures.append(dict(item=item["label"], source=source.as_posix(), sha256=before, failure=reason))
    write(out / "remove-source-failures.json", failures)
    print("PASS: both Remove Source commands retained the invalid originals", flush=True)


def remove_after_import(send, folder, out):
    """Verify sharing failure and the unlocked path using identical valid source bytes."""
    results = []
    for locked in (True, False):
        for suffix, ext in (("png", "wtex"), ("gltf", "wmodel")):
            stem = ("Busy" if locked else "Available") + suffix
            path = folder / (stem + "." + suffix)
            dest = path.with_suffix("." + ext)
            expected = path.read_bytes()
            check(not dest.exists(), dest)
            send("ui.activate", panel=BROWSER)
            row = ui_node(send, BROWSER, "browser.slice." + folder.name + "/" + path.name)
            click_at(send, row, "right")
            item = ui_node(send, BROWSER, "browser.item.import-" + ext + "-remove")
            check(item["enabled"] and "Remove Source" in item["label"], item)

            def completion():
                lines = (out / "reload.log").read_text(encoding="utf-8", errors="replace").splitlines()
                marker = "[model] Imported" if suffix == "gltf" else "[texture] imported source"
                return next((line for line in lines if marker in line and path.name in line), None)

            with path.open("rb") if locked else nullcontext():
                click_at(send, item)
                log = wait("source removal outcome " + path.name, completion, 30)
                check(dest.is_file(), log)
                if suffix == "png":
                    check(dest.read_bytes().split(b"---payload\n", 1)[1] == expected, dest)
                    check(("removedSource=no" if locked else "removedSource=yes") in log, log)
                else:
                    check(dest.read_bytes()[20:28] == (FIXTURES / "D5SkinFixture.wmodel").read_bytes()[20:28], dest)
                    check(("source kept" in log) == locked, log)
                if locked:
                    check(path.read_bytes() == expected, "A shared file was removed or changed")
                else:
                    wait("verified original removed " + path.name, lambda: not path.exists())
            if locked:
                # A delayed retry must never remove a new file at the former path.
                replacement = path.with_suffix(".new")
                replacement.write_bytes(expected + b"\n")
                replacement.replace(path)
                time.sleep(.25)
                check(path.read_bytes() == expected + b"\n", "A delayed retry removed the replacement")
            results.append(dict(file=path.name, locked=locked, output=digest(dest), evidence=log))
    write(out / "remove-source-sharing.json", results)
    print("PASS: shared originals and replacements preserved, unlocked originals removed after publication")


def exercise(exe, project, out):
    assets = project / "assets"
    paths, bad = sources(out, assets)
    original = {p: digest(p) for p in paths + bad}
    planned = ["→ " + MODELS[0], "→ " + TEXTURES[0], "Conflict, keep as " + MODELS[1],
               "Conflict, keep as " + TEXTURES[1]]

    def intact():
        check({p: digest(p) for p in original} == original, "An input file was removed or changed")

    def unpublished():
        check(not any((assets / p).exists() for p in MODELS + TEXTURES), "Premature import")
        intact()

    with editor(exe, project, out, "batch", language="en-US") as send:
        preview(send, paths, planned, out, "cancel-preview")
        unpublished()
        choose(send, "cancel")
        time.sleep(.4)
        unpublished()
        print("PASS: four-file preview and cancellation", flush=True)
        preview(send, paths, planned, out, "confirm-preview")
        unpublished()
        choose(send, "confirm")
        wait("two models and two textures", lambda: all((assets / path).is_file() for path in MODELS + TEXTURES), 40)
        intact()
        proof = inspect(assets, paths)
        write(out / "results.json", proof)
        print("PASS: four distinct artifacts match preview and source", proof, flush=True)
        # Successful texture import selects its output and navigates to textures/.
        # Return to the content root before testing another batch.
        send("ui.activate", panel=BROWSER)
        click_at(send, ui_node(send, BROWSER, "browser.crumb.0"))
        wait("content root", lambda: lookup(send, BROWSER, "browser.slice.input.weinput"))
        existing = ["models/Same_3/Same.wmodel", "textures/Same-2.wtex",
                    "models/Same_4/Same.wmodel", "textures/Same-3.wtex"]
        preview(send, paths, ["Conflict, keep as " + path for path in existing], out, "existing-preview")
        choose(send, "cancel")
        check(not any((assets / path).exists() for path in existing), "Cancelled batch published extra artifacts")
        check(inspect(assets, paths) == proof, "Existing target changed during collision review")
        print("PASS: existing and within-batch collisions reserved four unused targets", flush=True)
        preview(send, bad, ["→ models/Broken.wmodel", "→ textures/Broken.wtex"], out, "invalid-preview")
        choose(send, "confirm")

        def errors():
            log = (out / "batch.log").read_text(encoding="utf-8", errors="replace")
            return [line for line in log.splitlines() if "Broken" in line and "failed" in line.lower()]

        wait("both failed items reported", lambda: all(any(name in line for line in errors())
             for name in ("Broken.wtex", "Broken.gltf")), 30)
        write(out / "failures.json", errors())
        check(not list(assets.rglob("Broken.wmodel")) and not list(assets.rglob("Broken.wtex")), errors())
        intact()
        check(inspect(assets, paths) == proof, "Failed items altered previous imports")
        print("PASS: bad image and bad model retained their sources and published no assets", flush=True)
    folder = assets / "00ImportFailures"
    folder.mkdir()
    for source in bad:
        shutil.copy2(source, folder / ("Truncated" + source.suffix))
    for source in paths[2:]:
        for prefix in ("Busy", "Available"):
            shutil.copy2(source, folder / (prefix + source.suffix[1:] + source.suffix))
    with editor(exe, project, out, "reload", language="en-US") as send:
        check_remove_on_failure(send, folder, out)
        remove_after_import(send, folder, out)
        readback = {}
        for logical, item in proof["models"].items():
            before = len(scene_json(send, "scene.list"))
            send("asset.instance_model", path=logical)
            after = len(scene_json(send, "scene.list"))
            check(after > before, ("model not instantiated", logical))
            readback[logical] = dict(added=after - before, geometry=item["geometry"])
        for logical, item in proof["images"].items():
            send("asset.open", path=logical)
            # Earlier conversions can still own the primary texture page.
            # Only the newly activated document may satisfy the readback.
            active = next(row["active"] for row in scene_json(send, "ui.windows") if row["window"] == "main")
            check(active in ("texture_settings", "assetpage:texture_settings:" + logical), (active, logical))
            image = wait("decoded texture " + logical, lambda: n if
                         (n := lookup(send, active, "texture.preview.image"))
                         and "source=" + logical in n["value"].split(";") else None, 20)
            check("size=%dx%d;" % item["size"] in image["value"], image)
            readback[logical] = image["value"]
        write(out / "independent-readback.json", dict(pid=send.pid, items=readback))
        check(inspect(assets, paths) == proof, "Reload changed output bytes")
        intact()
        print("PASS: independent model placement and decoded texture sizes", readback)


def workspace_drops(exe, project, out):
    from EditorMultiWindowSmoke import (capture, checked_window, editor as workspace_editor, focus,
                                        private_desktop, user, visible, wait_frames, windows)

    paths, _ = sources(out, project / "assets")
    model, image = paths[:2]
    args = SimpleNamespace(width=1700, height=1050, lang="en-US", validate_vulkan=False, backend="opengl")
    rec = {}

    def content():
        files = [project / "project.we.yaml", image, model]
        files.extend(p for p in (project / "assets").rglob("*") if p.is_file())
        return {p.relative_to(out).as_posix(): digest(p) for p in files}

    def run(send, desktop):
        pid = rec["pid"]
        main = wait("private main window", lambda: ws[0]["hwnd"] if len(ws := visible(desktop, pid)) == 1 else None)
        send("ui.activate", panel=BROWSER)
        check(wait_frames(send, BROWSER, "browser.search")["window"] == "main", "main browser not visible")
        view = send("ui.workspace", op="new-window")
        send("ui.resize", panel=view, width=1500, height=940)
        window = wait_frames(send, view, "viewport.surface")["window"]
        native = wait("secondary native window", lambda: ws if len(ws := visible(desktop, pid)) == 2 else None, 20)
        hwnd, = [item["hwnd"] for item in native if item["hwnd"] != main]
        rec.update(native=native, focus=focus(hwnd, pid), window=window, viewport=view)

        def post(message, wparam, lparam):
            check(user.PostMessageW(checked_window(hwnd, pid), message, wparam, wintypes.LPARAM(lparam)),
                  ("PostMessageW", hwnd, message, ctypes.get_last_error()))

        def key(panel, name):
            return ("" if panel == BROWSER else panel + ".") + "browser." + name

        def get(panel, name):
            return ui_node(send, panel, key(panel, name))

        target = send("ui.workspace", op="tool", panel=BROWSER, target=view)
        check(target.startswith(BROWSER + "#") and get(target, "search")["window"] == window, target)
        click_at(send, get(target, "tree.materials"))
        wait("materials destination", lambda: get(target, "crumb.1")["label"] == "materials")
        baseline = content()
        write(out / "baseline.json", baseline)

        def unchanged():
            current = content()
            check(current == baseline, ("drop changed files",
                  sorted(k for k in current.keys() | baseline.keys() if current.get(k) != baseline.get(k))))

        browsers = [BROWSER, target]

        def previews():
            ids = {widget(key(panel, "import.confirm")) for panel in browsers}
            return [(n["window"], n["panel"]) for n in send("ui.tree") if n["visible"] and int(n["id"]) in ids]

        def cancel_preview(label, dropped, expected, hover):
            release = at(get(target, "search"))
            check(release[0] == hover[0] == window, (release, hover))
            # HDROP records the release position. By the time WUI samples
            # the next frame, the pointer may already be over a sibling.
            button(send, "move", hover)
            post_drop(pid, dropped, out, release[1:], post)
            post(0x0200, 0, (hover[1] & 0xffff) | ((hover[2] & 0xffff) << 16))
            button(send, "move", hover)
            owners = wait("targeted import preview", previews, 12)
            rec[label] = dict(release=release, hover=hover, owners=owners, destination=target)
            check(owners == [(window, target)], ("wrong drop recipient", rec[label]))
            rows = [get(target, f"import.detail.{i}")["value"] for i in range(2 * len(dropped))]
            rec[label]["rows"] = rows
            check(rows[::2] == [p.as_posix() for p in dropped] and rows[1::2] == expected, rows)
            capture(send, target, out, label, rec, key(target, "import.confirm"))
            unchanged()
            click_at(send, get(target, "import.cancel"))
            wait("all previews closed", lambda: not previews())
            wait_frames(send, target, key(target, "search"))
            unchanged()
            print("PASS: preview and cancel", rec[label], flush=True)

        cancel_preview("secondary", [image], ["→ materials/Same.wtex"], at(get(target, "search")))
        send("ui.activate", panel=view)
        surface = wait_frames(send, view, "viewport.surface")
        check(not lookup(send, target, key(target, "search")), "target still visible over viewport")
        x, y, w, h = surface["rect"]
        outside = (window, round(x + w / 2), round(y + h / 2))
        rec["invalid"] = dict(view=surface, release=outside)
        button(send, "move", outside)
        post_drop(pid, [image], out, outside[1:], post)
        wait_frames(send, view, "viewport.surface", 12)
        check(not previews(), "viewport drop opened a browser preview")
        send("ui.activate", panel=target)
        button(send, "move", at(get(target, "search")))
        wait_frames(send, target, key(target, "search"), 12)
        check(not previews(), "old viewport drop replayed when the browser became active")
        unchanged()
        print("PASS: no stale drop after switching back to the browser", flush=True)

        peer = send("ui.workspace", op="view-right", panel=target)
        browsers.append(peer)
        click_at(send, get(peer, "tree.audio"))
        wait("audio destination", lambda: get(peer, "crumb.1")["label"] == "audio")
        check(get(target, "crumb.1")["label"] == "materials", "browser directories leaked")
        hover = at(get(peer, "search"))
        check(hover[1] > at(get(target, "search"))[1], "browser panels did not split")
        rec.update(windows=windows(send), peer=peer)
        cancel_preview("split", [image, model], ["→ materials/Same.wtex", "→ materials/Same.wmodel"], hover)

    try:
        with private_desktop() as (desk, desktop):
            with workspace_editor(exe, project, out, desk, rec, args, "workspace", ui_scale=1) as send:
                run(send, desktop)
    finally:
        write(out / "workspace-result.json", rec)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--workspace-only", action="store_true", help="Only verify routing on a private desktop")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    if not args.workspace_only:
        exercise(stage(args.build.resolve(), out, args.config), project_copy(out), out)
    workspace = out / "workspace"
    workspace.mkdir()
    workspace_drops(stage(args.build.resolve(), workspace, args.config), project_copy(workspace), workspace)


if __name__ == "__main__":
    main()
