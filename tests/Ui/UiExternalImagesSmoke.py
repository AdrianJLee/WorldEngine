"""Exercise external image delivery on both layout formats with a fresh Editor on reload."""
import argparse
import re
import shutil
import uuid
from pathlib import Path

from ContentBrowserMenuSmoke import editor, stage, project_copy, check
from UiGenerationSmoke import Client, apply_and_save, exercise, key_for, legacy_and_backdrop

ROOT = Path(__file__).resolve().parents[2]


def component_images(options, client, generated):
    assets = options.project / "assets"
    menu = (assets / "ui/main_menu.wui").read_text(encoding="utf-8-sig")
    header, nodes = menu.split("Nodes:\n", 1)
    header = re.sub(r"(?m)^DocumentKey: .*", "DocumentKey: {key}", header)
    header = header.replace("Screen: MainMenu", "Screen: {screen}") + "Nodes:\n"
    panel, children = nodes.split("    Children:\n", 1)
    crest = children.split("      - Id: title", 1)[0]
    check("Type: Panel" in panel and "Type: Image" in crest and "duel.hud" in children, "Menu fixture changed")
    fill = "{ Min: [0,0], Max: [1,1], Pivot: [0,0], Offset: [0,0], Size: [0,0] }"

    def write(name, key, body):
        path = f"ui/external_{name}.wui"
        with (assets / path).open("x", encoding="utf-8") as target:
            target.write(header.format(key=key, screen="External" + name) + body)
        return path

    def definition(name, body, props):
        key, root = uuid.uuid4().hex, uuid.uuid4().hex
        body = re.sub(r"NodeKey: [0-9a-f]{32}", "NodeKey: " + root, body, count=1)
        body = body.replace("    Anchor:", "    Props:\n      componentDefinition: 1\n" +
                            "".join(f"      {field}: {value}\n" for field, value in props.items()) +
                            "    Anchor:", 1)
        return write(name, key, body), key, root

    # Keep the menu's real controls and expose a child's skin, too. A public
    # child must never grant permission to replace a private instance root.
    children = children.replace("Props: { label:", "Props: { skin: " + options.image +
                                ", componentPublic.property.skin: 1, label:", 1)
    menu_body = panel + "    Children:\n" + children
    public = definition("Menu", menu_body, {"skin": options.image, "componentPublic.property.skin": 1})
    private = definition("Private", menu_body, {"skin": options.image})
    icon = re.sub(r"(?m)^        Props: .*\n", "", crest)
    icon = re.sub(r"(?m)^    ", "", icon)
    portrait = definition("Portrait", icon, {"texture": options.image, "componentPublic.property.texture": 1})
    atlas = Path(generated).with_suffix(".watlas").as_posix()
    check((assets / atlas).is_file(), atlas)
    badge = definition("Badge", icon, {"atlas": atlas, "sprite": "whole", "componentPublic.property.atlas": 1,
                                       "componentPublic.property.sprite": 1})

    def instance(name, kind, source, anchor):
        path, key, root = source
        return (f"  - Id: {name}\n    NodeKey: {uuid.uuid4().hex}\n    Type: {kind}\n"
                f"    Props:\n      componentSource: {path}\n      componentKey: {key}\n"
                f"      componentRoot: {root}\n    Anchor: {anchor}\n")

    icon_anchor = crest.split("Anchor: ", 1)[1].strip()
    page = write("Page", uuid.uuid4().hex, instance("menu", "Panel", public, fill) +
                 instance("portrait", "Image", portrait, icon_anchor) +
                 instance("badge", "Image", badge, icon_anchor.replace("[0,24]", "[72,24]")))
    page_file = assets / page
    original = page_file.read_bytes()

    def snapshot(path=page):
        return client.call("ui.authoring.snapshot", path=path)

    def propose(base, text, reject=False):
        return client.call("ui.authoring.propose", path=base["path"], revision=base["revision"],
                           documentKey=base["documentKey"], content=text, reject=reject)

    def undo(changed, before):
        restored = client.call("ui.authoring.undo", path=changed["path"], revision=changed["revision"],
                               documentKey=changed["documentKey"])
        check(restored["layout"] == before["layout"] and not restored["dirty"], "Failed to restore fixture draft")

    def request(keys, reject=False):
        job = client.call("ui.art.request", path=page, scope="selection" if keys else "page",
                          nodeKeys=keys, reject=reject)
        return None if reject else job["jobId"]

    def unchanged(before, job_id):
        after = snapshot()
        check(all(before[k] == after[k] for k in ("layout", "revision", "dirty", "conflicts")) and
              page_file.read_bytes() == original, "A rejected component preview changed the authoring session")
        check(not list((assets / "textures/ui/generated").glob(job_id + ".*")), "Rejected art was published")
        client.call("ui.art.cancel", jobId=job_id)

    base = snapshot()
    menu_key, portrait_key, badge_key = [key_for(base["layout"], alias) for alias in ("menu", "portrait", "badge")]
    invalid = base["layout"].replace("componentSource:", f"skin: {options.image}\n      componentSource:", 1)
    propose(base, invalid, reject=True)
    check(snapshot()["revision"] == base["revision"] and not snapshot()["conflicts"], "Invalid instance leaked")
    # Only the in-memory definition changes between preview and application.
    job = request([menu_key])
    client.call("ui.art.submit", jobId=job, image=options.image)
    source = snapshot(public[0])
    bound = propose(source, source["layout"].replace("    Anchor:", '    Bind: { skin: "script:player.portrait" }\n    Anchor:', 1))
    request([menu_key], reject=True)
    client.call("ui.art.apply", jobId=job, reject=True)
    unchanged(base, job)
    undo(bound, source)

    # Both the candidate and current draft expand separately. Merging an old
    # override into a different component with the same key and type must fail.
    job = request([menu_key])
    client.call("ui.art.submit", jobId=job, image=options.image)
    replacement = base["layout"]
    for old, new in zip(public, private):
        replacement = replacement.replace(old, new)
    changed = propose(base, replacement)
    client.call("ui.art.apply", jobId=job, reject=True)
    unchanged(changed, job)
    job = request([portrait_key, menu_key])
    client.call("ui.art.submit", jobId=job, image=options.image, reject=True)
    check("skin" in client.call("ui.art.status", jobId=job)["diagnostic"], "Missing private-property diagnostic")
    unchanged(changed, job)
    undo(changed, base)

    job = request([menu_key, portrait_key])
    ready = client.call("ui.art.submit", jobId=job, image=options.image)
    layout = client.call("ui.art.preview", jobId=job)["candidate"]
    check(layout.count("componentOverride.") == 2 and layout.count(ready["image"]) == 2 and
          not re.search(r"(?m)^\s+(skin|texture):", layout), "Direct image field written to a linked instance")
    apply_and_save(client, page_file, page, job)
    job = request([badge_key])
    sprite = dict(name="badge", x=0, y=0, width=ready["width"], height=ready["height"])
    ready = client.call("ui.art.submit", jobId=job, image=options.image, sprites=[sprite])
    apply_and_save(client, page_file, page, job)
    layout = snapshot()["layout"]
    check(layout.count("componentOverride.") == 4 and ready["atlas"] in layout and
          not re.search(r"(?m)^\s+(sprite|atlas):", layout), "Atlas overrides did not survive save")

    job = request([])
    client.call("ui.art.submit", jobId=job, image=options.page_image)
    apply_and_save(client, page_file, page, job)
    layout = snapshot()["layout"]
    check(layout.index("Id: ui_art_backdrop") < layout.index("Id: menu") and "Children:" not in layout and
          layout.count("componentSource:") == 3 and layout.count("componentOverride.") == 4,
          "Page art modified the instance tree or dropped an override")
    return page


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, "Editor")
    project = project_copy(out)
    jpg = "textures/perlin-reference.jpg"
    shutil.copyfile(ROOT / "third_party/glm/doc/manual/noise-perlin1.jpg", project / "assets" / jpg)
    png = "textures/char_skin_wrinkle_nrm.png"
    with editor(exe, project, out, "images") as send:
        options = argparse.Namespace(project=project, port=send.port, mcp=None, role=None, path="ui/showcase_actions.wui",
                                     image=png, page_image=jpg)
        client = Client(options)
        client.open()
        layouts = [options.path, "ui/showcase_actions.ui.luau"]
        try:
            generated = exercise(options, client, layouts[0], png, jpg)
            exercise(options, client, layouts[1], jpg, png)
            legacy_and_backdrop(options, client, generated)
            component_page = component_images(options, client, generated)
            layouts.append(component_page)
            saved = {path: client.call("ui.authoring.snapshot", path=path)["layout"] for path in layouts}
        finally:
            client.close()
    with editor(exe, project, out, "readback") as send:
        for path, expected in saved.items():
            doc = send("ui.authoring.snapshot", path=path)
            check(doc["layout"] == expected and not doc["dirty"], path)
        # Request resolves all linked definitions from disk in the new process.
        client = Client(argparse.Namespace(port=send.port, mcp=None))
        job = client.call("ui.art.request", path=component_page, scope="selection",
                          nodeKeys=[key_for(saved[component_page], "menu")])
        client.call("ui.art.cancel", jobId=job["jobId"])
    print("PASS: external images, component overrides, protected targets, undo, redo and independent reload")


if __name__ == "__main__":
    main()
