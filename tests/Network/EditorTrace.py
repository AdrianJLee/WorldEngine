"""Replay a NetworkCoop pickup and door lift (--quick) or a client reconnect through the editor.

python tests/Network/EditorTrace.py --editor build/x64-Debug/Editor/Debug/Editor.exe \
    --project templates/project-example [--dedicated] [--language zh-CN] [--quick]
"""

import argparse
from contextlib import ExitStack
import json
import math
from pathlib import Path
import re
import shutil
import sys
import tempfile
from typing import NamedTuple

sys.dont_write_bytecode = True
from EditorPlay import Children, Editor, ROOT, check_session, free_port, require, save_json, wait_for, widget_id
from RunMultiplayer import Peer


LEVEL = "scenes/NetworkCoop.wlevel"
TRACE = "network.trace."
LIMIT = 16 * 1024 * 1024
BUDGET = 8192


class Vault(NamedTuple):
    key: str
    door: str
    lift: float
    restricted: str


def drive_vault(project):
    # Editor-launched peers have no control port. Supply intent to the two
    # existing button handlers in the temporary project only. The client must
    # receive the private inventory grant before it can request Open.
    script = project / "assets/scripts/levels/NetworkCoop.luau"
    source = script.read_text(encoding="utf-8-sig")
    driver = """
local traceNext, traceDelay = "take", 0
ecs:AddSystem("TraceVaultPlayer", function(dt)
    if Net:IsAuthority() or not traceNext or (traceNext == "open" and not carrying) then return end
    for _, member in ipairs(Net:Players()) do
        if member.id == Net:LocalId() and member.ready then traceDelay += dt end
    end
end)
local function tracePress(id)
    -- Allow multiple 100 ms samples of the original and picked-up states.
    if id ~= traceNext or traceDelay < 0.4 then return false end
    traceDelay = 0
    traceNext = if id == "take" then "open" else nil
    return true
end
"""
    marker = "ui.onDraw(function()"
    require(source.count(marker) == 1 and source.index("local carrying") < source.index(marker),
            "Expected the NetworkCoop HUD in the inventory handler's scope")
    source = source.replace(marker, driver + marker)
    for action in ("take", "open"):
        source, count = re.subn(rf'(?m)^( +if ui\.button\("vault_{action}",[^\n]*\)) then$',
                                rf'\1 or tracePress("{action}") then', source)
        require(count == 1, f"Expected the NetworkCoop {action} button")
    script.write_text(source, encoding="utf-8")


def numbers(text):
    return [int(d) for d in re.findall(r"\d+", text)]


def segment(editor, group, index):
    key = f"{widget_id(group)}.segment.{index}"
    editor.click(key)
    editor.node(key, lambda n: n["value"] == "true")


def open_editor(args, project, output, name):
    # Make the trace rows visible even at 720p. Navigation still uses the Run menu.
    save_json(project / "local" / f"{name}-layout.json",
              {"version": 2, "root": {"type": "tabs", "panels": ["view", "network", "properties"], "active": 0},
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
        require(row.get("replicationBudget") == (0 if role == "client" else BUDGET)
                and type(row.get("replicationDeferred")) is int and row["replicationDeferred"] >= 0, path)
        if "poses" in row or "posesTruncated" in row:
            require(role != "client" and isinstance(row.get("posesTruncated"), bool), "Pose consent leaked")
            require(0 <= row["poseTick"] <= row["tick"], "unmatched snapshot tick")
            poses = row["poses"]
            require(len({p["object"] for p in poses}) == len(poses) <= 64, "Invalid public pose set")
            for pose in poses:
                require(set(pose) == {"object", "p", "q", "s"} and isinstance(pose["object"], str)
                        and pose["object"].isdigit() and 0 < int(pose["object"]) < 2**64, pose)
                for key, width in (("p", 3), ("q", 4), ("s", 3)):
                    require(len(pose[key]) == width and all(math.isfinite(x) for x in pose[key]), pose)
        previous = row["elapsedMs"]
        require(all(set(m) == {"player", "ready"} for m in row["members"]), "Non-local member data")
        for b in row["traffic"]:
            require(set(b) == {"peer", "id", "object", "in", "out", "baseline", "delta", "resync"}, b.keys())
            require(isinstance(b["object"], str) and b["object"].isdigit(), b["object"])
        require(set(row) <= {"version", "wireVersion", "elapsedMs", "role", "state", "error", "players", "ready", "local",
                             "port", "sent", "received", "rtt", "route", "scene", "tick", "dropped", "queued",
                             "rejected", "lease", "draining", "signaling", "roomReady", "members", "truncated",
                             "traffic", "fixedP95Us", "fixedP99Us", "fixedSamples", "corrections",
                             "peakCorrectionMm", "replicationBudget", "replicationDeferred", "poses",
                             "posesTruncated", "poseTick", "throttled"}, "Unexpected data in the trace")
    return frames


def replicated(frame, uuid):
    return next((b for b in frame["traffic"] if b["object"] == uuid and b["baseline"] > 0), None)


def vault_exchange(frame, uuid):
    # Both a successful pickup and a keyless Open produce a reliable result.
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


def record(editor, args, vault):
    editor.command("scene.open", path=str(editor.project / "assets" / LEVEL))
    wait_for("real NetworkCoop entities", lambda: any(
        e["name"] == "Amber key" for e in json.loads(editor.command("scene.list"))))
    player = json.loads(editor.command("scene.get", name="Cobalt player", component="NetworkIdentityComponent"))
    policy = player["component"]["fields"]
    require(policy["Enabled"] and policy["SyncTransform"] and policy["OwnerOnly"], player)
    if not args.quick:
        key_file = editor.project / "assets/levels/NetworkCoop/entities" / (vault.key + ".entity")
        saved_file = key_file.read_bytes()
        saved_scale = json.loads(editor.command("scene.get", name="Amber key"))["scale"]
        draft = [saved_scale[0] * 2, *saved_scale[1:]]
        editor.command("scene.set", name="Amber key", property="Scale", value=",".join(map(str, draft)))
        require(json.loads(editor.command("state.dump"))["dirty"], "Key draft did not make the scene dirty")
    editor.open_from_menu()
    if not args.quick:
        editor.node("network.scene", lambda n: n["states"] == "dirty" and n["value"] == LEVEL)
        editor.node("network.start", lambda n: LEVEL in n["tooltip"] and n["enabled"])
        editor.node("network.save_scene", lambda n: n["interactive"] and n["enabled"])
    editor.node("network.record", lambda n: n["value"] == "false" and n["tooltip"])
    editor.node("network.recordPoses", lambda n: n["value"] == "false" and not n["interactive"] and n["tooltip"])
    editor.node("network.budget", lambda n: n["value"] == "0" and n["tooltip"])
    if args.dedicated:
        segment(editor, "network.mode", 1)
    port = free_port()
    editor.number("network.port", port)
    editor.number("network.budget", 1, final="1024")
    editor.number("network.budget", BUDGET)
    editor.click("network.record")
    editor.node("network.record", lambda n: n["value"] == "true")
    editor.node("network.recordPoses", lambda n: n["value"] == "false" and n["interactive"])
    editor.click("network.recordPoses")
    editor.node("network.recordPoses", lambda n: n["value"] == "true" and n["tooltip"])
    editor.click("network.record")
    editor.node("network.recordPoses", lambda n: n["value"] == "false" and not n["interactive"])
    editor.click("network.record")
    editor.node("network.recordPoses", lambda n: n["value"] == "false" and n["interactive"])
    editor.click("network.recordPoses")
    editor.node("network.recordPoses", lambda n: n["value"] == "true")
    editor.capture("trace-setup")
    authority = "server" if args.dedicated else "host"
    children = Children()
    try:
        root = check_session(editor, args, children, {"port": port, "capacity": 8})
        directory, = root.glob(f"{editor.process.pid}-*")
        editor.node("network.scene", lambda n: n["value"] == LEVEL)
        editor.node("network.record", lambda n: n["value"] == "true" and not n["interactive"])
        editor.node("network.recordPoses", lambda n: n["value"] == "true" and not n["interactive"])
        editor.node("network.liveBudget", lambda n: numbers(n["value"])[0] == BUDGET)

        opened_at = None

        def recorded():
            nonlocal opened_at
            for index in (0, 1):
                try:
                    row = json.loads((directory / f"{index}.json").read_text(encoding="utf-8-sig"))
                except (OSError, json.JSONDecodeError):
                    return False
                require(row.get("replicationBudget") == (0 if index else BUDGET), row)
                require("poses" not in row and "posesTruncated" not in row, "Pose data in live status")
                if not (row["elapsedMs"] >= (1000 if args.quick else 2000) and replicated(row, vault.key)):
                    return False
                if args.quick:
                    door = replicated(row, vault.door)
                    if not (door and door["delta"] and replicated(row, vault.key)["delta"]):
                        return False
                    if index == 0:
                        if opened_at is None:
                            opened_at = row["elapsedMs"]
                        # Keep recording after delivery, through multiple pose samples.
                        if row["elapsedMs"] - opened_at < 350:
                            return False
                    elif not vault_exchange(row, vault.key):
                        return False
            return True

        wait_for("replicated pickup and door lift" if args.quick else "NetworkCoop baselines",
                 recorded, 20 if args.quick else 60)
        if args.quick:
            row = json.loads((directory / "1.json").read_bytes())
            meter = [b for b in row["traffic"] if b["object"] == vault.door and "applied" in b]
            require(any(b["applied"] for b in meter), "Client never applied the door override")
            total = sum(b["in"] for b in meter)
            require(total > 0 and row["local"] > 0, "Missing client receive statistics")
            editor.click("shell.attach.main")
            editor.command("scene.select", name="Vault door")
            editor.command("ui.activate", panel="properties")
            prefix = "properties.NetworkIdentityComponent."
            editor.capture("live-replication")
            editor.node(prefix + "Recipients", lambda n: n["value"] == f'P{row["local"]}' and n["tooltip"])
            editor.node(prefix + "Received", lambda n: n["value"] == f"{total} B")
            editor.node(prefix + "ReceiveRate", lambda n: n["value"].endswith(" B/s"))
            if not args.dedicated:
                # Owner-only player belongs to the host. No remote client may
                # inherit the previous selection's recipient or byte count.
                editor.command("scene.select", name="Cobalt player")
                editor.node(prefix + "Received", lambda n: n["value"] == "0 B")
                editor.node(prefix + "Recipients", lambda n: n["value"] in ("None", "无"))
            editor.click("shell.attach.network")
        if not args.quick:
            client_path, reconnect = record_reconnect(editor, args, directory, port, vault.key)
        else:
            reconnect = None
        segment(editor, "network.page", 3)
        editor.node(TRACE + "hint")
        require(widget_id(TRACE + "load") not in editor.tree(), "Opened a live file")
        segment(editor, "network.page", 0)
        editor.click("network.stop")
        editor.node("network.start")
        editor.node("network.recordPoses", lambda n: n["value"] == "false" and n["interactive"])
        children.check_exit()
        if args.quick:
            editor.click("shell.attach.main")
            editor.command("ui.activate", panel="properties")
            editor.node(prefix + "Enabled")
            require(widget_id(prefix + "Recipients") not in editor.tree(), "Live counters survived Stop")
            editor.click("shell.attach.network")
        require(widget_id("network.error") not in editor.tree(), "Stop reported a process error")
    finally:
        children.close()
    paths = [directory / f"{authority}.jsonl", directory / "client-1.jsonl"]
    if not args.quick:
        poses = [pose for frame in read_frames(paths[0], authority) if (pose := pose_for(frame, vault.key))]
        require(poses and all(same_values(p["s"], saved_scale) for p in poses),
                "Network authority used the unsaved key transform")
        current = json.loads(editor.command("scene.get", name="Amber key"))["scale"]
        require(same_values(current, draft) and key_file.read_bytes() == saved_file, "Saved play replaced the draft or disk")
        save_json(editor.folder / "unsaved-key.json", dict(draft=draft, disk=saved_scale, recorded=poses[0]["s"]))
        editor.command("scene.set", name="Amber key", property="Scale", value=",".join(map(str, saved_scale)))
    if reconnect:
        paths.append(client_path)
    require(set(directory.iterdir()) == set(paths), "Missing recordings or leftover control files")
    config = json.loads((editor.project / "local/network-play.json").read_text(encoding="utf-8-sig"))
    require(config["recordTrace"] is True and config["lastTrace"] == directory.name
            and config["replicationBudget"] == BUDGET and "recordPoses" not in config, config)
    save_json(editor.folder / "config.json", config)
    for path in paths:
        shutil.copyfile(path, editor.folder / path.name)
    return paths, reconnect


def decimal_values(text):
    return [float(d) for d in re.findall(r"[-+]?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?", text)]


def same_values(a, b):
    return len(a) == len(b) and all(math.isclose(x, y, rel_tol=1e-6, abs_tol=1e-6) for x, y in zip(a, b))


def pose_for(row, uuid):
    return next((p for p in row.get("poses", ()) if p["object"] == uuid), None)


def door_transition(frames, vault, key, door):
    # Both are root entities. The editor still holds their authored transforms.
    # Compare the authoritative world poses against those and CoopKey.Lift.
    closed = door["location"]
    raised = closed.copy()
    raised[1] += vault.lift
    samples = [i for i, row in enumerate(frames) if pose_for(row, vault.door)]
    require(len(samples) >= 4, "No door poses before and after the pickup")
    first, last = samples[0], samples[-1]
    require(samples == list(range(first, last + 1)), "Missing door samples during the vault action")
    picked = opened = None
    for i in samples:
        row = frames[i]
        held, gate = pose_for(row, vault.key), pose_for(row, vault.door)
        require(held and row["scene"] == frames[first]["scene"], "Lost the key or changed scene")
        require(same_values(held["s"], key["scale"]) and same_values(gate["s"], door["scale"]),
                "A position-only action changed the scale")
        if picked is None and not same_values(held["p"], key["location"]):
            picked = i
        if picked is not None:
            require(held["p"][1] < 0 and same_values(held["p"][::2], key["location"][::2]),
                    "Pickup did not lower the key beneath its original position")
        if opened is None and not same_values(gate["p"], closed):
            opened = i
        require(same_values(gate["p"], closed if opened is None else raised),
                f"Unexpected door position at sample {i + 1}: {gate['p']}")
    require(picked is not None and opened is not None and first < picked < opened < last
            and frames[opened]["state"] == "playing", f"Expected pickup then lift in {first, picked, opened, last}")
    return opened


def inspect_poses(editor, frames, vault, quick):
    require(not any(p["object"] == vault.restricted for row in frames for p in row.get("poses", ())),
            "Owner-only player appeared in the public pose recording")
    memory = {"Amber key": json.loads(editor.command("scene.get", name="Amber key"))}
    uuid = vault.door if quick else vault.key
    if quick:
        memory["Vault door"] = json.loads(editor.command("scene.get", name="Vault door"))
        index = door_transition(frames, vault, memory["Amber key"], memory["Vault door"])
    else:
        candidates = [i for i in range(1, len(frames) - 1)
                      if frames[i]["state"] == "playing" and all(pose_for(f, uuid) for f in frames[i-1:i+2])
                      and frames[i]["elapsedMs"] < frames[i+1]["elapsedMs"]]
        require(candidates, "No consecutive public key samples")
        index = candidates[len(candidates) // 2]
        pose = pose_for(frames[index], uuid)
        require(same_values(pose["p"], memory["Amber key"]["location"])
                and same_values(pose["s"], memory["Amber key"]["scale"]),
                "The recorded Amber key does not match the saved NetworkCoop transform")
    row = frames[index]
    editor.number(TRACE + "time", row["elapsedMs"])
    segment(editor, TRACE + "detail", 1)
    editor.click(TRACE + "object")
    option = next(i for i, p in enumerate(row["poses"]) if p["object"] == uuid)
    key = f"{widget_id(TRACE + 'object')}.option.{option}"
    editor.node(key, lambda n: n["label"] == uuid)
    editor.click(key)

    def check_sample(i):
        expected = frames[i]
        editor.node(TRACE + "index", lambda n: numbers(n["value"]) == [i + 1, len(frames)])
        editor.node(TRACE + "object", lambda n: n["value"] == uuid)
        editor.node(TRACE + "time", lambda n: n["value"] == str(expected["elapsedMs"]))
        editor.node(TRACE + "budget", lambda n: numbers(n["value"]) ==
                    [expected["replicationBudget"], expected["replicationDeferred"]])
        for field, name in (("p", "position"), ("q", "rotation"), ("s", "scale")):
            editor.node(TRACE + name, lambda n: same_values(decimal_values(n["value"]), pose_for(expected, uuid)[field]))
        start = i
        while (start > 0 and i - start < 63 and frames[start - 1]["scene"] == expected["scene"]
               and pose_for(frames[start - 1], uuid)):
            start -= 1
        editor.node(TRACE + "history", lambda n: numbers(n["value"]) ==
                    [frames[start]["elapsedMs"], expected["elapsedMs"], i + 1 - start])
        for axis, suffix in enumerate("xyz"):
            samples = [pose_for(f, uuid)["p"][axis] for f in frames[start:i + 1]]
            editor.node(TRACE + "history." + suffix,
                        lambda n: same_values(decimal_values(n["value"]), [min(samples), max(samples)]))

    check_sample(index)
    editor.click(TRACE + "previous")
    check_sample(index - 1)
    if quick:
        editor.capture("diagnostics-closed")
    editor.click(TRACE + "next")
    check_sample(index)
    editor.capture("diagnostics-poses")
    for name, entity in memory.items():
        require(json.loads(editor.command("scene.get", name=name)) == entity, f"Replay modified {name}")
    segment(editor, TRACE + "detail", 0)


def inspect(editor, path, vault, source=0, reconnect=None, quick=False):
    uuid = vault.key
    role = path.stem.split("-")[0]
    frames = read_frames(path, role)
    if source and not quick:
        editor.node(TRACE + "filter", lambda n: n["value"] == uuid)
    if source:
        editor.click(TRACE + "source")
        editor.click(f"{widget_id(TRACE + 'source')}.option.{source}")
    else:
        editor.click(TRACE + "load")
    editor.node(TRACE + "file", lambda n: n["states"] == path.stem and n["value"].endswith(path.name))
    editor.node(TRACE + "context", lambda n: path.parent.name in n["value"])
    if source and not quick:
        editor.node(TRACE + "filter", lambda n: n["value"] == uuid)
        editor.node(TRACE + "context", lambda n: uuid in n["value"])
    end = frames[-1]["elapsedMs"]
    editor.node(TRACE + "time", lambda n: n["value"] == str(end))
    if role != "client":
        inspect_poses(editor, frames, vault, quick)
    else:
        require(widget_id(TRACE + "detail") not in editor.tree(), "Client offered a pose viewer")
    if quick:
        return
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
    editor.node(TRACE + "health", lambda n: numbers(n["value"]) == [row["queued"], row["dropped"], row["rejected"], row["throttled"]])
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
    # The empty WUI field exposes localized placeholder text. Its context
    # readout independently confirms whether any traffic filter is active.
    if search["value"].isdecimal():
        editor.click(TRACE + "filter")
        editor.node(TRACE + "filter", lambda n: n["focused"])
        editor.command("ui.key", id=search["id"], key="A", ctrl=1)
        editor.command("ui.key", id=search["id"], key="Backspace")
        editor.node(TRACE + "context", lambda n: "Object/filter All" in n["value"] or "对象/筛选 全部" in n["value"])
    editor.command("ui.type", id=search["id"], text=value)
    editor.node(TRACE + "filter", lambda n: n["value"] == value and n["focused"])
    editor.command("ui.key", id=search["id"], key="Enter")


def check_bucket(editor, entry):
    node = editor.node(TRACE + "bucket.0", lambda n: numbers(n["label"]) == [
        entry["peer"], entry["id"], int(entry["object"])])
    values = numbers(node["value"])
    require(byte_totals(node["value"]) == [entry["in"], entry["out"]] and
            values[-3:] == [entry["baseline"], entry["delta"], entry["resync"]], (node, entry))


def check_reload(editor, path, vault, language):
    original = path.read_bytes()
    first = json.loads(original.splitlines()[0].decode("utf-8-sig"))
    try:
        # Keep the real session data while varying the independent protocol field.
        path.write_text(json.dumps(dict(first, wireVersion=2)), encoding="utf-8")
        editor.click(TRACE + "load")
        editor.node(TRACE + "wire_version", lambda n: numbers(n["value"]) == [2])
        last = json.loads(original.splitlines()[-1])
        added = {"wireVersion", "poses", "poseTick", "throttled", "posesTruncated", "replicationBudget", "replicationDeferred"}
        legacy = [{k: v for k, v in row.items() if k not in added} for row in (first, last)]
        path.write_text("\n".join(map(json.dumps, legacy)), encoding="utf-8")
        editor.click(TRACE + "load")
        unknown = "游戏协议版本 未知" if language == "zh-CN" else "Game protocol version Unknown"
        editor.node(TRACE + "wire_version", lambda n: n["value"].split() == unknown.split())
        editor.number(TRACE + "time", first["elapsedMs"])
        editor.node(TRACE + "sample", lambda n: numbers(n["value"]) == [
            first["elapsedMs"], last["elapsedMs"], first["tick"], first["scene"]])
        editor.node(TRACE + "wire_version", lambda n: n["value"].split() == unknown.split())
        require(all(widget_id(TRACE + k) not in editor.tree() for k in ("detail", "budget")), "Legacy data invented")
        editor.capture("diagnostics-legacy")

        sample = next(row for row in map(json.loads, original.splitlines()) if row.get("poses"))
        pose = sample["poses"][0]
        # One timestamp is legal for multiple samples. Preserve the selected
        # UUID across reordering and a missing sample without carrying values over.
        missing = dict(sample, poses=[])
        path.write_text("\n".join(map(json.dumps, (missing, sample))), encoding="utf-8")
        editor.click(TRACE + "load")
        editor.node(TRACE + "index", lambda n: numbers(n["value"]) == [2, 2])
        segment(editor, TRACE + "detail", 1)
        editor.node(TRACE + "object", lambda n: n["value"] == pose["object"])
        editor.click(TRACE + "previous")
        editor.node(TRACE + "index", lambda n: numbers(n["value"]) == [1, 2])
        editor.node(TRACE + "pose_missing")
        require(widget_id(TRACE + "position") not in editor.tree(), "Stale position in an empty sample")
        editor.click(TRACE + "next")
        editor.node(TRACE + "position", lambda n: same_values(decimal_values(n["value"]), pose["p"]))

        invalid = [json.dumps(dict(first, version=2)).encode(), b"[" * 32768,
                   json.dumps(dict(first, wireVersion="3")).encode(),
                   json.dumps(dict(first, wireVersion=2**32)).encode(),
                   b'{"wireVersion":2,' + json.dumps(first).encode()[1:],
                   json.dumps(dict(first, activeLevel="private")).encode(),
                   original + original.splitlines()[0] + b"\n",  # clock regression
                   json.dumps(dict(first, error="unredacted detail")).encode(),
                   json.dumps(dict(first, members=[{"player": 1, "ready": True, "onlineId": "private"}])).encode(),
                   original + b'{"version":1', b"x" * 65537, b"x" * (LIMIT + 1)]
        invalid.extend(json.dumps(dict(sample, poses=poses)).encode() for poses in (
            [dict(pose, object=str(2**64))], [pose, pose], [dict(pose, p=pose["p"][:2])],
            [dict(pose, q=[0, 0, 0, 0])], [dict(pose, s=[float("inf"), *pose["s"][1:]])],
            [dict(pose, object=str(int(pose["object"]) + i)) for i in range(65)]))
        invalid.append(json.dumps(dict(sample, replicationBudget=1023)).encode())
        for data in invalid:
            path.write_bytes(data)
            editor.click(TRACE + "load")
            editor.node(TRACE + "error", lambda n: bool(n["value"]))
            tree = editor.tree()
            require(all(widget_id(TRACE + key) not in tree for key in ("sample", "wire_version")),
                    "Stale sample after bad trace")
        path.write_bytes(b"\xef\xbb\xbf" + original)
        inspect(editor, path, vault)
    finally:
        path.write_bytes(original)


def check_next_recording(editor, args, paths, vault):
    """Use the same diagnostics panel and authority role across two real runs."""
    old = paths[0]
    previous = {path: path.read_bytes() for path in paths}
    frames = read_frames(old, old.stem)
    old_end = frames[-1]["elapsedMs"]
    rows = [row for row in frames[1:-1] if row["state"] == "playing" and replicated(row, vault.key)]
    require(rows, "Missing first-run key baseline")
    interior = rows[len(rows) // 2]
    editor.click(TRACE + "source")
    editor.click(f"{widget_id(TRACE + 'source')}.option.0")
    editor.node(TRACE + "file", lambda n: n["value"].endswith(f"{old.parent.name}/{old.name}"))
    editor.node(TRACE + "time", lambda n: n["value"] == str(old_end))
    seek(editor, interior, old_end)
    filter_traffic(editor, vault.key)
    check_bucket(editor, replicated(interior, vault.key))

    def context(run, value):
        target = (f"对象/筛选 {value or '全部'}" if args.language == "zh-CN" else f"Object/filter {value or 'All'}")
        clock = "各进程独立计时（毫秒），非同步时钟" if args.language == "zh-CN" else "Process-relative ms, clocks are not synchronized"
        return editor.node(TRACE + "context", lambda n: run in n["value"] and target in n["value"]
                           and clock in n["value"])["value"]

    before = context(old.parent.name, vault.key)
    editor.capture("first-run-filtered")
    segment(editor, "network.page", 0)
    editor.node("network.record", lambda n: n["value"] == "true" and n["interactive"])
    editor.node("network.recordPoses", lambda n: n["value"] == "false")
    port = free_port()
    editor.number("network.port", port)
    children = Children()
    try:
        root = check_session(editor, args, children, {"port": port, "capacity": 8})
        directory, = root.glob(f"{editor.process.pid}-*")
        require(directory != old.parent, "Second recording reused the first session directory")

        def past_first_run():
            try:
                peers = [json.loads((directory / f"{i}.json").read_text(encoding="utf-8-sig")) for i in (0, 1)]
            except (OSError, json.JSONDecodeError):
                return False
            # Give both processes multiple real samples beyond the previous end.
            return all(row["state"] == "playing" and row["elapsedMs"] > old_end + 500
                       and replicated(row, vault.key) for row in peers)

        wait_for("second recording beyond the first run's duration", past_first_run, 45 + old_end / 1000)
        editor.click("network.stop")
        editor.node("network.start")
        children.check_exit()
        require(widget_id("network.error") not in editor.tree(), "Second recording failed to stop")
    finally:
        children.close()

    current = directory / old.name
    client = directory / "client-1.jsonl"
    require(set(directory.iterdir()) == {current, client}, "Unexpected files retained after second recording")
    require(all(path.read_bytes() == data for path, data in previous.items()), "First recording was overwritten")
    config = json.loads((editor.project / "local/network-play.json").read_text(encoding="utf-8-sig"))
    require(config["recordTrace"] is True and config["lastTrace"] == directory.name, config)
    for path in (current, client):
        shutil.copyfile(path, editor.folder / f"second-{path.name}")
    frames = read_frames(current, current.stem)
    clients = read_frames(client, "client")
    end = frames[-1]["elapsedMs"]
    require(end > old_end and clients[-1]["elapsedMs"] > old_end, "Recordings have indistinguishable ranges")
    require(all("poses" not in row for row in frames), "First-run pose opt-in leaked into the next run")

    segment(editor, "network.page", 3)
    editor.node(TRACE + "file", lambda n: n["value"].endswith(f"{directory.name}/{current.name}"))
    after = context(directory.name, None)
    require(old.parent.name not in after and vault.key not in after, after)
    tree = editor.tree()
    require(all(widget_id(TRACE + key) not in tree for key in ("time", "sample", "filter", "object", "position")),
            "Previous run remained visible before loading the new recording")
    editor.click(TRACE + "load")
    editor.node(TRACE + "time", lambda n: n["value"] == str(end))
    editor.node(TRACE + "index", lambda n: numbers(n["value"]) == [len(frames), len(frames)])
    editor.node(TRACE + "filter", lambda n: not n["value"].isdecimal())
    require(context(directory.name, None) == after, "Old filter returned when loading the new recording")
    require(widget_id(TRACE + "detail") not in editor.tree(), "Old pose selector survived without pose data")
    seek(editor, frames[-1], end)
    editor.capture("second-run-unfiltered")
    later = [row for row in frames[:-1] if row["state"] == "playing" and row["elapsedMs"] > old_end
             and replicated(row, vault.key) and row["traffic"][0]["object"] != vault.key]
    require(later, "No distinct unfiltered traffic beyond the first run's range")
    row = later[len(later) // 2]
    seek(editor, row, end)
    check_bucket(editor, row["traffic"][0])
    editor.capture("second-run-beyond-first")
    filter_traffic(editor, vault.key)
    check_bucket(editor, replicated(row, vault.key))
    filtered = context(directory.name, vault.key)
    editor.capture("second-run-filtered")
    save_json(editor.folder / "run-isolation.json", {
        "first": {"context": before, "selectedMs": interior["elapsedMs"], "endMs": old_end},
        "second": {"context": after, "filteredContext": filtered, "selectedMs": row["elapsedMs"], "endMs": end,
                   "clientEndMs": clients[-1]["elapsedMs"], "unfiltered": row["traffic"][0],
                   "filtered": replicated(row, vault.key), "config": config},
        "firstFilesUnchanged": [path.name for path in paths],
    })
    return current


def check_unrecorded_fallback(editor, args, start_scene):
    # The attached Network Play workspace hides the main editor's File menu.
    editor.click("shell.attach.main")
    editor.node("shell.attach.main", lambda n: n["value"] == "active")
    editor.click("menu.file")
    editor.click("menu.file.new")
    wait_for("untitled scene", lambda: not json.loads(editor.command("scene.list")))
    editor.click("shell.attach.network")
    editor.node("network.record", lambda n: n["value"] == "false")
    editor.node("network.scene", lambda n: n["value"] == start_scene and n["states"] == "startup")
    editor.node("network.save_scene", lambda n: n["interactive"] and n["enabled"])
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


def run(args, project, output, vault, start_scene):
    editor = open_editor(args, project, output, "record")
    try:
        editor.connect()
        paths, reconnect = record(editor, args, vault)
        segment(editor, "network.page", 3)
        inspect(editor, paths[0], vault, quick=args.quick)
        inspect(editor, paths[1], vault, source=1, quick=args.quick)
        editor.quit()
    finally:
        editor.close()

    if args.quick:
        return
    editor = open_editor(args, project, output, "reopen")
    try:
        editor.connect()
        state = json.loads(editor.command("state.dump"))
        require(Path(state["scene"]).name == Path(start_scene).name, state)
        editor.command("scene.open", path=str(project / "assets" / LEVEL))
        wait_for("reopened NetworkCoop key", lambda: any(
            e["name"] == "Amber key" for e in json.loads(editor.command("scene.list"))))
        editor.open_from_menu()
        editor.node("network.record", lambda n: n["value"] == "true" and n["interactive"])
        editor.node("network.recordPoses", lambda n: n["value"] == "false" and n["interactive"])
        editor.node("network.budget", lambda n: n["value"] == str(BUDGET))
        segment(editor, "network.page", 3)
        check_reload(editor, paths[0], vault, args.language)
        inspect(editor, paths[2], vault, source=2, reconnect=reconnect)
        latest = check_next_recording(editor, args, paths, vault)
        editor.quit()
    finally:
        editor.close()

    # Reopen the real saved selection. Keep the separate no-recording fallback
    # check with a fresh launcher PID so its control directory is unambiguous.
    editor = open_editor(args, project, output, "fallback")
    try:
        editor.connect()
        editor.open_from_menu()
        editor.node("network.record", lambda n: n["value"] == "true")
        segment(editor, "network.page", 3)
        editor.node(TRACE + "file", lambda n: n["value"].endswith(f"{latest.parent.name}/{latest.name}"))
        segment(editor, "network.page", 0)
        editor.click("network.record")
        editor.node("network.record", lambda n: n["value"] == "false")
        check_unrecorded_fallback(editor, args, start_scene)
        editor.quit()
        config = json.loads((project / "local/network-play.json").read_text(encoding="utf-8-sig"))
        require(config["recordTrace"] is False and config["lastTrace"] == latest.parent.name, config)
    finally:
        editor.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--dedicated", action="store_true")
    parser.add_argument("--quick", action="store_true",
                        help="Play the vault once. Check consent, pickup and door poses, privacy, stepping and budget.")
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
        config = key.read_text(encoding="utf-8-sig")
        vault = Vault(key.stem, re.search(r"(?m)^    Door: (\d+)$", config)[1],
                      float(re.search(r"(?m)^    Lift: (\S+)$", config)[1]),
                      re.search(r"(?m)^    PlayerOne: (\d+)$", config)[1])
        require(0.5 <= vault.lift <= 20 and int(vault.door) > 2**53, vault)
        # Exercise privacy against a real identity in the isolated copy.
        player = entities / f"{vault.restricted}.entity"
        data = player.read_text(encoding="utf-8-sig")
        data, count = re.subn(r"(?m)^    OwnerOnly:.*$", "    OwnerOnly: true", data)
        if not count:
            data, count = re.subn(r"(?m)^  World::NetworkIdentityComponent:$",
                                  "  World::NetworkIdentityComponent:\n    OwnerOnly: true", data)
        require(count == 1, "Expected a NetworkCoop player identity")
        player.write_text(data, encoding="utf-8")
        if args.quick:
            drive_vault(project)
        run(args, project, output, vault, startup[1])
    if args.quick:
        print("PASS: pose opt-in, pickup and door lift, UUID history, stepping, owner/client privacy and budget")
        return
    print("PASS: saved level, per-process traces, same-seat reconnect, replay, seek, UUID filter, two-run isolation, "
          "game protocol versions, legacy recordings and malformed files")


if __name__ == "__main__":
    main()
