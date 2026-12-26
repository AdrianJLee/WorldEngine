"""Join one NetworkCoop server with different automatic field declarations."""
import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import shutil
import tempfile

from RunMultiplayer import Peer, ROOT, free_port, isolated_packages, require, wait_for


TEMPLATE = ROOT / "templates/project-example"
KEY = "996000000000000005"
ENTITY = Path(f"assets/levels/NetworkCoop/entities/{KEY}.entity")

# Change the key before the second client joins. The real Vault.Action pickup
# then triggers another update while both clients are playing.
AUTHORITY = r'''
local announced = {}
local exchanged, taken = false, false
ecs:AddSystem("OptionalVaultFields", function()
    local _, config = vault()
    if not config then return end
    for _, member in ipairs(Net:Players()) do
        if member.ready and not announced[member.id] then
            print(string.format("[Optional] player=%d radius=%s lift=%s", member.id,
                tostring(Net:FieldNegotiated(4231, member.id)), tostring(Net:FieldNegotiated(4232, member.id))))
            announced[member.id] = true
            if not exchanged then
                config.Radius, config.Lift = config.Lift, config.Radius
                exchanged = true
            end
        end
    end
    if winner ~= 0 and not taken then
        config.Radius, config.Lift = 2 * config.Radius, 2 * config.Lift
        taken = true
    end
end)
'''

CLIENT_ONLY = r'''
assert(Net:Define(4233, "Key.Capacity", "field", 4))
assert(Net:BindField(4233, "Script::CoopKey.Capacity", "i32"))
assert(Net:SetFieldOptional(4233))
assert(not Net:SetFieldOptional(4101))
'''

OBSERVE = r'''
local function applied(m)
    if m.kind ~= "field" or m.object ~= key then return end
    assert(Net:ErrorCode() == "none" and not Net:CanRetry())
    assert(not Net:SetFieldOptional(4231))
    local _, config = vault()
    print(string.format("[Optional] key=%.4f,%.4f,%d radius=%s lift=%s capacity=%s",
        config.Radius, config.Lift, config.Capacity, tostring(Net:FieldNegotiated(4231)),
        tostring(Net:FieldNegotiated(4232)), tostring(Net:FieldNegotiated(4233))))
end
assert(Net:OnRequired(4231, applied))
'''


def project(folder, role, local_capacity):
    path = folder / role
    shutil.copytree(TEMPLATE, path, ignore=shutil.ignore_patterns("local", "intermediate", "build"))
    rules = [dict(id=4231, name="Key.Radius", kind="field", limit=4, realtime=False,
                  bind="Script::CoopKey.Radius", valueType="float", visibility="relevant")]
    if role != "legacy":
        name = "Key.ConflictingLift" if role == "conflict" else "Key.Lift"
        rules.append(dict(id=4232, name=name, kind="field", limit=4, realtime=False,
                          bind="Script::CoopKey.Lift", valueType="float", visibility="relevant", optional=True))
    (path / "network.protocol.json").write_text(json.dumps(dict(version=1, rules=rules)), encoding="utf-8")
    script = AUTHORITY if role == "server" else OBSERVE
    if role in ("late", "conflict"):
        # Deliberately differ from both the authority and the Schema default.
        # Resetting an unmatched binding to its type default would be visible.
        entity = path / ENTITY
        lines = entity.read_text(encoding="utf-8-sig").splitlines()
        entity.write_text("\n".join(f"    Capacity: {local_capacity}" if line.startswith("    Capacity: ")
                                    else line for line in lines) + "\n", encoding="utf-8")
        script = CLIENT_ONLY + OBSERVE + "assert(Net:OnRequired(4232, applied))\n"
    with (path / "assets/scripts/levels/NetworkCoop.luau").open("a", encoding="utf-8") as file:
        file.write(script)
    return path


class ConflictingPeer(Peer):
    """Peer normally raises on any failed join. Only this exact refusal is expected."""

    def status(self):
        self.check()
        try:
            status = json.loads(self.report.read_bytes())
        except (FileNotFoundError, PermissionError):
            return None
        if status["state"] in ("offline", "connecting"):
            return None
        require(status["state"] == "failed" and status["error"] == "version mismatch"
                and status["errorCode"] == "version_mismatch" and status["retryable"] is False
                and not status["local"] and not status["members"], status)
        return status


def observe(peer, radius, lift, capacity, supports_lift):
    expected = (f"[Optional] key={radius:.4f},{lift:.4f},{capacity} "
                f"radius=true lift={str(supports_lift).lower()} capacity=false")
    fields = {4231, 4232} if supports_lift else {4231}

    def received():
        state = peer.status()
        if not state or state["state"] != "playing":
            return False
        traffic = {row["id"]: row for row in state["traffic"]
                   if row["object"] == KEY and row["id"] in (4231, 4232, 4233) and row["in"]}
        require(not state["truncated"] and traffic.keys() <= fields, state)
        return (traffic.keys() == fields and all(row["applied"] for row in traffic.values())
                and expected in peer.text())

    wait_for(f"{peer.name} {expected}", received, 8)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    parser.add_argument("--server", type=Path, required=True)
    args = parser.parse_args()
    runtime, server = args.runtime.resolve(strict=True), args.server.resolve(strict=True)
    data = dict(line.strip().split(": ", 1) for line in (TEMPLATE / ENTITY).read_text(
        encoding="utf-8-sig").splitlines() if ": " in line)
    radius, lift, capacity = float(data["Radius"]), float(data["Lift"]), int(data["Capacity"])
    slots = len({data["PlayerOne"], data["PlayerTwo"]})
    require(radius != lift and 2 * radius != lift and slots != capacity, "need distinct authored values")
    output = Path(tempfile.mkdtemp(prefix="net-optional-", dir=ROOT / "build"))
    print("Optional field test artifacts:", output, flush=True)
    with isolated_packages(output) as folder, ExitStack() as stack:
        port = free_port()

        def launch(role):
            exe = server if role == "server" else runtime
            cls = ConflictingPeer if role == "conflict" else Peer
            return cls(stack, output, exe, project(folder, role, slots), role, port)

        host = launch("server")
        legacy = launch("legacy")
        observe(legacy, lift, lift, capacity, False)
        late = launch("late")
        observe(late, lift, radius, slots, True)
        clients = (legacy, late)
        identities = [peer.status()["local"] for peer in clients]
        require(all(identities) and len(set(identities)) == 2, identities)

        def playing():
            for peer in (host, *clients):
                state = peer.status()
                if not state or state["state"] != "playing" or state["ready"] != 2:
                    return False
                if {m["player"] for m in state["members"]} != set(identities):
                    return False
            return True

        wait_for("two distinct players ready in the same session", playing, 8)
        for player, supported in zip(identities, ("false", "true")):
            marker = f"[Optional] player={player} radius=true lift={supported}"
            wait_for(marker, lambda: marker in host.text(), 8)
        before = host.status()["rejected"]
        launch("conflict")
        wait_for("conflict rejected without displacing a player",
                 lambda: host.status()["rejected"] > before and playing(), 8)

        initial_height = legacy.height("Vault door")
        legacy.send("take", 1)
        observe(legacy, 2 * lift, lift, capacity, False)
        observe(late, 2 * lift, 2 * radius, slots, True)
        legacy.send("open", 2)
        wait_for("door opened by the authority's new Lift on both replicas",
                 lambda: playing() and all(abs(p.height("Vault door") - initial_height - 2 * radius) < .001
                                           for p in clients), 8)
    require("script_errors=0" in host.text(), "authority script failed")
    print("PASS: per-player fields, late baseline, retained authored values, conflict refusal and live vault updates")


if __name__ == "__main__":
    main()
