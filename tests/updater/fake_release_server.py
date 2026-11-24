"""A fake release server for the updater test: GitHub's "latest release" JSON, the release zip and
its SHA256SUMS, on 127.0.0.1 only. No internet.

    python tests/updater/fake_release_server.py --zip ColdWinter.zip --tag v0.2.0 [--mode ok]

Routes:
    /api/releases/latest     the release JSON (assets ColdWinter.zip and SHA256SUMS)
    /dl/ColdWinter.zip       the zip
    /dl/SHA256SUMS           "<sha256>  ColdWinter.zip" of the real zip

Modes (set with --mode, or FakeRelease.mode when imported):
    ok        serve everything as it is
    cut       send the full Content-Length, half of the zip, then drop the connection
    corrupt   send the zip with one byte flipped (SHA256SUMS still lists the real hash)
    nosums    leave SHA256SUMS out of the release
"""

import argparse
import hashlib
import json
import socket
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MODES = ("ok", "cut", "corrupt", "nosums")


class _Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass  # clients that close a kept-alive connection, and the "cut" mode itself


class FakeRelease:
    def __init__(self, zip_bytes, tag, mode="ok"):
        self.zip = zip_bytes
        self.tag = tag
        self.mode = mode
        self.requests = []
        handler = type("Handler", (_Handler,), {"release": self})
        self.server = _Server(("127.0.0.1", 0), handler)
        self.port = self.server.server_address[1]
        self.api = "http://127.0.0.1:%d/api" % self.port
        self._thread = None

    def start(self):
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self._thread.start()
        return self

    def stop(self):
        self.server.shutdown()
        self.server.server_close()

    def release_json(self):
        base = "http://127.0.0.1:%d/dl/" % self.port
        assets = [{"name": "ColdWinter.zip", "size": len(self.zip),
                   "url": "http://127.0.0.1/not-this-one",
                   "uploader": {"name": "not an asset", "url": "http://127.0.0.1/x"},
                   "browser_download_url": base + "ColdWinter.zip"}]
        if self.mode != "nosums":
            assets.append({"name": "SHA256SUMS", "browser_download_url": base + "SHA256SUMS"})
        return json.dumps({"tag_name": self.tag, "draft": False, "prerelease": False,
                           "name": "Cold Winter " + self.tag, "assets": assets}).encode()


class _Handler(BaseHTTPRequestHandler):
    release = None
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def _send(self, body, content_type="application/octet-stream"):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        r = self.release
        r.requests.append(self.path)
        if self.path == "/api/releases/latest":
            self._send(r.release_json(), "application/json")
        elif self.path == "/dl/SHA256SUMS" and r.mode != "nosums":
            digest = hashlib.sha256(r.zip).hexdigest()
            self._send(("%s  ColdWinter.zip\n" % digest).encode(), "text/plain")
        elif self.path == "/dl/ColdWinter.zip":
            if r.mode == "cut":
                self.send_response(200)
                self.send_header("Content-Length", str(len(r.zip)))
                self.end_headers()
                self.wfile.write(r.zip[: len(r.zip) // 2])
                self.wfile.flush()
                self.close_connection = True
                try:
                    self.connection.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
            elif r.mode == "corrupt":
                data = bytearray(r.zip)
                data[len(data) // 2] ^= 0xFF
                self._send(bytes(data))
            else:
                self._send(r.zip)
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--zip", required=True)
    parser.add_argument("--tag", default="v0.2.0")
    parser.add_argument("--mode", choices=MODES, default="ok")
    args = parser.parse_args()
    with open(args.zip, "rb") as f:
        release = FakeRelease(f.read(), args.tag, args.mode)
    print("serving %s (%s) at %s" % (args.tag, args.mode, release.api), flush=True)
    try:
        release.server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
