"""Record NetworkCoop replication and replay a client reconnect through the editor.

python tests/Network/EditorTrace.py --editor build/x64-Debug/Editor/Debug/Editor.exe \
    --project templates/project-example [--dedicated] [--language zh-CN]
"""

import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.dont_write_bytecode = True
from EditorPlay import Children, Editor, ROOT, check_session, free_port, require, save_json, wait_for, widget_id
from RunMultiplayer import Peer


LEVEL = "scenes/NetworkCoop.wlevel"
TRACE = "network.trace."
LIMIT = 16 * 1024 * 1024


def numbers(text):
    return [int(d) for d in re.findall(r"\d+", text)]


def segment(editor, group, index):
    key = f"{widget_id(group)}.segment.{index}"
    editor.click(key)
    editor.node(key, lambda n: n["value"] == "true")


def open_editor(args, project, output, name):
    # Make the trace rows visible even at 720p. Navigation still uses the Run menu.
    save_json(project / "local" / f"{name}-layout.json",
              {"version": 2, "root": {"type": "tabs", "panels": ["view", "network"], "active": 0},
               "floating": [], "float_memory": []})
    return Editor(args, project, output, name)


def read_frames(path, role):
    require(0 < path.stat().st_size <= LIMIT, path)
    frames = [json.loads(line) for line in path.read_text(encoding="utf-8-sig").splitlines()]
    require(len(frames) > 1, path)
    previous = -1
    for row in frames:
        require(row["version"] == 1 and row["role"] == role and not row.get("error"), path)
        require(type(row.get("wireVersion")) is int and row["wireVersion"] == 3,
                f"Missing or incorrect game protocol version in {path.name}")
        require(row["elapsedMs"] >= previous and len(row["traffic"]) <= 128, path)
        previous = row["elapsedMs"]
        require(all(set(m) == {"player", "ready"} for m in row["members"]), "Non-local member data")
        for b in row["traffic"]:
            require(set(b) == {"peer", "id", "object", "in", "out", "baseline", "delta", "resync"}, b.keys())
            require(isinstance(b["object"], str) and b["object"].isdigit(), b["object"])
        require(set(row) <= {"version", "wireVersion", "elapsedMs", "role", "state", "error", "players", "ready", "local",
                             "port", "sent", "received", "rtt", "route", "scene", "tick", "dropped", "queued",
                             "rejected", "lease", "draining", "signaling", "roomReady", "members", "truncated",
                             "traffic", "fixedP95Us", "fixedP99Us", "fixedSamples", "corrections",
                             "peakCorrectionMm"}, "Unexpected data in the trace")
    return frames


def replicated(frame, uuid):
    return next((b for b in frame["traffic"] if b["object"] == uuid and b["baseline"] > 0), None)


def vault_exchange(frame, uuid):
    # NetworkCoop replies to a keyless player's Open request in both modes,
    # including when this late client is a spectator. The vault stays intact.
    request = next((b for b in frame["traffic"] if b["id"] == 4101 and b["object"] == uuid and b["out"]), None)
    if request and any(b["id"] == 4102 and b["in"] and b["peer"] == request["peer"] for b in frame["traffic"]):
        return request


def record_reconnect(editor, args, directory, port, uuid):
    runtime = args.editor.parents[2] / "Runtime" / args.editor.parent.name / "Runtime.exe"
    path = directory / "client-2.jsonl"
    count = args.clients + int(not args.dedicated) + 1

    def roster():
        try:
            row = json.loads((directory / "0.json").read_bytes())
        except (OSError, json.JSONDecodeError):
            return None
        if row["state"] == "playing" and row["ready"] == row["players"]:
            return {member["player"] for member in row["members"]}

    # Only this independent test client gets a control port. The editor's
    # launcher and its process handles are exercised unchanged.
    with ExitStack() as stack:
        client = Peer(stack, editor.folder, runtime, editor.project, path.stem, port, ["--net-trace", path])

        def joined():
            row = client.status()
            if row and row["state"] == "playing" and row["ready"] == row["players"] == count and replicated(row, uuid):
                members = roster()
                if members and len(members) == count and row["local"] in members:
                    return row["local"]

        def exchanged():
            row = client.status()
            return row and row["elapsedMs"] >= 1000 and vault_exchange(row, uuid)

        player = wait_for("second client joined with the key baseline", joined, 60)
        client.send("open", 1)
        wait_for("reliable vault reply before suspend", exchanged)
        client.command("net.suspend")
        require(json.loads(client.command("net.status"))["state"] == "offline", "Client did not suspend")

        def released():
            members = roster()
            return members and len(members) == count - 1 and player not in members

        wait_for("suspended client left the active roster", released)
        # Report flushes each sample and emits none while offline. Use this
        # real file boundary, independent of ticks, counters or clock values.
        prefix = path.read_bytes()
        require(prefix.endswith(b"\n"), "Incomplete pre-suspend recording")
        client.command("net.resume")
        require(wait_for("second client rejoined with a fresh baseline", joined, 60) == player, "Seat changed")
        client.send("open", 2)
        wait_for("reliable vault reply after resume", exchanged)

    require(path.read_bytes().startswith(prefix), "Resume replaced the pre-suspend recording")
    return path, (prefix.count(b"\n"), player)


def record(editor, args, uuid):
    editor.command("scene.open", path=str(editor.project / "assets" / LEVEL))
    wait_for("real NetworkCoop entities", lambda: any(
        e["name"] == "Amber key" for e in json.loads(editor.command("scene.list"))))
    editor.open_from_menu()
    editor.node("network.record", lambda n: n["value"] == "false" and n["tooltip"])
    if args.dedicated:
        segment(editor, "network.mode", 1)
    port = free_port()
    editor.number("network.port", port)
    editor.click("network.record")
    editor.node("network.record", lambda n: n["value"] == "true")
    editor.capture("trace-setup")
    authority = "server" if args.dedicated else "host"
    children = Children()
    try:
        root = check_session(editor, args, children, {"port": port, "capacity": 8})
        directory, = root.glob(f"{editor.process.pid}-*")
        editor.node("network.scene", lambda n: n["value"] == LEVEL)
        editor.node("network.record", lambda n: n["value"] == "true" and not n["interactive"])

        def has_baselines():
            for index in (0, 1):
                try:
                    row = json.loads((directory / f"{index}.json").read_text(encoding="utf-8-sig"))
                except (OSError, json.JSONDecodeError):
                    return False
                if not (row["elapsedMs"] >= 2000 and replicated(row, uuid)):
                    return False
            return True

        wait_for("NetworkCoop baseline in both live processes", has_baselines, 60)
        client_path, reconnect = record_reconnect(editor, args, directory, port, uuid)
        segment(editor, "network.page", 3)
        editor.node(TRACE + "hint")
        require(widget_id(TRACE + "load") not in editor.tree(), "Opened a live file")
        segment(editor, "network.page", 0)
        editor.click("network.stop")
        editor.node("network.start")
        children.check_exit()
        require(widget_id("network.error") not in editor.tree(), "Stop reported a process error")
    finally:
        children.close()
    paths = [directory / f"{authority}.jsonl", directory / "client-1.jsonl", client_path]
    require(set(directory.iterdir()) == set(paths), "Missing recordings or leftover control files")
    config = json.loads((editor.project / "local/network-play.json").read_text(encoding="utf-8-sig"))
    require(config["recordTrace"] is True and config["lastTrace"] == directory.name, config)
    save_json(editor.folder / "config.json", config)
    for path in paths:
        shutil.copyfile(path, editor.folder / path.name)
    return paths, reconnect


def inspect(editor, path, uuid, source=0, reconnect=None):
    role = path.stem.split("-")[0]
    frames = read_frames(path, role)
    if source:
        editor.click(TRACE + "source")
        editor.click(f"{widget_id(TRACE + 'source')}.option.{source}")
    else:
        editor.click(TRACE + "load")
    editor.node(TRACE + "file", lambda n: n["states"] == path.stem and n["value"].endswith(path.name))
    end = frames[-1]["elapsedMs"]
    editor.node(TRACE + "time", lambda n: n["value"] == str(end))
    first = frames[0]
    editor.number(TRACE + "time", first["elapsedMs"])
    editor.node(TRACE + "sample", lambda n: numbers(n["value"]) == [
        first["elapsedMs"], end, first["tick"], first["scene"]])
    editor.node(TRACE + "wire_version", lambda n: numbers(n["value"]) == [first["wireVersion"]])
    editor.click(TRACE + "play")
    editor.node(TRACE + "sample", lambda n: numbers(n["value"])[0] > first["elapsedMs"])

    def replay_finished():
        node = editor.tree().get(widget_id(TRACE + "time"))
        return node and node["visible"] and node["value"] == str(end)

    wait_for("real-time replay to reach the last sample", replay_finished, 25 + end / 1000)
    if reconnect:
        split, player = reconnect
        require(0 < split < len(frames), "Missing one side of the reconnect")
        before, after = frames[split - 1], frames[-1]
        require(before["elapsedMs"] < after["elapsedMs"], "Recording clock did not advance across resume")
        for label, row in (("before", before), ("after", after)):
            entry = vault_exchange(row, uuid)
            require(row["state"] == "playing" and row["local"] == player and replicated(row, uuid) and entry,
                    f"Missing seat, baseline or vault exchange {label} reconnect")
            seek(editor, row, end)
            if label == "before":
                filter_traffic(editor, str(entry["id"]))
            check_bucket(editor, entry)
            editor.capture(f"diagnostics-{path.stem}-{label}")
        return
    # Select a real interior sample and cross-check bytes and sync counts against
    # the file, not against the editor's own time or data labels.
    candidates = [row for row in frames[1:-1] if row["state"] == "playing" and replicated(row, uuid)]
    require(candidates, f"Missing interior sample for {uuid} on {role}")
    row = candidates[len(candidates) // 2]
    seek(editor, row, end)
    entry = replicated(row, uuid)
    require(entry["in" if role == "client" else "out"] > 0, entry)
    filter_traffic(editor, uuid)
    check_bucket(editor, entry)
    editor.capture("diagnostics-" + path.stem)


def seek(editor, row, end):
    editor.number(TRACE + "time", row["elapsedMs"])
    editor.node(TRACE + "sample", lambda n: numbers(n["value"]) == [
        row["elapsedMs"], end, row["tick"], row["scene"]] and n["states"] == row["state"])
    editor.node(TRACE + "wire_version", lambda n: numbers(n["value"]) == [row["wireVersion"]])
    editor.node(TRACE + "connection", lambda n: numbers(n["value"]) == [
        row["rtt"], row["local"], row["ready"], row["players"]])
    editor.node(TRACE + "health", lambda n: numbers(n["value"]) == [row["queued"], row["dropped"], row["rejected"]])
    editor.node(TRACE + "corrections", lambda n: numbers(n["value"]) == [
        row["corrections"], row["peakCorrectionMm"]])
    if row.get("fixedSamples"):
        expected = [f"{row[key] / 1000:.3f}" for key in ("fixedP95Us", "fixedP99Us")]
        editor.node(TRACE + "fixed", lambda n: re.findall(r"\d+\.\d{3}", n["value"]) == expected and
                    numbers(n["value"])[-1] == row["fixedSamples"])
    # When a peer leaves, cumulative bytes may decrease and the rate is "-".
    editor.node(TRACE + "bytes", lambda n: byte_totals(n["value"]) == [row["received"], row["sent"]])


def byte_totals(text):
    return [int(value) for value in re.findall(r"(\d+) B \(", text)]


def filter_traffic(editor, value):
    search = editor.node(TRACE + "filter")
    editor.command("ui.type", id=search["id"], text=value)
    editor.node(TRACE + "filter", lambda n: n["value"] == value and n["focused"])
    editor.command("ui.key", id=search["id"], key="Enter")


def check_bucket(editor, entry):
    node = editor.node(TRACE + "bucket.0", lambda n: numbers(n["label"]) == [
        entry["peer"], entry["id"], int(entry["object"])])
    values = numbers(node["value"])
    require(byte_totals(node["value"]) == [entry["in"], entry["out"]] and
            values[-3:] == [entry["baseline"], entry["delta"], entry["resync"]], (node, entry))


def check_reload(editor, path, uuid, language):
    original = path.read_bytes()
    first = json.loads(original.splitlines()[0].decode("utf-8-sig"))
    try:
        # Keep the real session data while varying the independent protocol field.
        path.write_text(json.dumps(dict(first, wireVersion=2)), encoding="utf-8")
        editor.click(TRACE + "load")
        editor.node(TRACE + "wire_version", lambda n: numbers(n["value"]) == [2])
        last = json.loads(original.splitlines()[-1])
        legacy = [{k: v for k, v in row.items() if k != "wireVersion"} for row in (first, last)]
        path.write_text("\n".join(map(json.dumps, legacy)), encoding="utf-8")
        editor.click(TRACE + "load")
        unknown = "游戏协议版本 未知" if language == "zh-CN" else "Game protocol version Unknown"
        editor.node(TRACE + "wire_version", lambda n: n["value"].split() == unknown.split())
        editor.number(TRACE + "time", first["elapsedMs"])
        editor.node(TRACE + "sample", lambda n: numbers(n["value"]) == [
            first["elapsedMs"], last["elapsedMs"], first["tick"], first["scene"]])
        editor.node(TRACE + "wire_version", lambda n: n["value"].split() == unknown.split())
        editor.capture("diagnostics-legacy")

        invalid = [json.dumps(dict(first, version=2)).encode(), b"[" * 32768,
                   json.dumps(dict(first, wireVersion="3")).encode(),
                   json.dumps(dict(first, wireVersion=2**32)).encode(),
                   b'{"wireVersion":2,' + json.dumps(first).encode()[1:],
                   json.dumps(dict(first, activeLevel="private")).encode(),
                   original + original.splitlines()[0] + b"\n",  # clock regression
                   json.dumps(dict(first, error="unredacted detail")).encode(),
                   json.dumps(dict(first, members=[{"player": 1, "ready": True, "onlineId": "private"}])).encode(),
                   original + b'{"version":1', b"x" * 65537, b"x" * (LIMIT + 1)]
        for data in invalid:
            path.write_bytes(data)
            editor.click(TRACE + "load")
            editor.node(TRACE + "error", lambda n: bool(n["value"]))
            tree = editor.tree()
            require(all(widget_id(TRACE + key) not in tree for key in ("sample", "wire_version")),
                    "Stale sample after bad trace")
        path.write_bytes(b"\xef\xbb\xbf" + original)
        inspect(editor, path, uuid)
    finally:
        path.write_bytes(original)


def check_unrecorded_fallback(editor, args, start_scene):
    # The attached Network Play workspace hides the main editor's File menu.
    editor.click("shell.attach.main")
    editor.node("shell.attach.main", lambda n: n["value"] == "active")
    editor.click("menu.file")
    editor.click("menu.file.new")
    wait_for("untitled scene", lambda: not json.loads(editor.command("scene.list")))
    editor.click("shell.attach.network")
    editor.node("network.record", lambda n: n["value"] == "false")
    port = free_port()
    editor.number("network.port", port)
    children = Children()
    try:
        root = check_session(editor, args, children, {"port": port, "capacity": 8})
        editor.node("network.scene", lambda n: n["value"] == start_scene)
        run, = root.glob(f"{editor.process.pid}-*")
        require(not list(run.glob("*.jsonl")), "Recording continued while switched off")
        editor.click("network.stop")
        editor.node("network.start")
        children.check_exit()
        require(not run.exists(), "Unrecorded session left control files")
    finally:
        children.close()


def run(args, project, output, uuid, start_scene):
    editor = open_editor(args, project, output, "record")
    try:
        editor.connect()
        paths, reconnect = record(editor, args, uuid)
        segment(editor, "network.page", 3)
        inspect(editor, paths[0], uuid)
        inspect(editor, paths[1], uuid, source=1)
        editor.quit()
    finally:
        editor.close()

    editor = open_editor(args, project, output, "reopen")
    try:
        editor.connect()
        editor.open_from_menu()
        editor.node("network.record", lambda n: n["value"] == "true" and n["interactive"])
        segment(editor, "network.page", 3)
        check_reload(editor, paths[0], uuid, args.language)
        inspect(editor, paths[2], uuid, source=2, reconnect=reconnect)
        segment(editor, "network.page", 0)
        editor.click("network.record")
        editor.node("network.record", lambda n: n["value"] == "false")
        check_unrecorded_fallback(editor, args, start_scene)
        editor.quit()
        config = json.loads((project / "local/network-play.json").read_text(encoding="utf-8-sig"))
        require(config["recordTrace"] is False and config["lastTrace"] == paths[0].parent.name, config)
    finally:
        editor.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--dedicated", action="store_true")
    parser.add_argument("--artifacts", type=Path, default=ROOT / "build")
    parser.add_argument("--renderer", choices=["opengl", "vulkan"])
    parser.add_argument("--language", choices=["en", "zh-CN"], default="en")
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--size", default="1280x720")
    args = parser.parse_args()
    args.clients = 1
    args.editor = args.editor.resolve(strict=True)
    args.project = args.project.resolve(strict=True)
    args.artifacts.mkdir(exist_ok=True, parents=True)
    output = Path(tempfile.mkdtemp(prefix="editor-trace-", dir=args.artifacts)).resolve()
    print(f"Editor trace artifacts: {output}", flush=True)
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="network trace ", dir=build) as temp:
        project = Path(temp) / "projects/default"
        (project / "local").mkdir(parents=True)
        for name in ("assets", "plugins", "src"):
            if (args.project / name).is_dir():
                shutil.copytree(args.project / name, project / name)
        manifest = (args.project / "project.we.yaml").read_text(encoding="utf-8-sig")
        startup = re.search(r"(?m)^start_scene:\s*(\S+)", manifest)
        require(startup and startup[1] != LEVEL, "Expected a different startup level for the scene override check")
        if args.renderer:
            manifest, count = re.subn(r"(?m)^renderer:.*$", f"renderer: {args.renderer}", manifest)
            require(count == 1, "Expected a renderer setting")
        (project / "project.we.yaml").write_text(manifest, encoding="utf-8")
        entities = project / "assets/levels/NetworkCoop/entities"
        key, = [p for p in entities.glob("*.entity") if "Script::CoopKey:" in p.read_text(encoding="utf-8-sig")]
        require(int(key.stem) > 2**53, "The trace test needs a real full-width object ID")
        run(args, project, output, key.stem, startup[1])
    print("PASS: saved level, per-process traces, same-seat reconnect, replay, seek, UUID filter, "
          "game protocol versions, legacy recordings and malformed files")


if __name__ == "__main__":
    main()
