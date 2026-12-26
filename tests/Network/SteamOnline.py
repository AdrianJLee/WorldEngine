"""Run an opt-in Steamworks check through a real Runtime, Luau and WorldOnline."""

import argparse
from contextlib import ExitStack
import json
from pathlib import Path
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from EditorPlay import ROOT, require, wait_for
from PlayLobby import Player
from ServerOnline import HOST, Lobby, hidden, visible_window


# Run in the Vault's level scope. No token is printed, passed to Steam, put on
# the command line or read back through AI control. Only short phase names are
# displayed. The guest obtains the private invitation from its own mailbox.
PROBE = r'''
local steamPhase, steamRun = "start", false
do
    local mode, appId, peer = "@MODE@", "@APP@", "@PEER@"
    local platform, online = "platform:steam", "online"
    local busy, delay, elapsed = false, 0, 0
    local myself, guest, code, offer, sender, play, ready
    local firstLobby
    local function validWorld(id)
        return type(id) == "string" and #id == 24 and string.match(id, "^[0-9a-f]+$")
    end
    local function phase(nextPhase)
        steamPhase, elapsed = nextPhase, 0
    end
    local function call(service, method, body, received, expected)
        busy = true
        local id = Online[method](body, function(e)
            if not e.done then return end
            busy = false
            local why = (e.json and e.json.error) or e.error
            if expected then
                if e.ok or why ~= expected then return phase("fail-" .. method) end
            elseif not e.ok or not e.json or not e.json.ok then
                return phase("fail-" .. method .. "-" .. why)
            end
            received(e.json)
        end, service)
        if not id or id == 0 then phase("fail-start-" .. method) end
        return id
    end
    local function world(method, extra, cb)
        call(online, method, '{"token":"' .. guest.token .. '"' .. extra .. '}', cb)
    end
    local function checkRoom(r)
        return r and r.code == code and r.private and r.capacity == 2
    end
    local function pollLobby(cb)
        delay = 0.10
        call(platform, "Poll", "{}", cb)
    end
    local function stop()
        if play then Net:Leave() end
        phase("leave-steam")
    end
    ecs:AddSystem("SteamOnlineCheck", function(dt)
        if not steamRun or busy or steamPhase == "pass" or string.sub(steamPhase, 1, 4) == "fail" then return end
        elapsed += dt
        delay -= dt
        if delay > 0 then return end
        if steamPhase == "start" then
            call(platform, "Guest", if mode == "expire" then '{"inviteTtlSeconds":5}' else '{}', function(g)
                if mode == "missing" then return phase("world-guest") end
                if g.appId ~= appId or not string.match(g.playerId, "^%d+$") or g.playerId == peer then
                    return phase("fail-identity")
                end
                myself = g.playerId
                phase("cancel")
            end, if mode == "missing" then "SteamLibraryUnavailable" else nil)
        elseif steamPhase == "cancel" then
            local id = call(platform, "Poll", "{}", function() phase("world-guest") end, "Cancelled")
            if not Online.Abort(id) then phase("fail-abort") end
        elseif steamPhase == "world-guest" then
            call(online, "Guest", "{}", function(g)
                if not validWorld(g.playerId) or #g.token ~= 43 or not string.match(g.token, "^[%w_%-]+$") then
                    return phase("fail-guest")
                end
                guest = g
                if mode == "missing" then return phase("leave-world") end
                phase(if mode == "host" or mode == "send" or mode == "solo" then "create" else "listening")
            end)
        elseif steamPhase == "create" then
            world("CreateRoom", ',"private":true,"capacity":2', function(data)
                code = data.room.code
                if not checkRoom(data.room) or #code ~= 8 or not string.match(code, "^[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]+$")
                    or data.room.hostId ~= guest.playerId then return phase("fail-world-room") end
                phase("lobby")
            end)
        elseif steamPhase == "lobby" then
            call(platform, "CreateRoom", '{"capacity":2,"code":"' .. code .. '","worldPlayerId":"' .. guest.playerId .. '"}',
                function(data)
                    if data.room.code ~= code or data.room.ownerId ~= myself or data.room.lobbyId == firstLobby then
                        return phase("fail-lobby")
                    end
                    if mode == "solo" and not firstLobby then
                        firstLobby = data.room.lobbyId
                        phase("recreate")
                    elseif mode == "solo" then
                        stop()
                    else
                        phase("invite")
                    end
                end)
        elseif steamPhase == "recreate" then
            call(platform, "Leave", "{}", function() phase("lobby") end)
        elseif steamPhase == "invite" then
            call(platform, "Invite", '{"playerId":"' .. peer .. '"}', function(data)
                phase(if data.sent then "sent" else "fail-send")
            end)
        elseif steamPhase == "sent" then
            pollLobby(function(data)
                if not data.room or data.room.code ~= code then return phase("fail-host-lobby") end
                for _, member in ipairs(data.room.members) do
                    if member.playerId ~= myself then
                        if mode == "send" or member.playerId ~= peer then return phase("fail-unexpected-peer") end
                        if validWorld(member.worldPlayerId) then
                            sender = member.worldPlayerId
                            return phase("authorize")
                        end
                    end
                end
                if mode == "send" and elapsed >= 12 then stop() end
            end)
        elseif steamPhase == "authorize" then
            world("Invite", ',"playerId":"' .. sender .. '"', function(data)
                if data.code ~= code then return phase("fail-authorize") end
                play = Net:HostRoom(code, guest.token, 2)
                phase("connecting")
            end)
        elseif steamPhase == "listening" then
            pollLobby(function(data)
                for _, item in ipairs(data.invites) do
                    if item.from == peer and item.expiresIn > 0 and string.match(item.invite, "^%d+$") then
                        offer = item.invite
                        return phase(if mode == "accept" then "accept" else mode)
                    end
                end
            end)
        elseif steamPhase == "reject" then
            call(platform, "Invite", '{"invite":"' .. offer .. '","accept":false}', function(data)
                phase(if data.accepted == false then "replay" else "fail-reject")
            end)
        elseif steamPhase == "expire" then
            pollLobby(function(data)
                for _, item in ipairs(data.invites) do
                    if item.invite == offer then return end
                end
                phase("replay")
            end)
        elseif steamPhase == "replay" then
            call(platform, "JoinRoom", '{"invite":"' .. offer .. '"}', stop, "InvalidInvite")
        elseif steamPhase == "accept" then
            call(platform, "JoinRoom", '{"invite":"' .. offer .. '","worldPlayerId":"' .. guest.playerId .. '"}',
                function(data)
                    code = data.room.code
                    if data.room.ownerId ~= peer or #code ~= 8 or not string.match(code, "^[ABCDEFGHJKLMNPQRSTUVWXYZ23456789]+$") then
                        return phase("fail-owner")
                    end
                    phase("owner")
                end)
        elseif steamPhase == "owner" then
            pollLobby(function(data)
                if not data.room or data.room.ownerId ~= peer then return phase("fail-owner") end
                for _, member in ipairs(data.room.members) do
                    if member.playerId == peer and validWorld(member.worldPlayerId) then
                        sender = member.worldPlayerId
                        return phase("mailbox")
                    end
                end
            end)
        elseif steamPhase == "mailbox" then
            delay = 0.25
            world("Poll", "", function(data)
                for _, item in ipairs(data.invites) do
                    if item.from == sender and item.code == code and string.match(item.invite, "^[%w_%-]+$") then
                        offer = item.invite
                        return phase("admit")
                    end
                end
            end)
        elseif steamPhase == "admit" then
            world("JoinRoom", ',"code":"' .. code .. '","invite":"' .. offer .. '"', function(data)
                if not checkRoom(data.room) or data.room.hostId ~= sender then return phase("fail-admission") end
                play = Net:JoinRoom(code, guest.token)
                phase("connecting")
            end)
        elseif steamPhase == "connecting" then
            if not play or play:State() == "failed" then return phase("fail-session") end
            if play:State() ~= "succeeded" then return end
            if not ready then ready = Net:SetReady(true) end
            if not ready or #Net:Players() ~= 2 then return end
            for _, p in ipairs(Net:Players()) do
                if not p.ready then return end
            end
            phase("playing")
        elseif steamPhase == "playing" and elapsed >= 3 then
            stop()
        elseif steamPhase == "leave-steam" then
            call(platform, "Leave", "{}", function(data)
                phase(if data.state == "idle" then "leave-world" else "fail-leave")
            end)
        elseif steamPhase == "leave-world" then
            world("Leave", "", function(data)
                phase(if data.state == "idle" then "pass" else "fail-world-leave")
            end)
        end
    end)
end
'''

DISPLAY = '''
    ui.text(400, 40, "Steam:" .. steamPhase, 14, "#FFFFFFFF")
    if not steamRun and ui.button("steam_run", 400, 140, 240, 36, "Begin check") then steamRun = true end
'''


def stage(args, directory, stack):
    project = directory / "vault"
    subprocess.run([sys.executable, "-B", ROOT / "tools/Network/CreateExample.py", "--language", "luau",
                    "--output", project], check=True, **hidden())
    with (project / "project.we.yaml").open("a", encoding="utf-8") as manifest:
        manifest.write("\nplugins:\n  shipped: [we.online.steam]\n")
    script = project / "assets/scripts/levels/NetworkCoop.luau"
    source = script.read_text(encoding="utf-8-sig")
    marker = "ui.onDraw(function()"
    require(source.count(marker) == 1, "Unexpected Vault level script")
    probe = PROBE.replace("@MODE@", args.mode).replace("@APP@", args.app_id or "").replace("@PEER@", args.peer or "")
    script.write_text(source.replace(marker, probe + "\n" + marker + DISPLAY), encoding="utf-8")
    if args.services:
        settings = json.loads(args.services.read_text(encoding="utf-8-sig"))
        endpoint = settings["services"]["online"]
        require(endpoint["protocol"] == "https" and not endpoint.get("allowInsecure"),
                "Two machines must use a trusted HTTPS WorldOnline endpoint")
    else:
        local = Lobby(stack, [secrets.token_urlsafe(32)])
        endpoint = {"protocol": "http", "host": HOST, "port": local.port, "allowInsecure": True}
    (project / "network.services.json").write_text(json.dumps({"services": {"online": endpoint}}), encoding="utf-8")
    runtime = directory / "Runtime.exe"
    for item in ("Runtime.exe", "WorldRuntime.dll", "bin/online/steam/steam_api64.dll"):
        if args.mode == "missing" and item.endswith("steam_api64.dll"):
            continue
        target = directory / item
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(args.runtime.parent / item, target)
    (directory / "bin/plugins").mkdir()
    config = args.runtime.parent.name
    game = args.game or args.runtime.parents[2] / "bin" / config / "Game" / config / "Game.dll"
    shutil.copyfile(game, directory / "bin/Game.dll")
    shutil.copyfile(args.plugin, directory / "bin/plugins/SteamOnline.dll")
    if args.app_id:
        (directory / "steam_appid.txt").write_text(args.app_id + "\n", encoding="ascii")
    return runtime, project


def run(args):
    with tempfile.TemporaryDirectory(prefix="WorldSteam-") as tmp, ExitStack() as stack:
        directory = Path(tmp)
        runtime, project = stage(args, directory, stack)
        player = Player(stack, directory, runtime, project, "steam")
        player.expect("Steam:start", "Begin check")
        player.command("ui.click", x="520", y="158")
        seen = {}

        def check():
            phase = next((s[6:] for s in player.labels() if s.startswith("Steam:")), "")
            require(not phase.startswith("fail"), "Steam probe: " + phase)
            if phase and phase not in seen:
                print("Steam:", phase, flush=True)
                seen[phase] = time.monotonic()
            if phase == "playing" and "verified" not in seen:
                status = player.status()
                expected = "host" if args.mode == "host" else "client"
                require(status["state"] == "playing" and status["role"] == expected and
                        status["players"] == status["ready"] == 2 and status["roomReady"] and
                        status["signaling"] == "room", "Expected two ready players using WorldOnline signaling")
                seen["verified"] = time.monotonic()
            return phase == "pass"

        wait_for("Steam " + args.mode, check, args.timeout)
        if args.mode in ("host", "accept"):
            require("verified" in seen, "The Runtime never reached the two-player session")
        if args.mode == "expire":
            require("expire" in seen and seen["pass"] - seen["expire"] >= 4.0, "Invitation expired too soon")
        require(player.status()["state"] == "offline" and not visible_window(player.proc.pid),
                "Runtime did not return to offline/hidden")
    print("PASS:", args.mode, "(sender-only checks do not prove delivery or remote rejection)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True, help="Development Runtime.exe (skeleton Game.dll)")
    parser.add_argument("--game", type=Path, help="Skeleton Game.dll for a nonstandard development build layout")
    parser.add_argument("--plugin", type=Path, required=True, help="Built SteamOnline.dll")
    parser.add_argument("--mode", choices=("missing", "solo", "host", "send", "accept", "expire", "reject"), required=True)
    parser.add_argument("--app-id", help="Authorized development Steam AppID")
    parser.add_argument("--peer", help="Expected SteamID64. Only host and send issue a real invitation.")
    parser.add_argument("--services", type=Path, help="Shared HTTPS network.services.json for two-machine play")
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()
    if args.mode != "missing" and not re.fullmatch(r"[1-9][0-9]{0,9}", args.app_id or ""):
        parser.error("Provide your authorized --app-id")
    if args.app_id and (not args.app_id.isascii() or not args.app_id.isdecimal() or not 0 < int(args.app_id) < 2**32):
        parser.error("Invalid --app-id")
    if args.mode not in ("solo", "missing") and not re.fullmatch(r"[1-9][0-9]{16}", args.peer or ""):
        parser.error("Provide the other account's --peer SteamID64")
    if args.peer and not re.fullmatch(r"[1-9][0-9]{16}", args.peer):
        parser.error("Invalid --peer SteamID64")
    if args.mode in ("host", "accept") and not args.services:
        parser.error("Provide --services pointing at the same trusted HTTPS WorldOnline on both machines")
    args.runtime = args.runtime.resolve(strict=True)
    args.plugin = args.plugin.resolve(strict=True)
    run(args)


if __name__ == "__main__":
    main()
