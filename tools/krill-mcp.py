#!/usr/bin/env python3
"""krill-mcp: Krill's tools (run_command, write_file) as an MCP server over stdio.

In subscription mode the bridge runs the user's own Claude Code (`claude -p`),
which starts this server. Each tool call is handed to the bridge through a local
unix socket; the bridge asks Krill to carry it out, and Krill asks the user.
Standard library only.

Usage: krill-mcp.py <bridge-tool-socket>
"""

import json
import socket
import sys


def tools() -> list:
    """The tool list, fetched from the bridge so it's defined in one place."""
    return call({"list": True})["tools"]


def call(request: dict) -> dict:
    with socket.socket(socket.AF_UNIX) as s:
        s.connect(sys.argv[1])
        s.sendall(json.dumps(request).encode() + b"\n")
        data = b""
        while not data.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                break
            data += chunk
    return json.loads(data)


def reply(msg_id, result=None, error=None) -> None:
    out = {"jsonrpc": "2.0", "id": msg_id}
    if error:
        out["error"] = error
    else:
        out["result"] = result
    sys.stdout.write(json.dumps(out) + "\n")
    sys.stdout.flush()


def main() -> None:
    for line in sys.stdin:
        if not line.strip():
            continue
        msg = json.loads(line)
        method, msg_id = msg.get("method"), msg.get("id")
        if msg_id is None:
            continue  # notifications need no answer
        params = msg.get("params") or {}
        if method == "initialize":
            reply(msg_id, {
                "protocolVersion": params.get("protocolVersion", "2025-06-18"),
                "capabilities": {"tools": {}},
                "serverInfo": {"name": "krill", "version": "0.3"},
            })
        elif method == "tools/list":
            reply(msg_id, {"tools": tools()})
        elif method == "tools/call":
            try:
                r = call({"name": params.get("name"), "arguments": params.get("arguments") or {}})
            except OSError as e:
                r = {"text": f"Krill bridge unreachable: {e}", "is_error": True}
            reply(msg_id, {"content": [{"type": "text", "text": r["text"]}], "isError": r["is_error"]})
        elif method == "ping":
            reply(msg_id, {})
        else:
            reply(msg_id, error={"code": -32601, "message": f"unknown method {method}"})


if __name__ == "__main__":
    main()
