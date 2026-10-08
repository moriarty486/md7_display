#!/usr/bin/env python3
"""Factory diagnostics harness for Board A (Settings -> Diagnostics page).

Drives the on-device factory self-test from the host over the USB console
(the same /dev/secondary channel the "cap" capture uses):

    diag   -> open the Diagnostics page (switches to Settings if needed)
    dfake  -> run the simulated first self-test (all 12 piano keys are
              injected through the real key handler) and record the result
    dauto  -> auto-run EVERY step (keys, buttons, screen colours, WS2812
              patterns, USB/links, ES8388, speaker tone, motor spin) and
              record one result per step plus a summary
    dres   -> re-print the last recorded results

The device answers with machine-readable lines:

    I (123) DIAG: DIAG_RESULT seq=1 test=keys seen=17/17 injected=1 pass=1
    I (456) DIAG: DIAG_SUMMARY seq=1 total=9 pass=7 fail=0 manual=2

Usage (one-shot):
    python3 scripts/diag_harness.py open
    python3 scripts/diag_harness.py fake-keys
    python3 scripts/diag_harness.py auto
    python3 scripts/diag_harness.py status

Usage (socket server — serial stays open, multiple clients):
    python3 scripts/diag_harness.py serve --listen 127.0.0.1:8765
    printf '{"cmd":"open"}\\n'      | nc 127.0.0.1 8765
    printf '{"cmd":"fake_keys"}\\n' | nc 127.0.0.1 8765
    printf '{"cmd":"auto"}\\n'      | nc 127.0.0.1 8765

Every result is appended to --record (default build/diag_harness_results.jsonl).
"""

import argparse
import json
import os
import re
import socketserver
import sys
import threading
import time

try:
    import serial
except ImportError:
    sys.exit("pyserial required: pip3 install pyserial")

DEFAULT_PORT = "/dev/cu.usbmodem11401"
DEFAULT_RECORD = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "build", "diag_harness_results.jsonl")

RESULT_RE = re.compile(r"DIAG_RESULT\s+(.*)")
SUMMARY_RE = re.compile(r"DIAG_SUMMARY\s+(.*)")

# cmd -> (console line, expected reply marker, timeout s, settle s)
COMMANDS = {
    "open":      ("diag",  "DIAG: page open", 15.0, 0.0),
    "fake_keys": ("dfake", "DIAG_RESULT",     20.0, 0.5),
    "auto":      ("dauto", "DIAG_SUMMARY",    90.0, 0.5),
    "status":    ("dres",  "DIAG_RESULT",     10.0, 0.8),
    "fn":        ("dfn",   "requested by harness", 8.0, 0.4),
    "chigh":     ("dch",   "requested by harness", 8.0, 0.4),
}
# "goto" (socket: {"cmd":"goto","step":N}, N = 0-8) parks the page on one
# panel; "chigh" runs/re-runs the current check (device console "dch");
# "fn" presses Fn, cycling to the next check (device console "dfn"); "key"
# presses a piano key ({"cmd":"key","n":0-9} → device console "dkeyN").


def parse_kv(match):
    """'seq=1 page=1 ...' -> dict (numbers decoded, everything else text)."""
    if not match:
        return None
    out = {}
    for token in match.group(1).split():
        if "=" not in token:
            continue
        key, value = token.split("=", 1)
        out[key] = int(value) if value.lstrip("-").isdigit() else value
    return out


def parse_log(log):
    """Collect every DIAG_RESULT line plus the DIAG_SUMMARY (if present)."""
    results = []
    summary = None
    for line in log:
        if "DIAG_RESULT" in line:
            parsed = parse_kv(RESULT_RE.search(line))
            if parsed:
                results.append(parsed)
        elif "DIAG_SUMMARY" in line:
            summary = parse_kv(SUMMARY_RE.search(line))
    return results, summary


class Board:
    """Serial link to Board A with a background line reader."""

    def __init__(self, port, baud=115200):
        self.ser = serial.Serial(port, baud, timeout=0.2)
        self.lines = []
        self.lock = threading.Lock()          # one command at a time
        self._cv = threading.Condition()
        self._stop = False
        self._reader = threading.Thread(target=self._read_loop, daemon=True)
        self._reader.start()

    def close(self):
        self._stop = True
        self._reader.join(timeout=1.0)
        self.ser.close()

    def _read_loop(self):
        buf = b""
        while not self._stop:
            try:
                data = self.ser.read(256)
            except Exception:
                time.sleep(0.05)
                continue
            if not data:
                continue
            buf += data
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("utf-8", "replace").rstrip("\r")
                with self._cv:
                    self.lines.append(line)
                    if len(self.lines) > 2000:
                        self.lines = self.lines[-1000:]
                    self._cv.notify_all()

    def _wait(self, marker, start, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            with self._cv:
                for line in self.lines[start:]:
                    if marker in line:
                        return line
                self._cv.wait(0.1)
        return None

    def command(self, line, expect, timeout, retries=2, settle=0.0):
        """Send one console line, wait for the expected reply marker."""
        for attempt in range(retries + 1):
            with self.lock:
                start = len(self.lines)
                self.ser.write((line + "\n").encode())
                reply = self._wait(expect, start, timeout)
                if reply is not None:
                    if settle:
                        time.sleep(settle)   # let multi-line replies land
                    log = list(self.lines[start:])
                    return reply, log
            if attempt < retries:
                time.sleep(1.0)
        return None, list(self.lines[start:])

    def run(self, name, extra=None):
        """Execute a named harness command; returns a response dict."""
        if name == "raw":
            line = (extra or {}).get("line", "")
            marker = (extra or {}).get("expect", "")
            reply, log = self.command(line, marker, 5.0)
            return {"ok": reply is not None, "cmd": "raw", "line": reply,
                    "results": [], "summary": None, "log": log[-30:]}
        if name == "key":
            n = (extra or {}).get("n", 0)
            try:
                n = int(n)
            except (TypeError, ValueError):
                return {"ok": False, "error": "n must be an integer 0-9"}
            if not 0 <= n <= 9:
                return {"ok": False, "error": "n must be 0-9 (C..A)"}
            reply, log = self.command("dkey%d" % n, "requested by harness",
                                      8.0, settle=0.4)
            return {"ok": reply is not None, "cmd": "key", "line": reply,
                    "results": [], "summary": None, "log": log[-30:]}
        if name == "goto":
            step = (extra or {}).get("step", 0)
            try:
                step = int(step)
            except (TypeError, ValueError):
                return {"ok": False, "error": "step must be an integer 0-9"}
            if not 0 <= step <= 8:
                return {"ok": False, "error": "step must be 0-8"}
            reply, log = self.command("dgo%d" % step, "parked on step", 8.0,
                                      settle=0.4)
            return {"ok": reply is not None, "cmd": "goto", "line": reply,
                    "results": [], "summary": None, "log": log[-30:]}
        if name not in COMMANDS:
            return {"ok": False, "error": "unknown command '%s'" % name,
                    "known": sorted(COMMANDS) + ["goto", "raw"]}
        line, marker, timeout, settle = COMMANDS[name]
        reply, log = self.command(line, marker, timeout, settle=settle)
        results, summary = parse_log(log)
        return {"ok": reply is not None, "cmd": name, "line": reply,
                "results": results, "summary": summary, "log": log[-30:]}


def record(path, response):
    """Append one JSON record per result/summary (skips plain commands)."""
    if not path:
        return
    stamp = {"ts": time.time(), "time": time.strftime("%Y-%m-%dT%H:%M:%S"),
             "cmd": response.get("cmd")}
    entries = []
    for result in response.get("results") or []:
        entries.append(dict(stamp, kind="result", result=result))
    if response.get("summary"):
        entries.append(dict(stamp, kind="summary", result=response["summary"]))
    if not entries:
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a") as handle:
        for entry in entries:
            handle.write(json.dumps(entry) + "\n")


def print_response(response):
    if response.get("summary"):
        print("SUMMARY:", json.dumps(response["summary"]))
    for result in response.get("results") or []:
        print("RESULT :", json.dumps(result))
    if not response.get("results") and response.get("line"):
        print(response["line"])
    if not response.get("ok"):
        print("FAILED:", json.dumps({k: v for k, v in response.items()
                                     if k not in ("log", "results")}),
              file=sys.stderr)
        for line in response.get("log", [])[-10:]:
            print("  |", line, file=sys.stderr)


def serve(board, listen, record_path):
    host, _, port = listen.rpartition(":")
    host = host or "127.0.0.1"

    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            raw = self.rfile.readline(4096).decode("utf-8", "replace").strip()
            if not raw:
                return
            try:
                request = json.loads(raw)
            except json.JSONDecodeError:
                self.wfile.write(b'{"ok": false, "error": "bad json"}\n')
                return
            response = board.run(request.get("cmd", ""), request)
            record(record_path, response)
            self.wfile.write((json.dumps(response) + "\n").encode())

    class Server(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    with Server((host, int(port)), Handler) as server:
        print("diag harness socket on %s:%s (serial %s)" %
              (host, port, board.ser.port), flush=True)
        print("commands: open, fake_keys, auto, status, raw", flush=True)
        server.serve_forever()


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", default=DEFAULT_PORT, help="serial port")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--record", default=DEFAULT_RECORD,
                        help="JSONL result record (default: %s)" % DEFAULT_RECORD)
    sub = parser.add_subparsers(dest="action", required=True)
    sub.add_parser("open", help="open the diagnostics page")
    sub.add_parser("fake-keys", help="run the fake first self-test (keys)")
    sub.add_parser("auto", help="auto-run every self-test step")
    sub.add_parser("status", help="print the last recorded results")
    srv = sub.add_parser("serve", help="serve a JSON socket")
    srv.add_argument("--listen", default="127.0.0.1:8765")
    args = parser.parse_args()

    board = Board(args.port, args.baud)
    try:
        if args.action == "serve":
            serve(board, args.listen, args.record)
            return
        name = {"fake-keys": "fake_keys"}.get(args.action, args.action)
        response = board.run(name)
        record(args.record, response)
        print_response(response)
        sys.exit(0 if response.get("ok") else 1)
    finally:
        if args.action != "serve":
            board.close()


if __name__ == "__main__":
    main()
