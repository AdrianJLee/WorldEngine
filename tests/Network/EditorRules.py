"""Drive Network Play's project editors on an isolated copy of the example project.

python tests/Network/EditorRules.py --editor build/x64-Debug/Editor/Debug/Editor.exe \
    --project templates/project-example
"""

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from EditorPlay import Editor, ROOT, require, save_json, wait_for, widget_id

sys.path.insert(0, str(ROOT / "tools/network"))
from CompileProtocol import generate


RULE = "network.rule."
SERVICE = "network.service."
EXTRA = {"uuid": 18446744073709551537, "weight": 1.123456789012345, "labels": ["测试", "a,b"]}
RULE_DATA = {"id": 39, "name": "Pickup.Key", "kind": "event", "limit": 1100, "realtime": True}
SERVICE_DATA = {"protocol": "udp", "host": "127.0.0.1", "port": 27778, "path": "/",
                "allowInsecure": True, "maxBytes": 65507, "maxDownloadBytes": 1048576,
                "timeoutMs": 6000, "concurrency": 2, "reconnects": 0}


def segment(editor, key, index):
    target = f"{widget_id(key)}.segment.{index}"
    editor.click(target)
    editor.node(target, lambda n: n["value"] == "true")


def page(editor, index):
    segment(editor, "network.page", index)
    editor.node(("network.start", RULE + "status", SERVICE + "status")[index])


def value(editor, key, expected):
    expected = str(expected).lower() if isinstance(expected, bool) else str(expected)
    node = editor.node(key, lambda n: n["value"] == expected)
    require(node["interactive"] and node["enabled"] and node["tooltip"], node)


def text(editor, key, content):
    editor.click(key)
    node = editor.node(key, lambda n: n["kind"] == "text-field" and n["focused"])
    editor.command("ui.key", id=node["id"], key="A", ctrl=1)
    editor.command("ui.key", id=node["id"], key="Backspace")
    editor.node(key, lambda n: n["value"] == "")
    editor.command("ui.type", id=node["id"], text=content)
    editor.node(key, lambda n: n["value"] == content)
    editor.command("ui.key", id=node["id"], key="Enter")
    editor.node(key, lambda n: not n["focused"] and n["value"] == content)


def blocked(editor, prefix):
    error = editor.node(prefix + "error")
    require(error["value"], error)
    editor.node(prefix + "save", lambda n: not n["enabled"])


def save(editor, prefix):
    editor.node(prefix + "save", lambda n: n["enabled"])
    editor.click(prefix + "save")
    editor.node(prefix + "status", lambda n: n["states"] == "clean")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def check_rule(editor, rule):
    for field in ("id", "name", "limit", "realtime"):
        value(editor, RULE + field, rule[field])
    kind = ["request", "event", "field"].index(rule["kind"])
    editor.node(f"{widget_id(RULE + 'kind')}.segment.{kind}", lambda n: n["value"] == "true")


def check_service(editor, data):
    value(editor, SERVICE + "name", "Lobby")
    for field, expected in data.items():
        if field in ("path", "maxDownloadBytes", "reconnects") and data["protocol"] == "udp":
            node = editor.node(SERVICE + field, lambda n: n["value"] == str(expected))
            require(not node["interactive"] and not node["enabled"] and node["tooltip"], node)
        elif field != "extension":
            value(editor, SERVICE + field, expected)


def check_source(editor):
    # Inspect the example's actual, parallel-local ID declaration. Creating a
    # draft with that number must identify both sources without touching Luau.
    logical = "scripts/levels/NetworkCoop.luau"
    script = editor.project / "assets" / logical
    original = script.read_bytes()
    code = original.decode("utf-8-sig")
    first_id = int(re.search(r"local\s+action\s*,[^=]+?=\s*(\d+)", code)[1])
    declaration = next(i for i, line in enumerate(code.splitlines(), 1) if '"Vault.Action"' in line)
    location = f"{logical}:{declaration}"

    def source_row():
        nodes = editor.tree()
        for i in range(256):
            key = RULE + f"source.{i}"
            node = nodes.get(widget_id(key))
            if node and location in node["value"] and "Vault.Action" in node["value"]:
                require(str(first_id) in node["value"], node)
                return key

    key = wait_for("network declaration in the example script", source_row)
    editor.number(RULE + "id", first_id)
    editor.node(key, lambda n: n["states"] == "conflict" and "#1" in n["value"])
    editor.capture("source-conflict")
    editor.click(RULE + "undo")
    check_rule(editor, RULE_DATA)
    editor.node(key, lambda n: n["states"] == "source")
    editor.click(key + ".open")
    editor.node("script.editor", lambda n: n["value"] == logical)
    require(script.read_bytes() == original, "Opening a declaration modified the script")
    editor.command("ui.activate", panel="network")
    check_rule(editor, RULE_DATA)


CPP_FILE = "src/Rules/VaultRules.hpp"
LUA_FILE = "scripts/ExtraRules.luau"
CPP_CODE = r'''#pragma once
#include "World/Network/NetSession.h"
/*
// @net 51 event Ignore.Comment 1 reliable
n.Define(51, "Ignore.Comment", MessageKind::Field, 8);
*/
constexpr auto example = R"doc(
// @net 52 event Ignore.Raw 1 reliable
n.Define(52, "Ignore.Raw", MessageKind::Event, 8);
)doc";
constexpr auto message = "n.Define(53, \"Ignore.Quoted\", MessageKind::Field, 32)";
constexpr int answer = 42; // @net 54 event Ignore.Trailing 1 reliable
// continued \
// @net 55 event Ignore.Continued 1 reliable
inline bool RegisterVault(World::Network::NetSession& n) {
    return n.Define(
        2u, "Vault.Native", World::Network::MessageKind::Event, 32);
}
    // @net 3 request Vault.Trigger 16 realtime
'''
LUA_CODE = '''--[=[
-- @net 56 request Ignore.Comment 16 reliable
Net:Define(56, "Ignore.Comment", "event", 8)
]=]
local example = [==[
-- @net 57 field Ignore.Long 32 reliable
Net.Define(57, "Ignore.Long", "event", 8)
]==]
local message = 'Net:Define(58, "Ignore.Quoted", "event", 8)'
local answer = 42 -- @net 59 event Ignore.Trailing 1 reliable
    -- @net 4 field Vault.Notice 32 reliable
return {}
'''


def source_location(logical, code, marker):
    return f"{logical}:{next(i for i, line in enumerate(code.splitlines(), 1) if marker in line)}"


NATIVE = source_location(CPP_FILE, CPP_CODE, "return n.Define")
TRIGGER = source_location(CPP_FILE, CPP_CODE, "@net 3 ")
NOTICE = source_location(LUA_FILE, LUA_CODE, "@net 4 ")


def source_row(editor, location, state="source", contains=""):
    def find():
        nodes = editor.tree()
        for i in range(257):
            key = RULE + f"source.{i}"
            node = nodes.get(widget_id(key))
            if (node and node["visible"] and location == f'{node["label"]}:{location.rsplit(":", 1)[1]}'
                    and location in node["value"] and node["states"] == state and contains in node["value"]):
                return key
    return wait_for(f"{location} {state} {contains}", find)


def check_mixed_sources(editor):
    native = source_row(editor, NATIVE, contains="Vault.Native")
    require("C++" in editor.node(native)["value"], "Missing native origin")
    open_cpp = editor.node(native + ".open")
    require(open_cpp["enabled"] and open_cpp["interactive"] and NATIVE in open_cpp["tooltip"], open_cpp)
    source_row(editor, TRIGGER, contains="request  16 B  realtime")
    source_row(editor, NOTICE, contains="field  32 B  reliable")
    summary = editor.node(RULE + "summary")["value"]
    # Four real Net:Define calls in NetworkCoop, one native call and two
    # annotations. No quoted examples, comments, or generated duplicates.
    require(int(re.findall(r"\d+", summary)[-1]) == 7, summary)


def author_mixed_sources(editor):
    visual = editor.project / "network.protocol.json"
    original = visual.read_bytes()
    cpp = editor.project / CPP_FILE
    lua = editor.project / "assets" / LUA_FILE
    cpp.parent.mkdir(parents=True, exist_ok=True)
    cpp.write_text(CPP_CODE, encoding="utf-8-sig")
    lua.write_text(LUA_CODE, encoding="utf-8-sig")
    generate(editor.project)
    generated = editor.project / "network.generated.json"
    compiled = generated.read_bytes()
    require(read(generated)["rules"] == [
        dict(id=3, kind="request", name="Vault.Trigger", limit=16, realtime=True),
        dict(id=4, kind="field", name="Vault.Notice", limit=32, realtime=False),
    ], read(generated))
    editor.click(RULE + "rescan")
    check_mixed_sources(editor)
    editor.click(RULE + "new")
    value(editor, RULE + "id", 5)  # 1 retired, 2 native, 3 and 4 annotated.
    editor.number(RULE + "id", 2)
    source_row(editor, NATIVE, "conflict", "#2")
    editor.click(RULE + "undo")
    editor.number(RULE + "id", 3)
    blocked(editor, RULE)
    source_row(editor, TRIGGER, "conflict", "#2")
    editor.click(RULE + "undo")
    text(editor, RULE + "name", "Vault.Notice")
    blocked(editor, RULE)
    source_row(editor, NOTICE, "conflict", "#2")
    editor.click(RULE + "undo")
    value(editor, RULE + "id", 5)
    editor.node(RULE + "save", lambda n: n["enabled"])

    # A source edit between the last scan and Save must invalidate the draft.
    lua.write_text(LUA_CODE.replace("@net 4 ", "@net 3 "), encoding="utf-8")
    editor.click(RULE + "save")
    blocked(editor, RULE)
    source_row(editor, TRIGGER, "conflict", NOTICE)
    source_row(editor, NOTICE, "conflict", TRIGGER)
    editor.capture("annotation-conflict")
    for replacement in ("@net 1 field Vault.Notice 32 reliable", "@net 4 field Vault.Notice 32 realtime"):
        lua.write_text(LUA_CODE.replace("@net 4 field Vault.Notice 32 reliable", replacement), encoding="utf-8")
        editor.click(RULE + "rescan")
        blocked(editor, RULE)
        source_row(editor, NOTICE, "conflict")
        require(NOTICE in editor.node(RULE + "error")["value"], replacement)
    lua.write_text(LUA_CODE, encoding="utf-8-sig")
    editor.click(RULE + "rescan")
    editor.node(RULE + "save", lambda n: n["enabled"])
    value(editor, RULE + "id", 5)
    editor.click(RULE + "reload")
    editor.click(RULE + "discard")
    check_rule(editor, RULE_DATA)
    check_mixed_sources(editor)
    editor.capture("code-sources")
    require(visual.read_bytes() == original and generated.read_bytes() == compiled, "Conflict rewrote a protocol")
    require(cpp.read_text(encoding="utf-8-sig") == CPP_CODE and lua.read_text(encoding="utf-8-sig") == LUA_CODE,
            "Indexing changed declaration sources")


def author_protocol(editor):
    path = editor.project / "network.protocol.json"
    page(editor, 1)
    editor.node(RULE + "empty")
    editor.click(RULE + "new")
    value(editor, RULE + "name", "Message1")
    value(editor, RULE + "id", 1)
    editor.click(RULE + "delete")
    editor.node(RULE + "empty")
    require(not path.exists(), "Discarding a new rule unexpectedly wrote a file")
    editor.click(RULE + "new")
    value(editor, RULE + "id", 1)
    editor.number(RULE + "id", RULE_DATA["id"])
    text(editor, RULE + "name", RULE_DATA["name"])
    editor.click(RULE + "undo")
    value(editor, RULE + "name", "Message1")
    editor.click(RULE + "redo")
    value(editor, RULE + "name", RULE_DATA["name"])
    editor.number(RULE + "limit", RULE_DATA["limit"])
    editor.click(RULE + "realtime")
    value(editor, RULE + "realtime", True)
    editor.number(RULE + "limit", 1101)
    blocked(editor, RULE)
    editor.click(RULE + "undo")
    value(editor, RULE + "limit", 1100)
    editor.click(RULE + "redo")
    blocked(editor, RULE)
    editor.click(RULE + "undo")
    value(editor, RULE + "limit", 1100)
    segment(editor, RULE + "kind", 2)
    blocked(editor, RULE)
    segment(editor, RULE + "kind", 1)
    check_rule(editor, RULE_DATA)
    require(not path.exists(), "A draft leaked into the project")
    save(editor, RULE)
    document = {"version": 1, "rules": [RULE_DATA.copy()], "retired": []}
    require(read(path) == document, read(path))
    editor.capture("protocol")

    # The first unused ID is 1. Both kinds of collision must disable Save.
    editor.click(RULE + "new")
    value(editor, RULE + "id", 1)
    editor.number(RULE + "id", RULE_DATA["id"])
    blocked(editor, RULE)
    editor.number(RULE + "id", 1)
    text(editor, RULE + "name", RULE_DATA["name"])
    blocked(editor, RULE)
    text(editor, RULE + "name", "OldRule")
    save(editor, RULE)
    editor.click(RULE + "delete")
    value(editor, RULE + "name", RULE_DATA["name"])
    editor.click(RULE + "undo")
    value(editor, RULE + "name", "OldRule")
    editor.click(RULE + "redo")
    value(editor, RULE + "name", RULE_DATA["name"])
    editor.node(RULE + "retiring", lambda n: "1" in n["value"])
    require(read(path)["retired"] == [], "Retirement leaked to disk before Save")
    save(editor, RULE)
    document["retired"] = [1]
    require(read(path) == document, read(path))
    editor.click(RULE + "new")
    value(editor, RULE + "id", 2)
    editor.number(RULE + "id", 1)
    blocked(editor, RULE)
    editor.click(RULE + "reload")
    editor.click(RULE + "cancel")
    value(editor, RULE + "id", 1)
    editor.click(RULE + "reload")
    editor.click(RULE + "discard")
    check_rule(editor, RULE_DATA)

    # An external writer must win. Reload, then edit a different property to
    # check exact preservation of extension data (including a uint64).
    editor.number(RULE + "limit", 700)
    document["extension"] = EXTRA
    document["rules"][0].update(limit=768, extension=EXTRA)
    save_json(path, document)
    editor.click(RULE + "save")
    editor.node(RULE + "error")
    require(read(path) == document, "Editor overwrote external changes")
    editor.click(RULE + "reload")
    editor.click(RULE + "discard")
    check_rule(editor, document["rules"][0])
    editor.number(RULE + "limit", RULE_DATA["limit"])
    save(editor, RULE)
    document["rules"][0].update(RULE_DATA)
    require(read(path) == document, read(path))

    original = path.read_bytes()
    path.write_text('{"version":1,"rules":[],"rules":[]}', encoding="utf-8")
    editor.click(RULE + "reload")
    blocked(editor, RULE)
    editor.node(RULE + "status", lambda n: n["states"] == "invalid")
    require(not editor.node(RULE + "new")["enabled"], "Invalid document could be overwritten")
    path.write_bytes(original)
    editor.click(RULE + "reload")
    check_rule(editor, RULE_DATA)
    check_source(editor)
    author_mixed_sources(editor)
    save_json(editor.folder / path.name, read(path))


def author_services(editor):
    path = editor.project / "network.services.json"
    page(editor, 2)
    editor.node(SERVICE + "empty")
    editor.click(SERVICE + "new")
    value(editor, SERVICE + "protocol", "https")
    text(editor, SERVICE + "name", "Lobby")
    text(editor, SERVICE + "host", "https://invalid")
    blocked(editor, SERVICE)
    text(editor, SERVICE + "host", SERVICE_DATA["host"])
    text(editor, SERVICE + "path", "/../forbidden")
    blocked(editor, SERVICE)
    text(editor, SERVICE + "path", "/rooms")
    editor.number(SERVICE + "maxDownloadBytes", 12345678)
    editor.click(SERVICE + "protocol")
    editor.click(f"{widget_id(SERVICE + 'protocol')}.option.5")
    value(editor, SERVICE + "protocol", "udp")
    blocked(editor, SERVICE)
    editor.click(SERVICE + "allowInsecure")
    value(editor, SERVICE + "allowInsecure", True)
    editor.number(SERVICE + "maxBytes", 65508, final="65507")
    for field in ("port", "timeoutMs", "concurrency"):
        editor.number(SERVICE + field, SERVICE_DATA[field])
    check_service(editor, SERVICE_DATA)
    editor.click(SERVICE + "protocol")
    editor.click(f"{widget_id(SERVICE + 'protocol')}.option.0")
    value(editor, SERVICE + "path", "/rooms")
    value(editor, SERVICE + "maxDownloadBytes", 12345678)
    value(editor, SERVICE + "maxBytes", 65536)
    editor.click(SERVICE + "protocol")
    editor.click(f"{widget_id(SERVICE + 'protocol')}.option.5")
    check_service(editor, SERVICE_DATA)
    editor.click(SERVICE + "reset")
    value(editor, SERVICE + "protocol", "https")
    editor.click(SERVICE + "undo")
    check_service(editor, SERVICE_DATA)
    save(editor, SERVICE)
    document = {"services": {"Lobby": SERVICE_DATA.copy()}}
    require(read(path) == document, read(path))
    editor.capture("services")
    document["services"]["Lobby"].update(timeoutMs=12000, extension=EXTRA)
    save_json(path, document)
    editor.click(SERVICE + "reload")
    check_service(editor, document["services"]["Lobby"])
    editor.number(SERVICE + "timeoutMs", SERVICE_DATA["timeoutMs"])
    editor.click(SERVICE + "delete")
    editor.node(SERVICE + "empty")
    editor.click(SERVICE + "undo")
    check_service(editor, SERVICE_DATA)
    save(editor, SERVICE)
    document["services"]["Lobby"].update(SERVICE_DATA)
    require(read(path) == document, read(path))
    original = path.read_bytes()
    malformed = {"services": {"Lobby": dict(SERVICE_DATA, allowInsecure=False)}}
    save_json(path, malformed)
    editor.click(SERVICE + "reload")
    blocked(editor, SERVICE)
    require(read(path) == malformed, "Invalid policy was silently rewritten")
    path.write_bytes(original)
    editor.click(SERVICE + "reload")
    check_service(editor, SERVICE_DATA)
    save_json(editor.folder / path.name, read(path))


def check_binding(editor, reload):
    page(editor, 1)
    file = editor.project / "network.protocol.json"
    path = "World::MeshRendererComponent.Color"
    optional = RULE + "optional"
    if not reload:
        editor.click(RULE + "new")
        segment(editor, RULE + "kind", 2)
        editor.node(RULE + "bind")
        require(widget_id(optional) not in editor.tree(), "Manual fields cannot be optional")
        editor.click(RULE + "bind")
        search = wait_for("schema search", lambda: next((n for n in editor.tree().values()
                            if n["kind"] == "text-field" and n["focused"] and n["visible"]), None), 4)
        editor.command("ui.type", id=search["id"], text=path)
        wait_for("filtered field", lambda: any(path in n["label"] and n["visible"]
                 for n in editor.tree().values()), 4)
        editor.command("ui.key", id=search["id"], key="Enter")
        editor.node(RULE + "bind", lambda n: path in n["value"])
        editor.click(RULE + "owner")
        value(editor, RULE + "owner", True)
        editor.click(RULE + "undo")
        value(editor, RULE + "owner", False)
        editor.click(RULE + "redo")
        value(editor, optional, False)
        editor.click(optional)
        value(editor, optional, True)
        editor.click(RULE + "undo")
        value(editor, optional, False)
        value(editor, RULE + "owner", True)
        editor.click(RULE + "redo")
        value(editor, optional, True)
        # Removing a binding or switching to a message clears both flags in
        # the same edit. Undo must restore the complete automatic field.
        editor.click(RULE + "bind")
        editor.click(f"{widget_id(RULE + 'bind')}.option.0")
        editor.node(RULE + "bind", lambda n: path not in n["value"])
        require(widget_id(optional) not in editor.tree(), "Optional survived unbinding")
        editor.node(RULE + "save", lambda n: n["enabled"])
        editor.click(RULE + "undo")
        value(editor, optional, True)
        segment(editor, RULE + "kind", 1)
        editor.node(RULE + "rate")
        require(widget_id(optional) not in editor.tree(), "Message exposed field options")
        editor.node(RULE + "save", lambda n: n["enabled"])
        editor.click(RULE + "undo")
        value(editor, optional, True)
        editor.number(RULE + "limit", 15)
        blocked(editor, RULE)
        editor.number(RULE + "limit", 16)
        save(editor, RULE)
        row = read(file)["rules"][0]
        require(row["bind"] == path and row["valueType"] == "vec4"
                and row["visibility"] == "owner" and row["limit"] == 16 and row["optional"] is True, row)
        editor.capture("optional-field")
        generate(editor.project, check=True)
        save_json(editor.folder / file.name, read(file))
    else:
        editor.node(RULE + "bind", lambda n: path in n["value"] and "vec4" in n["value"])
        value(editor, RULE + "owner", True)
        value(editor, optional, True)
        data = read(file)
        field = data["rules"][0]
        field.update(bind="Script::CoopKey.Radius", valueType="float", visibility="relevant", optional=False)
        save_json(file, data)
        editor.click(RULE + "reload")
        editor.node(RULE + "bind", lambda n: "Script::CoopKey.Radius" in n["value"])
        value(editor, RULE + "owner", False)
        value(editor, optional, False)
        editor.click(RULE + "owner")
        save(editor, RULE)
        saved = read(file)["rules"][0]
        require(saved["visibility"] == "owner" and "optional" not in saved, saved)
        editor.capture("field-reload")


def check_message_policy(editor, reload):
    file = editor.project / "network.protocol.json"
    policy = dict(rate=30, bandwidth=1049, priority=2)
    keys = policy.keys()

    def controls(rate, bandwidth, priority):
        value(editor, RULE + "rate", rate)
        require(widget_id(RULE + "optional") not in editor.tree(), "Message exposed field options")
        value(editor, RULE + "bandwidth", bandwidth)
        editor.node(RULE + "priority", lambda n: n["enabled"] and n["interactive"] and n["tooltip"])
        editor.node(f"{widget_id(RULE + 'priority')}.segment.{priority}", lambda n: n["value"] == "true")

    def field_only():
        editor.node(RULE + "bind")
        nodes = editor.tree()
        require(not any(widget_id(RULE + k) in nodes for k in keys), "Message controls leaked into a field")

    field_only()
    require(not keys & read(file)["rules"][0].keys(), "Field serialized a message policy")
    if not reload:
        editor.click(RULE + "new")
        controls(0, 0, 1)
        value(editor, RULE + "limit", policy["bandwidth"] - 25)
        editor.number(RULE + "rate", policy["rate"])
        editor.number(RULE + "bandwidth", policy["bandwidth"] - 1)
        blocked(editor, RULE)
        editor.node(RULE + "error", lambda n: str(policy["bandwidth"]) in n["value"])
        editor.number(RULE + "bandwidth", policy["bandwidth"])
        segment(editor, RULE + "priority", policy["priority"])
        segment(editor, RULE + "kind", 2)
        field_only()
        editor.click(RULE + "undo")
        controls(**policy)

        # The editor and compiler must agree on both forms of @net options.
        cpp = editor.project / CPP_FILE
        cpp.parent.mkdir(parents=True, exist_ok=True)
        annotation = "// @net 51 request Vault.Throttle 16 reliable 30 4096 1\n"
        binding = "// @net 52 field Key.Lift 4 reliable Script::CoopKey.Lift float relevant optional\n"
        for invalid in (annotation.replace("4096", "40"), annotation.rstrip() + " optional",
                        binding.replace("Script::CoopKey.Lift float relevant ", ""),
                        binding.replace("optional", "optional optional"), binding.replace("optional", "true")):
            cpp.write_text(invalid, encoding="utf-8")
            editor.click(RULE + "rescan")
            blocked(editor, RULE)
            source_row(editor, CPP_FILE + ":1", "conflict")
        cpp.write_text(annotation + binding, encoding="utf-8")
        editor.click(RULE + "rescan")
        source_row(editor, CPP_FILE + ":1", contains="4096 B/s")
        source_row(editor, CPP_FILE + ":2", contains="Script::CoopKey.Lift  float  relevant  optional")
        save(editor, RULE)
        data = read(file)
        row = data["rules"][1]
        require(row["kind"] == "request" and all(row[k] == v for k, v in policy.items()), row)
        generate(editor.project)
        generated = read(editor.project / "network.generated.json")["rules"]
        require(generated == [
            dict(id=51, kind="request", name="Vault.Throttle", limit=16,
                 realtime=False, rate=30, bandwidth=4096, priority=1),
            dict(id=52, kind="field", name="Key.Lift", limit=4, realtime=False,
                 bind="Script::CoopKey.Lift", valueType="float", visibility="relevant", optional=True),
        ], generated)
        save_json(editor.folder / file.name, data)
        editor.capture("message-policy")
    else:
        editor.click(RULE + "select")
        editor.click(f"{widget_id(RULE + 'select')}.option.1")
        controls(**policy)
        data = read(file)
        field, message = data["rules"]
        partial = message.copy()
        del partial["priority"]
        manual = {k: v for k, v in field.items() if k not in ("bind", "valueType", "visibility")}
        for rows in ([field, partial], [dict(field, rate=0, bandwidth=0, priority=1), message],
                     [dict(field, optional="true"), message], [dict(field, optional=1), message],
                     [dict(manual, optional=False), message], [field, dict(message, optional=True)],
                     [field, dict(message, kind="event", optional=False)]):
            save_json(file, dict(data, rules=rows))
            editor.click(RULE + "reload")
            editor.node(RULE + "status", lambda n: n["states"] == "invalid")
            blocked(editor, RULE)
            require(read(file)["rules"] == rows, "Editor rewrote a malformed rule")
        message.update(kind="event", rate=10000, bandwidth=16777216, priority=0)
        save_json(file, dict(data, rules=[message, field]))
        editor.click(RULE + "reload")
        controls(10000, 16777216, 0)
        segment(editor, RULE + "priority", 1)
        save(editor, RULE)
        require(read(file)["rules"] == [dict(message, priority=1), field], read(file))
        editor.click(RULE + "reset")
        controls(0, 0, 1)
        save(editor, RULE)
        require(not keys & read(file)["rules"][0].keys(), "Default policy was not omitted")
        generate(editor.project, check=True)


def run(args, project, output, reload):
    editor = Editor(args, project, output, "reload" if reload else "author")
    try:
        editor.connect()
        editor.open_from_menu()
        if args.fields_only:
            check_binding(editor, reload)
            check_message_policy(editor, reload)
        elif reload:
            page(editor, 1)
            check_rule(editor, RULE_DATA)
            check_mixed_sources(editor)
            editor.click(RULE + "new")
            value(editor, RULE + "id", 5)
            editor.click(RULE + "undo")
            check_rule(editor, RULE_DATA)
            page(editor, 2)
            check_service(editor, SERVICE_DATA)
            editor.capture("reload")
        else:
            author_protocol(editor)
            author_services(editor)
        page(editor, 0)
        editor.node("network.ready")
        editor.quit()
    except Exception:
        if editor.stream and editor.process.poll() is None:
            save_json(editor.folder / "failed.tree.json", list(editor.tree().values()))
        raise
    finally:
        editor.close()


def draft_recovery(args, project, output):
    """Interrupt only our isolated editor, then use the normal recovery and close dialogs."""
    layout = project / "local/network-drafts.json"
    protocol, services = project / "network.protocol.json", project / "network.services.json"
    original = protocol.read_bytes(), services.read_bytes()
    expected = read(protocol)
    expected["rules"][0].update(id=5, name="RecoveredEvent")
    expected["retired"].append(RULE_DATA["id"])

    def copies():
        return list(layout.parent.glob(layout.name + ".workspaces/recovery/*/session-*/*.wedraft"))

    def ready():
        try:
            files = copies()
            body = b"".join(path.read_bytes() for path in files)
            return len(files) == 2 and all(token in body for token in
                                           (b"RecoveredEvent", b"pending_host", b"recover-lobby"))
        except OSError:
            return False

    def modal_click(key):
        node = editor.node(key)
        x, y, w, h = node["hitRect"]
        require(node["enabled"] and w > 0 and h > 0, node)
        for event in ("move", "press", "release"):
            editor.command("ui.mouse." + event, window=node["window"], x=round(x + w / 2),
                           y=round(y + h / 2), button="left")
            time.sleep(.09)

    def absent(key):
        node = editor.tree().get(widget_id(key))
        return not node or not node["visible"]

    def close_panel():
        try:
            editor.command("ui.close", panel="network")
        except AssertionError as error:
            if "waiting for confirmation" not in str(error):
                raise
        editor.node("draft.cancel")
        editor.node("draft.item.1")
        require(absent("draft.item.2"), "Expected exactly two unsaved network documents")

    def transport(index):
        editor.click(SERVICE + "protocol")
        editor.click(f"{widget_id(SERVICE + 'protocol')}.option.{index}")
        value(editor, SERVICE + "protocol", "udp" if index == 5 else "https")

    env = {"WLD_WUI_LAYOUT_PATH": str(layout)}
    editor = Editor(args, project, output, "draft-interrupt", extra_env=env)
    try:
        editor.connect()
        editor.open_from_menu()
        page(editor, 1)
        editor.number(RULE + "id", 5)
        text(editor, RULE + "name", "RecoveredEvent")
        editor.node(RULE + "retiring", lambda n: "39" in n["value"])
        page(editor, 2)
        transport(0)
        text(editor, SERVICE + "path", "/recover-lobby")
        transport(5)
        editor.number(SERVICE + "timeoutMs", 7222)
        text(editor, SERVICE + "host", "pending_host")
        blocked(editor, SERVICE)
        close_panel()
        editor.capture("two-drafts")
        modal_click("draft.cancel")
        wait_for("cancel close", lambda: absent("draft.cancel"))
        value(editor, SERVICE + "host", "pending_host")
        wait_for("both latest local recovery files", ready)
        require((protocol.read_bytes(), services.read_bytes()) == original, "Cancel or autosave wrote a project file")
    finally:
        if editor.process.poll() is None:
            editor.process.kill()
            editor.process.wait(timeout=15)
        editor.close()

    external = read(services)
    external["services"]["Lobby"]["timeoutMs"] = 12000
    save_json(services, external)
    replacement = services.read_bytes()
    editor = Editor(args, project, output, "draft-restore", extra_env=env)
    try:
        editor.connect()
        editor.node("draft.restore")
        results = []
        for index in (0, 1):
            modal_click(f"draft.compare.{index}")
            comparison = editor.node("draft.comparison", lambda n: n["label"] not in results)
            require(comparison["value"].strip(), comparison)
            results.append(comparison["label"])
        editor.capture("compare")
        modal_click("draft.restore")
        wait_for("second network copy", lambda: absent("draft.item.1") and not absent("draft.restore"))
        modal_click("draft.restore")
        wait_for("both documents restored", lambda: absent("draft.restore"))
        page(editor, 1)
        check_rule(editor, dict(RULE_DATA, id=5, name="RecoveredEvent"))
        editor.node(RULE + "retiring", lambda n: "39" in n["value"])
        page(editor, 2)
        value(editor, SERVICE + "host", "pending_host")
        blocked(editor, SERVICE)
        transport(0)
        value(editor, SERVICE + "path", "/recover-lobby")
        transport(5)
        value(editor, SERVICE + "host", "pending_host")
        text(editor, SERVICE + "host", SERVICE_DATA["host"])
        check_service(editor, dict(SERVICE_DATA, timeoutMs=7222))
        segment(editor, "network.page", 4)
        editor.node("network.publish.submit", lambda n: not n["enabled"])
        editor.capture("restored-publish-blocked")
        require((protocol.read_bytes(), services.read_bytes()) == (original[0], replacement),
                "Recovery changed project files or overwrote external edits")
        close_panel()
        modal_click("draft.save")
        wait_for("one save and one conflict", lambda: absent("draft.item.1") and not absent("draft.cancel"))
        require(read(protocol) == expected, "Recovery changed protocol extensions or retired the wrong ID")
        require(services.read_bytes() == replacement, "Close overwrote a newer service file")
        editor.capture("conflict")
        modal_click("draft.discard")
        modal_click("draft.discard")
        wait_for("explicit discard", lambda: absent("draft.cancel") and not copies())
        require(services.read_bytes() == replacement, "Discard rewrote external changes")
        save_json(editor.folder / "saved-protocol.json", read(protocol))
        save_json(editor.folder / "unchanged-services.json", read(services))
        editor.quit()
    finally:
        if editor.process.poll() is None:
            editor.process.kill()
            editor.process.wait(timeout=15)
        editor.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--editor", type=Path, required=True)
    parser.add_argument("--project", type=Path, default=ROOT / "templates/project-example")
    parser.add_argument("--artifacts", type=Path)
    parser.add_argument("--renderer", choices=["opengl", "vulkan"], default="opengl")
    parser.add_argument("--language", choices=["en", "zh-CN"], default="en")
    parser.add_argument("--scale", type=float, default=1.0)
    parser.add_argument("--size", default="1280x720")
    parser.add_argument("--fields-only", action="store_true")
    args = parser.parse_args()
    args.editor = args.editor.resolve(strict=True)
    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    artifacts = args.artifacts or build
    artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="editor-rules-", dir=artifacts)).resolve()
    print(f"Network rules artifacts: {output}", flush=True)
    with tempfile.TemporaryDirectory(prefix="network rules ", dir=build) as temp:
        project = Path(temp) / "projects/default"
        (project / "local").mkdir(parents=True)
        shutil.copytree(args.project / "assets", project / "assets")
        source = (args.project / "project.we.yaml").read_text(encoding="utf-8")
        manifest, count = re.subn(r"(?m)^renderer:.*$", f"renderer: {args.renderer}", source)
        require(count == 1, "Expected one top-level renderer entry")
        (project / "project.we.yaml").write_text(manifest, encoding="utf-8")
        run(args, project, output, False)
        run(args, project, output, True)
        if args.fields_only:
            print("PASS: Schema fields, optional negotiation settings, visibility, message limits, queue priority, @net, undo/redo and independent reload")
            return
        for name in ("network.protocol.json", "network.services.json"):
            require(read(project / name) == read(output / "author" / name), f"{name} changed on reload")
        draft_recovery(args, project, output)
    print("PASS: protocol and services, C++/Luau sources, @net, conflicts, retirement, undo/redo, independent reload, "
          "network draft recovery, cancel, partial save and external change protection")


if __name__ == "__main__":
    main()
