#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Several tool rounds with extended thinking against a mock model.

Thinking, redacted thinking and signatures must come back unchanged; a
rejected signature is recovered from; an unrelated error keeps thinking on.

    test_toolloop.py CGTP
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_web import free_port, post, wait_for


def block(index, start, *deltas):
    events = [("content_block_start", {"index": index, "content_block": start})]
    events += [("content_block_delta", {"index": index, "delta": d}) for d in deltas]
    return events + [("content_block_stop", {"index": index})]


def thinking(index, text, signature):
    return block(index, {"type": "thinking", "thinking": "", "signature": ""},
                 {"type": "thinking_delta", "thinking": text},
                 {"type": "signature_delta", "signature": signature})


def tool(index, call, query):
    return block(index, {"type": "tool_use", "id": call, "name": "lookup", "input": {}},
                 {"type": "input_json_delta", "partial_json": json.dumps({"q": query})})


def text(index, words):
    return block(index, {"type": "text", "text": ""}, {"type": "text_delta", "text": words})


class Api(BaseHTTPRequestHandler):
    seen = []
    script = []

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["content-length"])))
        Api.seen.append(body)
        step = Api.script.pop(0)
        if isinstance(step, str):
            self.send_response(400)
            self.send_header("content-type", "application/json")
            self.end_headers()
            self.wfile.write(json.dumps({"error": {"type": "invalid_request_error",
                                                   "message": step}}).encode())
            return
        stop, blocks = step
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.end_headers()
        events = [("message_start", {"message": {"usage": {"input_tokens": 1}}})] + blocks
        events += [("message_delta", {"delta": {"stop_reason": stop},
                                      "usage": {"output_tokens": 1}}),
                   ("message_stop", {})]
        for name, data in events:
            data["type"] = name
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())

    def log_message(self, *args):
        pass


def kinds(message):
    return [b["type"] for b in message["content"]]


def main():
    cgtp = os.path.abspath(sys.argv[1])
    server = ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    web_port = free_port()
    first = thinking(0, "hmm", "sig-1")
    first += block(1, {"type": "redacted_thinking", "data": "opaque=="})
    first += tool(2, "t1", "one")
    second = thinking(0, "more", "sig-2") + tool(1, "t2", "two")
    Api.script = [
        ("tool_use", first),
        ("tool_use", second),
        ("end_turn", text(0, "answer one")),
        ("tool_use", thinking(0, "again", "sig-3") + tool(1, "t3", "three")),
        "messages.1.content.0: Invalid `signature` in `thinking` block",
        ("end_turn", text(0, "answer two")),
        "max_tokens: that is too many",
        ("end_turn", text(0, "answer three")),
    ]
    with tempfile.TemporaryDirectory(prefix="cgtp-loop-") as home:
        conf = os.path.join(home, "conf")
        with open(conf, "w") as fp:
            fp.write(f"frontend=web\nweb_port={web_port}\ndatabase={home}/db\n"
                     "thinking_budget=1024\n")
        env = {
            "HOME": home,
            "PATH": os.environ.get("PATH", ""),
            "CGTP_CONFIG": conf,
            "ANTHROPIC_API_KEY": "x",
            "ANTHROPIC_BASE_URL": f"http://127.0.0.1:{server.server_port}/v1/messages",
        }
        app = subprocess.Popen([cgtp], env=env, cwd=home, stdout=subprocess.PIPE, text=True)
        try:
            token = re.search(r"\?t=([0-9a-f]{32})", app.stdout.readline()).group(1)
            base = f"http://127.0.0.1:{web_port}"

            def turn(words, expect):
                assert post(base, token, a="submit", text=words)["ok"]
                return wait_for(base, token, lambda s: not s["busy"] and any(
                    expect in m["text"] for m in s["messages"] + [{"text": s["notice"]}]))

            state = turn("search twice", "answer one")
            replies = [m["text"] for m in state["messages"] if m["text"].endswith("answer one")]
            assert replies and not replies[0].startswith("\n"), state["messages"]
            assert len(Api.seen) == 3
            history = Api.seen[2]["messages"]
            assert kinds(history[1]) == ["thinking", "redacted_thinking", "tool_use"], history
            assert history[1]["content"][0]["signature"] == "sig-1"
            assert history[1]["content"][1]["data"] == "opaque=="
            assert history[3]["content"][0]["signature"] == "sig-2"
            assert [m["content"][0]["tool_use_id"] for m in (history[2], history[4])] == ["t1", "t2"]

            turn("and again", "answer two")
            assert "thinking" in Api.seen[4] and "thinking" not in Api.seen[5]
            assert all("thinking" not in kinds(m) for m in Api.seen[5]["messages"]
                       if isinstance(m["content"], list))

            turn("too long", "that is too many")
            turn("once more", "answer three")
            assert "thinking" in Api.seen[7], "an unrelated error must not turn thinking off"
            assert post(base, token, a="quit")["ok"]
            assert app.wait(timeout=10) == 0
        finally:
            if app.poll() is None:
                app.kill()
            server.shutdown()


if __name__ == "__main__":
    main()
