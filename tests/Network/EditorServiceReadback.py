"""Verify an EditorRules author/network.services.json snapshot in a hidden, offline Runtime.

python -B tests/Network/EditorServiceReadback.py --build build/x64-Release --out build/service-readback \
    --services <editor-rules-artifacts>/author/network.services.json
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import uuid

from EditorRules import EXTRA, ROOT, SERVICE_DATA, require, save_json


# ServiceClient::Configure checks kind and size first, then rejects stream=true for UDP.
# Every call must fail synchronously, before Start can dispatch a socket worker.
PROBE = """
do
    local function unexpected() error("readback dispatched a network callback") end
    local function udp(name, size)
        local id = Datagram.Open(name, {data=string.rep("x", size), stream=true}, unexpected)
        assert(id == 0, "readback started a UDP operation")
        return Datagram.LastError()
    end
    local http = Http.Request("Lobby", {method="INVALID"}, unexpected)
    assert(http == 0, "readback started an HTTP operation")
    local wrongKind = Http.LastError()
    local missing = udp("MissingLobby", 1)
    local below = udp("Lobby", $BELOW)
    local at = udp("Lobby", $LIMIT)
    local above = udp("Lobby", $ABOVE)
    print("[EditorServiceReadback] " .. table.concat({wrongKind, missing, below, at, above}, ","))
end
"""


def digest(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--services", type=Path, required=True)
    args = parser.parse_args()
    snapshot = args.services.resolve(strict=True)
    original = snapshot.read_bytes()
    require(json.loads(original) == {"services": {"Lobby": dict(SERVICE_DATA, extension=EXTRA)}},
            "Expected the isolated EditorRules Lobby fixture")
    require(SERVICE_DATA["host"] == "127.0.0.1" and SERVICE_DATA["protocol"] == "udp", "Loopback UDP only")
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    host = out / "host"
    (host / "bin").mkdir(parents=True)
    build = args.build.resolve()
    for file in ("Runtime.exe", "WorldRuntime.dll"):
        shutil.copy2(build / "Runtime" / args.config / file, host)
    shutil.copy2(build / "Server" / args.config / "bin/Game.dll", host / "bin")
    project = out / "project"
    shutil.copytree(ROOT / "templates/project-example", project, ignore=shutil.ignore_patterns("build", "local", ".we"))
    manifest = project / "project.we.yaml"
    text = re.sub(r"(?m)^id:.*$", "id: com.worldengine.readback" + uuid.uuid4().hex[:12],
                  manifest.read_text(encoding="utf-8"))
    text = re.sub(r"(?m)^start_scene:.*$", "start_scene: scenes/ScriptingShowcase.wlevel", text)
    manifest.write_text(text, encoding="utf-8")
    limit = SERVICE_DATA["maxBytes"]
    probe = PROBE.replace("$BELOW", str(limit - 1)).replace("$LIMIT", str(limit)).replace("$ABOVE", str(limit + 1))
    with (project / "assets/scripts/levels/ScriptingShowcase.luau").open("a", encoding="utf-8") as script:
        script.write(probe)

    # Using --headless on the command line also starts the AI listener. Use only the environment here.
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_HEADLESS="1", WLD_MCP_AUTO_LAUNCH="0",
               WLD_CAPTURE_PRESENT_FRAME="36", WLD_CAPTURE_PRESENT_QUIT="1")
    for key in ("LOCALAPPDATA", "APPDATA"):
        (out / key).mkdir()
        env[key] = str(out / key)
    policy = project / "network.services.json"
    evidence = dict(snapshot=str(snapshot), sha256=digest(original), sizes=[limit - 1, limit, limit + 1],
                    columns=["wrongKind", "unknownService", "below", "at", "above"], cases={})
    for label, changes, expected in (
        ("smaller", {"maxBytes": limit - 1}, ["Invalid", "TooLarge", "TooLarge"]),
        ("insecure-disabled", {"allowInsecure": False}, ["Denied"] * 3),
        ("editor", {}, ["Invalid", "Invalid", "TooLarge"]),
    ):
        if changes:
            document = json.loads(original)
            document["services"]["Lobby"].update(changes)
            save_json(policy, document)
        else:
            policy.write_bytes(original)
        before = policy.read_bytes()
        capture = out / (label + ".ppm")
        env["WLD_CAPTURE_PRESENT"] = str(capture)
        log = out / (label + ".log")
        with log.open("wb") as stream:
            result = subprocess.run([host / "Runtime.exe", "--project", project], cwd=host, env=env,
                                    creationflags=subprocess.CREATE_NO_WINDOW, stdout=stream,
                                    stderr=subprocess.STDOUT, timeout=90)
        require(result.returncode == 0 and capture.is_file(), (label, result.returncode, log))
        output = log.read_text(encoding="utf-8", errors="replace")
        rows = re.findall(r"\[EditorServiceReadback\] ([A-Za-z,]+)", output)
        require(len(rows) == 1 and rows[0].split(",") == ["Denied", "Denied", *expected], (label, rows, log))
        require(policy.read_bytes() == before and snapshot.read_bytes() == original, "Runtime changed a policy")
        evidence["cases"][label] = dict(changes=changes, sha256=digest(before), errors=rows[0].split(","))
        save_json(out / "readback.json", evidence)
        print("PASS", label, rows[0], flush=True)


if __name__ == "__main__":
    main()
