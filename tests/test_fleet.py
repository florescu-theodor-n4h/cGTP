#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""/ide and /fleet end to end, driven through the web front end.

A scripted local API plays the coordinator and two workers; one worker tries
to write outside its scope. Also checks that a selector deletion needs
/confirm.

    test_fleet.py CGTP
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from test_web import free_port, post, wait_for

PLAN = {"tasks": [
    {"title": "one", "instructions": "TASK-ONE", "scope": ["a/"]},
    {"title": "two", "instructions": "TASK-TWO", "scope": ["b.txt"]},
]}


def tool_use(index, call_id, name, data):
    return [
        ("content_block_start", {"index": index, "content_block":
            {"type": "tool_use", "id": call_id, "name": name, "input": {}}}),
        ("content_block_delta", {"index": index, "delta":
            {"type": "input_json_delta", "partial_json": json.dumps(data)}}),
        ("content_block_stop", {"index": index}),
    ]


def text_block(text):
    return [
        ("content_block_start", {"index": 0, "content_block": {"type": "text", "text": ""}}),
        ("content_block_delta", {"index": 0, "delta": {"type": "text_delta", "text": text}}),
        ("content_block_stop", {"index": 0}),
    ]


class Api(BaseHTTPRequestHandler):
    refusals = []

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["content-length"])))
        first = body["messages"][0]["content"]
        last = body["messages"][-1]["content"]
        stop = "end_turn"
        if isinstance(last, list):
            Api.refusals += [r["content"] for r in last if r.get("is_error")]
            blocks = text_block("worker report")
        elif "Split the goal" in first:
            blocks = text_block("Here is the plan: " + json.dumps(PLAN))
        elif first.startswith("TASK-ONE"):
            blocks = tool_use(0, "t1", "write_file", {"path": "a/one.txt", "content": "1\n"})
            blocks += tool_use(1, "t2", "write_file", {"path": "b.txt", "content": "stolen\n"})
            stop = "tool_use"
        elif first.startswith("TASK-TWO"):
            blocks = tool_use(0, "t3", "write_file", {"path": "b.txt", "content": "2\n"})
            stop = "tool_use"
        else:
            blocks = text_block("plain reply")
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.end_headers()
        events = [("message_start", {"message": {"usage": {"input_tokens": 1000}}})] + blocks
        events += [("message_delta", {"delta": {"stop_reason": stop},
                                      "usage": {"output_tokens": 100}}),
                   ("message_stop", {})]
        for name, data in events:
            data["type"] = name
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())

    def log_message(self, *args):
        pass


def main():
    cgtp = os.path.abspath(sys.argv[1])
    if not shutil.which("git"):
        sys.exit(77)
    os.umask(0o022)
    server = ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    web_port = free_port()
    with tempfile.TemporaryDirectory(prefix="cgtp-fleet-", dir="/tmp") as home:
        os.chmod(home, 0o755)
        project = os.path.join(home, "project")
        os.makedirs(os.path.join(project, "a"))
        subprocess.run(["git", "init", "-q", project], check=True)
        conf = os.path.join(home, "conf")
        with open(conf, "w") as fp:
            fp.write(f"frontend=web\nweb_port={web_port}\ndatabase={home}/db\n"
                     "price.claude-sonnet-4-5=3:15\n")
        env = {
            "HOME": home,
            "PATH": os.environ.get("PATH", ""),
            "CGTP_CONFIG": conf,
            "ANTHROPIC_API_KEY": "x",
            "ANTHROPIC_BASE_URL": f"http://127.0.0.1:{server.server_port}/v1/messages",
        }
        app = subprocess.Popen([cgtp], env=env, cwd=project, stdout=subprocess.PIPE, text=True)
        try:
            token = re.search(r"\?t=([0-9a-f]{32})", app.stdout.readline()).group(1)
            base = f"http://127.0.0.1:{web_port}"

            def say(text):
                assert post(base, token, a="submit", text=text)["ok"]

            def shows(needle):
                return lambda s: not s["busy"] and any(needle in m["text"] for m in s["messages"])

            say("/fleet do it")
            wait_for(base, token, lambda s: "turn on /ide" in s["notice"])
            say("/ide on")
            wait_for(base, token, shows("IDE mode on"))
            say("/fleet do it")
            state = wait_for(base, token, lambda s: s["approval"])
            assert "writes: a/" in state["approval"] and "TASK-TWO" in state["approval"]
            assert post(base, token, a="approve")["ok"]
            wait_for(base, token, shows("Fleet finished"))
            wait_for(base, token, shows("+++ b/a/one.txt\n@@ -0,0 +1,1 @@\n+1\n"))
            with open(os.path.join(project, "a", "one.txt")) as fp:
                assert fp.read() == "1\n"
            with open(os.path.join(project, "b.txt")) as fp:
                assert fp.read() == "2\n"
            assert any("outside your assigned scope" in r for r in Api.refusals), Api.refusals

            say("/changes")
            wait_for(base, token, shows("write_file a/one.txt"))
            say("/ide off")
            wait_for(base, token, lambda s: "IDE mode off" in s["notice"])

            say("remember me")
            wait_for(base, token, shows("plain reply"))
            say("/delete @a")
            wait_for(base, token, shows("Type `/confirm`"))
            assert wait_for(base, token, lambda s: True)["convs"]
            say("/confirm")
            wait_for(base, token, lambda s: "Deleted 1 chat" in s["notice"] and not s["convs"])
            assert post(base, token, a="quit")["ok"]
            assert app.wait(timeout=10) == 0
        finally:
            if app.poll() is None:
                app.kill()
            server.shutdown()


if __name__ == "__main__":
    main()
