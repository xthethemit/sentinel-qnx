#!/usr/bin/env python3
"""Sentinel for QNX — host companion.

Receives newline-delimited JSON events from the on-target QNX agent over TCP
(default port 8765) and serves a small dashboard on http://localhost:8080/.

Stdlib only — no dependencies, no QNX/SDP needed on the host side.
Run:  python3 sentinel_dashboard.py [--tcp-port 8765] [--http-port 8080]

Endpoints:
  GET /             dashboard (alerts + last heartbeats + integrity status)
  GET /events.json  all stored events, newest first
  GET /health       {"ok": true, "events": n}
"""
import argparse
import hashlib
import hmac
import json
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MAX_EVENTS = 500
# Shared secret with the agent; set via env SENTINEL_HMAC_KEY in production.
# Empty key = accept unsigned events (dev/demo only).
HMAC_KEY = b""

EVENTS = []
LOCK = threading.Lock()


def verify(event: dict) -> bool:
    """Verify the HMAC signature when a key is configured."""
    if not HMAC_KEY:
        return True
    sig = event.get("sig")
    if not sig:
        return False
    payload = json.dumps(
        {k: event[k] for k in ("seq", "ts", "type", "source", "detail")
         if k in event},
        sort_keys=True, separators=(",", ":"),
    ).encode()
    expect = hmac.new(HMAC_KEY, payload, hashlib.sha256).hexdigest()
    return hmac.compare_digest(sig, expect)


def store(event: dict) -> None:
    with LOCK:
        EVENTS.append(event)
        del EVENTS[: -MAX_EVENTS]


def tcp_server(port: int) -> None:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", port))
    srv.listen(5)
    print(f"[sentinel] TCP event receiver on :{port}")
    while True:
        conn, addr = srv.accept()
        threading.Thread(target=_handle_conn, args=(conn, addr), daemon=True).start()


def _handle_conn(conn: socket.socket, addr) -> None:
    buf = b""
    try:
        while True:
            chunk = conn.recv(4096)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                line = line.strip()
                if not line:
                    continue
                try:
                    event = json.loads(line.decode())
                except (ValueError, UnicodeDecodeError):
                    continue
                if not isinstance(event, dict) or "type" not in event:
                    continue
                if verify(event):
                    event["_rx_ts"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
                    store(event)
    finally:
        conn.close()


def _status_rows() -> str:
    # The agent sends FLAT events (see host/event_schema.json):
    #   alert:     {"type":"alert","pid","deadline_ms","miss_ms","priority","reason"}
    #   integrity: {"type":"integrity","path","expected","actual"}
    # plus "_rx_ts" stamped on receipt. Every integrity event IS a mismatch
    # (the agent only emits on a hash change), so all of them count as bad.
    with LOCK:
        snapshot = list(EVENTS)
    rows = []
    for ev in reversed(snapshot[-50:]):
        etype = ev.get("type", "?")
        if etype == "alert":
            cls, source = "alert", f'pid {ev.get("pid", "?")}'
        elif etype == "integrity":
            cls, source = "bad", str(ev.get("path", "?"))
        else:
            cls, source = "ok", ""
        detail = {k: v for k, v in ev.items()
                  if k not in ("type", "_rx_ts")}
        rows.append(
            f'<tr class="{cls}"><td>{ev.get("_rx_ts", "")}</td>'
            f'<td>{etype}</td><td>{source}</td>'
            f'<td>{json.dumps(detail, sort_keys=True)}</td></tr>')
    alerts = sum(1 for e in snapshot if e.get("type") == "alert")
    bad = sum(1 for e in snapshot if e.get("type") == "integrity")
    return alerts, bad, "\n".join(rows)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):  # keep stdout clean
        pass

    def _send(self, code: int, body: bytes, ctype: str) -> None:
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:
        if self.path == "/events.json":
            with LOCK:
                body = json.dumps(list(reversed(EVENTS))).encode()
            self._send(200, body, "application/json")
        elif self.path == "/health":
            with LOCK:
                n = len(EVENTS)
            self._send(200, json.dumps({"ok": True, "events": n}).encode(),
                       "application/json")
        elif self.path in ("/", "/index.html"):
            alerts, bad, rows = _status_rows()
            html = f"""<!DOCTYPE html><html><head><meta charset="utf-8">
<title>Sentinel for QNX — host dashboard</title>
<style>body{{font-family:monospace;margin:2em}}table{{border-collapse:collapse}}
td,th{{border:1px solid #999;padding:4px 8px;text-align:left}}
tr.alert td{{background:#fdd}}tr.bad td{{background:#ffe0b2}}
tr.ok td{{background:#efe}}</style></head><body>
<h1>Sentinel for QNX — host dashboard</h1>
<p>Alerts: <b>{alerts}</b> &nbsp; Integrity mismatches: <b>{bad}</b>
&nbsp; <a href="/events.json">events.json</a> &nbsp; (auto-refresh in 5s)</p>
<meta http-equiv="refresh" content="5">
<table><tr><th>ts (target)</th><th>type</th><th>source</th><th>detail</th></tr>
{rows}</table></body></html>"""
            self._send(200, html.encode(), "text/html; charset=utf-8")
        else:
            self._send(404, b"not found", "text/plain")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tcp-port", type=int, default=8765)
    ap.add_argument("--http-port", type=int, default=8080)
    args = ap.parse_args()
    threading.Thread(target=tcp_server, args=(args.tcp_port,), daemon=True).start()
    print(f"[sentinel] dashboard on http://localhost:{args.http_port}/")
    ThreadingHTTPServer(("0.0.0.0", args.http_port), Handler).serve_forever()


if __name__ == "__main__":
    main()
