# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Unreliable stand-in for the Messages API, for the network tests.

Paths: /drop2 closes the first two connections without answering,
/cut stops in the middle of the stream, /stall pauses mid-stream, and
anything else streams a complete reply. Prints its port, then serves on
loopback until killed.
"""
import json
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

seen = {}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("content-length", 0)))
        seen[self.path] = seen.get(self.path, 0) + 1
        if self.path == "/drop2" and seen[self.path] <= 2:
            self.close_connection = True
            return
        if self.path == "/nothink" and b'"thinking"' in body:
            error = json.dumps({"type": "error", "error": {
                "type": "invalid_request_error", "message": "thinking is not supported"}}).encode()
            self.send_response(400)
            self.send_header("content-type", "application/json")
            self.send_header("content-length", str(len(error)))
            self.end_headers()
            self.wfile.write(error)
            return
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.send_header("connection", "close")
        self.end_headers()

        def event(data):
            self.wfile.write(f"event: {data['type']}\ndata: {json.dumps(data)}\n\n".encode())
            self.wfile.flush()

        def text(t):
            event({"type": "content_block_delta", "index": 0,
                   "delta": {"type": "text_delta", "text": t}})

        event({"type": "message_start", "message": {"usage": {"input_tokens": 1}}})
        text("first half, ")
        if self.path == "/cut":
            self.close_connection = True
            return
        if self.path == "/stall":
            time.sleep(2)
        text("second half")
        event({"type": "message_delta", "delta": {"stop_reason": "end_turn"},
               "usage": {"output_tokens": 2}})
        event({"type": "message_stop"})
        self.close_connection = True

    def log_message(self, *args):
        pass


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
print(server.server_address[1], flush=True)
sys.stdout.close()
server.serve_forever()
