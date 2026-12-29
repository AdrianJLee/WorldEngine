"""Verify that repairing Ember preserves a second installed version and a page using it."""
import argparse
import hashlib
from pathlib import Path
import re
import shutil

from AssetPreviewSmoke import write
from ContentBrowserMenuSmoke import check, editor, project_copy, wait
from EditorLocalizationSmoke import stage
from EditorSettingsSafetySmoke import repair
from UiThemeEditorSmoke import ENGINE, LAYOUT, Native, PACKAGE, read_only, scalar, sha


def files(directory):
    return {item.relative_to(directory).as_posix(): hashlib.sha256(item.read_bytes()).hexdigest()
            for item in sorted(directory.rglob("*")) if item.is_file()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Debug")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    game = project / f"build/x64-{args.config}/bin/{args.config}/Game/{args.config}/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    assets = project / "assets"
    source = ENGINE / PACKAGE.removeprefix("engine/")
    version = scalar(source, "Version")
    parts = version.split(".")
    other_version = ".".join(parts[:-1] + [str(int(parts[-1]) + 1)])
    other = "ui/Ember-next.wuipackage"
    # The project package references the real shipped theme, atlas and texture with their original digests.
    manifest = source.read_text(encoding="utf-8-sig")
    manifest = re.sub(r"(?m)^Version: .*", "Version: " + other_version, manifest)
    manifest = re.sub(r"(?m)^Source: .*", "Source: " + other, manifest)
    with (assets / other).open("x", encoding="utf-8") as stream:
        stream.write(manifest)

    def location(path, number):
        return f"ui/theme-packs/Ember/{number}-{sha(path)[:16]}/Ember.wuitheme"

    first = location(source, version)
    second = location(assets / other, other_version)
    directories = [(assets / item).parent for item in (first, second)]
    evidence = {"versions": [version, other_version], "installed": [first, second]}
    with editor(exe, project, out, "install", language="en") as send:
        ui = Native(send, out)
        for package, target in ((PACKAGE, first), (other, second)):
            ui.open(package)
            check(ui.need("locateInstalled", False)["tooltip"] == target, package)
            ui.press("install")
            check(ui.need("locateInstalled", True)["tooltip"] == target, target)
            lock = (assets / target).parent / "theme.lock.yaml"
            check(scalar(lock, "Theme") == target and scalar(lock, "Source") == package, lock)
            read_only(ui, target)
    before = [files(folder) for folder in directories]
    required = {"Ember.wuitheme", "Ember.watlas", "Ember.wtex", "theme.lock.yaml"}
    check(all(required <= set(items) for items in before) and before[0] != before[1], before)
    # Bind a genuine page in the private fixture to the sibling installation before the repair process starts.
    page = assets / LAYOUT
    original = page.read_bytes()
    check(b"\nTheme:" not in original and original.count(b"\nScreen:") == 1, page)
    page.write_bytes(original.replace(b"\nScreen:", b"\nTheme: " + second.encode() + b"\nScreen:", 1))
    authored = page.read_bytes()
    with editor(exe, project, out, "repair", language="en") as send:
        repair(send, assets, out, evidence)
        check(evidence["repair"]["theme"] == first and first != second, evidence)
        snapshot = send("ui.authoring.snapshot", path=LAYOUT)
        check(not snapshot["dirty"] and second in snapshot["layout"] and page.read_bytes() == authored,
              "Repair rebound or edited the page")
        check([files(folder) for folder in directories] == before, "Repair changed installed files")
    with editor(exe, project, out, "verify", language="en") as send:
        ui = Native(send, out)
        for package, target in ((PACKAGE, first), (other, second)):
            ui.open(package)
            check(ui.need("locateInstalled", True)["tooltip"] == target, target)
            ui.press("install")
            wait("verify installed " + target, lambda: target in ui.need("status")["value"])
            ui.select_page(LAYOUT)
            ui.need("apply", target != second)
            ui.capture("reloaded-" + ("first" if target == first else "second"))
        snapshot = send("ui.authoring.snapshot", path=LAYOUT)
        check(not snapshot["dirty"] and second in snapshot["layout"], "Page lost the installed theme on restart")
    after = [files(folder) for folder in directories]
    check(before == after and page.read_bytes() == authored, "Restart changed an installation or the bound page")
    evidence.update(before=before, after=after, boundPage=LAYOUT, retainedTheme=second,
                    pageHash=hashlib.sha256(authored).hexdigest(), passed=True)
    write(out / "result.json", evidence)
    print("PASS: two installed Ember versions, damaged dependency, backup, repair, page binding and restart")


if __name__ == "__main__":
    main()
