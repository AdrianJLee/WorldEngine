"""Exercise WorldRuntime over OS loopback; no third-party Python modules."""
import base64
import hashlib
import http.server
import json
import pathlib
import socketserver
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time


ROOT = pathlib.Path(__file__).resolve().parents[2]
BIND = ("127.0.0.1", 0)
FIXTURE = ROOT / "projects/default/assets/scripts/templates/SystemTemplate.luau"
if not FIXTURE.is_file():
    FIXTURE = ROOT / "templates/project-example/assets/scripts/templates/SystemTemplate.luau"
ASSET = FIXTURE.read_bytes()
SLOW = 0.8


class Http(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def reply(self, code, body=b"", location=None):
        self.send_response(code)
        self.send_header("Content-Length", str(len(body)))
        if location:
            self.send_header("Location", location)
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/echo?format=raw" and self.headers.get("X-Test") == "World":
            self.reply(200, body)
        elif self.path == "/v1/Guest" and self.headers.get_content_type() == "application/json" and json.loads(body) == {"name": "test"}:
            self.reply(200, b'{"ok":true,"playerId":42,"token":"fixture"}')
        elif self.path == "/v1/JoinRoom" and json.loads(body).get("token") == "fixture":
            self.reply(409, b'{"ok":false,"error":"RoomFull"}')
        else:
            self.reply(400, b"bad request")

    def do_GET(self):
        if self.path == "/slow":
            time.sleep(SLOW)
            self.reply(200, b"eventually")
        elif self.path == "/asset":
            self.reply(200, ASSET)
        elif self.path == "/large":
            self.reply(200, ASSET * 64)
        elif self.path == "/redirect":
            self.reply(302, location="/asset")
        elif self.path == "/partial":
            self.send_response(200)
            self.send_header("Content-Length", "32")
            self.end_headers()
            self.wfile.write(b"short")
            self.close_connection = True
        elif self.path.startswith("/ws"):
            self.upgrade()
        else:
            self.reply(404, b"missing")

    def upgrade(self):
        self.close_connection = True
        key = self.headers["Sec-WebSocket-Key"]
        accept = hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")).digest()
        self.send_response(101)
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", base64.b64encode(accept).decode("ascii"))
        self.end_headers()
        if self.path == "/ws-close":
            self.wfile.write(b"\x88\x02\x03\xe8")
            return
        if self.path == "/ws-idle":
            time.sleep(SLOW)
            return
        if self.path == "/ws-limit":
            self.wfile.write(b"\x82\x7e" + struct.pack("!H", 512) + bytes(512))
            return
        # Fragment a pushed text message; subsequent text/binary frames echo.
        self.wfile.write(b"\x01\x02pu\x80\x02sh")
        while True:
            head = self.rfile.read(2)
            if len(head) != 2:
                return
            opcode = head[0] & 15
            assert head[1] & 128, "WebSocket clients must mask frames"
            size = head[1] & 127
            if size == 126:
                size = struct.unpack("!H", self.rfile.read(2))[0]
            if size > 4096 or size == 127:
                raise ValueError("unexpected frame size")
            mask = self.rfile.read(4)
            raw = self.rfile.read(size)
            if len(mask) < 4 or len(raw) < size:
                return
            data = bytes(b ^ mask[i % 4] for i, b in enumerate(raw))
            if opcode == 8:
                self.wfile.write(b"\x88\x02\x03\xe8")
                return
            if opcode == 9:
                opcode = 10
            self.wfile.write(bytes([128 | opcode]) + (bytes([size]) if size < 126 else b"\x7e" + struct.pack("!H", size)) + data)


class Stream(socketserver.StreamRequestHandler):
    def handle(self):
        header = self.rfile.read(4)
        if not header:
            return
        size = struct.unpack("!I", header)[0]
        if size > 65536:
            raise ValueError("oversized client TCP frame")
        body = self.rfile.read(size)
        if body == b"broken":
            self.wfile.write(header + body[:2])
            return
        if body == b"limit":
            self.wfile.write(struct.pack("!I", 0xFFFFFFFF))
            return
        self.wfile.write(header[:2])
        time.sleep(0.025)
        self.wfile.write(header[2:] + body[:1])
        time.sleep(0.025)
        # Tail coalesces with another complete frame, including embedded NUL.
        self.wfile.write(body[1:] + struct.pack("!I", 3) + b"a\x00b")
        self.rfile.read(1)


class Datagram(socketserver.BaseRequestHandler):
    def handle(self):
        data, sock = self.request
        sock.sendto(bytes(512) if data == b"limit" else data, self.client_address)


class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True
    request_queue_size = 32

    def handle_error(self, request, address):
        if not isinstance(sys.exc_info()[1], (ConnectionError, ssl.SSLError)):
            super().handle_error(request, address)

    def get_request(self):
        sock, addr = super().get_request()
        sock.settimeout(5)
        return sock, addr


def main(exe):
    http = Server(BIND, Http)
    tcp = Server(BIND, Stream)
    udp = socketserver.ThreadingUDPServer(BIND, Datagram)
    tls = Server(BIND, Http)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    # The pinned dependency's public test certificate is deliberately untrusted.
    fixtures = ROOT / "third_party/mbedtls/framework/data_files"
    ctx.load_cert_chain(fixtures / "server2-sha256.crt", fixtures / "server2.key")
    tls.socket = ctx.wrap_socket(tls.socket, server_side=True)
    servers = [http, tcp, udp, tls]

    def endpoint(server, protocol, **options):
        return dict(host=BIND[0], port=server.server_address[1], protocol=protocol,
                    allowInsecure=protocol not in ("https", "wss"), timeoutMs=4000, **options)

    services = {
        "web": endpoint(http, "http", maxBytes=len(ASSET) * 2, maxDownloadBytes=len(ASSET) * 64, concurrency=8),
        "online": endpoint(http, "http"),
        "plainremote": dict(endpoint(http, "http"), host="example.invalid"),
        "ws": endpoint(http, "ws", maxBytes=128),
        "retry": endpoint(http, "ws", path="/ws-close", reconnects=2),
        "tcp": endpoint(tcp, "tcp"),
        "udp": endpoint(udp, "udp", maxBytes=128),
        "badcert": endpoint(tls, "https"),
        "badwss": endpoint(tls, "wss"),
    }
    try:
        for server in servers:
            threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        with tempfile.TemporaryDirectory(prefix="we-service-") as temp:
            path = pathlib.Path(temp)
            (path / "network.services.json").write_text(json.dumps({"services": services}), encoding="utf-8")
            (path / "payload.bin").write_bytes(ASSET)
            subprocess.run([exe, temp], check=True, timeout=70)
    finally:
        for server in servers:
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    main(sys.argv[1])
