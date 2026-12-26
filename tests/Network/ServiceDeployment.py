"""Exercise WorldOnline signalling and WorldRelay together on IPv4 loopback."""

import argparse
import contextlib
import json
from pathlib import Path
import re
import secrets
import subprocess
import sys

sys.dont_write_bytecode = True
from OnlineTests import HOST, SERVICE, Service
from RelayDeployment import Node, check_mapping, credentials
from RunTransport import EXCHANGE_BYTES, RELAY_ADDRESS, Process, child_env, exchange, require


# Host networking is needed for the two loopback addresses and the dynamically
# allocated TURN ports. Never follow the caller's Docker context to a remote host.
DOCKER = ["docker", "--host", "unix:///var/run/docker.sock"]


def environment():
    return {k: v for k, v in child_env().items()
            if not k.startswith("DOCKER_") and k != "WLD_ONLINE_SERVER_KEY"}


def docker(*args, account=None):
    env = environment()
    env.update(account or {})
    result = subprocess.run([*DOCKER, *args], env=env, stdin=subprocess.DEVNULL,
                            capture_output=True, timeout=15)
    require(result.returncode == 0,
            f"Local docker {args[0]} failed. Check the socket, permissions and local image tags.")
    return result.stdout.decode("ascii").strip()


@contextlib.contextmanager
def container(image, options, account=None):
    # Keep stdin for stop/health/grant. Pass bootstrap values by environment
    # name only. The real room credentials are issued later over the pipe.
    label = "org.worldengine.deployment-test=" + secrets.token_hex(16)
    variables = [arg for key in (account or {}) for arg in ("--env", key)]
    cid = None
    try:
        created = docker("create", "--pull=never", "--interactive", "--network=host",
                         "--read-only", "--cap-drop=ALL", "--security-opt=no-new-privileges",
                         "--no-healthcheck", "--log-driver=none", "--label", label,
                         *variables, "--", image, *options, account=account)
        require(re.fullmatch("[0-9a-f]{64}", created), "Missing Docker container ID")
        cid = created
        yield [*DOCKER, "start", "--attach", "--interactive", cid]
        require(docker("inspect", "--format", "{{.State.Status}} {{.State.ExitCode}}", cid)
                == "exited 0", "Container did not exit cleanly")
    finally:
        # A cancelled create can leave a container without returning its ID.
        # Only look up this invocation's random label, never names or images.
        ids = [cid] if cid else docker("ps", "-aq", "--no-trunc", "--filter", "label=" + label).splitlines()
        for owned in ids:
            require(re.fullmatch("[0-9a-f]{64}", owned), "Invalid Docker cleanup ID")
            docker("rm", "--force", owned)


class Lobby(Service):
    """Use the same bounded HTTP client and service assertions for both launchers."""

    def __init__(self, stack, image):
        options = ["--host", HOST, "--port", "0", "--stdin-control"]
        command = (stack.enter_context(container(image, options)) if image else
                   [sys.executable, "-I", "-B", str(SERVICE), *options])
        self.worker = Process(command, environment(), False)
        stack.callback(self.worker.dispose)
        self.private = []
        info = json.loads(" ".join(self.worker.read()))
        require(info["host"] == HOST and info["tls"] is False and 0 < info["port"] <= 65535,
                "Unexpected WorldOnline listener")
        self.port = info["port"]
        require(self.request("/health") == (200, {"ok": True, "version": 1}),
                "WorldOnline health check failed")

    def close(self):
        self.worker.write(b"stop\n")
        line = " ".join(self.worker.read())
        self.worker.finish()
        require(not any(value in line for value in self.private), "Secret in WorldOnline output")
        report = json.loads(line)
        require(report["stopped"] is True and report["success"] > 0 and report["rejected"] >= 3
                and report["errors"] == report["overload"] == 0, "Unexpected WorldOnline exit counters")
        return {key: report[key] for key in ("success", "rejected", "errors", "overload")}


class ContainerNode(Node):
    def __init__(self, stack, image):
        self.bootstrap = credentials()
        self.secrets = list(self.bootstrap.values())
        options = ["--bind", RELAY_ADDRESS, "--external", RELAY_ADDRESS, "--port", "0"]
        command = stack.enter_context(container(image, options, self.bootstrap))
        Process.__init__(self, command, environment(), False)
        stack.callback(self.dispose)
        line = self.read()
        require(len(line) == 2 and line[0] == "READY" and 0 < int(line[1]) <= 65535,
                "Missing container relay listener")
        self.port = int(line[1])


def private_room(lobby):
    owner, guest, outsider = [lobby.call("Guest") for _ in range(3)]
    room = lobby.call("CreateRoom", owner, private=True, capacity=2)["room"]
    code = room["code"]
    require(room["private"] and lobby.call("ListRooms", outsider, search=code)["total"] == 0,
            "Private room exposed in public search")
    lobby.deny("InvalidInvite", "JoinRoom", guest, code=code)
    invite = lobby.call("Invite", owner, playerId=guest["playerId"])["invite"]
    lobby.deny("InvalidInvite", "JoinRoom", outsider, code=code, invite=invite)
    offer = lobby.call("Poll", guest)["invites"][0]
    require(offer["invite"] == invite and offer["from"] == owner["playerId"] and offer["code"] == code,
            "Invitation did not reach its intended recipient")
    joined = lobby.call("JoinRoom", guest, code=code, invite=offer["invite"])["room"]
    require(joined["code"] == code and {p["playerId"] for p in joined["members"]}
            == {owner["playerId"], guest["playerId"]}, "Incorrect private room membership")
    lobby.deny("PeerNotAuthorized", "Signal", owner, to=outsider["playerId"], data="denied")
    require(not lobby.call("Poll", outsider)["signals"], "Outsider received room signalling")
    lobby.private.append(code)
    return owner, guest


def negotiate_in_room(lobby, owner, guest, a, b):
    a.connect(True)
    b.connect(False)
    for src, dst, sender, recipient in ((a, b, owner, guest), (b, a, guest, owner)):
        # CheckedPeer verifies every local candidate is a WorldRelay allocation.
        # Apply the description obtained from Poll, including its original CRLFs.
        description = src.expect(b"D", 12000).decode("utf-8")
        lobby.private.append(description)
        require(lobby.call("Signal", sender, to=recipient["playerId"], data=description)["sent"],
                "WorldOnline did not queue the description")
        messages = lobby.call("Poll", recipient)["signals"]
        require(messages == [{"from": sender["playerId"], "data": description}]
                and not lobby.call("Poll", recipient)["signals"], "Lost or duplicate room description")
        received = messages[0]["data"].encode("utf-8")
        require(dst.command(b"D", received)[0] == b"+", "Remote description rejected")
    for peer in (a, b):
        peer.expect(b"O", 12000)
        require(peer.stats()["route"] == "r", "ICE did not select two relay candidates")


def run(args):
    with contextlib.ExitStack() as stack:
        lobby = Lobby(stack, args.online_image if args.docker else None)
        node = ContainerNode(stack, args.relay_image) if args.docker else Node(stack, args.relay)
        check_mapping(node)
        require(node.health()["active"] == 0, "Unexpected existing allocations")
        owner, guest = private_room(lobby)
        account = credentials()
        node.grant(account)
        node.denied(args.peer, dict(account, WE_TURN_PASSWORD=secrets.token_hex(24)), "auth_denied")
        a, b = [node.peer(stack, args.peer, account) for _ in range(2)]
        negotiate_in_room(lobby, owner, guest, a, b)
        before = node.health()
        result = exchange(a, b)
        after = node.health()
        require(before["active"] == after["active"] == 2, "Expected exactly two TURN allocations")
        for key in ("forwarded", "delivered"):
            require(after[key] - before[key] >= 2 * EXCHANGE_BYTES, "Insufficient relay payload bytes")
        a.stop()
        b.stop()
        node.stop()
        for player in (guest, owner):
            require(lobby.call("Leave", player)["room"] is None, "Room exit failed")
        online = lobby.close()
    return dict(result, scope="loopback", platform=sys.platform, mode="docker" if args.docker else "native",
                online=online, relay=after, bytes_per_direction=EXCHANGE_BYTES, clean_exit=True)


def executable(value):
    path = Path(value).resolve()
    if not path.is_file():
        raise argparse.ArgumentTypeError(f"Missing executable: {path}")
    return str(path)


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--peer", required=True, type=executable, help="Host WorldNetProbe executable")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--relay", type=executable, help="Native WorldRelay executable")
    mode.add_argument("--docker", action="store_true", help="Use local Linux Docker images")
    parser.add_argument("--online-image", help="Local WorldOnline image (default worldonline:v1)")
    parser.add_argument("--relay-image", help="Local WorldRelay image (default worldrelay:local)")
    args = parser.parse_args()
    if args.docker and sys.platform != "linux":
        parser.error("--docker requires a native Linux host with local Docker Engine")
    if not args.docker and (args.online_image is not None or args.relay_image is not None):
        parser.error("Image options require --docker")
    args.online_image = args.online_image or "worldonline:v1"
    args.relay_image = args.relay_image or "worldrelay:local"
    return args


if __name__ == "__main__":
    print(json.dumps(run(options()), sort_keys=True))
