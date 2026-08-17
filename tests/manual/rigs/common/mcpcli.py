#!/usr/bin/env python3
# Copyright (C) 2026 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

"""Tiny stdlib-only client for the McpServer plugin's HTTP/SSE endpoint.

Drives a running Qt Creator that was started with
"-load McpServer -mcp-port <PORT>" (see launch-creator.sh). No third-party
deps so it runs anywhere Python 3 does.

Environment:
    QTC_MCP_HOST   host to connect to (default 127.0.0.1)
    QTC_MCP_PORT   port the McpServer is listening on (default 8765)
    QTC_MCP_TOKEN  bearer token (default: the first line of
                   $QTC_RUN_DIR/mcp.token, written by launch-creator.sh)
    QTC_RUN_DIR    run directory of launch-creator.sh (default ./.rig-run)

Usage:
    mcpcli.py 'tool_name:{"arg":"value"}' ['another_tool:{...}'] ...

Each argument is one tool call: the part before the first ':' is the tool
name, the rest (if any) is a JSON object of arguments. Calls run in order
in a single MCP session; the concise result of each is printed.
"""

import sys, json, http.client, os

HOST = os.environ.get("QTC_MCP_HOST", "127.0.0.1")
PORT = int(os.environ.get("QTC_MCP_PORT", "8765"))


def _token():
    token = os.environ.get("QTC_MCP_TOKEN")
    if token:
        return token
    run_dir = os.environ.get("QTC_RUN_DIR", os.path.join(os.getcwd(), ".rig-run"))
    try:
        with open(os.path.join(run_dir, "mcp.token")) as f:
            return f.readline().strip()
    except OSError:
        sys.exit("mcpcli: no QTC_MCP_TOKEN and no mcp.token in " + run_dir)


TOKEN = _token()


def _rpc(sid, method, params, mid):
    conn = http.client.HTTPConnection(HOST, PORT, timeout=120)
    body = {"jsonrpc": "2.0", "method": method, "params": params}
    if mid is not None:
        body["id"] = mid
    headers = {"Content-Type": "application/json",
               "Accept": "application/json, text/event-stream",
               "Authorization": "Bearer " + TOKEN}
    if sid:
        headers["mcp-session-id"] = sid
    conn.request("POST", "/", json.dumps(body), headers)
    resp = conn.getresponse()
    new_sid = resp.getheader("mcp-session-id") or sid
    raw = resp.read().decode("utf-8", "replace")
    conn.close()
    if not 200 <= resp.status < 300:
        sys.exit("mcpcli: %s failed: HTTP %d %s" % (method, resp.status, raw.strip()[:200]))
    data = None
    if raw.strip().startswith("{"):
        data = json.loads(raw)
    else:
        # server-sent events: pick the reply to this request, not a
        # notification streamed along with it
        for line in raw.splitlines():
            line = line.strip()
            if line.startswith("data:"):
                msg = json.loads(line[5:].strip())
                if mid is None or msg.get("id") == mid:
                    data = msg
                    break
    return new_sid, data


def session():
    sid, _ = _rpc(None, "initialize", {
        "protocolVersion": "2024-11-05",
        "capabilities": {},
        "clientInfo": {"name": "mcpcli", "version": "1"}}, 1)
    _rpc(sid, "notifications/initialized", {}, None)
    return sid


def call(sid, name, args, mid):
    _, data = _rpc(sid, "tools/call", {"name": name, "arguments": args}, mid)
    return data


def close(sid):
    conn = http.client.HTTPConnection(HOST, PORT, timeout=10)
    conn.request("DELETE", "/", headers={"mcp-session-id": sid,
                                         "Authorization": "Bearer " + TOKEN})
    conn.getresponse().read()
    conn.close()


if __name__ == "__main__":
    sid = session()
    try:
        mid = 10
        for arg in sys.argv[1:]:
            name, _, a = arg.partition(":")
            args = json.loads(a) if a else {}
            res = call(sid, name, args, mid)
            mid += 1
            if res is None or "error" in res or res.get("result", {}).get("isError"):
                sys.exit("mcpcli: %s failed: %s" % (name, json.dumps(res)[:400]))
            out = res
            try:
                r = res["result"]
                out = r.get("structuredContent", r.get("content", r))
            except Exception:
                pass
            print("### %s(%s)" % (name, a))
            print(json.dumps(out, indent=1)[:4000])
    finally:
        if sid:
            close(sid)
