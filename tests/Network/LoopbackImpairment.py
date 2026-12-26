"""Bounded UDP link between local test peers and the local TURN fixture.

Only client-to-relay datagrams are impaired. The pattern counts arrivals across
all clients while enabled, but reordering is measured separately per client.
"""

from contextlib import ExitStack
from dataclasses import dataclass
import heapq
import selectors
import socket
import threading
import time


_LOOPBACK = "127.0.0.1"
# TURN permissions match IPs, not ports. Keep the relay IP distinct from
# both peers so a host candidate cannot impersonate a permitted allocation.
RELAY_ADDRESS = "127.0.0.2"
_MAX_CLIENTS = 16
_MAX_PENDING = 1024
_MAX_DATAGRAM = 65535
_POLL_SECONDS = 0.010


@dataclass
class _Route:
    client: tuple[str, int]
    upstream: socket.socket
    highest_sent: int = 0


class Impairment:
    """Use one context per test. The link starts in transparent mode."""

    def __init__(self, relay_port: int):
        if type(relay_port) is not int or not 1 <= relay_port <= 65535:
            raise ValueError("Expected a local UDP port in 1..65535")
        self._relay = (RELAY_ADDRESS, relay_port)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._thread = None
        self._failure = None
        self._enabled = False
        self._ordinal = 0
        self._counts = dict(dropped=0, duplicated=0, reordered=0, forwarded=0)

    def __enter__(self):
        if self._thread is not None:
            raise RuntimeError("Impairment contexts cannot be reused")
        listener = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            listener.bind((_LOOPBACK, 0))
            listener.setblocking(False)
            self.port = listener.getsockname()[1]
            self._thread = threading.Thread(
                target=self._run, args=(listener,), name="LoopbackImpairment"
            )
            self._thread.start()
        except BaseException:
            listener.close()
            raise
        return self

    def __exit__(self, exc_type, exc, traceback):
        self._stop.set()
        self._thread.join()
        self._check()

    def _check(self):
        if self._failure is not None:
            raise RuntimeError("Loopback UDP link failed") from self._failure

    def enable(self):
        with self._lock:
            self._check()
            self._enabled = True

    def disable(self):
        with self._lock:
            self._check()
            self._enabled = False

    def stats(self) -> dict[str, int]:
        """Successful sends in both directions, plus upstream fault counts.

        A delayed original counts as reordered only when a later original on
        that route was actually sent first. Duplicates are not inversions.
        """
        with self._lock:
            self._check()
            return self._counts.copy()

    def _run(self, listener):
        try:
            with listener, ExitStack() as sockets, selectors.DefaultSelector() as selector:
                selector.register(listener, selectors.EVENT_READ)
                routes = {}
                pending = []
                while not self._stop.is_set():
                    timeout = _POLL_SECONDS
                    if pending:
                        timeout = min(timeout, max(0.0, pending[0][0] - time.monotonic()))
                    ready = selector.select(timeout)
                    # Never hold the control lock across a blocking wait. Read
                    # once per ready socket to keep shutdown and replies timely.
                    with self._lock:
                        self._release(pending)
                        for key, _ in ready:
                            if key.data is None:
                                self._receive(listener, routes, sockets, selector, pending)
                            else:
                                self._reply(listener, key.data)
        except BaseException as error:
            with self._lock:
                self._failure = error

    def _receive(self, listener, routes, sockets, selector, pending):
        try:
            data, address = listener.recvfrom(_MAX_DATAGRAM)
        except BlockingIOError:
            return
        if address[0] != _LOOPBACK or address[1] == self.port:
            return

        route = routes.get(address)
        if route is None:
            if len(routes) >= _MAX_CLIENTS:
                raise RuntimeError("Too many loopback client endpoints")
            # TURN allocations are keyed by source endpoint. Each client must
            # retain its own socket, connected only to the fixed loopback relay.
            upstream = sockets.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
            upstream.bind((_LOOPBACK, 0))
            upstream.connect(self._relay)
            upstream.setblocking(False)
            route = routes[address] = _Route(address, upstream)
            selector.register(upstream, selectors.EVENT_READ, route)

        if not self._enabled:
            self._send(route, data)
            return
        self._ordinal += 1
        number = self._ordinal
        if number % 13 == 0:
            self._counts["dropped"] += 1
            return
        if len(pending) >= _MAX_PENDING:
            raise RuntimeError("Loopback delay queue full")
        delay = 0.010 + (0.045 if number % 7 == 0 else 0.0)
        heapq.heappush(pending, (time.monotonic() + delay, number, route, data))

    def _release(self, pending):
        if pending and not self._enabled:
            # Restore transparent operation before reading new packets. Keep
            # any outstanding originals in arrival order on this transition.
            for _, number, route, data in sorted(pending, key=lambda item: item[1]):
                self._deliver(number, route, data)
            pending.clear()
        while pending and pending[0][0] <= time.monotonic():
            _, number, route, data = heapq.heappop(pending)
            self._deliver(number, route, data)

    def _deliver(self, number, route, data):
        self._send(route, data)
        if number < route.highest_sent:
            self._counts["reordered"] += 1
        route.highest_sent = max(route.highest_sent, number)
        if number % 17 == 0:
            self._send(route, data)
            self._counts["duplicated"] += 1

    def _send(self, route, data):
        if route.upstream.send(data) != len(data):
            raise OSError("Incomplete UDP send to local relay")
        self._counts["forwarded"] += 1

    def _reply(self, listener, route):
        try:
            data = route.upstream.recv(_MAX_DATAGRAM)
        except BlockingIOError:
            return
        if listener.sendto(data, route.client) != len(data):
            raise OSError("Incomplete UDP send to local client")
        self._counts["forwarded"] += 1
