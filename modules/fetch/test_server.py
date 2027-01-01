# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Local pages for test_fetch: writes its port to argv[1] and serves."""
import gzip
import os
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PAGE = b"""<!DOCTYPE html><html><head><title>Fixture &amp; page</title>
<style>p { color: red }</style><script>var secret = "<p>not text</p>";</script></head>
<body><!-- hidden comment --><h1>Heading</h1>
<p>Some   spaced
text &lt;here&gt; &#233;&#x21;</p>
<ul><li><a href="/next?a=1&amp;b=2" title="x>y">Next page</a></li>
<li><a href="#top">top</a></li></ul>
<pre>  keep
    this</pre></body></html>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, status, kind, body, extra=()):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        for name, value in extra:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def redirect(self, where):
        self.reply(302, "text/plain", b"moved", [("Location", where)])

    def do_GET(self):
        port = self.server.server_address[1]
        path = self.path.split("?")[0]
        if path == "/page":
            self.reply(200, "text/html; charset=utf-8", PAGE)
        elif path == "/gzip":
            self.reply(200, "text/plain", gzip.compress(b"z" * 100000),
                       [("Content-Encoding", "gzip")])
        elif path == "/redirect":
            self.redirect("/page")
        elif path == "/to-private":
            self.redirect("http://localhost:%d/page" % port)
        elif path == "/to-file":
            self.redirect("file:///etc/passwd")
        elif path == "/loop":
            self.redirect("/loop")
        elif path == "/binary":
            self.reply(200, "application/octet-stream", b"\x00\x01\x02")
        elif path == "/disguised":
            self.reply(200, "text/plain", b"ab\x00cd")
        elif path == "/json":
            self.reply(200, "application/problem+json", b'{"ok": true}')
        elif path == "/slow":
            time.sleep(5)
            self.reply(200, "text/plain", b"late")
        else:
            self.reply(404, "text/plain", b"no such page")


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
server.daemon_threads = True
with open(sys.argv[1] + ".tmp", "w") as out:
    out.write(str(server.server_address[1]))
os.rename(sys.argv[1] + ".tmp", sys.argv[1])
server.serve_forever()
