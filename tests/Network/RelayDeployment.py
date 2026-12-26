"""Exercise the independently deployable node with two actual ICE/DTLS/SCTP peers."""
import argparse
import contextlib
import json
import secrets
import socket
import struct
import subprocess
import sys

sys.dont_write_bytecode = True
from RunTransport import (EXCHANGE_BYTES, HIDDEN, RELAY_ADDRESS, Peer, Process,
                          child_env, exchange, negotiate, require)


def credentials():
    return {"WE_TURN_USER": secrets.token_hex(12), "WE_TURN_PASSWORD": secrets.token_hex(24)}


class Node(Process):
    def __init__(self, stack, exe, *options):
        self.bootstrap = credentials()
        self.secrets = list(self.bootstrap.values())
        super().__init__([exe, "--bind", RELAY_ADDRESS, "--external", RELAY_ADDRESS,
                          "--port", "0", *options], dict(child_env(), **self.bootstrap), False)
        stack.callback(self.dispose)
        line = self.read()
        require(len(line) == 2 and line[0] == "READY" and 0 < int(line[1]) <= 65535,
                "Missing relay listener")
        self.port = int(line[1])

    def read(self, timeout=10):
        reply = super().read(timeout)
        require(not any(secret in " ".join(reply) for secret in self.secrets), "Secret in output")
        return reply

    def request(self, text):
        self.write(text.encode("ascii") + b"\n")
        return self.read()

    def health(self, state="ready"):
        reply = self.request("health")
        require(reply[:2] == ["HEALTH", state], "Unexpected relay state")
        return {key: int(value) for key, value in (item.split("=") for item in reply[2:])}

    def grant(self, account, allowed=True, quota=2):
        self.secrets.extend(account.values())
        reply = self.request("grant {} {} {}".format(quota, account["WE_TURN_USER"],
                                                   account["WE_TURN_PASSWORD"]))
        require(reply == (["GRANTED"] if allowed else ["REJECTED", "grant"]),
                "Unexpected grant decision")

    def peer(self, stack, exe, account, short=False):
        env = dict(child_env(), WE_TURN_HOST=RELAY_ADDRESS, WE_TURN_PORT=str(self.port), **account)
        if short:
            env["WE_PROBE_SHORT_TIMEOUT"] = "1"
        peer = CheckedPeer(exe, env)
        stack.callback(peer.dispose)
        return peer

    def denied(self, exe, account, metric, state="ready"):
        before = self.health(state)
        with contextlib.ExitStack() as stack:
            peer = self.peer(stack, exe, account, short=True)
            peer.connect(True)
            peer.expect(b"F", 5000)
            require(peer.stats()["route"] == "?", "Denied peer obtained a route")
            peer.stop()
        after = self.health(state)
        require(after[metric] > before[metric] and after["active"] == before["active"],
                "A failed negotiation did not prove the intended admission rejection")

    def stop(self):
        require(self.request("stop")[:2] == ["STOPPED", "stop"], "Missing clean stop")
        self.finish()


class CheckedPeer(Peer):
    def expect(self, kind, milliseconds=5000):
        body = super().expect(kind, milliseconds)
        if kind == b"D":
            candidates = [line.split() for line in body.splitlines() if line.startswith(b"a=candidate:")]
            require(candidates and all(c[4] == RELAY_ADDRESS.encode("ascii") and
                                       49152 <= int(c[5]) <= 49215 and c[6:8] == [b"typ", b"relay"]
                                       for c in candidates), "Invalid advertised allocation")
        return body


def check_startup(exe):
    account = credentials()
    for options, env in [
        ([], child_env()),
        (["--bind", "0.0.0.0"], dict(child_env(), **account)),
        (["--bind", "192.0.2.1"], dict(child_env(), **account)),
        (["--external", "192.0.2.1"], dict(child_env(), **account)),
        (["--port", "70000"], dict(child_env(), **account)),
        (["--relay-min", "54000", "--relay-max", "54001"], dict(child_env(), **account)),
        (["--max-allocations", "1", "--quota", "2"], dict(child_env(), **account)),
        (["--rate", "0"], dict(child_env(), **account)),
        (["--ttl", "1", "--ttl", "2"], dict(child_env(), **account)),
        (["--ttl", "60"], dict(child_env(), **account, WE_TURN_PASSWORD_FILE="conflicting")),
    ]:
        result = subprocess.run([exe, *options], env=env, input=b"stop\n", capture_output=True,
                                timeout=5, creationflags=HIDDEN)
        require(result.returncode != 0 and not result.stdout and b"WorldRelay" in result.stderr,
                "Invalid configuration accepted or abnormal exit")
        require(not any(s.encode() in result.stderr for s in account.values()), "Secret in diagnostic")


def check_mapping(node):
    magic = 0x2112A442
    transaction = secrets.token_bytes(12)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
        client.bind(("127.0.0.1", 0))
        client.settimeout(2)
        client.sendto(struct.pack("!HHI12s", 1, 0, magic, transaction), (RELAY_ADDRESS, node.port))
        message, source = client.recvfrom(4096)
        require(source == (RELAY_ADDRESS, node.port) and
                struct.unpack_from("!HHI12s", message) == (0x101, len(message) - 20, magic, transaction),
                "Invalid STUN binding response")
        offset = 20
        while offset + 4 <= len(message):
            attr, length = struct.unpack_from("!HH", message, offset)
            offset += 4
            if attr == 0x20 and length == 8:
                family, port, addr = struct.unpack_from("!HHI", message, offset)
                mapped = (socket.inet_ntoa(struct.pack("!I", addr ^ magic)), port ^ (magic >> 16))
                require(family == 1 and mapped == client.getsockname(), "STUN reported a proxy address")
                return
            offset += (length + 3) & ~3
    raise RuntimeError("Missing XOR-MAPPED-ADDRESS")


def check_isolation(args):
    with contextlib.ExitStack() as stack:
        node = Node(stack, args.relay)
        other = credentials()
        node.grant(other)
        a = node.peer(stack, args.peer, node.bootstrap, short=True)
        b = node.peer(stack, args.peer, other, short=True)
        a.connect(True)
        b.connect(False)
        for src, dst in ((a, b), (b, a)):
            require(dst.command(b"D", src.expect(b"D"))[0] == b"+", "Missing isolated candidates")
        for peer in (a, b):
            peer.expect(b"F", 5000)
            require(peer.stats()["route"] == "?", "Cross-match connection established")
        status = node.health()
        require(status["policy_denied"] and not status["forwarded"] and not status["delivered"],
                "Different matches did not exercise the allocation boundary")
        node.stop()
        a.stop()
        b.stop()


def check_limits(args):
    with contextlib.ExitStack() as stack:
        node = Node(stack, args.relay, "--rate", "4096")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            client.bind(("127.0.0.1", 0))
            request = struct.pack("!HHI12s", 1, 0, 0x2112A442, secrets.token_bytes(12))
            for _ in range(512):
                client.sendto(request, (RELAY_ADDRESS, node.port))
            health = node.health()
            require(health["udp_out"] and health["rate_denied"], "Node egress budget not enforced")
        node.stop()

    with contextlib.ExitStack() as stack:
        node = Node(stack, args.relay, "--ttl", "4")
        peer = node.peer(stack, args.peer, node.bootstrap)
        peer.connect(True)
        peer.expect(b"D")
        require(node.health()["active"] > 0, "Expiry needs a live allocation")
        node.write(b"grant 2 unfinished")
        require(node.read(7)[:2] == ["STOPPED", "expired"], "Partial input delayed expiry")
        node.finish()
        peer.stop()


def run(args):
    check_startup(args.relay)
    with contextlib.ExitStack() as stack:
        node = Node(stack, args.relay, "--drain-seconds", "30")
        check_mapping(node)
        wrong = dict(node.bootstrap, WE_TURN_PASSWORD=secrets.token_hex(24))
        node.denied(args.peer, wrong, "auth_denied")
        require(node.health()["active"] == 0, "Bad credential allocated a port")
        require(node.request("x" * 512) == ["REJECTED", "malformed"], "Overrun accepted")
        account = credentials()
        node.grant(account, allowed=False, quota=3)
        node.grant(account)
        node.grant(account, allowed=False)
        a = node.peer(stack, args.peer, account)
        b = node.peer(stack, args.peer, account)
        negotiate(a, b, "r")
        stats = node.health()
        require(stats["active"] == 2 and stats["grants"] == 2, "Incorrect active allocations")
        node.denied(args.peer, account, "quota_denied")
        require(node.request("drain") == ["DRAINING"], "Missing drain notification")
        node.grant(credentials(), allowed=False)
        node.denied(args.peer, node.bootstrap, "drain_denied", "draining")
        result = exchange(a, b)
        status = node.health("draining")
        require(min(status["forwarded"], status["delivered"]) >= 2 * EXCHANGE_BYTES and
                status["udp_in"] >= status["forwarded"] and status["udp_out"] >= status["delivered"],
                "Insufficient measured traffic through the node")
        result.update(scope="loopback", relay=status)
        node.stop()
        for peer in (a, b):
            require(peer.command(b"C", secrets.token_bytes(128))[0] in (b"+", b"X"),
                    "Unexpected send result after exit")
        for peer in (a, b):
            require(peer.poll(1800)[0] in (b"-", b"F", b"X") and
                    peer.stats()["received"] == EXCHANGE_BYTES, "Data bypassed the stopped relay")
            peer.stop()
    check_isolation(args)
    check_limits(args)
    return dict(result, cutoff=True, isolation=True, expiry=True, mapped_address=True, rate_limit=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--relay", required=True)
    parser.add_argument("--peer", required=True)
    print(json.dumps(run(parser.parse_args()), sort_keys=True))
