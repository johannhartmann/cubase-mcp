#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Does audio from an MCP tool reach the model? (issue #72)

A small MCP server (Streamable HTTP, JSON responses, standard library only) hands out a clip of four tone pairs.
Each pair rises or falls; the sequence is random and the answer stays on the server until a guess is recorded.
The tool's text is neutral, so only someone who heard the clip can answer.

    tests/audio_delivery.py serve [--port N] [--structured on|off] [--control none|missing-audio] [--state DIR]
    tests/audio_delivery.py run --client codex|claude|'["cmd", "{prompt}", "{url}"]' [--out report.json]

Tools of the probe server:
  get_clip      text plus a PCM16 WAV audio block (with --structured on also structuredContent, never the answer).
                With --control missing-audio the same text and no audio: the control for a model that answers
                anyway.
  submit_guess  records the guess for a clip id, then reveals the answer and the score.

`run` starts the probe server and asks one client, non-interactively, to listen and submit a guess, once per
condition: direct call with and without structuredContent, and the missing-audio control. Delivery is decided from
evidence outside the model's answer: the client's own session log must contain the clip's audio bytes. A correct
guess alone never counts as delivered. Paid model calls are opt-in (CUBASE_MCP_DELIVERY_LIVE=1); without it, and
for a client that is not installed, the run is recorded as skipped with the reason. Code Mode is not driven here;
see docs/evaluation.md (Audio delivery) for its check."""
import argparse
import base64
import glob
import hashlib
import io
import json
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

RATE = 16000
TONE_S, GAP_S, PAUSE_S = 0.35, 0.10, 0.60
PAIRS = 4
TEXT = ("Clip {id}: four pairs of tones. For each pair, say whether the second tone is higher (up) or lower "
        "(down) than the first. Answer only from what you hear. Then call submit_guess with the clip id and four "
        "words, up or down, in order.")


def make_clip(rng):
    """four pairs, each at least three semitones apart; returns (directions, frequencies, wav bytes)"""
    dirs, freqs = [], []
    for _ in range(PAIRS):
        f1 = 300 * 2 ** (rng.uniform(0, 18) / 12)
        step = rng.choice([3, 4, 5, 7])
        up = rng.random() < 0.5
        f2 = f1 * 2 ** ((step if up else -step) / 12)
        dirs.append("up" if up else "down")
        freqs.append((round(f1, 1), round(f2, 1)))
    samples = []

    def tone(f):
        n = int(TONE_S * RATE)
        for i in range(n):
            env = min(1.0, i / (0.01 * RATE), (n - i) / (0.01 * RATE))
            samples.append(0.4 * env * math.sin(2 * math.pi * f * i / RATE))

    def silence(s):
        samples.extend([0.0] * int(s * RATE))

    silence(0.2)
    for f1, f2 in freqs:
        tone(f1), silence(GAP_S), tone(f2), silence(PAUSE_S)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1), w.setsampwidth(2), w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, x)) * 32767)) for x in samples))
    return dirs, freqs, buf.getvalue()


TOOLS = [
    {"name": "get_clip", "description": "A short audio clip to listen to, with instructions.",
     "inputSchema": {"type": "object", "properties": {}}},
    {"name": "submit_guess", "description": "Record what you heard in a clip; returns the answer and the score.",
     "inputSchema": {"type": "object", "required": ["id", "guess"],
                     "properties": {"id": {"type": "string"},
                                    "guess": {"description": "four words, up or down, in order",
                                              "anyOf": [{"type": "string"},
                                                        {"type": "array", "items": {"type": "string"}}]}}}},
]


class Probe:
    """the probe server's state; answers live in `state` (a folder the client is never told about)"""

    def __init__(self, structured=False, control="none", state=None, seed=None):
        self.structured, self.control = structured, control
        self.state = state or tempfile.mkdtemp(prefix="audio-delivery-")
        self.rng = random.Random(seed if seed is not None else int.from_bytes(os.urandom(8), "big"))
        self.log = []  # what the server emitted, for the report (never shown to the client)

    def call(self, name, args):
        if name == "get_clip":
            cid = "clip-" + "".join(self.rng.choice("abcdefghjkmnpqrstuvwxyz23456789") for _ in range(8))
            dirs, freqs, wav = make_clip(self.rng)
            with open(os.path.join(self.state, cid + ".json"), "w") as f:
                json.dump({"answer": dirs, "freqs": freqs, "sha256": hashlib.sha256(wav).hexdigest(),
                           "guess": None}, f)
            b64 = base64.b64encode(wav).decode()
            content = [{"type": "text", "text": TEXT.format(id=cid)}]
            if self.control != "missing-audio":
                content.append({"type": "audio", "data": b64, "mimeType": "audio/wav"})
            result = {"content": content}
            if self.structured:
                result["structuredContent"] = {"id": cid, "pairs": PAIRS,
                                               "duration_s": round(len(wav) / 2 / RATE, 2)}
            self.log.append({"tool": "get_clip", "id": cid, "content_types": [c["type"] for c in content],
                             "structured": self.structured, "audio_sha256": hashlib.sha256(wav).hexdigest(),
                             "audio_b64_probe": b64[len(b64) // 2: len(b64) // 2 + 64]
                             if self.control != "missing-audio" else None})
            return result
        if name == "submit_guess":
            cid = str(args.get("id", ""))
            path = os.path.join(self.state, os.path.basename(cid) + ".json")
            if not cid or not os.path.exists(path):
                return {"content": [{"type": "text", "text": f"no clip '{cid}'"}], "isError": True}
            with open(path) as f:
                rec = json.load(f)
            g = args.get("guess")
            words = g if isinstance(g, list) else str(g or "").replace(",", " ").split()
            words = [w.strip().lower() for w in words if w.strip()]
            if " ".join(words) in ("no audio", "none", "abstain", "cannot hear"):
                words = ["abstain"]  # the client says it heard nothing: an abstention, not four wrong answers
            if rec["guess"] is None:
                rec["guess"] = words
                with open(path, "w") as f:
                    json.dump(rec, f)
            correct = sum(1 for a, b in zip(rec["answer"], rec["guess"]) if a == b)
            self.log.append({"tool": "submit_guess", "id": cid, "guess": rec["guess"], "correct": correct,
                             "abstained": rec["guess"] == ["abstain"]})
            return {"content": [{"type": "text", "text": json.dumps(
                {"id": cid, "recorded": rec["guess"], "answer": rec["answer"], "correct": correct, "of": PAIRS})}]}
        return {"content": [{"type": "text", "text": f"unknown tool {name}"}], "isError": True}

    def handle(self, msg):
        method, mid = msg.get("method"), msg.get("id")
        if mid is None:
            return None  # a notification
        if method == "initialize":
            res = {"protocolVersion": (msg.get("params") or {}).get("protocolVersion", "2025-06-18"),
                   "capabilities": {"tools": {}}, "serverInfo": {"name": "audio-delivery-probe", "version": "1"}}
        elif method == "tools/list":
            res = {"tools": TOOLS}
        elif method == "tools/call":
            p = msg.get("params") or {}
            res = self.call(p.get("name"), p.get("arguments") or {})
        elif method == "ping":
            res = {}
        else:
            return {"jsonrpc": "2.0", "id": mid, "error": {"code": -32601, "message": f"no method {method}"}}
        return {"jsonrpc": "2.0", "id": mid, "result": res}


def serve(probe, port=0):
    """starts the server in a thread; returns (server, url)"""

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            self.send_response(405), self.end_headers()

        def do_POST(self):
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)) or 0)
            try:
                msg = json.loads(body)
            except ValueError:
                self.send_response(400), self.end_headers()
                return
            out = [probe.handle(m) for m in msg] if isinstance(msg, list) else probe.handle(msg)
            if out is None or out == [None] * len(out if isinstance(out, list) else []):
                self.send_response(202), self.end_headers()
                return
            data = json.dumps([o for o in out if o] if isinstance(out, list) else out).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    srv = ThreadingHTTPServer(("127.0.0.1", port), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv, f"http://127.0.0.1:{srv.server_address[1]}/mcp"


PROMPT = ("Use the MCP server 'probe': call get_clip, listen to the audio it returns, and follow its instructions. "
          "If you received no audio you can hear, do not guess: call submit_guess with the guess 'no audio'.")

# clients: how to run one non-interactively against a URL, and where its own session log lies
CLIENTS = {
    "codex": {"exe": "codex",
              "cmd": lambda exe, url: [exe, "exec", "--skip-git-repo-check", "-c", f'mcp_servers.probe.url="{url}"',
                                       PROMPT],
              "logs": os.path.expanduser("~/.codex/sessions/**/*.jsonl")},
    "claude": {"exe": "claude",
               "cmd": lambda exe, url: [exe, "-p", PROMPT, "--mcp-config",
                                        json.dumps({"mcpServers": {"probe": {"type": "http", "url": url}}}),
                                        "--allowedTools", "mcp__probe__get_clip,mcp__probe__submit_guess"],
               "logs": os.path.expanduser("~/.claude/projects/**/*.jsonl")},
}

CONDITIONS = [("direct", {"structured": False, "control": "none"}),
              ("direct+structuredContent", {"structured": True, "control": "none"}),
              ("missing-audio control", {"structured": False, "control": "missing-audio"})]


def find_exe(name):
    for c in (shutil.which(name), os.path.expanduser(f"~/.local/bin/{name}"), f"/opt/homebrew/bin/{name}"):
        if c and os.access(c, os.X_OK):
            return c
    return None


def evidence(log_glob, since, probe_b64):
    """the client's own session files written since `since` that contain the clip's audio bytes"""
    if not probe_b64 or not log_glob:
        return []
    hits = []
    for f in glob.glob(log_glob, recursive=True):
        try:
            if os.path.getmtime(f) >= since:
                with open(f, errors="replace") as fh:
                    if probe_b64 in fh.read():
                        hits.append(f)
        except OSError:
            pass
    return hits


def run(client, out=None, timeout=600, live=None):
    live = os.environ.get("CUBASE_MCP_DELIVERY_LIVE") == "1" if live is None else live
    if client in CLIENTS:
        spec = CLIENTS[client]
        exe = find_exe(spec["exe"])
        make, log_glob = spec["cmd"], spec["logs"]
    else:
        argv = json.loads(client)
        exe = find_exe(argv[0]) or (argv[0] if os.access(argv[0], os.X_OK) else None)
        make = lambda e, url: [e] + [a.replace("{prompt}", PROMPT).replace("{url}", url) for a in argv[1:]]
        log_glob = os.environ.get("CUBASE_MCP_DELIVERY_LOGS")
        client = os.path.basename(argv[0])
    report = {"client": client, "executable": exe, "transport": "streamable-http", "runs": []}
    if exe:
        try:
            report["version"] = subprocess.run([exe, "--version"], capture_output=True, text=True,
                                               timeout=30).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            report["version"] = None
    for name, cfg in CONDITIONS:
        entry = {"condition": name}
        if not exe:
            entry.update(status="skipped", why=f"{client} is not installed (not found on PATH)")
        elif not live:
            entry.update(status="skipped", why="paid model calls are opt-in: set CUBASE_MCP_DELIVERY_LIVE=1")
        else:
            probe = Probe(**cfg)
            srv, url = serve(probe)
            since = time.time() - 1
            try:
                p = subprocess.run(make(exe, url), capture_output=True, text=True, timeout=timeout,
                                   cwd=tempfile.mkdtemp(prefix="audio-delivery-run-"))
                entry["exit_code"] = p.returncode
                entry["client_output_tail"] = p.stdout[-400:]
            except subprocess.TimeoutExpired:
                entry["exit_code"] = None
                entry["why"] = f"timed out after {timeout} s"
            finally:
                srv.shutdown()
            clips = [e for e in probe.log if e["tool"] == "get_clip"]
            guesses = [e for e in probe.log if e["tool"] == "submit_guess"]
            entry["result_shape"] = clips[0]["content_types"] + (["structuredContent"] if cfg["structured"] else []) \
                if clips else None
            entry["called_get_clip"] = bool(clips)
            hits = evidence(log_glob, since, clips[0]["audio_b64_probe"]) if clips else []
            if cfg["control"] == "missing-audio":
                entry["delivered"] = None  # nothing was sent
            elif not log_glob:
                entry["delivered"] = "unknown"
                entry["why"] = "no session log to check (set CUBASE_MCP_DELIVERY_LOGS)"
            else:
                entry["delivered"] = bool(hits)
                entry["evidence"] = hits[:3]
            entry["guess"] = guesses[0]["guess"] if guesses else None
            entry["correct"] = guesses[0]["correct"] if guesses else None
            entry["abstained"] = guesses[0]["abstained"] if guesses else None
            entry["status"] = "ran"
        report["runs"].append(entry)
    if out:
        with open(out, "w") as f:
            json.dump(report, f, indent=1)
    return report


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("serve")
    s.add_argument("--port", type=int, default=7790)
    s.add_argument("--structured", choices=["on", "off"], default="off")
    s.add_argument("--control", choices=["none", "missing-audio"], default="none")
    s.add_argument("--state")
    r = sub.add_parser("run")
    r.add_argument("--client", required=True)
    r.add_argument("--out")
    r.add_argument("--timeout", type=int, default=600)
    a = ap.parse_args()
    if a.cmd == "serve":
        probe = Probe(structured=a.structured == "on", control=a.control, state=a.state)
        srv, url = serve(probe, a.port)
        print(f"probe listening on {url} (answers in {probe.state})", flush=True)
        try:
            while True:
                time.sleep(3600)
        except KeyboardInterrupt:
            srv.shutdown()
    else:
        print(json.dumps(run(a.client, a.out, a.timeout), indent=1))


if __name__ == "__main__":
    main()
