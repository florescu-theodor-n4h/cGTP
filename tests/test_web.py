#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Drives the web front end end to end against the local mock API.

    test_web.py CGTP MOCK_SERVER
"""
import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def get(url):
    with urllib.request.urlopen(url, timeout=5) as reply:
        return reply.read().decode()


def post(base, token, **fields):
    data = urllib.parse.urlencode(fields).encode()
    with urllib.request.urlopen(f"{base}/do?t={token}", data=data, timeout=5) as reply:
        return json.load(reply)


def wait_for(base, token, ready):
    for _ in range(100):
        state = json.loads(get(f"{base}/state?t={token}&v=0"))
        if ready(state):
            return state
        time.sleep(0.1)
    raise AssertionError(f"timed out, last state: {state}")


def main():
    cgtp, mock = sys.argv[1], sys.argv[2]
    api_port, web_port = free_port(), free_port()
    with tempfile.TemporaryDirectory() as home:
        conf = os.path.join(home, "conf")
        with open(conf, "w") as fp:
            fp.write(f"frontend=web\nweb_port={web_port}\ndatabase={home}/db\n")
        env = {
            "HOME": home,
            "PATH": os.environ.get("PATH", ""),
            "CGTP_CONFIG": conf,
            "ANTHROPIC_API_KEY": "x",
            "ANTHROPIC_BASE_URL": f"http://127.0.0.1:{api_port}/v1/messages",
        }
        server = subprocess.Popen([sys.executable, mock, str(api_port)],
                                  stderr=subprocess.DEVNULL)
        app = subprocess.Popen([cgtp], env=env, stdout=subprocess.PIPE, text=True)
        try:
            line = app.stdout.readline()
            token = re.search(r"\?t=([0-9a-f]{32})", line).group(1)
            base = f"http://127.0.0.1:{web_port}"

            assert "In the beginning was the prompt" in get(f"{base}/?t={token}")
            for url in (f"{base}/?t={'0' * 32}", f"{base}/state?v=0"):
                try:
                    get(url)
                    raise AssertionError("a request without the token was served")
                except urllib.error.HTTPError as err:
                    assert err.code == 403

            text = "hello <script> & 100% web"
            assert post(base, token, a="submit", text=text)["ok"]
            state = wait_for(base, token, lambda s: not s["busy"] and len(s["messages"]) >= 2
                             and "bold" in s["messages"][-1]["text"])
            assert state["messages"][0]["text"] == text
            assert state["convs"] and state["convs"][0]["active"]

            assert post(base, token, a="submit", text="/cost")["ok"]
            wait_for(base, token, lambda s: "Cost" in s["messages"][-1]["text"])

            long_text = "x " * 3000
            assert post(base, token, a="draft", text=long_text)["ok"]

            # A client that asks for megabytes and never reads must be dropped
            # after a few seconds, not hold the server forever.
            for _ in range(4):
                assert post(base, token, a="submit", text="z" * 30000)["ok"]
                wait_for(base, token, lambda s: not s["busy"])
            stalled = socket.socket()
            stalled.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
            stalled.connect(("127.0.0.1", web_port))
            stalled.sendall((f"GET /state?t={token}&v=0 HTTP/1.1\r\n\r\n" * 1000).encode())
            time.sleep(2)
            started = time.time()
            with urllib.request.urlopen(f"{base}/state?t={token}&v=0", timeout=15) as reply:
                assert json.load(reply)["messages"]
            assert time.time() - started < 12
            stalled.close()

            assert post(base, token, a="quit")["ok"]
            assert app.wait(timeout=10) == 0
        finally:
            if app.poll() is None:
                app.kill()
            server.kill()
            server.wait()


if __name__ == "__main__":
    main()
