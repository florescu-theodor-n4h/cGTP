#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""The session features end to end, against two mock providers.

%file read-write grants, an unknown command sent as a prompt, forking,
a second provider, the model list, the rubber duck, sub-agents, automatic
compaction and --noclobber.

    test_sessions.py CGTP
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

MAIN = []   # requests to the Anthropic mock
OTHER = []  # requests to the OpenAI compatible mock


def block(start, delta):
    return [("content_block_start", {"index": 0, "content_block": start}),
            ("content_block_delta", {"index": 0, "delta": delta}),
            ("content_block_stop", {"index": 0})]


def said(words):
    return "end_turn", block({"type": "text", "text": ""}, {"type": "text_delta", "text": words})


def used(name, data):
    return "tool_use", block({"type": "tool_use", "id": "t1", "name": name, "input": {}},
                             {"type": "input_json_delta", "partial_json": json.dumps(data)})


class Api(BaseHTTPRequestHandler):
    def body(self):
        return json.loads(self.rfile.read(int(self.headers["content-length"])))

    def reply(self, data, kind="text/event-stream"):
        self.send_response(200)
        self.send_header("content-type", kind)
        self.end_headers()
        self.wfile.write(data.encode())

    def do_GET(self):
        assert self.path.split("?")[0] == "/v1/models", self.path
        self.reply(json.dumps({"data": [{"id": "llama-test"}, {"id": "bad id\u001b"}]}),
                   "application/json")

    def do_POST(self):
        body = self.body()
        last = body["messages"][-1]["content"]
        if self.path.endswith("/chat/completions"):
            OTHER.append(body)
            words = "SHORT-SUMMARY" if "Write a summary" in last else "other says hi"
            chunk = {"choices": [{"delta": {"content": words}, "finish_reason": "stop"}]}
            self.reply(f"data: {json.dumps(chunk)}\n\ndata: [DONE]\n\n")
            return
        MAIN.append(body)
        if isinstance(last, list):
            stop, blocks = said("tool done")
        elif "%hello.txt" in last:
            stop, blocks = used("granted_write", {"path": "hello.txt", "content": "new\n"})
        elif "delegate" in last:
            stop, blocks = used("agent_start", {"task": "AGENT-TASK"})
        elif "Write a summary" in last:
            stop, blocks = said("THE-SUMMARY")
        elif "AGENT-TASK" in last:
            stop, blocks = said("agent finished")
        else:
            stop, blocks = said(f"reply {len(MAIN)}")
        events = [("message_start", {"message": {"usage": {"input_tokens": 1}}})] + blocks
        events += [("message_delta", {"delta": {"stop_reason": stop},
                                      "usage": {"output_tokens": 1}}),
                   ("message_stop", {})]
        out = ""
        for name, data in events:
            data["type"] = name
            out += f"event: {name}\ndata: {json.dumps(data)}\n\n"
        self.reply(out)

    def log_message(self, *args):
        pass


def session(cgtp, home, env, web_port, script, *args):
    app = subprocess.Popen([cgtp, *args], env=env, cwd=home, stdout=subprocess.PIPE, text=True)
    try:
        token = re.search(r"\?t=([0-9a-f]{32})", app.stdout.readline()).group(1)
        base = f"http://127.0.0.1:{web_port}"

        def act(**kw):
            assert post(base, token, **kw)["ok"]

        def wait(cond):
            return wait_for(base, token, cond)

        def say(text):
            wait(lambda s: not s["busy"])
            act(a="submit", text=text)

        def shows(needle):
            return lambda s: not s["busy"] and any(needle in m["text"] for m in s["messages"])

        script(say, act, wait, shows)
        act(a="quit")
        assert app.wait(timeout=10) == 0
    finally:
        if app.poll() is None:
            app.kill()


def main():
    cgtp = os.path.abspath(sys.argv[1])
    os.umask(0o022)
    server = ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{server.server_port}/v1"
    web_port = free_port()
    with tempfile.TemporaryDirectory(prefix="cgtp-sessions-", dir="/tmp") as home:
        os.chmod(home, 0o755)
        hello = os.path.join(home, "hello.txt")
        with open(hello, "w") as fp:
            fp.write("old\n")
        conf = os.path.join(home, "conf")
        with open(conf, "w") as fp:
            fp.write(f"frontend=web\nweb_port={web_port}\ndatabase={home}/db\n"
                     f"provider.openai.base_url={url}/chat/completions\n"
                     "duck.model=openai:duck-model\n")
        env = {
            "HOME": home,
            "PATH": os.environ.get("PATH", ""),
            "CGTP_CONFIG": conf,
            "ANTHROPIC_API_KEY": "x",
            "ANTHROPIC_BASE_URL": f"{url}/messages",
        }

        def first(say, act, wait, shows):
            say("please fix %hello.txt")
            state = wait(lambda s: s["approval"])
            assert "-old" in state["approval"] and "+new" in state["approval"]
            act(a="approve")
            wait(shows("tool done"))
            with open(hello) as fp:
                assert fp.read() == "new\n"
            request = MAIN[0]
            assert "# Safety" in request["system"], request.get("system")
            assert "granted_write" in [t["name"] for t in request["tools"]]
            assert "old" in request["messages"][-1]["content"]

            say("/usr/lib/gcc: ERROR something")
            state = wait(lambda s: s["approval"])
            assert "Unknown command" in state["approval"]
            act(a="approve")
            wait(shows("reply 3"))
            assert MAIN[-1]["messages"][-1]["content"].startswith("/usr/lib/gcc:")
            assert "granted_write" not in [t["name"] for t in MAIN[-1]["tools"]]

            say("/fork")
            state = wait(lambda s: len(s["convs"]) == 2)
            assert any(c["active"] and c["title"].endswith("(fork)") for c in state["convs"])
            say("/fork summary")
            wait(shows("THE-SUMMARY"))
            wait(lambda s: len(s["convs"]) == 3)

            say("delegate this")
            wait(shows("tool done"))
            wait(lambda s: any(
                "AGENT-TASK" in json.dumps(r["messages"]) and "tools" not in r for r in MAIN))
            say("/agents")
            wait(shows("**Agents**"))

            say("/rubber-duck is this right?")
            wait(shows("other says hi"))
            assert OTHER[-1]["model"] == "duck-model"

            say("/models")
            state = wait(shows("From the current provider"))
            say("/model openai:llama-test")
            wait(lambda s: "openai:llama-test" in s["status"])
            say("hello other")
            wait(lambda s: not s["busy"] and s["messages"][-1] == {"r": 1, "text": "other says hi"})
            assert OTHER[-1]["model"] == "llama-test"
            say("/models")
            wait(shows("llama-test\n"))

        session(cgtp, home, env, web_port, first)

        with open(conf, "a") as fp:
            fp.write("compact.tokens=1\nmodels.compact=openai:cheap-model\n")

        def compacting(say, act, wait, shows):
            say("/new")
            for n in range(1, 5):
                say(f"question {n}")
                wait(lambda s: not s["busy"] and len(s["messages"]) >= 2 * n)
            assert "cheap-model" in [r["model"] for r in OTHER], OTHER
            assert any("Summary of our earlier conversation" in r["messages"][0]["content"]
                       and "SHORT-SUMMARY" in r["messages"][0]["content"] for r in MAIN), MAIN[-1]

        session(cgtp, home, env, web_port, compacting)

        def keeping(say, act, wait, shows):
            before = wait(lambda s: s["messages"] and s["convs"])
            chats = len(before["convs"])
            say("not saved over")
            wait(lambda s: not s["busy"] and len(s["convs"]) == chats + 1)

        session(cgtp, home, env, web_port, keeping, "--noclobber")
    server.shutdown()


if __name__ == "__main__":
    main()
