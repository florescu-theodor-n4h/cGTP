#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""/debug end to end, driven through the web front end.

Overrides reach the server, a rejected one gets a suggested fix, saving
appends to the config, the record hides the key, and an age rating turns
the command off.

    test_debug.py CGTP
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

KEY = "sk-very-secret"


class Api(BaseHTTPRequestHandler):
    seen = []

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["content-length"])))
        Api.seen.append((dict((k.lower(), v) for k, v in self.headers.items()), body))
        if "temperature" in body:
            self.send_response(400)
            self.send_header("content-type", "application/json")
            self.end_headers()
            self.wfile.write(json.dumps({"error": {
                "type": "invalid_request_error",
                "message": "temperature: Extra inputs are not permitted"}}).encode())
            return
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.send_header("request-id", "req_debug_1")
        self.end_headers()
        events = [
            ("message_start", {"message": {"usage": {"input_tokens": 1}}}),
            ("content_block_start", {"index": 0, "content_block": {"type": "text", "text": ""}}),
            ("content_block_delta", {"index": 0, "delta": {"type": "text_delta", "text": "fine"}}),
            ("content_block_stop", {"index": 0}),
            ("message_delta", {"delta": {"stop_reason": "end_turn"}, "usage": {"output_tokens": 1}}),
            ("message_stop", {}),
        ]
        for name, data in events:
            data["type"] = name
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())

    def log_message(self, *args):
        pass


def session(cgtp, home, env, conf, web_port, script):
    app = subprocess.Popen([cgtp], env=env, cwd=home, stdout=subprocess.PIPE, text=True)
    try:
        token = re.search(r"\?t=([0-9a-f]{32})", app.stdout.readline()).group(1)
        base = f"http://127.0.0.1:{web_port}"

        def say(text):
            assert post(base, token, a="submit", text=text)["ok"]

        def shows(needle):
            return lambda s: not s["busy"] and any(needle in m["text"] for m in s["messages"])

        def notes(needle):
            return lambda s: not s["busy"] and needle in s["notice"]

        script(say, shows, notes, lambda cond: wait_for(base, token, cond))
        assert post(base, token, a="quit")["ok"]
        assert app.wait(timeout=10) == 0
    finally:
        if app.poll() is None:
            app.kill()


def main():
    cgtp = os.path.abspath(sys.argv[1])
    server = ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    web_port = free_port()
    with tempfile.TemporaryDirectory(prefix="cgtp-debug-") as home:
        conf = os.path.join(home, "conf")
        with open(conf, "w") as fp:
            fp.write(f"frontend=web\nweb_port={web_port}\ndatabase={home}/db")
        env = {
            "HOME": home,
            "PATH": os.environ.get("PATH", ""),
            "CGTP_CONFIG": conf,
            "ANTHROPIC_API_KEY": KEY,
            "ANTHROPIC_BASE_URL": f"http://127.0.0.1:{server.server_port}/v1/messages",
        }

        def first(say, shows, notes, wait):
            say("/debug header x-api-key stolen")
            wait(notes("cannot be overridden"))
            say("/debug body tools []")
            wait(notes("cannot be overridden"))
            say("/debug header X-Cgtp-Test yes \"quoted\"")
            wait(notes("is set for the next requests"))
            say("/debug body temperature 0.5")
            wait(notes("temperature is set"))
            say("hello")
            wait(shows("`/debug fix` runs `/debug unset body temperature`"))
            say("/debug fix")
            wait(notes("Override temperature removed"))
            say("/retry")
            wait(shows("fine"))
            wait(shows("`/debug save` keeps them"))
            say("/debug last")
            state = wait(shows("Last exchange"))
            text = state["messages"][-1]["text"]
            assert "x-api-key: [redacted]" in text and KEY not in text, text
            assert "x-cgtp-test: yes" in text and "request-id: req_debug_1" in text, text
            say("/debug save")
            wait(notes("Saved to"))

        session(cgtp, home, env, conf, web_port, first)
        assert Api.seen[0][1]["temperature"] == 0.5
        assert Api.seen[-1][0]["x-cgtp-test"] == 'yes "quoted"'
        with open(conf) as fp:
            saved = fp.read()
        assert 'debug.header.x-cgtp-test="yes \\"quoted\\""\n' in saved, saved
        assert "temperature" not in saved and KEY not in saved

        def replies(n):
            return lambda s: not s["busy"] and sum(m["text"] == "fine" for m in s["messages"]) == n

        def reloaded(say, shows, notes, wait):
            say("again")
            wait(replies(2))
            say("/debug unset header x-cgtp-test")
            wait(notes("removed"))
            say("/debug save")
            wait(notes("Saved to"))

        session(cgtp, home, env, conf, web_port, reloaded)
        assert Api.seen[-1][0]["x-cgtp-test"] == 'yes "quoted"'
        with open(conf) as fp:
            assert fp.read().endswith('debug.header.x-cgtp-test=""\n')

        with open(conf, "a") as fp:
            fp.write("debug.header.x-cgtp-test=kept-out\npolicy.age_rating=13\n")

        def rated(say, shows, notes, wait):
            say("/debug header a b")
            wait(notes("disabled by the policy"))
            say("rated")
            wait(replies(3))

        session(cgtp, home, env, conf, web_port, rated)
        assert "x-cgtp-test" not in Api.seen[-1][0]
    server.shutdown()


if __name__ == "__main__":
    main()
