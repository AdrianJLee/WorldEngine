"""Black-box tests for WorldOnline. All requests use a private, ephemeral loopback listener."""

from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import os
from pathlib import Path
import queue
import secrets
import subprocess
import sys
import threading
import time
import unittest


SERVICE = Path(__file__).resolve().parents[2] / "Services" / "Online" / "WorldOnline.py"
HOST = "127.0.0.1"
HIDDEN = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def race(*actions):
    gate = threading.Barrier(len(actions), timeout=5)

    def run(action):
        gate.wait()
        return action()

    with ThreadPoolExecutor(max_workers=len(actions)) as pool:
        return list(pool.map(run, actions))


class Service:
    def __init__(self, *options, registration=True):
        self.key = secrets.token_urlsafe(32)
        self.signal = "description-" + secrets.token_urlsafe(16) + "\r\n候选地址"
        self.private = [self.key, self.signal.split("\r")[0]]
        env = os.environ.copy()
        env.pop("WLD_ONLINE_SERVER_KEY", None)
        if registration:
            env["WLD_ONLINE_SERVER_KEY"] = self.key
        self.process = subprocess.Popen(
            [sys.executable, "-I", "-B", str(SERVICE), "--host", HOST, "--port", "0",
             "--stdin-control", *options], env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=HIDDEN)
        ready = queue.Queue()
        threading.Thread(target=lambda: ready.put(self.process.stdout.readline(1024)), daemon=True).start()
        try:
            self.startup = ready.get(timeout=10)
            info = json.loads(self.startup)
            if info["host"] != HOST or info["tls"] or not 1 <= info["port"] <= 65535:
                raise AssertionError("unexpected service listener")
            self.port = info["port"]
        except Exception:
            self.process.kill()
            self.process.communicate(timeout=5)
            raise

    def close(self):
        try:
            out, err = self.process.communicate(b"stop\n", timeout=10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.communicate(timeout=5)
            raise AssertionError("service did not stop cleanly") from None
        if any(value.encode() in self.startup + out + err for value in self.private):
            raise AssertionError("secret or signalling data in service output")
        if self.process.returncode != 0 or err or not json.loads(out)["stopped"]:
            raise AssertionError("unclean service exit or unexpected stderr")

    def request(self, path, raw=None, headers=None):
        # HTTPConnection deliberately bypasses proxy settings and redirect handling.
        client = http.client.HTTPConnection(HOST, self.port, timeout=5)
        try:
            client.request("GET" if raw is None else "POST", path, body=raw,
                           headers=headers if headers is not None else {"Content-Type": "application/json"})
            response = client.getresponse()
            if response.getheader("Cache-Control") != "no-store":
                raise AssertionError("response can be cached")
            data = response.read(65537)
            if len(data) > 65536:
                raise AssertionError("response exceeds default client budget")
            return response.status, json.loads(data)
        finally:
            client.close()

    def call(self, operation, identity=None, *, errors=(), **fields):
        if identity is not None:
            fields["token"] = identity["token"] if isinstance(identity, dict) else identity
        status, result = self.request("/v1/" + operation, json.dumps(fields).encode())
        if status == 200 and result["ok"] is True:
            for source in (result, result.get("match") or {}):
                for key in ("token", "ticket", "invite"):
                    if key in source:
                        self.private.append(source[key])
            return result
        if (status not in (400, 401, 403, 404, 409, 413, 429, 503)
                or result["ok"] is not False or result.get("error") not in errors
                or type(result.get("retryable")) is not bool or not result.get("message")):
            raise AssertionError(f"{operation} failed with HTTP {status} ({result.get('error')})")
        return result

    def deny(self, error, operation, identity=None, **fields):
        if self.call(operation, identity, errors=(error,), **fields)["ok"]:
            raise AssertionError(f"{operation} unexpectedly succeeded, expected {error}")

    def register(self, port, **fields):
        return self.call("RegisterServer", self.key, endpoint=f"{HOST}:{port}", **fields)


class OnlineTests(unittest.TestCase):
    def start(self, *options, **kwargs):
        service = Service(*options, **kwargs)
        self.addCleanup(service.close)
        return service

    def test_protocol_and_credentials(self):
        s = self.start(registration=False)
        self.assertEqual(s.request("/health"), (200, {"ok": True, "version": 1}))
        features = s.call("Capabilities")
        self.assertEqual((features["version"], features["provider"]), (1, "WorldOnline"))
        self.assertTrue({"Guest", "FindMatch", "Signal", "Poll"} <= set(features["capabilities"]))
        self.assertFalse(features["serverRegistration"])
        s.deny("RegistrationDisabled", "RegisterServer", s.key, endpoint=HOST + ":9000")
        s.deny("Unauthorized", "Poll")
        s.deny("Unauthorized", "CreateRoom", secrets.token_urlsafe(32))
        s.deny("UnknownOperation", "BadOperation")
        p = s.call("Guest", name="测试一")
        self.assertEqual(p["name"], "测试一")
        s.deny("InvalidField", "CreateRoom", p, capacity=True)
        s.deny("InvalidField", "CreateRoom", p, capacity=65)
        s.deny("UnknownField", "CreateRoom", p, privte=True)
        s.deny("InvalidLease", "Heartbeat", p)
        for raw in (b'[]', b'{"name":"a","name":"b"}', b'{"name":NaN}', b'{',
                    b'{"name":{}}', b'{"name":"\\ud800"}', b'\xff'):
            self.assertEqual(s.request("/v1/Guest", raw)[0], 400)
        self.assertEqual(s.request("/v1/Guest", b"{}", {"Content-Type": "text/plain"})[0], 415)
        self.assertEqual(s.request("/v1/Guest", b"", {"Content-Type": "application/json",
                                                       "Content-Length": "65537"})[0], 413)
        self.assertIsNone(s.call("Poll", p)["room"])

    def test_invitation_privacy_ready_kick_and_succession(self):
        s = self.start()
        leader, guest, outsider = [s.call("Guest") for _ in range(3)]
        room = s.call("CreateRoom", leader, private=True, version="build42")["room"]
        code = room["code"]
        self.assertEqual(s.call("ListRooms", outsider, search=code)["total"], 0)
        join = {"code": code, "version": "build42"}
        s.deny("InvalidInvite", "JoinRoom", guest, **join)
        invitation = s.call("Invite", leader, playerId=guest["playerId"])["invite"]
        self.assertTrue(s.call("Poll", guest)["invites"][0]["invite"] == invitation)
        s.deny("InvalidInvite", "JoinRoom", outsider, invite=invitation, **join)
        s.call("Invite", guest, invite=invitation, accept=False)
        s.deny("InvalidInvite", "JoinRoom", guest, invite=invitation, **join)
        invitation = s.call("Invite", leader, playerId=guest["playerId"])["invite"]
        s.deny("VersionMismatch", "JoinRoom", guest, code=code, invite=invitation)
        s.call("JoinRoom", guest, invite=invitation, **join)
        s.deny("LeaderOnly", "Kick", guest, playerId=leader["playerId"])
        s.call("SetReady", guest, ready=True)
        self.assertTrue(s.call("Poll", leader)["room"]["members"][1]["ready"])
        s.call("Kick", leader, playerId=guest["playerId"])
        self.assertIsNone(s.call("Poll", guest)["room"])
        s.deny("InvalidInvite", "JoinRoom", guest, invite=invitation, **join)
        new = s.call("Invite", leader, playerId=guest["playerId"])["invite"]
        s.call("JoinRoom", guest, invite=new, **join)
        s.call("Invite", leader, playerId=outsider["playerId"])
        s.call("Leave", leader)
        promoted = s.call("Poll", guest)["room"]
        self.assertEqual(promoted["leaderId"], guest["playerId"])
        self.assertIsNone(promoted["hostId"])
        self.assertFalse(promoted["members"][0]["ready"])
        self.assertFalse(s.call("Poll", outsider)["invites"])
        s.call("Leave", guest)
        s.deny("RoomNotFound", "JoinRoom", outsider, **join)

    def test_last_room_place_and_search(self):
        s = self.start()
        leader = s.call("Guest")
        guests = [s.call("Guest") for _ in range(8)]
        room = s.call("CreateRoom", leader, capacity=2, name="Mountain", mode="duo")["room"]
        self.assertEqual(s.call("ListRooms", guests[0], mode="solo")["total"], 0)
        found = s.call("ListRooms", guests[0], search="OUN", mode="duo")["rooms"]
        self.assertEqual([row["code"] for row in found], [room["code"]])
        self.assertNotIn("members", found[0])
        results = race(*(lambda p=p: s.call("JoinRoom", p, code=room["code"], errors=("RoomFull",))
                         for p in guests))
        self.assertEqual(sum(item["ok"] for item in results), 1)
        winner = guests[next(i for i, item in enumerate(results) if item["ok"])]
        actual = s.call("Poll", leader)["room"]
        self.assertEqual([p["playerId"] for p in actual["members"]], [leader["playerId"], winner["playerId"]])

    def test_signal_scope_backpressure_and_departure(self):
        s = self.start()
        a, b, c = [s.call("Guest") for _ in range(3)]
        code = s.call("CreateRoom", a)["room"]["code"]
        s.call("JoinRoom", b, code=code)
        s.call("CreateRoom", c)
        s.deny("PeerNotAuthorized", "Signal", a, to=c["playerId"], data=s.signal)
        s.deny("PeerNotAuthorized", "Signal", c, to=b["playerId"], data=s.signal)
        s.deny("SignalTooLarge", "Signal", a, to=b["playerId"], data="a" * 16385)
        s.call("Signal", a, to=b["playerId"], data=s.signal)
        received = s.call("Poll", b)["signals"]
        self.assertTrue(received == [{"from": a["playerId"], "data": s.signal}])
        self.assertFalse(s.call("Poll", b)["signals"])
        self.assertFalse(s.call("Poll", c)["signals"])
        for _ in range(2):
            s.call("Signal", b, to=a["playerId"], data="a" * 16000)
        s.deny("MailboxFull", "Signal", b, to=a["playerId"], data="a" * 1000)
        s.call("Signal", a, to=b["playerId"], data=s.signal)
        s.call("Leave", b)
        s.call("JoinRoom", b, code=code)
        self.assertFalse(s.call("Poll", a)["signals"])
        self.assertFalse(s.call("Poll", b)["signals"])

    def test_party_filtering_ready_admission_and_drain(self):
        s = self.start()
        a, b, c = [s.call("Guest") for _ in range(3)]
        profile = {"version": "v2", "region": "east", "mode": "duo"}
        code = s.call("CreateRoom", a, **profile)["room"]["code"]
        s.call("JoinRoom", b, code=code, version="v2")
        s.deny("NotReady", "FindMatch", a)
        for p in (a, b):
            s.call("SetReady", p, ready=True)
        s.deny("LeaderOnly", "FindMatch", b)
        s.deny("PlaylistMismatch", "FindMatch", a, mode="other")
        self.assertEqual(s.call("FindMatch", a, capacity=3)["state"], "queued")
        s.deny("MatchInProgress", "JoinRoom", c, code=code, version="v2")
        s.deny("MatchInProgress", "SetReady", b, ready=False)
        s.deny("Unauthorized", "RegisterServer", a, endpoint=HOST + ":9001")
        s.deny("InvalidEndpoint", "RegisterServer", s.key, endpoint="file:///invalid")
        for i, key in enumerate(profile):
            s.register(9001 + i, **{**profile, key: "other"})
        other = s.register(9004, capacity=2, **profile)
        node = s.register(9005, capacity=3, ready=False, **profile)
        s.deny("EndpointInUse", "RegisterServer", s.key, endpoint=HOST + ":9005")
        self.assertEqual(s.call("Poll", b)["state"], "queued")
        self.assertEqual(s.call("Heartbeat", node, ready=True)["reserved"], 2)
        slot_a, slot_b = [s.call("Poll", p)["match"] for p in (a, b)]
        self.assertEqual(slot_a["serverId"], node["serverId"])
        self.assertEqual(slot_b["endpoint"], HOST + ":9005")
        self.assertTrue(slot_a["ticket"] != slot_b["ticket"])
        self.assertTrue(s.call("FindMatch", a, capacity=3)["match"]["ticket"] == slot_a["ticket"])
        s.deny("InvalidTicket", "Admit", other, ticket=slot_a["ticket"])
        s.deny("InvalidTicket", "Admit", node, ticket=slot_a["ticket"], playerId=b["playerId"])
        s.deny("InvalidLease", "Admit", a, ticket=slot_a["ticket"])
        self.assertEqual(s.call("Admit", node, ticket=slot_a["ticket"])["playerId"], a["playerId"])
        s.deny("InvalidTicket", "Admit", node, ticket=slot_a["ticket"])
        s.deny("AlreadyAdmitted", "Cancel", a)
        state = s.call("Drain", node)
        self.assertEqual((state["draining"], state["ready"], state["reserved"], state["admitted"]),
                         (True, False, 0, 1))
        s.deny("InvalidTicket", "Admit", node, ticket=slot_b["ticket"])
        s.deny("Draining", "Heartbeat", node, ready=True)
        self.assertEqual(s.call("Poll", b)["state"], "expired")
        self.assertEqual(s.call("Poll", a)["state"], "admitted")
        s.call("Leave", a)
        self.assertEqual(s.call("Heartbeat", node)["admitted"], 0)
        self.assertEqual(s.call("FindMatch", c, capacity=3, **profile)["state"], "queued")
        self.assertEqual(s.call("Cancel", c)["state"], "idle")

    def test_last_server_seat_and_one_use_ticket(self):
        s = self.start()
        node = s.register(9100, capacity=1)
        guests = [s.call("Guest") for _ in range(8)]
        outcomes = race(*(lambda p=p: s.call("FindMatch", p) for p in guests))
        self.assertEqual(sum(item["state"] == "queued" for item in outcomes), 7)
        winner = next(item for item in outcomes if item["state"] == "reserved")
        ticket = winner["match"]["ticket"]
        attempts = race(*(lambda: s.call("Admit", node, ticket=ticket, errors=("InvalidTicket",))
                          for _ in range(6)))
        self.assertEqual(sum(item["ok"] for item in attempts), 1)
        admitted = next(item for item in attempts if item["ok"])
        self.assertEqual(admitted["playerId"], winner["playerId"])
        p = next(p for p in guests if p["playerId"] == winner["playerId"])
        self.assertNotIn("ticket", s.call("Poll", p)["match"])
        s.call("Leave", p)
        occupancy = s.call("Heartbeat", node)
        self.assertEqual((occupancy["reserved"], occupancy["admitted"]), (1, 0))
        self.assertEqual(sum(s.call("Poll", guest)["state"] == "reserved" for guest in guests), 1)

    def test_cancel_racing_allocation_and_admission(self):
        s = self.start()
        player = s.call("Guest")
        node = s.register(9200, ready=False, capacity=1)
        for _ in range(4):
            self.assertEqual(s.call("FindMatch", player)["state"], "queued")
            race(lambda: s.call("Cancel", player), lambda: s.call("Heartbeat", node, ready=True))
            self.assertEqual(s.call("Poll", player)["state"], "idle")
            self.assertEqual(s.call("Heartbeat", node)["reserved"], 0)
            ticket = s.call("FindMatch", player)["match"]["ticket"]
            cancel, admit = race(
                lambda: s.call("Cancel", player, errors=("AlreadyAdmitted",)),
                lambda: s.call("Admit", node, ticket=ticket, errors=("InvalidTicket",)))
            self.assertNotEqual(cancel["ok"], admit["ok"])
            expected = "admitted" if admit["ok"] else "idle"
            self.assertEqual(s.call("Poll", player)["state"], expected)
            s.call("Leave", player)
            state = s.call("Heartbeat", node, ready=False)
            self.assertEqual((state["reserved"], state["admitted"]), (0, 0))

    def test_mail_queue_and_reservation_expiry(self):
        s = self.start("--invite-ttl", "1", "--signal-ttl", "1",
                       "--queue-ttl", "1", "--ticket-ttl", "1")
        a, b, c, d, e = [s.call("Guest") for _ in range(5)]
        code = s.call("CreateRoom", a, private=True)["room"]["code"]
        offer = s.call("Invite", a, playerId=b["playerId"])
        s.call("JoinRoom", b, code=code, invite=offer["invite"])
        offer = s.call("Invite", a, playerId=c["playerId"])
        s.call("Signal", a, to=b["playerId"], data=s.signal)
        node = s.register(9300, capacity=1)
        ticket = s.call("FindMatch", d)["match"]["ticket"]
        self.assertEqual(s.call("FindMatch", e, region="other")["state"], "queued")
        time.sleep(1.15)
        s.deny("InvalidInvite", "JoinRoom", c, code=code, invite=offer["invite"])
        self.assertFalse(s.call("Poll", c)["invites"])
        self.assertFalse(s.call("Poll", b)["signals"])
        s.deny("InvalidTicket", "Admit", node, ticket=ticket)
        self.assertEqual(s.call("Heartbeat", node)["reserved"], 0)
        for p in (d, e):
            self.assertEqual(s.call("Poll", p)["state"], "expired")
        self.assertEqual(s.call("FindMatch", e)["state"], "reserved")

    def test_lost_server_releases_clients_and_allows_reregistration(self):
        s = self.start("--lease-ttl", "1")
        node = s.register(9400)
        a, b = s.call("Guest"), s.call("Guest")
        s.call("Admit", node, ticket=s.call("FindMatch", a)["match"]["ticket"])
        ticket = s.call("FindMatch", b)["match"]["ticket"]
        time.sleep(1.15)
        s.deny("InvalidLease", "Heartbeat", node)
        s.deny("InvalidLease", "Admit", node, ticket=ticket)
        for p in (a, b):
            self.assertEqual(s.call("Poll", p)["state"], "expired")
            self.assertEqual(s.call("FindMatch", p)["state"], "queued")
        replacement = s.register(9400)
        self.assertNotEqual(node["serverId"], replacement["serverId"])
        self.assertEqual(replacement["reserved"], 2)
        s.deny("InvalidTicket", "Admit", replacement, ticket=ticket)
        self.assertEqual(s.call("Poll", b)["match"]["serverId"], replacement["serverId"])

    def test_only_an_empty_drained_lease_can_release_its_endpoint(self):
        s = self.start()
        self.assertIn("UnregisterServer", s.call("Capabilities")["capabilities"])
        player, waiting = s.call("Guest"), s.call("Guest")
        endpoint = HOST + ":9401"
        node = s.register(9401, roster="")
        s.deny("InvalidLease", "UnregisterServer", player)
        s.deny("InvalidLease", "UnregisterServer", s.key)
        s.deny("NotDraining", "UnregisterServer", node)
        ticket = s.call("FindMatch", player)["match"]["ticket"]
        s.call("Admit", node, ticket=ticket)
        revoked = s.call("FindMatch", waiting)["match"]["ticket"]
        state = s.call("Drain", node, roster=player["playerId"], revision=1)
        self.assertEqual((state["admitted"], state["reserved"]), (1, 0))
        s.deny("ServerOccupied", "UnregisterServer", node)
        s.deny("UnknownField", "UnregisterServer", node, roster="", revision=2)
        s.deny("StaleRoster", "Drain", node, roster="", revision=1)
        self.assertEqual(s.call("Poll", player)["state"], "admitted")
        self.assertEqual(s.call("Poll", waiting)["state"], "expired")
        # A player leaving the lobby cannot free a game-side reconnect slot.
        s.call("Leave", player)
        s.deny("ServerOccupied", "UnregisterServer", node)
        s.deny("EndpointInUse", "RegisterServer", s.key, endpoint=endpoint)
        self.assertEqual(s.call("FindMatch", waiting)["state"], "queued")
        self.assertEqual(s.call("Drain", node, roster="", revision=2)["admitted"], 0)
        releases = race(*(lambda: s.call("UnregisterServer", node, errors=("InvalidLease",))
                          for _ in range(2)))
        self.assertEqual([r["serverId"] for r in releases if r.get("unregistered")], [node["serverId"]])
        replacement = s.register(9401, roster="")
        self.assertNotEqual(node["serverId"], replacement["serverId"])
        s.deny("InvalidLease", "UnregisterServer", node)
        s.deny("InvalidLease", "Drain", node, roster="", revision=3)
        s.deny("InvalidLease", "Heartbeat", node, ready=True)
        s.deny("InvalidTicket", "Admit", replacement, ticket=revoked)
        match = s.call("Poll", waiting)["match"]
        self.assertEqual((match["serverId"], match["endpoint"]), (replacement["serverId"], endpoint))
        self.assertEqual(s.call("Admit", replacement, ticket=match["ticket"])["playerId"], waiting["playerId"])

    def test_unregister_preserves_untracked_admissions_and_recovered_rosters(self):
        s = self.start()
        guest = s.call("Guest")
        node = s.register(9402)
        s.call("Admit", node, ticket=s.call("FindMatch", guest)["match"]["ticket"])
        s.call("Drain", node)
        s.deny("ServerOccupied", "UnregisterServer", node)
        s.call("Leave", guest)
        self.assertTrue(s.call("UnregisterServer", node)["unregistered"])
        # A re-registering game can have a nonempty roster and no local tickets.
        recovered = s.register(9402, roster=guest["playerId"], ready=False)
        s.deny("NotDraining", "UnregisterServer", recovered)
        s.call("Drain", recovered)
        s.deny("ServerOccupied", "UnregisterServer", recovered)
        self.assertEqual(s.call("Drain", recovered, roster="", revision=1)["admitted"], 0)
        self.assertTrue(s.call("UnregisterServer", recovered)["unregistered"])

    def test_expired_identity_reclaims_room_and_seat(self):
        s = self.start("--token-ttl", "1")
        a, b = s.call("Guest"), s.call("Guest")
        code = s.call("CreateRoom", a)["room"]["code"]
        node = s.register(9500, capacity=1)
        ticket = s.call("FindMatch", b)["match"]["ticket"]
        time.sleep(1.15)
        s.deny("Unauthorized", "Poll", a)
        s.deny("Unauthorized", "Leave", b)
        s.deny("InvalidTicket", "Admit", node, ticket=ticket)
        self.assertEqual(s.call("Heartbeat", node)["reserved"], 0)
        replacement = s.call("Guest")
        s.deny("RoomNotFound", "JoinRoom", replacement, code=code)
        self.assertEqual(s.call("FindMatch", replacement)["state"], "reserved")


if __name__ == "__main__":
    unittest.main(verbosity=2)
