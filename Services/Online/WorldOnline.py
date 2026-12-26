"""WorldOnline v1. Single-process, ephemeral control plane for WorldEngine."""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import math
import os
import re
import secrets
import signal
import socket
import socketserver
import ssl
import sys
import threading
import time


MAX_PLAYERS = 2048
MAX_ROOMS = 512
MAX_SERVERS = 128
MAX_MEMBERS = 64
MAX_BODY = 65536
MAX_CONNECTIONS = 32
MAX_SIGNALS = 32
MAX_MAIL_BYTES = 32768
MAX_INVITES = 16
PAGE_SIZE = 32

# All v1 requests are flat JSON objects. Refuse mistyped options rather than
# silently making, for example, a private room public.
PLAYLIST = {"version", "region", "mode"}
FIELDS = {
    "Capabilities": set(),
    "Guest": {"name"},
    "CreateRoom": PLAYLIST | {"capacity", "name", "private"},
    "JoinRoom": {"code", "version", "invite"},
    "ListRooms": PLAYLIST | {"search", "offset"},
    "Invite": {"playerId", "invite", "accept"},
    "SetReady": {"ready"},
    "Kick": {"playerId"},
    "Leave": set(),
    "FindMatch": PLAYLIST | {"capacity"},
    "Cancel": set(),
    "Poll": {"pollNonce"},
    "RegisterServer": PLAYLIST | {"endpoint", "capacity", "ready", "roster"},
    "Heartbeat": {"ready", "roster", "revision"},
    "Drain": {"roster", "revision"},
    "UnregisterServer": set(),
    "Admit": {"ticket", "playerId"},
    "Signal": {"to", "data"},
}


class Rejected(Exception):
    def __init__(self, error, status=400, retry=False):
        super().__init__(error)
        self.status = status
        self.body = {"ok": False, "error": error, "retryable": retry,
                     "message": "WorldOnline." + error}


def encode(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":")).encode("utf-8")


def text(body, key, default=None, maximum=64):
    value = body.get(key, default)
    if (not isinstance(value, str) or not value.strip() or not value.isprintable()
            or len(value.encode("utf-8")) > maximum):
        raise Rejected("InvalidField")
    return value


def number(body, key, default, low=1, high=MAX_MEMBERS):
    value = body.get(key, default)
    if type(value) is not int or not low <= value <= high:
        raise Rejected("InvalidField")
    return value


def flag(body, key, default=None):
    value = body.get(key, default)
    if type(value) is not bool:
        raise Rejected("InvalidField")
    return value


def endpoint(body):
    # Validate syntax only. Registration must never initiate an outbound request.
    value = text(body, "endpoint", maximum=260)
    host, sep, port = value.rpartition(":")
    if not sep or not re.fullmatch(r"[0-9]{1,5}", port) or not 1 <= int(port) <= 65535:
        raise Rejected("InvalidEndpoint")
    if host.startswith("[") and host.endswith("]") and "%" not in host:
        try:
            ipaddress.IPv6Address(host[1:-1])
        except ValueError:
            raise Rejected("InvalidEndpoint") from None
    elif len(host) > 253 or any(not re.fullmatch(
            r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?", part)
            for part in host.split(".")):
        raise Rejected("InvalidEndpoint")
    return value


def playlist(body, defaults=None):
    defaults = defaults or {"version": "1", "region": "local", "mode": "default"}
    return {key: text(body, key, defaults[key], 32) for key in ("version", "region", "mode")}


def roster(body, capacity):
    # The protocol is flat. A player ID is exactly 12 bytes of lower-case hex.
    value = body["roster"]
    if type(value) is not str or len(value) > capacity * 25:
        raise Rejected("InvalidRoster")
    ids = value.split(",") if value else []
    if (len(ids) > capacity or len(set(ids)) != len(ids)
            or any(not re.fullmatch("[0-9a-f]{24}", pid) for pid in ids)):
        raise Rejected("InvalidRoster")
    return set(ids)


@dataclass
class Server:
    server_id: str
    endpoint: str
    playlist: dict
    capacity: int
    ready: bool
    deadline: float
    draining: bool = False
    # A nonempty ticket holds exactly one place. None means already admitted.
    seats: dict[str, str | None] = field(default_factory=dict)
    # A game may outlive a guest token or even a lobby process. Keep those
    # occupants in the capacity calculation without granting them new tokens.
    roster: set[str] | None = None
    revision: int = 0

    def occupied(self):
        return len(self.seats) if self.roster is None else len(self.roster | self.seats.keys())

    def summary(self, now):
        reserved = sum(ticket is not None for ticket in self.seats.values())
        return {"serverId": self.server_id, "capacity": self.capacity,
                "reserved": reserved, "admitted": self.occupied() - reserved,
                "ready": self.ready, "draining": self.draining,
                "expiresIn": math.ceil(self.deadline - now)}


@dataclass
class Party:
    members: tuple[str, ...]
    playlist: dict
    minimum: int
    deadline: float
    server: Server | None = None


@dataclass
class Invitation:
    code: str
    sender: str
    secret: str
    deadline: float


@dataclass
class Message:
    sender: str
    data: str
    size: int
    deadline: float


@dataclass
class Player:
    player_id: str
    token: str
    name: str
    deadline: float
    room: Room | None = None
    ready: bool = False
    party: Party | None = None
    expired: bool = False
    invites: dict[str, Invitation] = field(default_factory=dict)
    messages: list[Message] = field(default_factory=list)


@dataclass
class Room:
    code: str
    name: str
    playlist: dict
    capacity: int
    private: bool
    members: dict[str, Player]
    host: str | None

    @property
    def leader(self):
        return next(iter(self.members))

    def require_leader(self, player):
        if player.player_id != self.leader:
            raise Rejected("LeaderOnly", 403)

    def require_idle(self):
        if any(member.party for member in self.members.values()):
            raise Rejected("MatchInProgress", 409)

    def summary(self):
        return {"code": self.code, "name": self.name, **self.playlist,
                "capacity": self.capacity, "count": len(self.members)}

    def snapshot(self):
        return {**self.summary(), "private": self.private, "leaderId": self.leader,
                "hostId": self.host, "members": [
                    {"playerId": p.player_id, "name": p.name, "ready": p.ready}
                    for p in self.members.values()]}


class Lobby:
    """The lock covers all state transitions, never socket I/O or TLS."""

    def __init__(self, options, registration_key):
        self.options = options
        self.registration_key = registration_key
        # Generated once for this in-memory authority, never persisted or used
        # as a credential. The authenticated endpoint identifies the service.
        self.instance_id = secrets.token_hex(16)
        self.lock = threading.Lock()
        self.players: dict[str, Player] = {}
        self.tokens: dict[str, Player] = {}
        self.rooms: dict[str, Room] = {}
        self.servers: dict[str, Server] = {}
        self.queue: dict[str, Party] = {}
        self.next_expiry = math.inf

    def deadline(self, now, ttl):
        due = now + ttl
        self.next_expiry = min(self.next_expiry, due)
        return due

    def allocate(self, now):
        # FIFO among compatible parties. Do not split a party or block another
        # playlist when a larger group is waiting for more capacity.
        if not self.queue:
            return
        playing = {pid for server in self.servers.values() for pid in server.roster or ()}
        for leader, party in list(self.queue.items()):
            if not playing.isdisjoint(party.members):
                continue
            for server in self.servers.values():
                if (not server.ready or server.draining or server.playlist != party.playlist
                        or server.capacity < party.minimum
                        or server.capacity - server.occupied() < len(party.members)):
                    continue
                party.server = server
                party.deadline = self.deadline(now, self.options.ticket_ttl)
                for pid in party.members:
                    server.seats[pid] = secrets.token_urlsafe(32)
                del self.queue[leader]
                break

    def release_pending(self, party, expired):
        # Never roll back a successful admission if a teammate times out.
        if not party.server:
            self.queue.pop(party.members[0], None)
        for pid in party.members:
            member = self.players.get(pid)
            if not member or member.party is not party:
                continue
            if party.server:
                if party.server.seats[pid] is None:
                    continue
                del party.server.seats[pid]
            member.party = None
            member.expired = expired

    def retire(self, server, dead=False):
        for pid, ticket in list(server.seats.items()):
            if dead or ticket is not None:
                player = self.players[pid]
                player.party = None
                player.expired = True
                del server.seats[pid]

    def detach(self, player):
        pid = player.player_id
        party = player.party
        if party:
            if party.server and party.server.seats[pid] is None:
                del party.server.seats[pid]
                player.party = None
            else:
                self.release_pending(party, expired=False)
        player.expired = player.ready = False
        player.messages.clear()
        room = player.room
        if not room:
            return
        if room.leader == pid:
            # Invitations are grants by this leader, even if the room survives.
            for guest in self.players.values():
                guest.invites.pop(room.code, None)
        if room.host == pid:
            room.host = None
        del room.members[pid]
        player.room = None
        for member in room.members.values():
            member.messages = [m for m in member.messages if m.sender != pid]
        if not room.members:
            del self.rooms[room.code]

    def reap(self, now):
        if now < self.next_expiry:
            return
        self.next_expiry = math.inf
        for token, server in list(self.servers.items()):
            if server.deadline <= now:
                self.retire(server, dead=True)
                del self.servers[token]
            else:
                self.next_expiry = min(self.next_expiry, server.deadline)
        for pid, player in list(self.players.items()):
            if player.deadline <= now:
                self.detach(player)
                del self.tokens[player.token]
                del self.players[pid]
                continue
            self.next_expiry = min(self.next_expiry, player.deadline)
            party = player.party
            if party and (not party.server or party.server.seats[pid] is not None):
                if party.deadline <= now:
                    self.release_pending(party, expired=True)
                else:
                    self.next_expiry = min(self.next_expiry, party.deadline)
            for code, invitation in list(player.invites.items()):
                if invitation.deadline <= now:
                    del player.invites[code]
                else:
                    self.next_expiry = min(self.next_expiry, invitation.deadline)
            if player.messages:
                player.messages = [m for m in player.messages if m.deadline > now]
                if player.messages:
                    self.next_expiry = min(self.next_expiry, player.messages[0].deadline)
        self.allocate(now)

    def tick(self):
        with self.lock:
            self.reap(time.monotonic())

    def execute(self, operation, body):
        with self.lock:
            now = time.monotonic()
            self.reap(now)
            if body.keys() - FIELDS[operation] - {"token"}:
                raise Rejected("UnknownField")
            if operation == "Capabilities":
                return {"version": 1, "provider": "WorldOnline",
                        "capabilities": list(FIELDS), "serverRegistration": bool(self.registration_key)}
            if operation == "Guest":
                if len(self.players) >= MAX_PLAYERS:
                    raise Rejected("ServiceFull", 503, True)
                pid = secrets.token_hex(12)
                player = Player(pid, secrets.token_urlsafe(32), text(body, "name", "Guest"),
                                self.deadline(now, self.options.token_ttl))
                self.players[pid] = self.tokens[player.token] = player
                return {"playerId": pid, "token": player.token,
                        "name": player.name, "expiresIn": self.options.token_ttl}
            poll = {}
            if operation == "Poll":
                poll["instanceId"] = self.instance_id
                if "pollNonce" in body:
                    nonce = body["pollNonce"]
                    if not isinstance(nonce, str) or not re.fullmatch(r"[0-9a-f]{32}", nonce):
                        raise Rejected("InvalidField")
                    poll["pollNonce"] = nonce
            token = body.get("token")
            if not isinstance(token, str) or not token or len(token) > 256:
                raise Rejected("Unauthorized", 401)
            if operation == "RegisterServer":
                return self.register(body, token, now)
            if operation in ("Heartbeat", "Drain", "UnregisterServer", "Admit"):
                server = self.servers.get(token)
                if not server:
                    raise Rejected("InvalidLease", 401)
                if operation == "UnregisterServer":
                    # The lease identifies exactly one generation of this endpoint.
                    # Never let a release request supply its own occupancy snapshot.
                    if not server.draining:
                        raise Rejected("NotDraining", 409)
                    if server.occupied():
                        raise Rejected("ServerOccupied", 409, True)
                    del self.servers[token]
                    return {"serverId": server.server_id, "unregistered": True}
                return self.server_operation(operation, body, server, now)
            player = self.tokens.get(token)
            if not player:
                error = Rejected("Unauthorized", 401)
                error.body.update(poll)
                raise error
            if operation == "Poll":
                if player.room and len(player.room.members) == 2:
                    expiry = min(member.deadline for member in player.room.members.values())
                    poll["pairExpiresInMs"] = math.floor((expiry - now) * 1000)
                return {**self.match_operation(operation, body, player, now), **poll}
            if operation in ("FindMatch", "Cancel"):
                return self.match_operation(operation, body, player, now)
            return self.room_operation(operation, body, player, now)

    def register(self, body, token, now):
        if not self.registration_key:
            raise Rejected("RegistrationDisabled", 503)
        if not secrets.compare_digest(token.encode("utf-8"), self.registration_key):
            raise Rejected("Unauthorized", 401)
        address = endpoint(body)
        if any(s.endpoint.casefold() == address.casefold() for s in self.servers.values()):
            raise Rejected("EndpointInUse", 409, True)
        if len(self.servers) >= MAX_SERVERS:
            raise Rejected("ServiceFull", 503, True)
        server = Server(secrets.token_hex(12), address, playlist(body),
                        number(body, "capacity", 4), flag(body, "ready", True),
                        self.deadline(now, self.options.lease_ttl))
        if "roster" in body:
            server.roster = roster(body, server.capacity)
        lease = secrets.token_urlsafe(32)
        self.servers[lease] = server
        self.allocate(now)
        return {**server.summary(now), "token": lease}

    def server_operation(self, operation, body, server, now):
        if operation == "Admit":
            ticket = text(body, "ticket", maximum=128).encode("utf-8")
            for pid, pending in server.seats.items():
                if pending and secrets.compare_digest(pending.encode("ascii"), ticket):
                    if "playerId" in body and body["playerId"] != pid:
                        break
                    server.seats[pid] = None
                    if server.roster is not None:
                        server.roster.add(pid)
                    return {"serverId": server.server_id, "playerId": pid}
            raise Rejected("InvalidTicket", 403)
        ready = False if operation == "Drain" else flag(body, "ready", server.ready)
        if ready and server.draining:
            raise Rejected("Draining", 409)
        if "roster" in body or "revision" in body:
            if server.roster is None or "roster" not in body:
                raise Rejected("InvalidRoster")
            updated = roster(body, server.capacity)
            revision = number(body, "revision", None, high=4294967295)
            if revision <= server.revision:
                raise Rejected("StaleRoster", 409)
            # Only Admit can add an identity during a lease. A delayed snapshot
            # must never revoke a newer admission or resurrect a released seat.
            if not updated.issubset(server.roster):
                raise Rejected("InvalidRoster")
            for pid in server.roster - updated:
                if pid in server.seats:
                    del server.seats[pid]
                    self.players[pid].party = None
                    self.players[pid].expired = False
            server.roster = updated
            server.revision = revision
        server.draining |= operation == "Drain"
        server.ready = ready
        if not server.ready:
            self.retire(server)
        server.deadline = self.deadline(now, self.options.lease_ttl)
        self.allocate(now)
        return server.summary(now)

    def match_operation(self, operation, body, player, now):
        room = player.room
        pid = player.player_id
        if operation != "Poll" and room:
            room.require_leader(player)
        if operation == "FindMatch":
            selected = playlist(body, room.playlist if room else None)
            if room and room.playlist != selected:
                raise Rejected("PlaylistMismatch", 409)
            members = tuple(room.members) if room else (pid,)
            minimum = number(body, "capacity", len(members), low=len(members))
            if player.party:
                if (player.party.members != members or player.party.playlist != selected
                        or player.party.minimum != minimum):
                    raise Rejected("MatchInProgress", 409)
                # A retry after loss of an HTTP response must not replace a ticket.
            else:
                if room:
                    room.require_idle()
                    if not all(member.ready for member in room.members.values()):
                        raise Rejected("NotReady", 409, True)
                party = Party(members, selected, minimum, self.deadline(now, self.options.queue_ttl))
                self.queue[pid] = party
                for member_id in members:
                    self.players[member_id].party = party
                    self.players[member_id].expired = False
                self.allocate(now)
        elif operation == "Cancel":
            party = player.party
            if party:
                if party.server and any(
                        member_id in party.server.seats and party.server.seats[member_id] is None
                        for member_id in party.members):
                    raise Rejected("AlreadyAdmitted", 409)
                self.release_pending(party, expired=False)
                self.allocate(now)
            player.expired = False

        state = "expired" if player.expired else "idle"
        match = None
        party = player.party
        if party:
            state = "queued"
            if party.server:
                server = party.server
                match = {"serverId": server.server_id, "endpoint": server.endpoint}
                ticket = server.seats[pid]
                if ticket:
                    state = "reserved"
                    match.update(ticket=ticket, expiresIn=math.ceil(party.deadline - now))
                else:
                    state = "admitted"
        messages = []
        if operation == "Poll":
            messages = [{"from": m.sender, "data": m.data} for m in player.messages]
            player.messages.clear()
        return {"playerId": pid, "room": room.snapshot() if room else None,
                "state": state, "match": match, "signals": messages, "invites": [
                    {"invite": offer.secret, "code": offer.code, "from": offer.sender,
                     "expiresIn": math.ceil(offer.deadline - now)} for offer in player.invites.values()]}

    def room_operation(self, operation, body, player, now):
        room = player.room
        pid = player.player_id
        if operation == "ListRooms":
            filters = {key: text(body, key, maximum=32) for key in PLAYLIST if key in body}
            query = text(body, "search").casefold() if "search" in body else ""
            offset = number(body, "offset", 0, 0, MAX_ROOMS)
            visible = [item for item in self.rooms.values() if not item.private
                       and (query in item.name.casefold() or query in item.code.casefold())
                       and all(item.playlist[key] == value for key, value in filters.items())]
            return {"total": len(visible),
                    "rooms": [item.summary() for item in visible[offset:offset + PAGE_SIZE]]}
        if operation == "Leave":
            self.detach(player)
            self.allocate(now)
            return {"room": None, "state": "idle"}
        if operation == "Invite" and "accept" in body:
            if flag(body, "accept") or "playerId" in body:
                raise Rejected("InvalidField")
            secret = text(body, "invite")
            for code, invitation in player.invites.items():
                if invitation.secret == secret:
                    del player.invites[code]
                    return {"code": code, "accepted": False}
            raise Rejected("InvalidInvite", 403)
        if operation in ("CreateRoom", "JoinRoom"):
            if player.party or room:
                raise Rejected("AlreadyGrouped", 409)
            if operation == "CreateRoom":
                if len(self.rooms) >= MAX_ROOMS:
                    raise Rejected("ServiceFull", 503, True)
                while True:
                    code = "".join(secrets.choice("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") for _ in range(8))
                    if code not in self.rooms:
                        break
                room = Room(code, text(body, "name", player.name), playlist(body),
                            number(body, "capacity", 4), flag(body, "private", False), {}, pid)
                self.rooms[code] = room
            else:
                code = text(body, "code", maximum=8).upper()
                room = self.rooms.get(code)
                if not room:
                    raise Rejected("RoomNotFound", 404)
                if room.private or "invite" in body:
                    invitation = player.invites.get(code)
                    if not invitation or body.get("invite") != invitation.secret:
                        raise Rejected("InvalidInvite", 403)
                if text(body, "version", "1", 32) != room.playlist["version"]:
                    raise Rejected("VersionMismatch", 409)
                if len(room.members) >= room.capacity:
                    raise Rejected("RoomFull", 409, True)
                room.require_idle()
            room.members[pid] = player
            player.room = room
            player.ready = player.expired = False
            player.invites.pop(room.code, None)
            return {"room": room.snapshot()}
        if not room:
            raise Rejected("NotInRoom", 409)
        if operation == "Signal":
            target = room.members.get(text(body, "to"))
            if not target or target is player:
                raise Rejected("PeerNotAuthorized", 403)
            data = body.get("data")
            if not isinstance(data, str) or not data or "\0" in data:
                raise Rejected("InvalidField")
            size = len(encode(data))
            if size > 16384:
                raise Rejected("SignalTooLarge", 413)
            if (len(target.messages) >= MAX_SIGNALS or
                    sum(message.size for message in target.messages) + size > MAX_MAIL_BYTES):
                raise Rejected("MailboxFull", 429, True)
            target.messages.append(Message(pid, data, size, self.deadline(now, self.options.signal_ttl)))
            return {"sent": True}
        room.require_idle()
        if operation == "SetReady":
            player.ready = flag(body, "ready")
        elif operation == "Kick":
            room.require_leader(player)
            target = room.members.get(text(body, "playerId"))
            if not target or target is player:
                raise Rejected("InvalidMember", 409)
            self.detach(target)
        elif operation == "Invite":
            room.require_leader(player)
            if "invite" in body:
                raise Rejected("InvalidField")
            target = self.players.get(text(body, "playerId"))
            if not target or target.room is room:
                raise Rejected("InvalidMember", 409)
            if room.code not in target.invites and len(target.invites) >= MAX_INVITES:
                raise Rejected("MailboxFull", 429, True)
            invitation = Invitation(room.code, pid, secrets.token_urlsafe(24),
                                    self.deadline(now, self.options.invite_ttl))
            target.invites[room.code] = invitation
            return {"code": room.code, "invite": invitation.secret, "expiresIn": self.options.invite_ttl}
        else:
            raise Rejected("UnknownOperation", 404)
        return {"room": room.snapshot()}


def unique_fields(pairs):
    body = dict(pairs)
    if len(body) != len(pairs):
        raise Rejected("InvalidJson")
    return body


def invalid_number(_):
    raise Rejected("InvalidJson")


def integer(value):
    if len(value) > 10:
        raise Rejected("InvalidJson")
    return int(value)


class Handler(BaseHTTPRequestHandler):
    # One bounded request per connection. Never log a URL, header, body or error
    # thrown by the HTTP parser: even malformed requests can contain credentials.
    def log_message(self, *args):
        pass

    def reply(self, status, body):
        content = encode(body)
        self.close_connection = True
        self.send_response_only(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(content)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        if getattr(self, "command", None) != "HEAD":
            self.wfile.write(content)
        self.server.record(status)

    def send_error(self, code, message=None, explain=None):
        self.reply(code, Rejected("InvalidRequest", code).body)

    def do_GET(self):
        if self.path == "/health":
            self.reply(200, {"ok": True, "version": 1})
        else:
            self.reply(404, Rejected("NotFound", 404).body)

    def read_body(self):
        if "Transfer-Encoding" in self.headers or "Content-Encoding" in self.headers:
            raise Rejected("UnsupportedEncoding", 415)
        if self.headers.get_content_type() != "application/json":
            raise Rejected("ExpectedJson", 415)
        lengths = self.headers.get_all("Content-Length", [])
        if not lengths:
            raise Rejected("LengthRequired", 411)
        if len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,10}", lengths[0]):
            raise Rejected("InvalidLength")
        length = int(lengths[0])
        if length > MAX_BODY:
            raise Rejected("RequestTooLarge", 413)
        raw = self.rfile.read(length)
        if len(raw) != length:
            raise Rejected("IncompleteBody")
        try:
            body = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_fields,
                              parse_constant=invalid_number, parse_float=invalid_number,
                              parse_int=integer)
            if type(body) is not dict or any(type(v) not in (str, int, bool) for v in body.values()):
                raise Rejected("InvalidJson")
            # Reject lone escaped surrogates before any transition can commit.
            encode(body)
            return body
        except (ValueError, RecursionError):
            raise Rejected("InvalidJson") from None

    def do_POST(self):
        try:
            operation = self.path.removeprefix("/v1/")
            if self.path == operation or operation not in FIELDS:
                raise Rejected("UnknownOperation", 404)
            result = self.server.lobby.execute(operation, self.read_body())
        except Rejected as error:
            self.reply(error.status, error.body)
        except OSError:
            self.reply(408, Rejected("RequestTimeout", 408, True).body)
        except Exception:
            self.reply(500, Rejected("Internal", 500, True).body)
        else:
            self.reply(200, {"ok": True, **result})


class OnlineHTTP(ThreadingHTTPServer):
    daemon_threads = False
    allow_reuse_address = os.name != "nt"
    request_queue_size = 64
    timeout = 0.25

    def __init__(self, host, port, lobby, tls):
        self.address_family = socket.AF_INET6 if host.version == 6 else socket.AF_INET
        self.lobby = lobby
        self.tls = tls
        self.guard = threading.Lock()
        self.active = {}
        self.counts = {"success": 0, "rejected": 0, "errors": 0, "overload": 0}
        super().__init__((str(host), port), Handler)

    def server_bind(self):
        # HTTPServer.server_bind does a reverse DNS lookup, even in local tests.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]

    def record(self, status):
        with self.guard:
            self.counts["success" if status < 400 else "rejected" if status < 500 else "errors"] += 1

    def get_request(self):
        client, address = super().get_request()
        client.settimeout(5)
        if self.tls:
            # A stalled TLS handshake consumes a bounded worker, not the accept loop.
            client = self.tls.wrap_socket(client, server_side=True, do_handshake_on_connect=False)
        return client, address

    def process_request(self, request, client_address):
        with self.guard:
            if len(self.active) >= MAX_CONNECTIONS:
                self.counts["overload"] += 1
                request.close()
                return
            self.active[request] = time.monotonic() + 10
        try:
            super().process_request(request, client_address)
        except Exception:
            with self.guard:
                self.active.pop(request, None)
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            with self.guard:
                self.active.pop(request, None)

    def handle_error(self, request, client_address):
        self.record(500)

    def expire_connections(self, cutoff):
        # A trickle of bytes can defeat a socket inactivity timeout alone.
        with self.guard:
            stale = [client for client, deadline in self.active.items() if deadline <= cutoff]
        for client in stale:
            try:
                client.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def finish(self):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            with self.guard:
                if not self.active:
                    return
            self.expire_connections(time.monotonic())
            time.sleep(0.05)
        self.expire_connections(math.inf)


def options():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", type=ipaddress.ip_address, default="127.0.0.1", help="IP literal")
    parser.add_argument("--port", type=int, default=8080, help="0 selects a free port")
    parser.add_argument("--cert", help="PEM certificate chain")
    parser.add_argument("--key", help="PEM private key file")
    parser.add_argument("--stdin-control", action="store_true", help="stop on 'stop' or EOF from stdin")
    for name, default in (("token", 3600), ("invite", 60), ("queue", 120),
                          ("ticket", 15), ("lease", 30), ("signal", 30)):
        parser.add_argument(f"--{name}-ttl", type=int, default=default, metavar="SECONDS",
                            help=f"default {default}, range 1..86400")
    args = parser.parse_args()
    if not 0 <= args.port <= 65535:
        parser.error("port must be in 0..65535")
    if any(not 1 <= value <= 86400 for key, value in vars(args).items() if key.endswith("_ttl")):
        parser.error("TTL must be in 1..86400 seconds")
    if bool(args.cert) != bool(args.key) or (not args.host.is_loopback and not args.cert):
        parser.error("--cert and --key are required together and on every non-loopback listener")
    return args


def main():
    args = options()
    registration_key = os.environ.pop("WLD_ONLINE_SERVER_KEY", "").encode("utf-8")
    if registration_key and not 16 <= len(registration_key) <= 256:
        sys.exit("WLD_ONLINE_SERVER_KEY must contain 16..256 bytes")
    tls = None
    if args.cert:
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(args.cert, args.key, password=b"")
    stop = threading.Event()

    def request_stop(*_):
        stop.set()

    def control():
        for line in sys.stdin:
            if line.strip() == "stop":
                break
        stop.set()

    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, request_stop)
    if hasattr(signal, "SIGBREAK"):
        signal.signal(signal.SIGBREAK, request_stop)
    lobby = Lobby(args, registration_key)
    with OnlineHTTP(args.host, args.port, lobby, tls) as httpd:
        if args.stdin_control:
            threading.Thread(target=control, daemon=True).start()
        print(json.dumps({"host": str(args.host), "port": httpd.server_port, "tls": bool(tls)}), flush=True)
        while not stop.is_set():
            httpd.handle_request()
            httpd.expire_connections(time.monotonic())
            lobby.tick()
        httpd.finish()
    print(json.dumps({"stopped": True, **httpd.counts}), flush=True)


if __name__ == "__main__":
    main()
