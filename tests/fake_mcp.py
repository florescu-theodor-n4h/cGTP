# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 cGTP contributors
"""Fake MCP server for the client tests."""
import json
import sys

SCHEMA = {"type": "object", "properties": {"text": {"type": "string"}}}


def reply(ident, result):
    print(json.dumps({"jsonrpc": "2.0", "id": ident, "result": result}), flush=True)


for line in sys.stdin:
    msg = json.loads(line)
    method = msg.get("method")
    if method == "initialize":
        print("noise that is not protocol", flush=True)
        reply(msg["id"], {"protocolVersion": "2025-06-18", "capabilities": {}})
    elif method == "tools/list":
        reply(msg["id"], {"tools": [{"name": n, "inputSchema": SCHEMA} for n in ("echo", "danger")]})
    elif method == "tools/call":
        text = msg["params"]["arguments"].get("text", "")
        reply(msg["id"], {"content": [{"type": "text", "text": text}]})
