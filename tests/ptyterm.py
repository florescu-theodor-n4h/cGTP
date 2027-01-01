# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""A program on a pseudo terminal with a small screen emulator.

Just enough of the xterm sequences ncurses writes to read the screen back.
"""
import codecs
import fcntl
import os
import pty
import re
import select
import signal
import struct
import termios
import time

CSI = re.compile(r"\x1b\[([?>=]?)([0-9;]*)([ -/]*)([@-~])")


class Terminal:
    def __init__(self, argv, env, cwd, rows=24, cols=80):
        self.rows, self.cols = rows, cols
        self.cells = [[" "] * cols for _ in range(rows)]
        self.y = self.x = 0
        self.top, self.bottom = 0, rows - 1
        self.last = " "
        self.rest = ""
        self.raw = ""
        self.modes = set()
        self.decode = codecs.getincrementaldecoder("utf-8")("replace")
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(cwd)
            os.execve(argv[0], argv, env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    # -- input and waiting -------------------------------------------------

    def send(self, data):
        os.write(self.fd, data.encode() if isinstance(data, str) else data)
        self.pump(0.15)

    def pump(self, seconds):
        end = time.time() + seconds
        while True:
            left = end - time.time()
            if not select.select([self.fd], [], [], max(left, 0))[0]:
                return
            try:
                data = os.read(self.fd, 65536)
            except OSError:
                return
            if not data:
                return
            self.feed(self.decode.decode(data))
            if left <= 0:
                return

    def wait(self, needle, seconds=15, gone=False):
        end = time.time() + seconds
        while time.time() < end:
            if (needle in self.text()) != gone:
                return
            self.pump(0.1)
        raise AssertionError(f"{'still' if gone else 'no'} {needle!r} on screen:\n{self.text()}")

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)

    def row_of(self, needle):
        for number, row in enumerate(self.cells):
            if needle in "".join(row):
                return number
        raise AssertionError(f"no {needle!r} on screen:\n{self.text()}")

    def close(self):
        try:
            os.kill(self.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        os.waitpid(self.pid, 0)
        os.close(self.fd)

    # -- output ------------------------------------------------------------

    def scroll(self, count, top):
        region = self.cells[top:self.bottom + 1]
        blank = [[" "] * self.cols for _ in range(min(abs(count), len(region)))]
        if count > 0:
            region = region[len(blank):] + blank
        else:
            region = blank + region[:len(region) - len(blank)]
        self.cells[top:self.bottom + 1] = region

    def down(self):
        if self.y == self.bottom:
            self.scroll(1, self.top)
        elif self.y < self.rows - 1:
            self.y += 1

    def put(self, ch):
        if self.x >= self.cols:
            self.x = 0
            self.down()
        self.cells[self.y][self.x] = ch
        self.x += 1
        self.last = ch

    def erase(self, y, start, end):
        self.cells[y][start:end] = [" "] * (end - start)

    def control(self, private, args, final):
        values = [int(v) if v else 0 for v in args.split(";")] if args else []
        n = values[0] if values and values[0] else 1
        row = self.cells[self.y]
        if private:
            if final in "hl":
                for v in values:
                    # Any of the tracking modes replaces or ends the others.
                    if v in (1000, 1002, 1003):
                        self.modes -= {1000, 1002, 1003}
                    if final == "h":
                        self.modes.add(v)
                    else:
                        self.modes.discard(v)
            return
        if final in "Hf":
            self.y = min(max(n, 1), self.rows) - 1
            self.x = min(max(values[1] if len(values) > 1 else 1, 1), self.cols) - 1
        elif final == "A":
            self.y = max(self.y - n, 0)
        elif final == "B":
            self.y = min(self.y + n, self.rows - 1)
        elif final == "C":
            self.x = min(self.x + n, self.cols - 1)
        elif final == "D":
            self.x = max(self.x - n, 0)
        elif final == "G":
            self.x = min(n, self.cols) - 1
        elif final == "d":
            self.y = min(n, self.rows) - 1
        elif final == "J":
            mode = values[0] if values else 0
            if mode == 0:
                self.erase(self.y, self.x, self.cols)
                rows = range(self.y + 1, self.rows)
            elif mode == 1:
                self.erase(self.y, 0, self.x + 1)
                rows = range(self.y)
            else:
                rows = range(self.rows)
            for y in rows:
                self.erase(y, 0, self.cols)
        elif final == "K":
            mode = values[0] if values else 0
            self.erase(self.y, self.x if mode == 0 else 0,
                       self.x + 1 if mode == 1 else self.cols)
        elif final == "X":
            self.erase(self.y, self.x, min(self.x + n, self.cols))
        elif final == "P":
            del row[self.x:self.x + n]
            row += [" "] * (self.cols - len(row))
        elif final == "@":
            row[self.x:self.x] = [" "] * n
            del row[self.cols:]
        elif final == "b":
            for _ in range(n):
                self.put(self.last)
        elif final in "LM" and self.top <= self.y <= self.bottom:
            self.scroll(-n if final == "L" else n, self.y)
        elif final in "ST":
            self.scroll(n if final == "S" else -n, self.top)
        elif final == "r":
            self.top = (values[0] if values and values[0] else 1) - 1
            self.bottom = (values[1] if len(values) > 1 and values[1] else self.rows) - 1
            self.y = self.x = 0

    def feed(self, data):
        self.raw += data
        data = self.rest + data
        self.rest = ""
        i = 0
        while i < len(data):
            ch = data[i]
            if ch == "\x1b":
                match = CSI.match(data, i)
                if match:
                    self.control(match[1], match[2], match[4])
                    i = match.end()
                    continue
                if len(data) - i < 2 or data[i + 1] == "[":
                    self.rest = data[i:]
                    return
                if data[i + 1] == "]":
                    end = data.find("\x07", i)
                    if end < 0:
                        self.rest = data[i:]
                        return
                    i = end + 1
                elif data[i + 1] in "()":
                    if len(data) - i < 3:
                        self.rest = data[i:]
                        return
                    i += 3
                else:
                    if data[i + 1] == "M":
                        if self.y == self.top:
                            self.scroll(-1, self.top)
                        else:
                            self.y -= 1
                    i += 2
                continue
            if ch == "\r":
                self.x = 0
            elif ch == "\n":
                self.down()
            elif ch == "\b":
                self.x = max(self.x - 1, 0)
            elif ch == "\t":
                self.x = min((self.x // 8 + 1) * 8, self.cols - 1)
            elif ch >= " " and ch != "\x7f":
                self.put(ch)
            i += 1
