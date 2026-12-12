"""Loopback HTTP fixture for vendor setup tests. Run with python -m unittest tests.test_setup_vendor.

The test-only HTTPS handler routes validated production requests to the fixture while preserving urllib redirects.
"""

import http.client
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from unittest import mock
from urllib.request import HTTPSHandler, ProxyHandler, build_opener

from tools.setup import vendor_transfer


def route(port):
    class Loopback(HTTPSHandler):
        def https_open(self, req):
            def connect(host, **kw):
                return http.client.HTTPConnection("127.0.0.1", port, timeout=2)
            return self.do_open(connect, req)

    def opener(*handlers):
        return build_opener(ProxyHandler({}), Loopback(), *handlers)

    return mock.patch.object(vendor_transfer, "build_opener", opener)


class Server:
    def __init__(self):
        self.requests = []
        self.responses = {}
        self.stalled = threading.Event()
        self.release = threading.Event()

        class Handler(BaseHTTPRequestHandler):
            def do_GET(handler):  # noqa: N802 - http.server entry point
                offset = handler.headers.get("Range")
                self.requests.append((handler.path, offset))
                replies = self.responses.get(handler.path, [(404, b"")])
                code, body = replies.pop(0) if len(replies) > 1 else replies[0]
                start = int(offset[6:-1]) if offset and code == "range" else 0
                handler.send_response(206 if start else code if isinstance(code, int) else 200)
                if code == 302:
                    handler.send_header("Location", body.decode())
                if start:
                    handler.send_header("Content-Range", f"bytes {start}-{len(body)-1}/{len(body)}")
                handler.send_header("Content-Length", str(len(body) - start))
                handler.end_headers()
                if code in ("stall", "interrupt"):
                    handler.wfile.write(body[:100000])
                    handler.wfile.flush()
                    if code == "stall":
                        self.stalled.set()
                        self.release.wait(12)
                else:
                    handler.wfile.write(body[start:])

            def log_message(self, *args):
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self.server.server_port
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def close(self):
        self.release.set()
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
