#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""The terminal front end driven by real keys and mouse reports.

Wheel, Home and End, the mouse after the copy view, scroll lock, word
motion, message jumps, visual selection, the F1 help and the ! shell.

    test_tui.py CGTP
"""
import json
import os
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from ptyterm import Terminal

UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
HOME, END = "\x1bOH", "\x1bOF"
CTRL_UP, CTRL_DOWN = "\x1b[1;5A", "\x1b[1;5B"
CTRL_RIGHT, CTRL_LEFT = "\x1b[1;5C", "\x1b[1;5D"
F1, F9 = "\x1bOP", "\x1b[20~"
ESC, ENTER = "\x1b", "\r"

WHEEL_UP, WHEEL_DOWN = "\x1b[<64;10;5M", "\x1b[<65;10;5M"


def drag(first, last, col=10):
    return f"\x1b[<0;{col};{first + 1}M", f"\x1b[<0;{col};{last + 1}m"


class Api(BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["content-length"])))
        last = body["messages"][-1]["content"]
        if "slow" in last:
            time.sleep(2)
        if "long" in last:
            words = "\n\n".join(f"row-{n:02d}" for n in range(1, 41))
        else:
            words = f"answer to {last}\n\nsecond-{last}\n\nthird-{last}"
        events = [("message_start", {"message": {"usage": {"input_tokens": 1}}}),
                  ("content_block_start", {"index": 0,
                                           "content_block": {"type": "text", "text": ""}}),
                  ("content_block_delta", {"index": 0,
                                           "delta": {"type": "text_delta", "text": words}}),
                  ("content_block_stop", {"index": 0}),
                  ("message_delta", {"delta": {"stop_reason": "end_turn"},
                                     "usage": {"output_tokens": 1}}),
                  ("message_stop", {})]
        self.send_response(200)
        self.send_header("content-type", "text/event-stream")
        self.end_headers()
        for name, data in events:
            data["type"] = name
            self.wfile.write(f"event: {name}\ndata: {json.dumps(data)}\n\n".encode())

    def log_message(self, *args):
        pass


def start(cgtp, home, server, extra="", db="db"):
    conf = os.path.join(home, "conf")
    with open(conf, "w") as fp:
        fp.write(f"database={home}/{db}\nclipboard=osc52\n{extra}")
    env = {
        "HOME": home,
        "PATH": os.environ.get("PATH", ""),
        "TERM": "xterm",
        "LANG": "C.UTF-8",
        "CGTP_CONFIG": conf,
        "ANTHROPIC_API_KEY": "x",
        "ANTHROPIC_BASE_URL": f"http://127.0.0.1:{server.server_port}/v1/messages",
    }
    term = Terminal([cgtp], env, home)
    term.wait("claude-sonnet-4-5  |")
    return term


def enter(term, words):
    """Types, waits until it is on screen as a person would, then submits."""
    term.send(words)
    term.wait(words[-12:])
    term.pump(0.2)
    term.send(ENTER)


def say(term, words, expect):
    enter(term, words)
    term.wait(expect)


def navigation(term):
    say(term, "long please", "row-40")
    term.send(WHEEL_UP * 3)
    term.wait("row-40", gone=True)
    term.send(WHEEL_DOWN * 6)
    term.wait("row-40")

    term.send(HOME)
    term.wait("long please")
    term.wait("row-40", gone=True)
    term.send(END)
    term.wait("row-40")

    # In normal mode they go to the first and the last block.
    term.send(ESC)
    term.send(HOME)
    term.wait("long please")
    term.send(END)
    term.wait("row-40")
    term.send("i")


def mouse_after_copy_view(term):
    term.send(ESC)
    term.send(ENTER)
    term.wait("row-40")
    assert 1002 in term.modes, term.modes
    term.send("q")
    assert term.modes & {1000, 1002, 1003}, f"mouse reporting is off: {term.modes}"
    term.send("i")
    term.send(WHEEL_UP * 3)
    term.wait("row-40", gone=True)
    term.send(END)
    term.wait("row-40")


def scroll_lock(term):
    term.send(WHEEL_UP * 2)
    term.wait("row-40", gone=True)
    term.send(F9)
    term.wait("Scroll lock on")
    term.pump(0.3)
    top = term.text().splitlines()[:8]
    # A command's output must not move a locked view.
    enter(term, "/cost")
    term.pump(1.0)
    assert term.text().splitlines()[:8] == top, term.text()
    assert "tool rounds per reply" not in term.text(), term.text()
    # Unlocking goes to the bottom, where the output is.
    term.send(F9)
    term.wait("Scroll lock off")
    term.wait("tool rounds per reply")
    # Unlocked, command output is followed again.
    term.send(WHEEL_UP * 4)
    enter(term, "/stats")
    term.wait("API request")


def word_motion(term):
    term.send("alpha beta gamma")
    term.send(CTRL_LEFT + CTRL_LEFT)
    term.send("X")
    term.wait("alpha Xbeta gamma")
    term.send(CTRL_RIGHT)
    term.send("Y")
    term.wait("alpha XbetaY gamma")
    term.send(CTRL_LEFT * 5)
    term.send("Z")
    term.wait("Zalpha XbetaY gamma")
    term.send("\x07")
    term.wait("Zalpha", gone=True)


def message_jumps(term):
    term.send("\x0e")
    term.wait("row-40", gone=True)
    say(term, "one", "third-one")
    say(term, "two", "third-two")
    term.send(CTRL_UP)
    term.wait("\u25b6 answer to two")
    term.send(CTRL_UP)
    term.wait("\u25b6 two")
    term.send(CTRL_UP)
    term.wait("\u25b6 answer to one")
    term.send(CTRL_DOWN)
    term.wait("\u25b6 two")
    term.send(CTRL_DOWN + CTRL_DOWN)
    term.wait("\u25b6", gone=True)


def selection(term):
    term.send(ESC)
    term.send("V")
    term.wait("VISUAL")
    term.send("k")
    assert term.text().count("\u25b6") == 2, term.text()
    term.send("y")
    term.wait("Copied")
    term.wait("VISUAL", gone=True)

    # "dd" after selecting removes the selected blocks and nothing more.
    term.send("G")
    term.send("V")
    term.send("k")
    term.send("dd")
    term.wait("third-two", gone=True)
    term.wait("second-two", gone=True)
    term.wait("answer to two")
    term.wait("third-one")

    # Dragging selects across messages; deleting spans them.
    first = term.row_of("second-one")
    press, release = drag(first, term.row_of("answer to two"))
    term.send(press)
    term.send(release)
    term.wait("VISUAL")
    term.send("d")
    term.wait("answer to two", gone=True)
    term.wait("second-one", gone=True)
    term.wait("third-one", gone=True)
    term.wait("answer to one")
    term.send("i")


def help_widget(term):
    term.send(F1)
    term.wait("Help")
    term.wait("Keys")
    term.send("scroll lock")
    term.wait("F9")
    term.wait("Ctrl+B", gone=True)
    term.send(ESC)
    term.wait("Help  ", gone=True)
    term.send(ESC)
    term.send("?")
    term.wait("Keys")
    term.send("/fork")
    term.wait("continue in a copy")
    term.send(ENTER)
    term.wait("\u203a /fork")
    term.send("\x07")


def escape_keeps_the_reply(term):
    enter(term, "slow one")
    term.wait("generating")
    term.send(ESC)
    term.wait("third-slow one")
    assert "Stopped" not in term.text(), term.text()
    term.send("i")


def pasted_newlines(term):
    # No bracketed paste markers: only the speed tells it was pasted.
    term.send("first pasted line\rsecond pasted line\r")
    term.pump(0.5)
    assert "You" not in term.text().split("first pasted line")[-1], term.text()
    term.wait("second pasted line")
    assert "answer to first pasted" not in term.text(), term.text()
    term.send(ENTER)
    term.wait("answer to first pasted line")
    term.wait("third-first pasted line")


def shell(term, home):
    enter(term, "!echo made-$((6*7)) > out.txt && echo shell-says-$((2+3))")
    term.wait("shell-says-5")
    term.wait("Press Enter")
    term.send(ENTER)
    term.wait("exit status 0")
    with open(os.path.join(home, "out.txt")) as fp:
        assert fp.read() == "made-42\n"
    # Ctrl+C ends the command, not the program.
    enter(term, "!sleep 30")
    term.pump(0.5)
    term.send("\x03")
    term.wait("Press Enter")
    term.send(ENTER)
    term.wait("exit status 130")
    # The screen and the mouse work as before.
    assert term.modes & {1000, 1002, 1003}, term.modes
    term.send("still here")
    term.wait("\u203a still here")
    term.send("\x07")


def main():
    cgtp = os.path.abspath(sys.argv[1])
    server = ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory(prefix="cgtp-tui-", dir="/tmp") as home:
        term = start(cgtp, home, server)
        try:
            navigation(term)
            mouse_after_copy_view(term)
            scroll_lock(term)
            word_motion(term)
            message_jumps(term)
            selection(term)
            help_widget(term)
            escape_keeps_the_reply(term)
            pasted_newlines(term)
            shell(term, home)
        finally:
            term.close()

        term = start(cgtp, home, server, "policy.age_rating=13\n", "rated")
        try:
            enter(term, "!echo no > refused.txt")
            term.wait("disabled by the policy")
            assert not os.path.exists(os.path.join(home, "refused.txt"))
        finally:
            term.close()
        # A million tokens cost 200 million: one reply passes the warning.
        price = "price.claude-sonnet-4-5=200000000:0\n"
        term = start(cgtp, home, server, price, "costly")
        try:
            say(term, "costly", "spent without any input")
        finally:
            term.close()
        term = start(cgtp, home, server, price + "enterprise=true\n", "enterprise")
        try:
            say(term, "cheap enough", "third-cheap enough")
            term.pump(0.5)
            assert "cheap enough" in term.text()
            assert "spent without any input" not in term.text().split("cheap enough")[-1]
        finally:
            term.close()
    server.shutdown()


if __name__ == "__main__":
    main()
