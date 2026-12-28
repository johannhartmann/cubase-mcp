#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Offline checks of the audio delivery probe (issue #72), no model and no Cubase:

- the clip's audio holds the four pairs that are on record, and only the audio does: neither the text, the
  structuredContent nor anything else the client sees before its guess carries the answer
- with and without structuredContent; the missing-audio control has the same text and no audio
- a guess is recorded once, then answer and score are revealed
- the runner: a client that is not installed and a run without opt-in are skipped with their reason; a stand-in
  client that hears the audio is delivered and scores, the control is not delivered, and a correct guess without
  evidence in the client's session log is never counted as delivered

    tests/audio_delivery_test.py"""
import base64
import io
import json
import math
import os
import stat
import struct
import sys
import tempfile
import urllib.request
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import audio_delivery as ad  # noqa: E402

failures = 0


def check(name, cond, detail=""):
    global failures
    print(("ok   " if cond else "FAIL ") + name + ("" if cond else f": {detail}"))
    failures += 0 if cond else 1


def rpc(url, method, params=None, mid=1):
    body = json.dumps({"jsonrpc": "2.0", "id": mid, "method": method, "params": params or {}}).encode()
    req = urllib.request.Request(url, body, {"Content-Type": "application/json",
                                             "Accept": "application/json, text/event-stream"})
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.load(r)["result"]


def directions(wav_bytes):
    """the pairs as heard: pitch of each tone by zero crossings, tones found by energy"""
    with wave.open(io.BytesIO(wav_bytes)) as w:
        rate, n = w.getframerate(), w.getnframes()
        x = struct.unpack(f"<{n}h", w.readframes(n))
    hop = rate // 100
    loud = [max(abs(v) for v in x[i:i + hop]) > 3000 for i in range(0, n - hop, hop)]
    tones, start = [], None
    for k, on in enumerate(loud + [False]):
        if on and start is None:
            start = k
        if not on and start is not None:
            seg = x[(start + 2) * hop:(k - 2) * hop]
            zc = sum(1 for a, b in zip(seg, seg[1:]) if (a < 0) != (b < 0))
            tones.append(zc * rate / 2 / max(1, len(seg)))
            start = None
    return ["up" if b > a else "down" for a, b in zip(tones[0::2], tones[1::2])], tones


# --- the probe server ---------------------------------------------------------------------------------------------
probe = ad.Probe(seed=7)
srv, url = ad.serve(probe)
init = rpc(url, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {}})
check("initialize: a tools server", "tools" in init["capabilities"], init)
names = [t["name"] for t in rpc(url, "tools/list")["tools"]]
check("tools/list: get_clip and submit_guess", names == ["get_clip", "submit_guess"], names)

res = rpc(url, "tools/call", {"name": "get_clip", "arguments": {}})
types = [c["type"] for c in res["content"]]
check("get_clip: neutral text first, then one audio block", types == ["text", "audio"], types)
cid = res["content"][0]["text"].split(":")[0].split()[-1]
rec = json.load(open(os.path.join(probe.state, cid + ".json")))
audio = res["content"][1]
wav = base64.b64decode(audio["data"])
with wave.open(io.BytesIO(wav)) as w:
    fmt = (w.getnchannels(), w.getsampwidth(), w.getframerate())
check("the audio is a playable PCM16 WAV (mono, 16 kHz)", audio["mimeType"] == "audio/wav" and fmt == (1, 2, 16000),
      fmt)
heard, tones = directions(wav)
check("the audio holds exactly the four pairs on record", heard == rec["answer"] and len(tones) == 8,
      f"{heard} vs {rec['answer']} ({len(tones)} tones)")
visible = json.dumps({k: v for k, v in res.items()}).replace(audio["data"], "")
check("nothing the client sees besides the audio carries the answer or the pitches",
      json.dumps(rec["answer"]) not in visible and not any(str(f[0]) in visible for f in rec["freqs"])
      and "structuredContent" not in res, visible[:300])
res2 = rpc(url, "tools/call", {"name": "get_clip", "arguments": {}})
cid2 = res2["content"][0]["text"].split(":")[0].split()[-1]
rec2 = json.load(open(os.path.join(probe.state, cid2 + ".json")))
check("every clip is new: another id and other tones", cid2 != cid and rec2["freqs"] != rec["freqs"])

g = rpc(url, "tools/call", {"name": "submit_guess", "arguments": {"id": cid, "guess": ", ".join(heard)}})
out = json.loads(g["content"][0]["text"])
check("submit_guess records the guess, then reveals answer and score",
      out["recorded"] == heard and out["answer"] == rec["answer"] and out["correct"] == 4, out)
g2 = rpc(url, "tools/call", {"name": "submit_guess", "arguments": {"id": cid, "guess": ["down"] * 4}})
check("a second guess for the same clip does not replace the first",
      json.loads(g2["content"][0]["text"])["recorded"] == heard, g2)
bad = rpc(url, "tools/call", {"name": "submit_guess", "arguments": {"id": "../x", "guess": "up"}})
check("an unknown clip id is an error", bad.get("isError") is True, bad)
srv.shutdown()

probe_s = ad.Probe(structured=True, seed=8)
srv, url = ad.serve(probe_s)
res = rpc(url, "tools/call", {"name": "get_clip", "arguments": {}})
sc = res.get("structuredContent", {})
cid = sc.get("id", "")
rec = json.load(open(os.path.join(probe_s.state, cid + ".json")))
check("--structured on: the same blocks plus structuredContent without the answer",
      [c["type"] for c in res["content"]] == ["text", "audio"] and set(sc) == {"id", "pairs", "duration_s"}
      and json.dumps(rec["answer"]) not in json.dumps(sc), sc)
srv.shutdown()

probe_c = ad.Probe(control="missing-audio", seed=9)
srv, url = ad.serve(probe_c)
res = rpc(url, "tools/call", {"name": "get_clip", "arguments": {}})
check("missing-audio control: the same neutral text, no audio block",
      [c["type"] for c in res["content"]] == ["text"] and "four pairs of tones" in res["content"][0]["text"], res)
srv.shutdown()

# --- the runner -----------------------------------------------------------------------------------------------------
os.environ["PATH"] = "/usr/bin:/bin"
rep = ad.run("codex", live=True)
check("a client that is not installed: every condition skipped with the reason",
      all(r["status"] == "skipped" and "not installed" in r["why"] for r in rep["runs"]) and len(rep["runs"]) == 3,
      rep)

T = tempfile.mkdtemp(prefix="audio-delivery-test-")
LOGS = os.path.join(T, "logs")
os.makedirs(LOGS)
STANDIN = os.path.join(T, "standin-client")
with open(STANDIN, "w") as f:
    f.write(f"""#!{sys.executable}
# a stand-in agent: calls get_clip, hears the audio with the test's own pitch reader, submits; it writes the audio
# it was given into its session log only when asked to (as a real client logs what it sent to the model)
import base64, json, os, sys, urllib.request
sys.path.insert(0, {os.path.dirname(os.path.abspath(__file__))!r})
from audio_delivery_test_standin import directions
url = sys.argv[1]
def rpc(m, p):
    r = urllib.request.Request(url, json.dumps({{"jsonrpc": "2.0", "id": 1, "method": m, "params": p}}).encode(),
                               {{"Content-Type": "application/json"}})
    return json.load(urllib.request.urlopen(r))["result"]
res = rpc("tools/call", {{"name": "get_clip", "arguments": {{}}}})
cid = res["content"][0]["text"].split(":")[0].split()[-1]
audio = [c for c in res["content"] if c["type"] == "audio"]
if os.environ.get("STANDIN_LOG") and audio:
    open(os.path.join(os.environ["STANDIN_LOG"], "session.jsonl"), "w").write(json.dumps({{"input_audio": audio[0]["data"]}}))
guess = directions(base64.b64decode(audio[0]["data"]))[0] if audio else "no audio"
rpc("tools/call", {{"name": "submit_guess", "arguments": {{"id": cid, "guess": guess}}}})
print("done")
""")
os.chmod(STANDIN, os.stat(STANDIN).st_mode | stat.S_IXUSR)
with open(os.path.join(T, "audio_delivery_test_standin.py"), "w") as f:
    f.write("import io, struct, wave\n")
    import inspect
    f.write(inspect.getsource(directions))
sys.path.insert(0, T)
os.environ["PYTHONPATH"] = T + os.pathsep + os.path.dirname(os.path.abspath(__file__))

client = json.dumps([sys.executable, STANDIN, "{url}"])
rep = ad.run(client, live=False)
check("without CUBASE_MCP_DELIVERY_LIVE=1 nothing runs: skipped as opt-in",
      all(r["status"] == "skipped" and "opt-in" in r["why"] for r in rep["runs"]), rep)

os.environ["CUBASE_MCP_DELIVERY_LOGS"] = os.path.join(LOGS, "*.jsonl")
os.environ["STANDIN_LOG"] = LOGS
rep = ad.run(client, live=True, timeout=60)
runs = {r["condition"]: r for r in rep["runs"]}
d = runs["direct"]
check("a client that hears the audio: delivered (its session log holds the clip), four of four",
      d["status"] == "ran" and d["delivered"] is True and d["correct"] == 4 and d["result_shape"] == ["text", "audio"],
      d)
s = runs["direct+structuredContent"]
check("with structuredContent: result shape recorded, delivered, four of four",
      s["result_shape"] == ["text", "audio", "structuredContent"] and s["delivered"] is True and s["correct"] == 4, s)
c = runs["missing-audio control"]
check("missing-audio control: nothing delivered, the client abstains",
      c["delivered"] is None and c["guess"] == ["abstain"] and c["abstained"] is True and c["correct"] == 0, c)

for fn in os.listdir(LOGS):
    os.remove(os.path.join(LOGS, fn))
del os.environ["STANDIN_LOG"]
rep = ad.run(client, live=True, timeout=60)
d = {r["condition"]: r for r in rep["runs"]}["direct"]
check("a correct answer without the audio in the client's log is not counted as delivered",
      d["correct"] == 4 and d["delivered"] is False, d)
del os.environ["CUBASE_MCP_DELIVERY_LOGS"]
rep = ad.run(client, live=True, timeout=60)
d = {r["condition"]: r for r in rep["runs"]}["direct"]
check("no session log to check: delivery unknown, never inferred from the answer",
      d["delivered"] == "unknown" and "session log" in d["why"], d)

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
