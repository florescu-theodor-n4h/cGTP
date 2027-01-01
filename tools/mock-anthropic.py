#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Local stand-in for the Anthropic Messages API, for manual smoke tests.

    python3 tools/mock-anthropic.py 8765 &
    ANTHROPIC_BASE_URL=http://127.0.0.1:8765/v1/messages ANTHROPIC_API_KEY=x cgtp

Streams a fixed Markdown reply that echoes the last user message. It listens
on the loopback interface only and never contacts the real API.
"""
import json
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer

REPLY = """You said: {said}

Here is some code:

```python
def greet(name):
    return f"Hello, {{name}}"
```

And a second paragraph with **bold** text."""


class Handler(BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["content-length"])))
        last = body["messages"][-1]["content"]
        if not isinstance(last, str):
            last = json.dumps(last)
        text = REPLY.format(said=last[-200:])
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.end_headers()

        def event(name, data):
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())
            self.wfile.flush()

        event("message_start", {"type": "message_start", "message": {"usage": {"input_tokens": 7}}})
        event("content_block_start", {"type": "content_block_start", "index": 0,
                                      "content_block": {"type": "text", "text": ""}})
        for i in range(0, len(text), 12):
            event("content_block_delta", {"type": "content_block_delta", "index": 0,
                                          "delta": {"type": "text_delta", "text": text[i:i + 12]}})
        event("content_block_stop", {"type": "content_block_stop", "index": 0})
        event("message_delta", {"type": "message_delta", "delta": {"stop_reason": "end_turn"},
                                "usage": {"output_tokens": 42}})
        event("message_stop", {"type": "message_stop"})

    def log_message(self, *args):
        pass


HTTPServer(("127.0.0.1", int(sys.argv[1]) if len(sys.argv) > 1 else 8765), Handler).serve_forever()
