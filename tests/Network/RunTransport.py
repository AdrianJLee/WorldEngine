"""Run the N0 transport checks. Peer control uses private pipes, never a public signalling listener."""
import argparse
import contextlib
import json
import os
from pathlib import Path
import queue
import secrets
import socket
import struct
import subprocess
import sys
import threading
import time

sys.dont_write_bytecode = True
from LoopbackImpairment import Impairment, RELAY_ADDRESS

FRAME = struct.Struct("!cQI")
LIMITS = struct.Struct("!II")
STATS = struct.Struct("!7Q")
HIDDEN = getattr(subprocess, "CREATE_NO_WINDOW", 0)
EXCHANGE_BYTES = 32 * 512 + 1200 + 65536


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def child_env():
    return {k: v for k, v in os.environ.items() if not k.startswith(("WE_TURN_", "WE_PROBE_"))}


class Process:
    """Every read is bounded, including the case where the worker deadlocks during shutdown."""
    def __init__(self, cmd, env, binary):
        self.proc = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     creationflags=HIDDEN)
        self.inbox = queue.Queue()
        self.reader = threading.Thread(target=self._read, args=(binary,), daemon=True)
        self.reader.start()

    def _read(self, binary):
        pipe = self.proc.stdout
        try:
            while True:
                if not binary:
                    line = pipe.readline(512)
                    if not line:
                        break
                    self.inbox.put(line.decode("ascii").split())
                    continue
                header = pipe.read(FRAME.size)
                if not header:
                    break
                kind, conn, size = FRAME.unpack(header)
                require(size <= 65536, "Unexpected response length")
                data = pipe.read(size)
                require(len(data) == size, "Truncated response")
                self.inbox.put((kind, conn, data))
        finally:
            self.inbox.put(None)

    def read(self, timeout=10):
        try:
            event = self.inbox.get(timeout=timeout)
        except queue.Empty:
            raise RuntimeError(f"Process {self.proc.pid} stopped responding") from None
        require(event is not None, f"Process {self.proc.pid} exited unexpectedly")
        return event

    def write(self, data):
        self.proc.stdin.write(data)
        self.proc.stdin.flush()

    def finish(self):
        require(self.proc.wait(timeout=8) == 0, f"Process {self.proc.pid} failed")

    def dispose(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait(timeout=5)
        self.reader.join(timeout=2)
        self.proc.stdout.close()
        with contextlib.suppress(BrokenPipeError):
            self.proc.stdin.close()


class Relay(Process):
    def __init__(self, exe, env):
        super().__init__([exe, "--bind", RELAY_ADDRESS, "--external", RELAY_ADDRESS,
                          "--port", "0"], env, False)

    def start(self):
        line = self.read()
        require(len(line) == 2 and line[0] == "READY" and 0 < int(line[1]) <= 65535,
                "TURN fixture did not bind its test port")
        return int(line[1])

    def stop(self, expect_payload=True):
        self.write(b"stop\n")
        line = self.read()
        self.finish()
        require(len(line) == 7 and line[0] == "STATS", "Missing relay meter")
        up, down, data_up, data_down, allocated, denied = map(int, line[1:])
        require(up >= data_up and down >= data_down, "Invalid relay accounting")
        if expect_payload:
            require(allocated >= 2 and min(data_up, data_down) >= 2 * EXCHANGE_BYTES,
                    "Insufficient traffic through the two allocations")
        else:
            require(up and down and denied and not (allocated or data_up or data_down),
                    "Expected explicit authentication rejection and no allocation")
        return dict(udp_in=up, udp_out=down, tunnel_in=data_up, tunnel_out=data_down,
                    allocation_replies=allocated, auth_rejections=denied)


class Peer(Process):
    def __init__(self, exe, env):
        super().__init__([exe], env, True)
        self.conn = 0
        self.previous = 0

    def command(self, kind, data=b"", number=None):
        number = self.conn if number is None else number
        self.write(FRAME.pack(kind, number, len(data)) + data)
        reply = self.read(5 + (number / 1000 if kind == b"P" else 0))
        if kind not in (b"A", b"B", b"P"):
            require(reply[1] == number, "Mismatched reply generation")
        return reply

    def connect(self, offerer, limits=(1 << 20, 1024)):
        previous = self.conn
        kind, self.conn, _ = self.command(b"A" if offerer else b"B", LIMITS.pack(*limits))
        require(kind == b"I" and self.conn and self.conn != previous, "Generation was not advanced")
        self.previous = previous

    def poll(self, milliseconds=5000):
        kind, conn, body = self.command(b"P", number=milliseconds)
        require((kind == b"-" and conn == 0) or conn == self.conn, "Late event from an old generation")
        return kind, body

    def expect(self, kind, milliseconds=5000):
        event, data = self.poll(milliseconds)
        diagnostic = data.decode("ascii", "replace")[:120] if event == b"F" else ""
        require(kind == event, f"Expected {kind!r}, got {event!r} {diagnostic}")
        return data

    def send(self, lane, payload):
        deadline = time.monotonic() + 5
        while True:
            status = self.command(lane, payload)[0]
            if status == b"+":
                return
            require(status == b"B" and time.monotonic() < deadline, f"Send failed: {status!r}")
            time.sleep(0.002)

    def stats(self):
        route, _, values = self.command(b"T")
        return dict(route=route.decode("ascii"), **dict(zip(
            ("sent", "received", "dropped", "pressure", "queued", "buffered", "rtt_ms"),
            STATS.unpack(values))))

    def resources(self):
        status, _, values = self.command(b"M")
        require(status == b"+", "Missing process metrics")
        return dict(zip(("user_us", "kernel_us", "peak_rss_bytes"), struct.unpack("!3Q", values)))

    def close(self):
        self.command(b"X")
        self.command(b"X")

    def stop(self):
        self.write(FRAME.pack(b"Q", 0, 0))
        self.finish()


def negotiate(a, b, route, limits=(1 << 20, 1024)):
    a.connect(True, limits)
    b.connect(False, limits)
    for source, destination in ((a, b), (b, a)):
        sdp = source.expect(b"D", 12000)
        candidates = [l for l in sdp.splitlines() if l.startswith(b"a=candidate:")]
        require(candidates, "Empty candidate list")
        if route == "r":
            require(all(b" typ relay" in l for l in candidates), "Non-relay candidate was advertised")
            direct = sdp.replace(b" typ relay", b" typ host", 1)
            require(destination.command(b"D", direct)[0] == b"!", "Relay policy allowed host candidate")
        require(destination.command(b"D", sdp)[0] == b"+", "SDP negotiation failed")
        require(destination.command(b"D", sdp)[0] == b"!", "Duplicate SDP accepted")
    for peer in (a, b):
        peer.expect(b"O", 12000)
        require(peer.stats()["route"] == route, "Unexpected selected ICE candidate pair")
        if peer.previous:
            require(peer.command(b"C", b"stale", peer.previous)[0] == b"X", "Stale send accepted")
            peer.command(b"X", number=peer.previous)


def exchange(a, b):
    times = []
    for i in range(32):
        # Unpredictable binary content including NULs. Check both directions and order.
        data = struct.pack("!I", i) + secrets.token_bytes(508)
        start = time.perf_counter_ns()
        a.send(b"C", data)
        received = b.expect(b"C")
        require(received == data, "Control corruption, duplicate or reordering")
        b.send(b"C", received)
        require(a.expect(b"C") == data, "Control echo mismatch")
        times.append((time.perf_counter_ns() - start) / 1e6)

    for peer, remote in ((a, b), (b, a)):
        for lane, size in ((b"R", 1200), (b"C", 65536)):
            data = secrets.token_bytes(size)
            require(peer.command(lane, data + b"!")[0] == b"L", "Over-limit send accepted")
            require(peer.command(lane, b"")[0] == b"!", "Empty send accepted")
            peer.send(lane, data)
            require(remote.expect(lane) == data, "Boundary-sized packet was not intact")
    for peer in (a, b):
        stats = peer.stats()
        require(stats["sent"] == stats["received"] == EXCHANGE_BYTES, "Application byte totals differ")
        require(not stats["queued"] and peer.poll(25)[0] == b"-", "Unexpected duplicate")
    return {"roundtrips": len(times), "supervisor_rtt_ms_p50": round(sorted(times)[15], 3),
            "supervisor_rtt_ms_p95": round(sorted(times)[30], 3)}


def measure(a, b, entity):
    # Both workers compare sequence + entity. No supervisor IPC inside timed rounds.
    for peer, kind in ((b, b"e"), (a, b"E")):
        peer.write(FRAME.pack(kind, peer.conn, len(entity)) + entity)
    status, generation, buf = a.read(13)
    require((status, generation) == (b"+", a.conn) and b.read() == (b"+", b.conn, b""),
            "In-process echo failed")
    samples = sorted(struct.unpack("!32Q", buf))
    expected = EXCHANGE_BYTES + 33 * (4 + len(entity))
    for peer in (a, b):
        stats = peer.stats()
        require(stats["sent"] == stats["received"] == expected, "Echo byte counts diverged")
    return dict(peer_rtt_us_p50=samples[15], peer_rtt_us_p95=samples[30],
                entity_bytes=len(entity), bytes_per_direction=expected)


def stale(a, b, entity):
    negotiate(a, b, "d")
    require(a.command(b"S", entity)[0] == b"+", "Coalescing failed")
    require(b.command(b"V", struct.pack("!Q", 10)) == (b"+", b.conn, entity), "Wrong live state")
    # Old, duplicate, expired, future, truncated, then a fresh authoritative update.
    for tick, now in ((9, 10), (10, 10), (11, 14), (15, 14), (0, 14)):
        data = struct.pack("!Q", tick) + b"invalid" if tick else b"short"
        a.send(b"R", data)
        require(b.command(b"V", struct.pack("!Q", now)) == (b"-", b.conn, entity),
                "Late or invalid state replaced the last good value")
    a.send(b"R", struct.pack("!Q", 14) + b"next")
    require(b.command(b"V", struct.pack("!Q", 14)) == (b"+", b.conn, b"next"),
            "Fresh state refused after rejected traffic")


def lifecycle(a, b):
    require(a.command(b"A", LIMITS.pack(0, 4))[1] == 0, "Invalid queue capacity accepted")
    b.connect(False)
    require(b.command(b"D", b"x" * 65537)[0] == b"!", "Oversize description accepted")
    b.close()
    require(not b.command(b"B", LIMITS.pack(2048, 4))[1], "Undelivered terminal overwritten")
    b.expect(b"X")
    require(b.poll(10)[0] == b"-", "Multiple terminal events")
    for i in range(6):
        negotiate(a, b, "d")
        require(not a.command(b"A", LIMITS.pack(2048, 4))[1], "Active connection overwritten")
        packet = secrets.token_bytes(64)
        a.send(b"C", packet)
        require(b.expect(b"C") == packet, "Stale delivery after reconnect")
        a.close()
        b.close()
        require(a.poll()[0] in (b"X", b"F") and b.poll()[0] in (b"X", b"F"), "Missing terminal")
        for peer in (a, b):
            require(peer.poll(10)[0] == b"-", "Callback after close")
            require(peer.command(b"C", packet)[0] == b"X", "Send accepted after close")


def pressure(a, b):
    negotiate(a, b, "d", (512, 2))
    require(a.command(b"C", bytes(513))[0] == b"B", "Queue byte bound not enforced")
    require(a.stats()["pressure"] == 1, "Missing send backpressure metric")
    for i in range(8):
        a.send(b"R", bytes([i]) * 220)
    deadline = time.monotonic() + 4
    while b.stats()["received"] < 8 * 220 and time.monotonic() < deadline:
        time.sleep(0.005)
    stats = b.stats()
    require(stats["queued"] == 440 and stats["dropped"] == 6, "Realtime queue not bounded")
    a.send(b"C", b"must deliver")
    deadline = time.monotonic() + 2
    while b.stats()["received"] == stats["received"] and time.monotonic() < deadline:
        time.sleep(0.005)
    require(b.expect(b"C") == b"must deliver", "Realtime backlog blocked reliable control")
    b.expect(b"R")
    before = b.stats()["received"]
    for i in range(3):
        a.send(b"C", bytes([i]) * 100)
    deadline = time.monotonic() + 3
    while b.stats()["received"] < before + 300 and time.monotonic() < deadline:
        time.sleep(0.005)
    stats = b.stats()
    require(stats["received"] == before + 300 and stats["queued"] == 200,
            "Overflow did not preserve exactly the first two reliable messages")
    require(not b.command(b"B", LIMITS.pack(2048, 4))[1], "Pending controls overwritten")
    require(b.expect(b"C") == bytes(100) and b.expect(b"C") == bytes([1]) * 100,
            "Reliable messages lost before overflow")
    require(b"queue" in b.expect(b"F").lower(), "Control overflow must terminate explicitly")
    require(b.poll(10)[0] == b"-", "Repeated overflow notification")


def weak_link(a, b, link):
    link.enable()
    batch = [struct.pack("!I", i) + secrets.token_bytes(896) for i in range(96)]
    for packet in batch:
        a.send(b"C", packet)
        a.send(b"R", packet[:80])
        time.sleep(0.002)
    link.disable()
    received = 0
    realtime = set()
    valid = {msg[:80] for msg in batch}

    def record(body):
        require(body in valid and body not in realtime, "Corrupt or duplicate realtime payload")
        realtime.add(body)
    deadline = time.monotonic() + 12
    while received < len(batch) and time.monotonic() < deadline:
        lane, body = b.poll(300)
        if lane == b"C":
            require(body == batch[received], "Reliable stream diverged during impairment")
            received += 1
        elif lane == b"R":
            record(body)
        else:
            require(lane == b"-", "Peer closed during impairment")
    require(received == len(batch), "Control stream did not recover")
    while True:
        lane, body = b.poll(250)
        if lane == b"-":
            break
        require(lane == b"R", "Late duplicate control or disconnect")
        record(body)
    require(realtime, "No realtime samples received")
    require(not a.stats()["buffered"] and not b.stats()["queued"], "Backlog did not drain")
    metrics = link.stats()
    require(min(metrics[k] for k in ("dropped", "duplicated", "reordered")) > 0,
            "Weak network test did not exercise all injected faults")
    return dict(metrics, reliable=received, realtime=len(realtime))


def run(args):
    env = child_env()
    scenario = args.scenario
    result = {"scenario": scenario, "scope": "loopback"}
    with contextlib.ExitStack() as stack, contextlib.ExitStack() as links:
        if scenario in ("direct", "relay", "stale"):
            entity = Path(args.entity).read_bytes()
            require(b"960000000000000004" in entity and len(entity) <= 1192,
                    "Expected the Physics3DTest dynamic box entity")
        relay = None
        if scenario in ("relay", "cutoff", "impaired", "credentials"):
            env.update(WE_TURN_USER=secrets.token_hex(10), WE_TURN_PASSWORD=secrets.token_hex(24))
            relay = Relay(args.relay, env)
            stack.callback(relay.dispose)
            result["relay_pid"] = relay.proc.pid
            port = relay.start()
            if scenario == "impaired":
                link = links.enter_context(Impairment(port))
                port = link.port
            else:
                env["WE_TURN_HOST"] = RELAY_ADDRESS
            env["WE_TURN_PORT"] = str(port)
            if scenario == "credentials":
                env["WE_TURN_PASSWORD"] = secrets.token_hex(24)
        if scenario == "blocked":
            # Bind and discard all traffic on the only permitted path. No firewall changes.
            sink = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
            sink.bind(("127.0.0.1", 0))
            env.update(WE_TURN_PORT=str(sink.getsockname()[1]), WE_PROBE_SHORT_TIMEOUT="1",
                       WE_TURN_USER=secrets.token_hex(10), WE_TURN_PASSWORD=secrets.token_hex(24))
        a = Peer(args.peer, env)
        stack.callback(a.dispose)
        b = Peer(args.peer, env)
        stack.callback(b.dispose)
        result["pids"] = [a.proc.pid, b.proc.pid]
        if scenario == "blocked":
            a.connect(True)
            a.close()
            a.expect(b"X")
            a.connect(True)
            reason = a.expect(b"F", 5000)
            sink.settimeout(1)
            require(sink.recv(4096) and reason == b"ICE negotiation timed out" and
                    a.stats()["route"] == "?", "Unreachable UDP path did not time out")
            result["error"] = reason.decode("ascii")
        elif scenario == "credentials":
            a.connect(True)
            a.expect(b"F", 20000)
            require(a.stats()["route"] == "?", "Unauthorized connection selected a path")
        elif scenario == "lifecycle":
            lifecycle(a, b)
        elif scenario == "pressure":
            pressure(a, b)
        elif scenario == "stale":
            stale(a, b, entity)
        else:
            negotiate(a, b, "r" if relay else "d")
            result.update(exchange(a, b))
            if scenario in ("direct", "relay"):
                result.update(measure(a, b, entity))
            if scenario == "impaired":
                result["impairment"] = weak_link(a, b, link)
            if scenario == "cutoff":
                result["relay"] = relay.stop()
                relay = None
                # A fresh message generated only after the relay process exited must not arrive.
                for peer in (a, b):
                    status = peer.command(b"C", secrets.token_bytes(64))[0]
                    require(status in (b"+", b"X"), "Unexpected send result after cutoff")
                for peer in (a, b):
                    require(peer.poll(1800)[0] in (b"-", b"F", b"X"), "Traffic bypassed the stopped relay")
                    require(peer.stats()["received"] == EXCHANGE_BYTES, "Data arrived after relay exit")
                result.update(cutoff_blocked=True, cutoff_wait_ms_per_peer=1800)
        result["peers"] = [a.stats(), b.stats()]
        result["processes"] = [a.resources(), b.resources()]
        links.close()  # stop forwarding before either peer's UDP socket disappears
        a.stop()
        b.stop()
        if relay:
            result["relay"] = relay.stop(scenario != "credentials")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("scenario", choices=("direct", "relay", "cutoff", "lifecycle", "pressure",
                                              "impaired", "credentials", "blocked", "stale"))
    parser.add_argument("--entity", type=Path, default=Path(__file__).resolve().parents[2] /
                        "templates/project-example/assets/levels/Physics3DTest/entities/960000000000000004.entity")
    parser.add_argument("--peer", required=True)
    parser.add_argument("--relay", required=True)
    print(json.dumps(run(parser.parse_args()), sort_keys=True))
