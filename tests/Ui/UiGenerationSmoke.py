"""Exercise Editor UI art jobs on a running, isolated showcase project.

Existing project images exercise validation and application, not model quality.
Exercise the offline-only delivery contract, including rejection of the retired provider.
"""
import argparse
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import time
import uuid


def require(condition, message):
    if not condition:
        raise AssertionError(message)


class Client:
    def __init__(self, options):
        self.options = options
        self.sequence = 0
        self.mcp = None
        self.token = None

    def open(self):
        options = self.options
        if options.mcp:
            self.mcp = subprocess.Popen(
                [str(options.mcp), f"--project={options.project}", f"--port={options.port}"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8",
                env=dict(os.environ, WLD_MCP_AUTO_LAUNCH="0"),
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            self.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                    "clientInfo": {"name": "UiGenerationSmoke", "version": "1"}})
            self.rpc("tools/list", {})
            denied = dict(path=options.path, provider="external", scope="page")
            self.call("ui.art.request", reject=True, **denied)
            self.token = self.call("session.open", role="producer", root=options.project.as_posix(),
                                   task="UiGenerationSmokeRoleCheck")["token"]
            self.call("ui.art.request", reject=True, **denied)
            require(self.call("session.close", token=self.token)["closed"], "Producer session did not close")
            self.token = None
            self.token = self.call("session.open", role=options.role, root=options.project.as_posix(),
                                   task="UiGenerationSmoke")["token"]
            self.call("manage_tools", action="activate", group="ui")
            names = {tool["name"] for tool in self.rpc("tools/list", {})["tools"]}
            for operation in ("snapshot", "propose", "undo", "redo", "save"):
                require("ui.authoring." + operation in names, "Missing UI authoring operation")
            for operation in ("request", "submit", "preview", "apply", "cancel", "status"):
                require("ui.art." + operation in names, "Missing UI art operation")
            self.call("ui.art.request", reject=True, session="expired", **denied)
        status = self.call("ui.art.status")
        require(status["external"], "Offline submission not available")
        require("configured" not in status, "Unexpected generation service configuration")
        self.call("ui.art.request", reject=True, path=options.path, scope="page", provider="service")
        if options.mcp:
            require("ui.art.check" not in names, "Service probes should not be exported")
        print(json.dumps({"transport": "WeMcp" if self.mcp else "direct", "role": options.role,
                          "external": status["external"]}))

    def rpc(self, method, params):
        self.sequence += 1
        self.mcp.stdin.write(json.dumps({"jsonrpc": "2.0", "id": self.sequence, "method": method,
                                         "params": params}, ensure_ascii=False) + "\n")
        self.mcp.stdin.flush()
        while True:
            line = self.mcp.stdout.readline()
            require(line, f"MCP closed during {method}")
            if not line.startswith("{"):
                continue
            response = json.loads(line)
            if response.get("id") == self.sequence:
                require("error" not in response, str(response.get("error")))
                return response["result"]

    def call(self, name, reject=False, **kwargs):
        if self.mcp:
            response = self.rpc("tools/call", {"name": name, "arguments": kwargs})
            ok = not response.get("isError", False)
            text = response["content"][0]["text"]
        else:
            self.sequence += 1
            fields = {key: value if isinstance(value, str) else json.dumps(value, ensure_ascii=False)
                      for key, value in kwargs.items()}
            body = json.dumps(dict(fields, cmd=name, seq=self.sequence), ensure_ascii=False) + "\n"
            with socket.create_connection(("127.0.0.1", self.options.port), timeout=15) as sock:
                sock.sendall(body.encode("utf-8"))
                with sock.makefile("rb") as stream:
                    response = json.loads(stream.readline(16 * 1024 * 1024))
            ok = response["ok"]
            text = response.get("result") if ok else response.get("error")
        require(ok != reject, f"{name} returned {ok}: {str(text)[:320]}")
        if reject or name == "manage_tools":
            return None
        return json.loads(text) if isinstance(text, str) else text

    def close(self):
        if self.mcp:
            try:
                if self.token:
                    require(self.call("session.close", token=self.token)["closed"], "Artist session did not close")
            finally:
                self.mcp.stdin.close()
                try:
                    require(self.mcp.wait(timeout=10) == 0, "WeMcp failed to exit cleanly")
                except subprocess.TimeoutExpired:
                    self.mcp.kill()
                    self.mcp.wait()
                    raise


def asset(options, relative):
    root = (options.project / "assets").resolve(strict=True)
    path = (root / relative).resolve(strict=True)
    require(root in path.parents and path.is_file(), f"Invalid project asset: {relative}")
    return path


def key_for(text, alias):
    match = re.search(r'(?m)^\s*-\s*Id:\s*["\x27]?' + re.escape(alias) +
                      r'["\x27]?\s*$((?:\n[^\n]*){1,5})', text)
    require(match, f"Missing node {alias}")
    key = re.search(r'NodeKey:\s*["\x27]?([0-9a-f]{32})', match.group(1))
    require(key, f"Missing stable identity for {alias}")
    return key.group(1)


def wait_for_preview(client, job_id):
    deadline = time.monotonic() + 130
    while time.monotonic() < deadline:
        preview = client.call("ui.art.preview", jobId=job_id)
        if preview["status"] != "running":
            require(preview["status"] == "ready", str(preview.get("diagnostic")))
            return preview
        time.sleep(0.3)
    raise AssertionError("UI art preview timed out")


def apply_and_save(client, source, path, job_id):
    before = source.read_bytes()
    client.call("ui.art.apply", jobId=job_id, save=True, reject=True)
    applied = client.call("ui.art.apply", jobId=job_id)
    require(source.read_bytes() == before, "Image application wrote the layout")
    current = client.call("ui.authoring.snapshot", path=path)
    require(current["dirty"] and not current["conflicts"], "A reviewed draft should be pending")
    client.call("ui.authoring.save", path=path, documentKey=current["documentKey"], revision="0", reject=True)
    require(source.read_bytes() == before, "Stale revision was written")
    client.call("ui.authoring.save", path=path, documentKey=current["documentKey"], revision=current["revision"])
    return applied


def history(client, source, path, before, applied):
    require(applied["canUndo"], "Apply did not add an undo step")
    saved = source.read_bytes()
    identity = dict(path=path, documentKey=applied["documentKey"])
    client.call("ui.authoring.undo", reject=True, revision=before["revision"], **identity)
    undone = client.call("ui.authoring.undo", revision=applied["revision"], **identity)
    require(undone["canRedo"] and undone["dirty"] and undone["layout"] == before["layout"],
            "Undo failed to restore exactly the pre-apply draft")
    require(source.read_bytes() == saved, "Draft-only undo wrote the source")
    if not client.mcp:
        client.call("quit", reject=True)
    client.call("ui.authoring.redo", reject=True, revision=applied["revision"], **identity)
    redone = client.call("ui.authoring.redo", revision=undone["revision"], save=True, **identity)
    require(redone["canUndo"] and not redone["dirty"] and redone["layout"] == applied["layout"] and
            source.read_bytes() == saved, "Redo failed to restore the exact saved candidate")
    return redone


def exercise(options, client, path, image, page_image):
    source = asset(options, path)
    original = source.read_bytes()
    snapshot = client.call("ui.authoring.snapshot", path=path)
    require(snapshot["project"].casefold() == options.project.name.casefold(), "Wrong editor project")
    require(not snapshot["dirty"] and not snapshot["conflicts"], "An existing draft is open")
    require(snapshot["documentKey"].encode() in original and b"ShowcaseActivateSwitch" in original,
            "The source does not match the running isolated showcase")
    key = key_for(snapshot["layout"], "showcase_activate")
    client.call("ui.authoring.snapshot", reject=True, path="../project.we.yaml")
    client.call("record.start", reject=True, path=str(source))

    cancelled = client.call("ui.art.request", scope="selection", provider="external", path=path,
                            nodeKeys=[key], requestId=uuid.uuid4().hex)
    client.call("ui.art.submit", reject=True, jobId=cancelled["jobId"], image="../project.we.yaml")
    client.call("ui.art.submit", reject=True, jobId=cancelled["jobId"], image=path)
    client.call("ui.art.cancel", jobId=cancelled["jobId"])
    client.call("ui.art.submit", reject=True, jobId=cancelled["jobId"], image=image or path)
    expired = client.call("ui.art.request", scope="selection", provider="external", path=path,
                          nodeKeys=[key], requestId=uuid.uuid4().hex, timeoutMs=100)
    time.sleep(0.15)
    require(client.call("ui.art.status", jobId=expired["jobId"])["status"] == "failed",
            "Expired external job remained live")
    client.call("ui.art.submit", reject=True, jobId=expired["jobId"], image=image or path)
    require(source.read_bytes() == original, "Cancelled or invalid jobs changed the original")
    print(json.dumps({"path": path, "cancelled": cancelled["jobId"], "expired": expired["jobId"],
                      "lateSubmissionsRejected": True}))
    for scope, candidate in (("selection", image), ("page", page_image)):
        before = source.read_bytes()
        snapshot = client.call("ui.authoring.snapshot", path=path)
        args = dict(path=path, scope=scope, requestId=uuid.uuid4().hex, revision=snapshot["revision"],
                    documentKey=snapshot["documentKey"], nodeKeys=[key] if scope == "selection" else [])
        job = client.call("ui.art.request", **args)
        job_id = job["jobId"]
        require(client.call("ui.art.request", **args)["jobId"] == job_id, "Request replay created another job")
        raw = asset(options, candidate).read_bytes()
        first = client.call("ui.art.submit", jobId=job_id, image=candidate)
        replay = client.call("ui.art.submit", jobId=job_id, image=candidate)
        require(first["preview"] == replay["preview"], "Duplicate submission replaced the preview")
        preview = wait_for_preview(client, job_id)
        if options.mcp:
            direct = Client(argparse.Namespace(**dict(vars(options), mcp=None)))
            require(direct.call("ui.art.preview", jobId=job_id) == preview,
                    "MCP and the Editor did not see the same candidate")
        preview_file = (options.project / preview["preview"]).resolve(strict=True)
        require(options.project in preview_file.parents and preview["width"] > 0 and preview["height"] > 0,
                "Invalid local preview")
        require(preview_file.read_bytes() == raw, "External image bytes changed")
        require(source.read_bytes() == before, "Preview overwrote the layout")
        require("ShowcaseActivateSwitch" in preview["candidate"], "Existing gameplay action lost")
        if scope == "selection":
            require("skin:" in preview["candidate"], "Missing button skin")
            # Move the actual showcase button between submission and application.
            changed, count = re.subn(r'Offset:\s*\[\s*-24(?:\.0+)?,\s*24(?:\.0+)?\s*\]',
                                     'Offset: [-40, 40]', snapshot["layout"], count=1)
            require(count == 1, "Use an unmodified showcase copy for the movement check")
            client.call("ui.authoring.propose", path=path, documentKey=snapshot["documentKey"],
                        revision=snapshot["revision"], content=changed)
        else:
            for node_type in ("Button", "Label"):
                require(preview["candidate"].count("Type: " + node_type) == snapshot["layout"].count("Type: " + node_type),
                        f"Background modified the number of {node_type} controls")
            require("artRole: backdrop" in preview["candidate"], "Generated page background was not reserved")
        pre_apply = client.call("ui.authoring.snapshot", path=path)
        applied = apply_and_save(client, source, path, job_id)
        require(applied["status"] == "applied", "Failed to merge the candidate")
        after = source.read_bytes()
        require(after != before and applied["image"].encode() in after, "Missing persisted image reference")
        require(asset(options, applied["image"]).read_bytes() == preview_file.read_bytes(),
                "Versioned asset differs from its preview")
        client.call("ui.art.apply", jobId=job_id)
        require(source.read_bytes() == after, "Duplicate apply changed the source")
        fresh = client.call("ui.authoring.snapshot", path=path)
        require(not fresh["dirty"] and not fresh["conflicts"], "Persisted draft was not clean")
        require(key_for(fresh["layout"], "showcase_activate") == key and "ShowcaseActivateSwitch" in fresh["layout"],
                "Identity or action changed")
        require(re.search(r'Offset:\s*\[\s*-40(?:\.0+)?,\s*40(?:\.0+)?\s*\]', fresh["layout"]),
                "Concurrent positioning was lost")
        if path.endswith(".luau"):
            for line in original.splitlines():
                if line.lstrip().startswith(b"--"):
                    require(line in after, "An authored Luau comment was lost")
        fresh = history(client, source, path, pre_apply, fresh)
        print(json.dumps({"path": path, "scope": scope, "job": job_id, "image": applied["image"],
                          "provider": args.get("provider", "external"), "size": [preview["width"], preview["height"]],
                          "undoRedo": True}))

    # A real multi-target proposal with a bounded sprite from the decoded page.
    keys = [key, key_for(fresh["layout"], "ui_art_backdrop")]
    job = client.call("ui.art.request", provider="external", path=path, scope="selection", nodeKeys=keys)
    sprite = dict(name="whole", x=0, y=0, width=preview["width"], height=preview["height"])
    client.call("ui.art.submit", reject=True, jobId=job["jobId"], image=page_image,
                sprites=[dict(sprite, width=preview["width"] + 1)])
    ready = client.call("ui.art.submit", jobId=job["jobId"], image=page_image, sprites=[sprite])
    require(ready["nodeKeys"] == keys and ready["atlas"].endswith(".watlas"), "Invalid multi-selection")
    apply_and_save(client, source, path, job["jobId"])
    atlas = asset(options, ready["atlas"]).read_text(encoding="utf-8")
    require("whole" in atlas and ready["image"] in atlas, "Atlas does not reference the submitted image")
    require(source.read_bytes().count(ready["atlas"].encode()) >= 2, "The two selected nodes did not update")
    history(client, source, path, fresh, client.call("ui.authoring.snapshot", path=path))
    print(json.dumps({"path": path, "atlas": ready["atlas"], "targets": keys, "undoRedo": True}))
    # A replacement control may have the same script alias and type. The
    # original selection must disappear when its v2 key is removed.
    base = client.call("ui.authoring.snapshot", path=path)
    saved = source.read_bytes()
    selected = client.call("ui.art.request", provider="external", path=path, scope="selection", nodeKeys=[key])
    pending = client.call("ui.art.submit", jobId=selected["jobId"], image=image)
    replacement = uuid.uuid4().hex
    identity = dict(path=path, documentKey=base["documentKey"])
    changed = client.call("ui.authoring.propose", revision=base["revision"],
                          content=base["layout"].replace(key, replacement), **identity)
    require(key_for(changed["layout"], "showcase_activate") == replacement and changed["dirty"],
            "The target replacement did not change the node identity")
    client.call("ui.art.apply", reject=True, jobId=selected["jobId"])
    require(not (options.project / "assets" / pending["image"]).exists() and source.read_bytes() == saved,
            "The removed target caused an unrelated control or the asset library to change")
    client.call("ui.art.cancel", jobId=selected["jobId"])
    restored = client.call("ui.authoring.undo", revision=changed["revision"], **identity)
    require(not restored["dirty"] and restored["layout"] == base["layout"],
            "Undo failed to recover the original target")
    print(json.dumps({"path": path, "removedKeyRejected": key, "replacement": replacement}))
    return ready["image"]


def legacy_and_backdrop(options, client, generated):
    # Use the actual template's menu, with its two existing action buttons and
    # fixed-size panel. Export the copy without v2 identity fields to exercise v1.
    menu = asset(options, "ui/main_menu.wui")
    legacy = menu.read_text(encoding="utf-8-sig").replace("FormatVersion: 2", "FormatVersion: 1", 1)
    legacy = re.sub(r"(?m)^[ \t]*(?:DocumentKey|NodeKey):[^\n]*\n", "", legacy)
    require("FormatVersion: 1" in legacy and "continue_button" in legacy and "inventory_button" in legacy,
            "The menu fixture does not contain the expected actions")
    # An item filling its own small panel and an unmarked full-page decoration
    # both reference generated art. Neither is the reserved page background.
    fill = "{ Min: [0,0], Max: [1,1], Pivot: [0,0], Offset: [0,0], Size: [0,0] }"
    legacy, count = re.subn(
        r"(?m)(^      - Id: crest\n        Type: Image\n)        Props: .*\n        Anchor: .*",
        r"\g<1>" + f"        Props: {{ texture: {generated}, artRole: backdrop, allowOverlap: true }}\n"
                   f"        Anchor: {fill}", legacy, count=1)
    require(count == 1, "The menu crest is no longer an image in the fixed-size panel")
    legacy += ("\n  - Id: page_decoration\n    Type: Image\n"
               f"    Props: {{ texture: {generated}, allowOverlap: true }}\n    Anchor: {fill}\n")
    source = menu.with_name("legacy_menu_" + uuid.uuid4().hex + ".wui")
    with source.open("xb") as out:
        out.write(legacy.encode("utf-8"))
    path = "ui/" + source.name
    snapshot = client.call("ui.authoring.snapshot", path=path)
    require(not snapshot["documentKey"] and not snapshot["dirty"], "Expected a v1 menu copy")
    original = dict(path=path, revision=snapshot["revision"], documentKey=snapshot["documentKey"])
    job = client.call("ui.art.request", scope="selection", provider="external",
                      nodeKeys=["continue_button"], **original)
    ready = client.call("ui.art.submit", jobId=job["jobId"], image=options.image)
    # Reuse the same alias for another Button of the same type, still in the same screen.
    replaced = (legacy.replace("Id: continue_button", "Id: swap")
                .replace("Id: inventory_button", "Id: continue_button")
                .replace("Id: swap", "Id: inventory_button")).encode("utf-8")
    require(replaced != source.read_bytes(), "The v1 alias reuse did not occur")
    source.write_bytes(replaced)
    client.call("ui.art.apply", reject=True, jobId=job["jobId"])
    client.call("ui.authoring.propose", reject=True, content=snapshot["layout"], save=True, **original)
    require(source.read_bytes() == replaced and not (options.project / "assets" / ready["image"]).exists(),
            "A stale v1 preview published an asset or changed the replacement")
    client.call("ui.art.cancel", jobId=job["jobId"])
    require(not (options.project / ready["preview"]).exists(), "Cancelling a ready preview left its staged image")

    for image in (options.page_image, options.image):
        page = client.call("ui.art.request", path=path, provider="external", scope="page")
        result = client.call("ui.art.submit", jobId=page["jobId"], image=image)
        preview = client.call("ui.art.preview", jobId=page["jobId"])["candidate"]
        require(preview.count(generated) == 2 and preview.count("Id: ui_art_backdrop") == 1 and
                preview.count(result["image"]) == 1 and preview.count("artRole: backdrop") == 2,
                "A page job replaced a nested image, an unreserved decoration or duplicated the backdrop")
        apply_and_save(client, source, path, page["jobId"])
        actual = client.call("ui.authoring.snapshot", path=path)
        require(actual["layout"] == preview and not actual["dirty"] and result["image"].encode() in source.read_bytes(),
                "Page preview and persisted layout differ")
    print(json.dumps({"path": path, "staleAliasRejected": True, "unrelatedImagesPreserved": 2,
                      "backdropReused": True}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, type=Path, help="Disposable showcase project copy")
    parser.add_argument("--port", type=int, required=True, help="AI control port of the running Editor")
    parser.add_argument("--path", default="ui/showcase_actions.wui")
    parser.add_argument("--luau-path", default="ui/showcase_actions.ui.luau")
    parser.add_argument("--image", help="Icon asset relative to assets/")
    parser.add_argument("--page-image", help="Page image relative to assets/")
    parser.add_argument("--luau-image", help="Optional different icon for the Luau layout")
    parser.add_argument("--luau-page-image", help="Optional different background for the Luau layout")
    parser.add_argument("--mcp", type=Path, help="WeMcp executable. Without it, use direct loopback control")
    parser.add_argument("--role", help="Authorized project role, required with --mcp")
    options = parser.parse_args()
    options.project = options.project.resolve(strict=True)
    repo = Path(__file__).resolve().parents[2]
    require(repo / "templates" not in options.project.parents and
            (options.project / "project.we.yaml").is_file(), "Use an isolated project copy")
    require(options.image and options.page_image, "Provide both --image and --page-image")
    if options.mcp:
        require(options.role, "Set the authorized --role for the MCP test")
    client = Client(options)
    try:
        client.open()
        generated = exercise(options, client, options.path, options.image, options.page_image)
        exercise(options, client, options.luau_path, options.luau_image or options.image,
                 options.luau_page_image or options.page_image)
        legacy_and_backdrop(options, client, generated)
    finally:
        client.close()


if __name__ == "__main__":
    main()
