"""Exercise automatic component fields in packaged Luau on a real NetworkCoop level."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from RunMultiplayer import Peer, ROOT, SCENE, free_port, isolated_packages, require, wait_for

sys.path.insert(0, str(ROOT / "tools/network"))
from CompileProtocol import generate

# Read configuration from the actual level. The authority exchanges the two
# distance values and writes the roster size into the one-slot capacity.
DRIVER = r'''
assert(Net:Define(4234, "Script.Intent", "request", 4))
assert(Net:SetMessagePolicy(4234, 30, 4096, 2))
assert(Net:Define(4233, "Script.Capacity", "field", 4))
assert(Net:BindField(4233, "Script::CoopKey.Capacity", "i32"))
local seen = {}
local function observed(m)
    if m.kind ~= "field" or m.object ~= key then return end
    local _, config = vault()
    assert(config)
    seen[m.id] = true
    if seen[4231] and seen[4232] and seen[4233] then
        print("[BoundFields] " .. tostring(config.Radius) .. "," .. tostring(config.Lift) .. "," .. tostring(config.Capacity))
    end
end
for _, id in ipairs({4231, 4232, 4233}) do assert(Net:OnRequired(id, observed)) end
local exchanged = false
ecs:AddSystem("ExchangeDistances", function()
    if not Net:IsAuthority() or exchanged or #Net:Players() < 2 then return end
    local _, config = vault()
    if not config then return end
    config.Radius, config.Lift = config.Lift, config.Radius
    config.Capacity = #Net:Players()
    exchanged = true
    print("[BoundFields] sent")
end)
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    args = parser.parse_args()
    output = Path(tempfile.mkdtemp(prefix="net-fields-", dir=ROOT / "build"))
    print("Field test artifacts:", output, flush=True)
    with isolated_packages(output) as folder:
        project = folder / "projects/default"
        shutil.copytree(ROOT / "templates/project-example", project,
                        ignore=shutil.ignore_patterns("local", "intermediate", "build"))
        level = project / "assets/levels/NetworkCoop/entities/996000000000000005.entity"
        data = dict(line.strip().split(": ", 1) for line in level.read_text(encoding="utf-8-sig").splitlines()
                    if ": " in line)
        expected = (float(data["Lift"]), float(data["Radius"]), 2.0)
        require(expected[0] != expected[1] and int(data["Capacity"]) != 2, "need distinct authored values")
        source = project / "src/NetworkFields.h"
        source.parent.mkdir(exist_ok=True)
        source.write_text("// @net 4231 field Key.Radius 4 reliable Script::CoopKey.Radius float relevant\n", encoding="utf-8")
        panel = dict(version=1, retired=[], rules=[dict(id=4232, name="Key.Lift", kind="field", limit=4,
                     realtime=False, bind="Script::CoopKey.Lift", valueType="float", visibility="relevant")])
        (project / "network.protocol.json").write_text(json.dumps(panel), encoding="utf-8")
        script = project / "assets/scripts/levels/NetworkCoop.luau"
        with script.open("a", encoding="utf-8") as file:
            file.write(DRIVER)
        generate(project)
        for role in ("host", "client"):
            subprocess.run([sys.executable, "-B", ROOT / "tools/network/PackageRole.py", "--role", role,
                            "--module", "skeleton", "--scene", SCENE, "--server", args.server.resolve(),
                            "--runtime", args.runtime.resolve(), "--output", folder / role,
                            "--project", project], check=True)
        project.rename(folder / "unmounted")
        port = free_port()
        with ExitStack() as stack:
            host = Peer(stack, output, folder / "host/Runtime.exe", folder / "host", "host", port)
            guest = Peer(stack, output, folder / "client/Runtime.exe", folder / "client", "two", port)

            def received():
                host.check()
                guest.check()
                for line in guest.text().splitlines():
                    if "[BoundFields] " not in line:
                        continue
                    actual = tuple(map(float, line.split("[BoundFields] ", 1)[1].split(",")))
                    if len(actual) == 3 and all(abs(x-y) < .0001 for x, y in zip(actual, expected)):
                        return actual

            values = wait_for("three reflected properties at the receiving Luau callback", received, 8)
            require("[BoundFields] sent" in host.text(), "no authority-side mutation")
            wait_for("field traffic", lambda: {4231, 4232, 4233} <=
                     {v["id"] for v in guest.status()["traffic"] if v["in"]}, 4)
            print("PASS: packaged C++ annotation, panel and Luau BindField -> Script::CoopKey", values)


if __name__ == "__main__":
    main()
