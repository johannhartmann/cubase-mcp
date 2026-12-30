#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Previews of renders (issue #62), render variation baselines (issue #54) and blind auditions (issue #51) against
the test host. Starts its own host with a temporary HOME, writes WAV fixtures into that HOME's render cache and never
touches the user's real files.

    tests/media_test.py <testhost binary> <stdio bridge binary> <port>

The test host has no Cubase: nothing is rendered here. The renders are fixtures (a tone with a sharp onset, silence),
which is exactly the situation preview_audio is for: an existing render, reused without rendering again."""
import base64
import hashlib
import json
import math
import os
import select
import struct
import subprocess
import sys
import time
import urllib.request
import wave
import zlib
import tmpdirs  # removes its temp folders at exit

HOST, BRIDGE, PORT = sys.argv[1], sys.argv[2], int(sys.argv[3])
URL = f"http://127.0.0.1:{PORT}/mcp"
V = "2026-07-28"
failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    detail = " ".join(str(detail).split())[:200]  # one line
    print(f"{'ok  ' if ok else 'FAIL'} {name}" + (f": {detail}" if detail and not ok else ""))


def legacy(name, args=None, client="media-test"):
    """2025-11-25 request (handleMessage): the whole result"""
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json", "User-Agent": client})
    return json.load(urllib.request.urlopen(req, timeout=60))["result"]


def modern(name, args=None, client="media-modern"):
    """2026-07-28 request (handleModern): the whole result"""
    meta = {"io.modelcontextprotocol/protocolVersion": V, "io.modelcontextprotocol/clientInfo": {"name": client, "version": "1"}}
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}, "_meta": meta}}
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream", "MCP-Protocol-Version": V,
         "Mcp-Method": "tools/call", "Mcp-Name": name}
    return json.load(urllib.request.urlopen(urllib.request.Request(URL, json.dumps(body).encode(), h), timeout=60))["result"]


def tool(name, args=None, client="media-test"):
    r = legacy(name, args, client)
    return r.get("isError", False), r["content"][0]["text"], r.get("structuredContent") or {}


home = tmpdirs.mkdtemp(prefix="cubase-mcp-media-")
cache = os.path.join(home, "Library", "Caches", "cubase-mcp", "renders")
support = os.path.join(home, "Library", "Application Support", "cubase-mcp")
os.makedirs(cache)
os.makedirs(support)
RATE = 48000


def write_wav(path, seconds, fn, channels=2):
    frames = bytearray()
    for i in range(int(seconds * RATE)):
        v = fn(i / RATE)
        s = struct.pack("<h", max(-32767, min(32767, int(round(v * 32767)))))
        frames += s * channels
    with wave.open(path, "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(bytes(frames))
    return path


def tone(freq, gain_db, start=1.0):
    g = 10 ** (gain_db / 20)
    return lambda t: 0.0 if t < start else g * math.sin(2 * math.pi * freq * (t - start))


def render(name, seconds, fn, channels=2):
    return write_wav(os.path.join(cache, f"render-{name}.wav"), seconds, fn, channels)


TONE = render("1000-0", 4.0, tone(1000, -6))       # silence until 1.0 s, then a 1 kHz tone at -6 dBFS
# A minute old: its content hash is cached as on a slow machine, so the check that a replaced file with its old size
# and time gets another revision covers the cache.
os.utime(TONE, (time.time() - 60, time.time() - 60))
SILENCE = render("1001-0", 2.0, lambda t: 0.0)


def sidecar(path, rev, project=None, bars=True, tracks=None, from_s=10.0, to_s=14.0):
    meta = {"revision": rev, "project": project, "from_s": from_s, "to_s": to_s, "from": "5.1.1.0", "to": "9.1.1.0", "tracks": tracks,
            "rendered_at": "2026-12-16T12:00:00",
            "bars": [{"at_s": float(k), "label": f"{k + 5}.1.1.0"} for k in range(4)] if bars else []}
    with open(path + ".json", "w") as f:
        json.dump(meta, f)


def png_decode(data):
    """a palette PNG as rows of indices, checking every chunk CRC"""
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "signature"
    pos, chunks = 8, {}
    idat = b""
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + n]
        crc = struct.unpack(">I", data[pos + 8 + n:pos + 12 + n])[0]
        assert zlib.crc32(typ + body) & 0xFFFFFFFF == crc, f"CRC of {typ}"
        chunks[typ] = body
        if typ == b"IDAT":
            idat += body
        pos += 12 + n
    w, h, depth, ctype = struct.unpack(">IIBB", chunks[b"IHDR"][:10])
    assert depth == 8 and ctype == 3, "8-bit palette"
    pal = [tuple(chunks[b"PLTE"][i:i + 3]) for i in range(0, len(chunks[b"PLTE"]), 3)]
    raw = zlib.decompress(idat)
    rows, prev = [], bytes(w)
    for y in range(h):
        f, line = raw[y * (w + 1)], bytearray(raw[y * (w + 1) + 1:(y + 1) * (w + 1)])
        assert f in (0, 2), f"filter {f}"
        if f == 2:
            line = bytearray((line[x] + prev[x]) & 0xFF for x in range(w))
        rows.append(bytes(line))
        prev = bytes(line)
    return w, h, pal, rows


env = dict(os.environ, HOME=home)
env.pop("CUBASE_MCP_ACCESS", None)


def start_host():
    h = subprocess.Popen([HOST, str(PORT)], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            tool("cubase_status")
            break
        except Exception:
            time.sleep(0.1)
    return h


host = start_host()
try:
    names = [t["name"] for t in json.load(urllib.request.urlopen(urllib.request.Request(
        URL, json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).encode(), {"Content-Type": "application/json"})))["result"]["tools"]]
    report(all(n in names for n in ["preview_audio", "measure_render_variation", "watch_sound", "audition_takes"]), "the new tools are listed")
    schemas = {t["name"]: t["inputSchema"]["properties"] for t in json.load(urllib.request.urlopen(urllib.request.Request(
        URL, json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/list"}).encode(), {"Content-Type": "application/json"})))["result"]["tools"]}
    report("list" in schemas["measure_render_variation"] and "render_spread" in schemas.get("tune_to_target", {}),
           "measure_render_variation lists stored baselines; tune_to_target takes render_spread")
    _, _, ev0 = tool("get_events", {"types": ["render.finished"]})
    cursor = ev0.get("cursor")

    # --- issue #62: text only by default ---------------------------------------------------------------------
    r = legacy("preview_audio", {"file": TONE})
    st = r.get("structuredContent", {})
    rev = st.get("revision", "")
    report(not r["isError"] and len(r["content"]) == 1 and st["media"]["sent"] is False and "opt-in" in st["media"]["why"],
           "default: text and metadata only, media opt-in explained", json.dumps(r)[:300])
    report(st.get("scope", "").startswith("unknown") and st["bars"].startswith("unknown") and st["excerpt"]["sample_rate"] == RATE,
           "a render without metadata: scope and bars unknown, sample rate given", json.dumps(st)[:300])
    report(st["summary"]["silent"] is False and st["summary"]["loudest_band"] == "mid" and abs(st["summary"]["peak_dbfs"] + 6) < 0.2,
           "the text fallback describes the excerpt (peak, loudest band)", json.dumps(st["summary"]))
    sidecar(TONE, rev)
    _, _, st = tool("preview_audio", {"file": TONE, "from_bar": 6, "to_bar": 7})
    report(st["scope"] == "mix" and st["excerpt"]["offset_s"] == 1.0 and st["excerpt"]["length_s"] == 1.0 and st["excerpt"]["project_from_s"] == 11.0
           and st["bars"] == [{"at_s": 0.0, "bar": "6.1.1.0"}], "bars from the render's metadata: from_bar 6 to_bar 7 is [1, 2) s", json.dumps(st)[:400])
    report(st["summary"]["onsets_s"][:1] == [0.0], "onset alignment: the tone's onset is at the start of bar 6", json.dumps(st["summary"]))

    # --- media: audio over the legacy path -------------------------------------------------------------------
    r = legacy("preview_audio", {"file": TONE, "kind": "audio", "from_bar": 6, "to_bar": 7, "media": True})
    blocks = r["content"]
    ok = not r["isError"] and len(blocks) == 2 and blocks[1]["type"] == "audio" and blocks[1]["mimeType"] == "audio/wav"
    report(ok, "media: true attaches one audio content block (base64 WAV)", json.dumps(blocks[0])[:200])
    if ok:
        wav = base64.b64decode(blocks[1]["data"])
        p = os.path.join(home, "excerpt.wav")
        open(p, "wb").write(wav)
        with wave.open(p) as w:
            n, ch, rate = w.getnframes(), w.getnchannels(), w.getframerate()
            s = struct.unpack(f"<{n * ch}h", w.readframes(n))
        left = s[0::ch]
        crossings = sum(1 for i in range(1, len(left)) if (left[i - 1] < 0) != (left[i] < 0))
        report(n == RATE and ch == 2 and rate == RATE and 1990 <= crossings <= 2010 and max(left) > 16000,
               "the excerpt is 1 s of the 1 kHz tone at the render's rate", f"{n} {ch} {rate} {crossings} {max(left)}")
        report("data" not in blocks[0]["text"] and len(blocks[0]["text"]) < 4000 and r["structuredContent"]["media"]["bytes"] == len(wav),
               "the text block and structured content carry no recording, only its size", str(len(blocks[0]["text"])))
        saved = r["structuredContent"]["media"].get("file", "")
        report(os.path.dirname(saved).endswith("/Library/Caches/cubase-mcp/excerpts") and saved.startswith(home) and saved.endswith(".m4a")
               and "media.file" in r["structuredContent"]["media"]["note"],
               "the excerpt is saved as media.file too, compressed, and the note says when to open it", saved)
        # afconvert decodes it as any player would: the same second of the same tone, far smaller than the block
        back = os.path.join(home, "excerpt_back.wav")
        subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI16", saved, back], check=True)
        with wave.open(back) as w:
            n, ch, rate = w.getnframes(), w.getnchannels(), w.getframerate()
            s = struct.unpack(f"<{n * ch}h", w.readframes(n))
        left = s[0::ch]
        crossings = sum(1 for i in range(1, len(left)) if (left[i - 1] < 0) != (left[i] < 0))
        report(abs(n - RATE) <= 64 and ch == 2 and rate == RATE and 1980 <= crossings <= 2020 and max(left) > 15000 and os.path.getsize(saved) < len(wav) / 2,
               "media.file holds the same 1 s of the 1 kHz tone, at less than half the size (the .m4a container alone is about 48 kB)", f"{n} {ch} {rate} {crossings} {max(left)} {os.path.getsize(saved)}/{len(wav)}")
        report(not any(f.endswith(".wav") for f in os.listdir(os.path.dirname(saved))), "no WAV is left beside it")
        # only the newest 50 are kept, and nothing else in the folder is touched
        folder = os.path.dirname(saved)
        for i in range(60):
            old = os.path.join(folder, f"excerpt-1-{i}.wav")
            open(old, "wb").write(b"old")
            os.utime(old, (1000 + i, 1000 + i))
        open(os.path.join(folder, "mine.wav"), "wb").write(b"x")
        again = legacy("preview_audio", {"file": TONE, "kind": "audio", "length_s": 1, "media": True})["structuredContent"]["media"]["file"]
        left_over = os.listdir(folder)
        report(len([f for f in left_over if f.startswith("excerpt-")]) == 50 and "mine.wav" in left_over and os.path.exists(again)
               and os.path.exists(saved) and "excerpt-1-59.wav" in left_over and "excerpt-1-0.wav" not in left_over,
               "the newest 50 excerpts are kept, other files stay", str(len(left_over)))
    for a in ({"file": TONE, "kind": "audio", "length_s": 1}, {"file": TONE, "kind": "waveform", "media": True}):
        report("file" not in legacy("preview_audio", a)["structuredContent"]["media"], "no excerpt file without media: true, nor for a picture")
    r = legacy("preview_audio", {"file": TONE, "kind": "audio", "length_s": 1, "media": True, "mono": True})
    report(not r["isError"] and r["structuredContent"]["media"]["channels"] == 1 and len(base64.b64decode(r["content"][1]["data"])) == 44 + RATE * 2,
           "mono: one channel, half the size")

    # --- result_mode content_only (#73): text and the media block, no structuredContent ---------------------------
    def wav_check(data):
        p = os.path.join(home, "excerpt_co.wav")
        open(p, "wb").write(base64.b64decode(data))
        with wave.open(p) as w:
            n, ch, rate = w.getnframes(), w.getnchannels(), w.getframerate()
            s = struct.unpack(f"<{n * ch}h", w.readframes(n))
        left = s[0::ch]
        crossings = sum(1 for i in range(1, len(left)) if (left[i - 1] < 0) != (left[i] < 0))
        return n == RATE and rate == RATE and 1990 <= crossings <= 2010
    for name, call in (("legacy", legacy), ("2026-07-28", modern)):
        r = call("preview_audio", {"file": TONE, "kind": "audio", "from_bar": 6, "to_bar": 7, "media": True, "result_mode": "content_only"})
        c = r.get("content", [])
        try:
            body = json.loads(c[0]["text"])
        except Exception:
            body = {}
        report(not r.get("isError") and "structuredContent" not in r and len(c) == 2 and c[1]["type"] == "audio" and c[1]["mimeType"] == "audio/wav"
               and wav_check(c[1]["data"]), f"{name}: content_only sends the text and the audio block (1 kHz tone, decoded), no structuredContent",
               json.dumps({k: v for k, v in r.items() if k != "content"})[:200])
        report(os.path.isfile(body.get("media", {}).get("file", "")) and "media.file" in body["media"]["note"], f"{name}: content_only names the saved excerpt too")
        report(body.get("result_mode") == "content_only" and body.get("media", {}).get("bytes") == len(base64.b64decode(c[1]["data"])) and
               body.get("revision") == rev and "\n" not in c[0]["text"] and "data" not in body.get("media", {}),
               f"{name}: content_only text is the whole answer, compact, without the recording", c[0]["text"][:200] if c else "")
        r = call("preview_audio", {"file": TONE, "kind": "audio", "length_s": 1, "media": True})
        report("structuredContent" in r and len(r["content"]) == 2, f"{name}: the default stays mixed (text, audio, structuredContent)")
    r = modern("preview_audio", {"file": TONE, "kind": "waveform", "width": 300, "height": 80, "media": True, "result_mode": "content_only"})
    report(not r.get("isError") and "structuredContent" not in r and [b["type"] for b in r["content"]] == ["text", "image"] and
           r["content"][1]["mimeType"] == "image/png" and base64.b64decode(r["content"][1]["data"])[:8] == b"\x89PNG\r\n\x1a\n",
           "content_only waveform: text and a PNG image block", json.dumps([b["type"] for b in r.get("content", [])]))
    err, text, _ = tool("preview_audio", {"file": TONE, "result_mode": "content_only"})
    report(err and "media: true" in text and "Nothing was sent" in text, "content_only without media is refused, saying why", text[:160])
    err, text, _ = tool("preview_audio", {"file": TONE, "media": True, "result_mode": "structured"})
    report(err and "arguments.result_mode must be one of" in text and "content_only" in text, "an unknown result_mode is refused", text[:160])
    err, text, _ = tool("preview_audio", {"file": TONE, "kind": "audio", "media": True, "result_mode": "content_only", "revision": "rv_wrong"})
    report(err and "replaced" in text, "content_only keeps the revision check", text[:120])
    lst = json.loads(urllib.request.urlopen(urllib.request.Request(URL, json.dumps({"jsonrpc": "2.0", "id": 9, "method": "tools/list"}).encode(),
                                                                   {"Content-Type": "application/json", "User-Agent": "media-test"}), timeout=30).read())
    pa = [t for t in lst["result"]["tools"] if t["name"] == "preview_audio"][0]
    report("outputSchema" not in pa and pa["inputSchema"]["properties"]["result_mode"]["enum"] == ["mixed", "content_only"],
           "preview_audio declares no output schema (so leaving structuredContent out keeps the contract); result_mode is listed")

    # a 2024-11-05 client has no audio content type: it gets the text and a note instead of the block (#62)
    init = {"jsonrpc": "2.0", "id": 1, "method": "initialize",
            "params": {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "OldClient", "version": "1"}}}
    urllib.request.urlopen(urllib.request.Request(URL, json.dumps(init).encode(), {"Content-Type": "application/json", "User-Agent": "old-client"}), timeout=30).read()
    r = legacy("preview_audio", {"file": TONE, "kind": "audio", "length_s": 1, "media": True}, client="old-client")
    report(not r["isError"] and not any(b["type"] == "audio" for b in r["content"]) and any("no audio content" in b.get("text", "") for b in r["content"]),
           "a 2024-11-05 client gets no audio block, only a note saying why", json.dumps([b["type"] for b in r["content"]]))
    note = [b["text"] for b in r["content"] if "no audio content" in b.get("text", "")]
    report(note and "structuredContent" not in note[0] and TONE.split("/")[-1] in note[0] and "/excerpts/excerpt-" in note[0],
           "the 2024-11-05 note names the render itself and the saved excerpt, not a field that client may not read", (note or [""])[0][:200])
    r = legacy("preview_audio", {"file": TONE, "kind": "audio", "length_s": 1, "media": True, "result_mode": "content_only"}, client="old-client")
    report(not r["isError"] and "structuredContent" not in r and [b["type"] for b in r["content"]] == ["text", "text"],
           "2024-11-05 with content_only: the text and the note, no audio, no structuredContent", json.dumps([b["type"] for b in r["content"]]))

    # --- media: waveform and spectrogram over the 2026-07-28 path -----------------------------------------------
    r = modern("preview_audio", {"file": TONE, "kind": "waveform", "width": 400, "height": 100, "media": True})
    ok = not r["isError"] and len(r["content"]) == 2 and r["content"][1]["type"] == "image" and r["content"][1]["mimeType"] == "image/png"
    report(ok, "2026-07-28: waveform as an image content block", json.dumps(r)[:200])
    if ok:
        w, h, pal, rows = png_decode(base64.b64decode(r["content"][1]["data"]))
        lane0 = rows[:50]
        def colours(x0, x1):
            return {rows[y][x] for y in range(h) for x in range(x0, x1)}
        quiet, loud = colours(5, 95), colours(110, 390)  # 0..1 s silence (minus the bar line at 0), 1..4 s tone
        report(w == 400 and h == 100 and quiet <= {0, 1, 2, 6} and 3 in loud and 4 in loud,
               "waveform pixels: silence draws only the axis, the tone fills both lanes", f"{sorted(quiet)} {sorted(loud)}")
        report(all(rows[y][x] == 2 for y in range(0, 6) for x in (100, 200, 300)) and rows[25][50] == 1,
               "bar lines at 1, 2 and 3 s (x = 100, 200, 300), the axis in the silence")
    r = modern("preview_audio", {"file": TONE, "kind": "spectrogram", "width": 200, "height": 128, "media": True})
    ok = not r["isError"] and r["content"][1]["type"] == "image"
    report(ok, "spectrogram as an image content block", json.dumps(r.get("structuredContent", {}).get("media", {}))[:200])
    if ok:
        w, h, pal, rows = png_decode(base64.b64decode(r["content"][1]["data"]))
        ax = r["structuredContent"]["media"]["axes"]
        x = 150  # 3 s: the tone
        bright = max(range(h), key=lambda y: rows[y][x] if rows[y][x] < 254 else -1)
        f = ax["from_hz"] * (ax["to_hz"] / ax["from_hz"]) ** ((h - 1 - bright + 0.5) / h)
        report(abs(f - 1000) / 1000 < 0.08 and max(rows[y][20] for y in range(6, h)) == 0,
               "spectrogram: the brightest row of the tone is at 1 kHz, silence is black", f"{f:.0f} Hz")

    # --- a cancelled request (#62): no answer, no media, the server answers the next call ------------------------
    LONG = render("1002-0", 30.0, lambda t: 0.5 * math.sin(2 * math.pi * (200 + 40 * t) * t))
    big = {"file": LONG, "kind": "spectrogram", "width": 2000, "height": 800, "media": True}
    t0 = time.time()
    legacy("preview_audio", big)
    full_s = time.time() - t0
    import threading
    got = {}

    def slow_call():
        body = {"jsonrpc": "2.0", "id": "mt-cancel", "method": "tools/call", "params": {"name": "preview_audio", "arguments": big}}
        try:
            with urllib.request.urlopen(urllib.request.Request(URL, json.dumps(body).encode(),
                                                               {"Content-Type": "application/json", "User-Agent": "media-test"}), timeout=60) as r:
                got["status"], got["body"] = r.status, r.read()
        except Exception as e:
            got["error"] = str(e)
    th = threading.Thread(target=slow_call)
    t0 = time.time()
    th.start()
    time.sleep(min(0.05, full_s / 4))
    note = {"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": "mt-cancel", "reason": "test"}}
    with urllib.request.urlopen(urllib.request.Request(URL, json.dumps(note).encode(),
                                                       {"Content-Type": "application/json", "User-Agent": "media-test"})) as r:
        note_status = r.status
    th.join(60)
    took = time.time() - t0
    answered = b'"result"' in got.get("body", b"")
    # cancelled after a quarter of the time the same preview takes: had it finished first, it would carry a result
    report(note_status == 202 and not th.is_alive() and not answered,
           "a cancelled preview gets no result and carries no media", f"full {full_s:.2f} s, cancelled after {took:.2f} s, {str(got)[:120]}")
    err, text, st = tool("preview_audio", {"file": TONE})
    report(not err and st.get("media", {}).get("sent") is False, "the next call is answered normally", text[:120])

    # --- limits and bounds ------------------------------------------------------------------------------------
    for args, want, name in [({"offset_s": 5}, "out of range", "an excerpt starting after the end"),
                             ({"offset_s": 3, "length_s": 2}, "ends after", "an excerpt ending after the end"),
                             ({"kind": "audio", "length_s": 31}, "at most 30 s", "more than 30 s of audio"),
                             ({"from_bar": 12}, "not in this render", "a bar outside the render"),
                             ({"kind": "noise"}, "arguments.kind must be one of", "an unknown kind")]:
        err, text, _ = tool("preview_audio", dict({"file": TONE}, **args))
        report(err and want in text, f"refused: {name}", text[:160])
    err, text, _ = tool("preview_audio", {"file": "/etc/hosts"})
    report(err and "not a render of MCP for Cubase" in text, "a file outside the render cache is refused", text[:160])

    # --- issue #35: an existing render is reused: no render.finished ---------------------------------------------
    _, _, ev = tool("get_events", {"cursor": cursor, "types": ["render.finished"]})
    report(ev.get("events") == [], "previews announce no render.finished", json.dumps(ev)[:200])

    # --- revisions, eviction, project scope ---------------------------------------------------------------------
    err, text, _ = tool("preview_audio", {"file": TONE, "revision": rev})
    report(not err, "the current revision is accepted", text[:120])
    before = os.stat(TONE)
    render("1000-0", 4.0, tone(500, -12))  # re-rendered at the same path
    os.utime(TONE, ns=(before.st_atime_ns, before.st_mtime_ns))  # same size and time: only the content tells
    err, text, _ = tool("preview_audio", {"file": TONE, "revision": rev})
    report(err and "was replaced" in text, "a replaced render revision is refused", text[:160])
    err, text, st = tool("preview_audio", {"file": TONE})
    report(not err and st["revision"] != rev and st["bars"].startswith("unknown"), "the replaced file's old metadata is not applied", json.dumps(st)[:200])
    gone = render("1002-0", 1.0, tone(440, -6, 0))
    os.remove(gone)
    err, text, _ = tool("preview_audio", {"file": gone})
    report(err and "no longer in the render cache" in text, "an evicted render says so", text[:160])
    other = render("1003-0", 1.0, tone(440, -6, 0))
    _, _, st = tool("preview_audio", {"file": other})
    sidecar(other, st["revision"], project={"id": "prj_x", "name": "Other song"})
    err, text, _ = tool("preview_audio", {"file": other, "media": True})
    report(err and "Other song" in text and "nothing was sent" in text, "a render of another project is refused", text[:200])

    # --- access: observe may preview, paused may not --------------------------------------------------------------
    cfg = os.path.join(support, "access.json")
    for mode, allowed in [("observe", True), ("paused", False)]:
        with open(cfg, "w") as f:
            json.dump({"default": mode}, f)
        os.utime(cfg, (time.time(), time.time() + 2 + allowed))
        err, text, _ = tool("preview_audio", {"file": SILENCE})
        report((not err) == allowed, f"access {mode}: preview {'allowed' if allowed else 'refused'}", text[:120])
    os.remove(cfg)
    time.sleep(0.05)

    # --- the stdio bridge passes media through; a text-only client reads the text block ---------------------------
    br = subprocess.Popen([BRIDGE], env=dict(env, CUBASE_MCP_PORT=str(PORT)), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, text=True, bufsize=1)
    meta = {"io.modelcontextprotocol/protocolVersion": V, "io.modelcontextprotocol/clientInfo": {"name": "media-stdio", "version": "1"}}
    def bridge_call(i, args):
        br.stdin.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": "tools/call",
                                   "params": {"name": "preview_audio", "arguments": args, "_meta": meta}}) + "\n")
        br.stdin.flush()
        ready, _, _ = select.select([br.stdout], [], [], 20)
        return json.loads(br.stdout.readline()).get("result", {}) if ready else {}
    direct = legacy("preview_audio", {"file": SILENCE, "kind": "waveform", "width": 300, "height": 60, "media": True})
    via = bridge_call(1, {"file": SILENCE, "kind": "waveform", "width": 300, "height": 60, "media": True})
    report(len(via.get("content", [])) == 2 and via["content"][1] == direct["content"][1], "stdio bridge: the image block arrives unchanged")
    co = bridge_call(3, {"file": SILENCE, "kind": "waveform", "width": 300, "height": 60, "media": True, "result_mode": "content_only"})
    report("structuredContent" not in co and [b.get("type") for b in co.get("content", [])] == ["text", "image"] and co["content"][1] == direct["content"][1],
           "stdio bridge: content_only arrives as text and the same image block, no structuredContent", json.dumps(list(co.keys())))
    text_only = bridge_call(2, {"file": SILENCE})
    txt = text_only.get("content", [{}])[0].get("text", "")
    report(len(text_only.get("content", [])) == 1 and '"silent": true' in txt and "media" in txt,
           "a text-only client: one text block that says what the excerpt holds", txt[:160])
    br.stdin.close()
    br.wait(timeout=5)

    # --- issue #74: an arranger chain render (A-B-A): segments, occurrences, bars inside one segment ----------------
    def abA(t):
        f = 500 if t < 1.0 or t >= 2.0 else 1000
        return 0.5 * math.sin(2 * math.pi * f * t)
    CH = render("3000-0-chain", 3.0, abA)
    _, _, cst = tool("preview_audio", {"file": CH})
    crev = cst.get("revision", "")
    def seg(n, name, occ, f, t, sf):
        return {"segment": n, "entry": n, "section": "sec_" + name, "name": name, "occurrence": occ, "pass": 1, "partial": False,
                "from_s": f, "to_s": t, "source_from_s": sf, "source_to_s": sf + 1.0, "source_from": "?", "source_to": "?"}
    segs = [seg(1, "A", 1, 0.0, 1.0, 20.0), seg(2, "B", 1, 1.0, 2.0, 30.0), seg(3, "A", 2, 2.0, 3.0, 20.0)]
    cbars = [{"at_s": float(k), "label": ("11.1.1.0" if k != 1 else "16.1.1.0"), "segment": k + 1} for k in range(3)]
    with open(CH + ".json", "w") as f:
        json.dump({"revision": crev, "project": None, "tracks": None, "rendered_at": "2026-12-17T12:00:00", "arranger_chain": "ABA",
                   "sample_rate": RATE, "length_s": 3.0, "segments": segs, "chain_bars": cbars}, f)
    r = legacy("preview_audio", {"file": CH, "kind": "audio", "segment": 3, "media": True, "revision": crev})
    st3 = r.get("structuredContent", {})
    ok = not r.get("isError") and len(r["content"]) == 2
    if ok:
        p3 = os.path.join(home, "seg3.wav")
        open(p3, "wb").write(base64.b64decode(r["content"][1]["data"]))
        with wave.open(p3) as w:
            n, ch = w.getnframes(), w.getnchannels()
            smp = struct.unpack(f"<{n * ch}h", w.readframes(n))[0::ch]
        cross = sum(1 for i in range(1, len(smp)) if (smp[i - 1] < 0) != (smp[i] < 0))
        ok = n == RATE and 990 <= cross <= 1010
    ex = st3.get("excerpt", {})
    report(ok and ex.get("offset_s") == 2.0 and [(g["name"], g["occurrence"], g["project_from_s"]) for g in ex.get("segments", [])] == [("A", 2, 20.0)]
           and "project_from_s" not in ex and st3.get("arranger_chain") == "ABA",
           "chain: segment 3 is the second A (its audio, occurrence 2, project seconds of A, no continuous project time)", json.dumps(ex)[:300])
    _, _, sj = tool("preview_audio", {"file": CH, "offset_s": 0.5, "length_s": 1.0})
    report([(g["name"], g["excerpt_from_s"], g["project_from_s"], g["project_to_s"]) for g in sj["excerpt"].get("segments", [])] ==
           [("A", 0.0, 20.5, 21.0), ("B", 0.5, 30.0, 30.5)], "chain: an excerpt across a jump maps each side to its own project seconds",
           json.dumps(sj["excerpt"])[:300])
    err, text, _ = tool("preview_audio", {"file": CH, "from_bar": 11, "to_bar": 12})
    report(err and "segment" in text, "chain: from_bar without segment is refused (bar 11 plays twice)", text[:160])
    _, _, sb = tool("preview_audio", {"file": CH, "segment": 3, "from_bar": 11, "to_bar": 12})
    report(sb.get("excerpt", {}).get("offset_s") == 2.0 and sb["excerpt"]["length_s"] == 1.0, "chain: from_bar counts inside the segment",
           json.dumps(sb.get("excerpt"))[:200])
    err, text, _ = tool("preview_audio", {"file": CH, "segment": 4})
    report(err and "1 to 3" in text, "chain: an unknown segment is refused with the range", text[:120])
    err, text, _ = tool("preview_audio", {"file": TONE, "segment": 1})
    report(err and "linearly" in text, "segment on a linear render is refused", text[:120])
    r = modern("preview_audio", {"file": CH, "kind": "waveform", "width": 300, "height": 80, "media": True, "result_mode": "content_only"})
    report(not r.get("isError") and [b["type"] for b in r["content"]] == ["text", "image"], "chain: a waveform across the jumps as an image")

    # Different phases can give the same musical performance. A pitch or timing change needs review.
    def voice(name, hz, phase, start=0.4):
        return render(name, 2, lambda t: 0 if t < start else .2 * math.sin(t * hz * 2 * math.pi + phase))

    voices = [voice(f"voice-{k}", 220, k) for k in range(3)]
    def consistency(paths):
        err, text, result = tool("measure_render_variation", {"files": paths, "vocal": True})
        report(not err, "vocal comparison accepted", text[:150])
        return result["variation"]

    musical = consistency(voices)
    report(not musical["null_test"]["identical"] and musical["musical_consistency"]["status"] == "consistent",
           "phase is not a musical failure")
    report(consistency(voices[:2])["musical_consistency"]["status"] == "insufficient_evidence", "two takes insufficient")
    for path in [voice("off-key", 245, 0), voice("late", 220, 0, .48)]:
        report(consistency(voices[:2] + [path])["musical_consistency"]["status"] == "review",
               "pitch or entry changed")
    report(consistency([SILENCE] * 3)["musical_consistency"]["status"] == "insufficient_evidence", "no pitch in silence")

    for key, fn in [
            ("quieter", lambda t: 0 if t < .4 else .08 * math.sin(t * 440 * math.pi)),
            ("gap", lambda t: 0 if t < .4 or .8 < t < 1.3 else .2 * math.sin(t * 440 * math.pi))]:
        changed = consistency(voices[:2] + [render("voice-" + key, 2, fn)])
        report(changed["musical_consistency"]["status"] == "review", f"isolated change detected: {key}")
    rich = render("voice-rich", 2, lambda t: 0 if t < .4 else .11 * math.sin(t * 440 * math.pi) + .16 * math.sin(t * 880 * math.pi))
    colour = consistency(voices[:2] + [rich])["musical_consistency"]
    report(colour["centroid_spread_percent"] > 10 and colour["status"] == "review",
           "spectral change detected at unchanged fundamental")
    repeat = consistency([voices[0]] * 3)
    report(repeat["null_test"]["identical"], "a repeated file is an exact copy, not evidence of independent takes")

    def float_file(name, gain, error=0.0, count=48000):
        data = bytearray()
        for i in range(count):
            data += struct.pack("<f", gain * (1 if i % 100 < 50 else -1) + (error if i == 37 else 0))
        path = os.path.join(cache, "render-" + name + ".wav")
        with open(path, "wb") as stream:
            stream.write(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", len(data)+36, b"WAVE", b"fmt ", 16,
                                     3, 1, RATE, RATE*4, 4, 32, b"data", len(data)) + data)
        return path

    err, text, near = tool("measure_render_variation", {"files": [float_file("near", .375), float_file("near-diff", .375, 1e-7)]})
    report(not err and not near["variation"]["null_test"]["identical"], "general null test detects one tiny float residual", text[:180])
    stems = [{"file": float_file("sum-a", .125), "role": "stem"}, {"file": float_file("sum-b", .25), "role": "stem"}]
    for path, state in [(float_file("sum-ok", .375), "exact"), (float_file("sum-diff", .375, 1e-7), "different"),
                        (float_file("sum-short", .375, count=47999), "incompatible"), (TONE, "incompatible")]:
        err, text, result = tool("check_delivery", {"files": [{"file": path, "role": "mix"}] + stems})
        report(not err and result["reconstruction"]["status"] == state, "stem sum " + state, text[:180])
        if state == "different":
            report(result["reconstruction"]["first_difference_frame"] == 37 and
                   result["reconstruction"]["different_samples"] == 1, "tiny residual located exactly")

    # --- issue #54: render variation from files -------------------------------------------------------------------
    same = [render(f"2000-{k}", 3.0, tone(440, -10, 0)) for k in range(3)]
    louder = render("2001-0", 3.0, tone(440, -9, 0))
    err, text, b = tool("measure_render_variation", {"files": same})
    base = b.get("baseline", "")
    report(not err and b["passes"] == 3 and b["variation"]["metrics"]["integrated_lufs"]["spread"] == 0 and
           b["variation"]["metrics"]["integrated_lufs"]["values"] == [b["variation"]["metrics"]["integrated_lufs"]["min"]] * 3 and
           b["variation"]["null_test"]["identical"] is True, "identical renders: three raw values, spread 0, null test passes", text[:200])
    err, text, a = tool("analyze_audio", {"file": louder, "baseline": base})
    v = a.get("variation", {})
    report(not err and v.get("valid") and v["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread" and "better" in json.dumps(v["notes"]),
           "a 1 dB gain change is larger than the spread (and not called better)", json.dumps(v)[:300])
    err, text, a = tool("analyze_audio", {"file": same[0], "baseline": base})
    report(not err and a["variation"]["summary"]["larger_than_spread"] == [], "an unchanged render is within the spread")
    err, text, _ = tool("analyze_audio", {"file": same[0], "baseline": "base_nope"})
    report(err and "unknown baseline" in text, "an unknown baseline is an error", text[:120])
    err, text, _ = tool("measure_render_variation", {"from": 1, "to": 2})
    report(err and "render budget" in text, "no renders without an explicit budget", text[:160])
    err, text, _ = tool("measure_render_variation", {"renders": 3, "from": 1, "to": 2})
    report(err and ("not connected" in text or "host interfaces not available" in text), "with a budget it renders (not possible in the test host)", text[:160])

    # --- issue #54: baselines bound to their passage, kept across restarts, bounded ----------------------------------
    def rev_of(f):
        return tool("preview_audio", {"file": f})[2].get("revision", "")

    def passage(name, project, tracks, from_s=10.0, gain=-10):
        f = render(name, 3.0, tone(440, gain, 0))
        sidecar(f, rev_of(f), project, tracks=tracks, from_s=from_s, to_s=from_s + 4)
        return f

    song = {"id": "prj_a", "name": "Song"}
    bound = [passage(f"2100-{k}", song, ["Bass"]) for k in range(3)]
    err, text, bb = tool("measure_render_variation", {"files": bound})
    bid = bb.get("baseline") or ""
    report(not err and bb["valid"] and bb["project"] == "Song" and bb["tracks"] == ["Bass"] and "routing" in bb.get("bound", "") and "stored" in bb,
           "files with render metadata: the baseline is bound to their project, range and tracks", text[:300])
    store = os.path.join(support, "render_baselines.json")
    on_disk = json.load(open(store)) if os.path.exists(store) else {}
    report(on_disk.get("version") == 1 and bid in [b["id"] for b in on_disk.get("baselines", [])] and base in [b["id"] for b in on_disk["baselines"]] and
           not [n for n in os.listdir(support) if ".tmp" in n], "stored in the temporary HOME's Application Support, no temporary file left", str(on_disk)[:200])
    cases = [("2110-0", song, ["Bass"], 10.0, None),
             ("2111-0", song, ["Bass"], 12.0, "another range"),
             ("2112-0", song, ["Drums"], 10.0, "other tracks"),
             ("2113-0", {"id": "prj_b", "name": "Other"}, ["Bass"], 10.0, "the baseline is of 'Song', now 'Other'"),
             ("2114-0", {"id": "prj_c", "name": "Song"}, ["Bass"], 10.0, "reopened")]
    for name, project, tracks, from_s, reason in cases:
        f = passage(name, project, tracks, from_s, gain=-9)
        err, text, r = tool("analyze_audio", {"file": f, "baseline": bid})
        v = r.get("variation", {})
        if reason is None:
            report(not err and v.get("valid") is True and v["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread" and "routing" in v.get("note", ""),
                   "the same passage: the baseline applies (routing not known, said)", json.dumps(v)[:300])
        else:
            report(not err and v.get("valid") is False and reason in v.get("why", ""), f"a mismatch says why: {reason}", json.dumps(v)[:300])
    err, text, r = tool("analyze_audio", {"file": louder, "baseline": bid})
    report(not err and r["variation"]["valid"] is False and "no render metadata" in r["variation"]["why"], "a file without render metadata: the passage is unknown",
           text[:200])
    mixed = [bound[0], passage("2120-0", song, ["Bass"], 12.0)]
    err, text, r = tool("measure_render_variation", {"files": mixed})
    report(not err and r["valid"] is False and r["baseline"] is None and "different" in r.get("invalid_because", "") and "Nothing was stored" in r["invalid_because"],
           "renders of different passages make no baseline", text[:200])
    host.terminate()
    host.wait(timeout=5)
    host = start_host()
    err, text, r = tool("analyze_audio", {"file": bound[1], "baseline": bid})
    err2, text2, r2 = tool("analyze_audio", {"file": louder, "baseline": base})
    report(not err and r["variation"]["valid"] is True and not err2 and r2["variation"]["metrics"]["integrated_lufs"]["verdict"] == "larger_than_spread",
           "after a restart: both baselines are still there and judge as before", (text + text2)[:300])
    err, text, ls = tool("measure_render_variation", {"list": True})
    st = {e["baseline"]: e for e in ls.get("stored", [])}
    report(not err and bid in st and st[bid]["project"] == "Song" and st[bid]["passes"] == 3 and st[bid]["applies"] is None and "cannot be read" in st[bid]["why"] and
           "files only" in str(st[base]["applies"]) and "newest 20" in ls.get("kept", ""),
           "list: the stored baselines; without a project, whether they apply is unknown (said)", text[:300])
    for k in range(21):
        tool("measure_render_variation", {"files": same[:2]})
    err, text, ls = tool("measure_render_variation", {"list": True})
    err2, text2, _ = tool("analyze_audio", {"file": same[0], "baseline": base})
    report(not err and len(ls["stored"]) == 20 and err2 and "unknown baseline" in text2 and "newest 20" in text2,
           "bounded: the newest 20 are kept, the oldest is gone with a clear error", (text2)[:200])
    with open(store, "w") as f:
        f.write('{"version": 1, "baselines": [ truncated')
    err, text, ls = tool("measure_render_variation", {"list": True})
    err2, text2, again = tool("measure_render_variation", {"files": same[:2]})
    report(not err and ls["stored"] == [] and "corrupt" in ls.get("problem", "") and os.path.exists(store + ".corrupt") and not err2 and
           [b["id"] for b in json.load(open(store))["baselines"]] == [again["baseline"]],
           "a corrupt store is moved aside and said; new baselines are stored again", text[:200])

    # --- issue #64: no Cubase, no pin; unknown pins ----------------------------------------------------------------
    err, text, _ = tool("watch_sound", {"action": "check", "pin": "snd_nope"})
    report(err and "unknown pin" in text, "watch_sound: an unknown pin", text[:120])
    err, text, _ = tool("watch_sound", {"action": "pin", "track": "Synth", "slot": 1})
    report(err and ("not connected" in text or "host interfaces not available" in text), "watch_sound pin needs Cubase", text[:120])

    # --- issue #51: blind audition of three takes ------------------------------------------------------------------
    takes = [render("3000-0", 2.0, tone(440, -6, 0)), render("3001-0", 2.0, tone(440, -12, 0)), render("3002-0", 2.0, tone(660, -9, 0))]
    err, text, au = tool("audition_takes", {"action": "prepare", "takes": [{"file": takes[0], "label": "original"},
                                                                         {"file": takes[1], "label": "quieter", "candidate": "var_1"},
                                                                         {"file": takes[2], "label": "fifth up", "candidate": "var_2"}]})
    aid = au.get("audition", "")
    heard = au.get("takes", [])
    report(not err and len(heard) == 3 and all("label" not in t and "metrics" not in t for t in heard) and
           "original" not in text and "quieter" not in text, "blind: three numbered takes, no names or metrics", text[:300])
    gains = sorted(t["gain_db"] for t in heard)
    report(gains[2] == 0 and abs(gains[0] + 6) < 0.3 and abs(gains[1] + 3) < 0.3 and all(g <= 0 for g in gains),
           "level matching turns the louder takes down to the quietest, never up", json.dumps(gains))
    err, text, vote = tool("audition_takes", {"action": "vote", "audition": aid, "take": 2, "feedback": "warmer"})
    report(not err and vote["recorded"]["take"] == 2 and "hidden" in vote.get("note", ""), "a vote is bound to the take heard", text[:200])
    replaced = next(t["file"] for t in heard if t["take"] == 3)
    before = os.stat(replaced)
    write_wav(replaced, 2.0, tone(220, -9, 0))
    # the same size and modification time, as on a file system with whole seconds: only the content tells
    os.utime(replaced, ns=(before.st_atime_ns, before.st_mtime_ns))
    err, text, _ = tool("audition_takes", {"action": "vote", "audition": aid, "take": 3})
    report(err and "re-rendered" in text, "a vote on a re-rendered take is refused", text[:160])
    host.terminate()
    host.wait(timeout=5)
    host = start_host()
    err, text, s = tool("audition_takes", {"action": "status", "audition": aid})
    report(not err and s["revealed"] is False and [t["votes"] for t in s["takes"]] == [0, 1, 0] and "label" not in json.dumps(s["takes"]),
           "after a restart: the audition, its order and votes are kept, still blind", text[:200])
    err, text, _ = tool("audition_takes", {"action": "reveal", "audition": aid})
    report(err and "after the choice" in text, "a vote does not reveal: only the musician's pick in the companion does", text[:200])
    os.makedirs(os.path.join(support, "audition-choices"), exist_ok=True)
    with open(os.path.join(support, "audition-choices", aid + ".json"), "w") as f:
        json.dump({"audition": aid, "take": 2, "revision": next(t["revision"] for t in heard if t["take"] == 2), "by": "companion",
                   "at": "2026-12-16T12:00:00"}, f)
    err, text, rv = tool("audition_takes", {"action": "reveal", "audition": aid})
    mapping = {t["take"]: t["label"] for t in rv.get("takes", [])}
    voted = next((v for v in rv.get("votes", []) if v["take"] == 2), {})
    report(not err and sorted(mapping.values()) == ["fifth up", "original", "quieter"] and voted["revision"] ==
           next(t["revision"] for t in rv["takes"] if t["take"] == 2) and [t["current"] for t in rv["takes"] if t["take"] == 3] == [False],
           "reveal: what each number was, the vote's exact revision, the replaced take marked", json.dumps(rv)[:300])
    err, text, _ = tool("audition_takes", {"action": "prepare", "takes": [takes[0], takes[0], takes[1]]})
    report(err and "twice" in text, "the same render twice is refused", text[:120])
    short = render("3003-0", 1.0, tone(440, -6, 0))
    err, text, au2 = tool("audition_takes", {"action": "prepare", "blind": False, "takes": [takes[0], takes[1], short, SILENCE]})
    notes = " ".join(au2.get("notes", []))
    report(not err and "differ in length" in notes and "silent" in notes and au2["takes"][0].get("label"),
           "open audition: names shown; different lengths and a silent take explained", notes[:300])

    # --- issue #51: the companion's pick (audition-choices/<id>.json), reveal only after a choice -----------------
    picks = [render("3010-0", 2.0, tone(440, -9, 0)), render("3011-0", 2.0, tone(550, -9, 0)), render("3012-0", 2.0, tone(660, -9, 0))]
    err, text, au3 = tool("audition_takes", {"action": "prepare", "takes": [{"file": picks[0], "label": "original"},
                                                                          {"file": picks[1], "label": "var 1", "candidate": "var_1", "proposal_revision": "rev_p1"},
                                                                          {"file": picks[2], "label": "var 2", "candidate": "var_2", "proposal_revision": "rev_p1"}]})
    aid3 = au3.get("audition", "")
    report(not any("proposal_revision" in t or "candidate" in t for t in au3.get("takes", [])),
           "blind prepare: no candidate or proposal revision shown (the original would stand out)", json.dumps(au3.get("takes"))[:200])
    heard3 = au3.get("takes", [])

    def py_revision(path):  # the extension's fileRevision, as the companion computes it (renderRevision in Audition.swift)
        st = os.stat(path)
        def fnv(data):
            h = 1469598103934665603
            for c in data:
                h = ((h ^ c) * 1099511628211) & (2**64 - 1)
            return h
        with open(path, "rb") as f:
            content = fnv(f.read())
        key = f"{os.path.basename(path)}|{st.st_size}|{st.st_mtime_ns // 10**9}.{st.st_mtime_ns % 10**9}|{content:016x}"
        return "rv_" + f"{fnv(key.encode()):016x}"[:12]
    report(not err and [t["letter"] for t in heard3] == ["A", "B", "C"] and all(py_revision(t["file"]) == t["revision"] for t in heard3),
           "prepare: letters A to C, revisions the companion can compute", text[:300])
    err, text, _ = tool("audition_takes", {"action": "reveal", "audition": aid3})
    report(err and "after the choice" in text, "a blind audition is not revealed before a choice", text[:200])
    err, text, s3 = tool("audition_takes", {"action": "status", "audition": aid3})
    report(not err and not any("proposal_revision" in t for t in s3.get("takes", [])), "blind status: no proposal revision shown", text[:200])
    report(not err and s3["revealed"] is False and "choice" not in s3 and "Waiting for a choice" in s3.get("next", "") and
           "var 1" not in text, "status before the pick: waiting, still blind", text[:200])
    choices = os.path.join(support, "audition-choices")
    os.makedirs(choices, exist_ok=True)
    chosen = next(t for t in heard3 if t["take"] == 2)

    def write_choice(c):
        with open(os.path.join(choices, aid3 + ".json"), "w") as f:
            json.dump(dict(c, audition=aid3, by="companion", at="2026-12-16T12:00:00"), f)
    write_choice({"take": 2, "revision": "rv_000000000000", "ranking": [2]})
    err, text, s3 = tool("audition_takes", {"action": "status", "audition": aid3})
    report(not err and s3["revealed"] is False and "another render" in s3.get("choice_refused", {}).get("why", "") and "choice" not in s3 and
           not os.path.exists(os.path.join(choices, aid3 + ".json")), "a pick of another render than prepared is refused, nothing revealed", text[:300])
    write_choice({"take": 2, "revision": chosen["revision"], "ranking": [2, 3, 2, 9], "notes": "warmer"})
    err, text, s3 = tool("audition_takes", {"action": "status", "audition": aid3})
    c3 = s3.get("choice", {})
    label2 = next((t.get("label") for t in s3.get("takes", []) if t["take"] == 2), None)
    report(not err and s3["revealed"] is True and c3.get("take") == 2 and c3.get("letter") == "B" and c3.get("ranking") == ["B", "C"] and
           c3.get("notes") == "warmer" and c3.get("label") == label2 and c3.get("revision") == chosen["revision"] and "choice_refused" not in s3 and
           "chose take 2 (B)" in s3.get("next", "") and "revealed only after the choice" in s3.get("next", "") and
           not os.path.exists(os.path.join(choices, aid3 + ".json")),
           "the companion's pick: merged once, revealed with it, the result says what was chosen and that it was revealed after", text[:400])
    cand = c3.get("candidate")
    report((cand is None and "not a create_variations candidate" in s3["next"]) or (cand and f"apply: {cand}" in s3["next"]),
           "the result tells how to keep the chosen take", s3.get("next", "")[:200])
    revealed = s3.get("takes", [])
    report(all((t.get("proposal_revision") == "rev_p1") == bool(t.get("candidate")) for t in revealed) and len(revealed) == 3 and
           (("revision: rev_p1" in s3["next"]) if cand else c3.get("proposal_revision") is None),
           "revealed takes carry the revision of their proposal; a chosen candidate gets the exact call to keep it (#51)",
           json.dumps([[t.get("candidate"), t.get("proposal_revision")] for t in revealed]) + " " + s3.get("next", "")[:150])
    err, text, _ = tool("audition_takes", {"action": "prepare", "takes": [{"file": picks[0], "proposal_revision": "rev_p1"}, picks[1]]})
    report(err and "needs 'candidate'" in text, "a proposal revision without its candidate is refused", text[:160])
    report(sum(1 for v in s3.get("votes", []) if v["take"] == 2 and v["revision"] == chosen["revision"]) == 1,
           "the pick counts as a vote for the exact take heard", json.dumps(s3.get("votes"))[:200])
    write_choice({"take": 1, "revision": next(t["revision"] for t in heard3 if t["take"] == 1)})
    err, text, s3b = tool("audition_takes", {"action": "list"})
    mine = next((x for x in s3b.get("auditions", []) if x["audition"] == aid3), {})
    report(not err and mine.get("chosen") == "B" and s3b["auditions"][0]["audition"] == aid3 and
           not os.path.exists(os.path.join(choices, aid3 + ".json")), "list: newest first; a second pick is not taken", text[:300])

    # --- issue #77: a reference the musician approved (the extension side; the excerpt itself is in the live test) ---
    refdir = os.path.join(home, "Music")
    os.makedirs(refdir, exist_ok=True)
    REF = write_wav(os.path.join(refdir, "Secret Reference.wav"), 3.0, tone(330, -6, 0))
    def refs(entries):
        with open(os.path.join(support, "references.json"), "w") as f:
            json.dump({"version": 1, "references": entries}, f)
    refs([{"id": "ref_0011223344556677", "label": "Secret Reference", "path": REF, "revision": "rv_x", "project": {"id": "prj_1", "name": "Song"}}])
    for args, want, what in (({"reference": "ref_nope"}, "unknown reference", "an unknown handle"),
                             ({"reference": "ref_0011223344556677", "kind": "audio", "media": True}, "no project is open", "no open project"),
                             ({"reference": "ref_0011223344556677", "from_bar": 1, "to_bar": 2}, "no project bars", "bars of an external recording"),
                             ({"reference": "ref_0011223344556677", "file": TONE}, "leave out file", "a path next to the handle")):
        err, text, _ = tool("preview_audio", args)
        report(err and want in text and REF not in text and "Music" not in text, f"reference: {what} is refused without naming the path", text[:160])
    refs([{"id": "ref_0011223344556677", "label": "Secret Reference", "path": REF, "revision": "rv_x", "project": {"id": "prj_1", "name": "Song"},
           "revoked": True}])
    err, text, _ = tool("preview_audio", {"reference": "ref_0011223344556677", "kind": "audio", "media": True})
    report(err and "revoked" in text, "reference: a revoked handle is refused", text[:160])
    os.remove(os.path.join(support, "references.json"))

    # --- issue #76: anonymous auditions, heard through preview_audio at the companion's gain ------------------------
    def rms_db(data):
        p = os.path.join(home, "anon.wav")
        open(p, "wb").write(base64.b64decode(data))
        with wave.open(p) as w:
            n, ch = w.getnframes(), w.getnchannels()
            smp = struct.unpack(f"<{n * ch}h", w.readframes(n))
        return 20 * math.log10(max(1e-9, math.sqrt(sum(x * x for x in smp) / len(smp)) / 32768)), base64.b64decode(data)
    # --- song auditions: controls (an identical copy, a level-only copy) and rounds in another order -----------------
    rt = [render("3020-0", 2.0, tone(440, -9, 0)), render("3021-0", 2.0, tone(550, -9, 0)), render("3022-0", 2.0, tone(660, -9, 0))]
    base_takes = [{"file": f, "label": f"song {i + 1}"} for i, f in enumerate(rt)]
    rt = [os.path.realpath(f) for f in rt]  # the server names renders by their canonical path (/var is /private/var)
    for bad, want, what in (([{"kind": "gain", "of": 1, "gain_db": 3}], "only quieter", "a louder gain control"),
                            ([{"kind": "copy", "of": 1, "gain_db": -3}], "identical audio", "a copy with a gain"),
                            ([{"kind": "copy", "of": 4}], "1 to 3", "a control of a take not listed"),
                            ([{"kind": "echo", "of": 1}], "arguments.controls[0].kind must be one of", "an unknown kind"),
                            ([{"kind": "copy", "of": 1}] * 6, "at most 8", "more than 8 takes in all")):
        err, text, _ = tool("audition_takes", {"action": "prepare", "takes": base_takes, "controls": bad})
        report(err and want in text, f"controls: {what} is refused", text[:160])
    err, text, _ = tool("audition_takes", {"action": "prepare", "blind": False, "takes": base_takes, "controls": [{"kind": "copy", "of": 1}]})
    report(err and "blind" in text, "controls: refused in an open audition", text[:160])
    err, text, ca = tool("audition_takes", {"action": "prepare", "anonymous": True, "takes": base_takes,
                                            "controls": [{"kind": "copy", "of": 1}, {"kind": "gain", "of": 2, "gain_db": -6}]})
    aidc = ca.get("audition", "")
    report(not err and len(ca["takes"]) == 5 and ca.get("controls") == 2 and "song" not in text and "control (" not in text and "render-" not in text,
           "controls: added as hidden takes, only their number is said", text[:300])
    audio = {}
    for k in range(1, 6):
        r = legacy("preview_audio", {"audition": aidc, "take": k, "kind": "audio", "length_s": 1, "media": True})
        audio[k] = rms_db(r["content"][1]["data"]) if not r.get("isError") else None
    hashes = [hashlib.sha256(v[1]).hexdigest() for v in audio.values() if v]
    lv = sorted(round(v[0], 1) for v in audio.values() if v)
    report(len(hashes) == 5 and len(set(hashes)) == 3 and lv[-1] - lv[0] < 0.3,
           "controls: the copy plays the same audio as its take, the level-only copy matched to it (three different sounds, one level)",
           f"{len(set(hashes))} {lv}")
    err, text, _ = tool("audition_takes", {"action": "reveal", "audition": aidc})
    report(err and "after the choice" in text, "controls: no reveal before the pick")
    # rounds: blind (not anonymous) shows the file per place, so the new order can be checked
    err, text, r1 = tool("audition_takes", {"action": "prepare", "takes": base_takes, "controls": [{"kind": "copy", "of": 3}]})
    aid_r1 = r1.get("audition", "")
    err, text, _ = tool("audition_takes", {"action": "prepare", "round_of": aid_r1, "takes": base_takes})
    report(err and "leave out takes" in text, "round_of: takes given again are refused", text[:160])
    err, text, r2 = tool("audition_takes", {"action": "prepare", "round_of": aid_r1})
    aid_r2 = r2.get("audition", "")
    f1, f2 = [t["file"] for t in r1.get("takes", [])], [t["file"] for t in r2.get("takes", [])]
    report(not err and r2.get("round") == 2 and r2.get("round_of") == aid_r1 and sorted(f1) == sorted(f2) and len(f1) == 4 and
           all(a != b for a, b in zip(f1, f2)), "round_of: the same four takes (control included), every one in another place", text[:300])
    err, text, r3 = tool("audition_takes", {"action": "prepare", "round_of": aid_r2})
    report(not err and r3.get("round") == 3 and r3.get("round_of") == aid_r1, "round_of a round: the third round of the same group", text[:200])
    err, text, _ = tool("audition_takes", {"action": "reveal", "audition": aid_r2})
    report(err and "after the choice" in text, "round_of: no reveal of any round before the musician's pick")
    # the model prefers 'song 2' in round 1 and the control of 'song 3' in round 2 (by source: song 3): unstable
    k1 = next(t["take"] for t in r1["takes"] if t["file"] == rt[1])
    ctl_file = next(f for f in f1 if f not in rt)
    k2 = next(t["take"] for t in r2["takes"] if t["file"] == ctl_file)
    tool("audition_takes", {"action": "vote", "audition": aid_r1, "take": k1, "feedback": "song 2 lands"})
    tool("audition_takes", {"action": "vote", "audition": aid_r2, "take": k2, "feedback": "this one"})
    k3 = next(t["take"] for t in r3["takes"] if t["file"] == rt[1])
    tool("audition_takes", {"action": "vote", "audition": r3["audition"], "take": k3})
    with open(os.path.join(choices, aid_r1 + ".json"), "w") as f:
        json.dump({"audition": aid_r1, "take": k1, "revision": next(t["revision"] for t in r1["takes"] if t["take"] == k1), "by": "companion",
                   "at": "2026-12-19T12:00:00"}, f)
    err, text, rv2 = tool("audition_takes", {"action": "reveal", "audition": aid_r2})
    rc = rv2.get("rounds_compared", {})
    model = [v for v in rc.get("by_voter", []) if v["by"] != "companion"]
    musician = [v for v in rc.get("by_voter", []) if v["by"] == "companion"]
    report(not err and rc.get("auditions") == [aid_r1, aid_r2, r3["audition"]] and model and
           model[0]["preferred"] == ["song 2", "song 3", "song 2"] and model[0]["verdict"] == "unstable" and
           musician and musician[0]["verdict"] == "too_few",
           "rounds: revealed after the pick in round 1; per voter, by source (a control counts for its take): unstable, too few", text[:500])
    cc = rv2.get("control_checks", [])
    ctl_take = next(t for t in rv2.get("takes", []) if t.get("control"))
    report(len(cc) == 1 and cc[0]["verdict"] == "split" and cc[0]["votes_control"] == 1 and ctl_take["control"]["kind"] == "copy" and
           ctl_take["control"]["of_take"] == next(t["take"] for t in rv2["takes"] if t.get("file") == rt[2]) and "control (copy) of song 3" == ctl_take.get("label"),
           "controls: revealed with what they copy; a vote on only one of the identical pair is a split", json.dumps(cc) + json.dumps(ctl_take)[:200])

    an = [render("3100-0", 2.0, tone(440, -6, 0)), render("3101-0", 2.0, tone(440, -12, 0)),   # gain-only duplicates
          render("3102-0", 2.0, tone(550, -9, 0)), render("3103-0", 2.0, tone(550, -9, 0)), SILENCE]  # identical A/A, silence
    err, text, aa = tool("audition_takes", {"action": "prepare", "anonymous": True,
                                            "takes": [{"file": f, "label": f"src{i}", "candidate": f"var_{i}"} for i, f in enumerate(an)]})
    aida = aa.get("audition", "")
    leaks = [w for w in ("render-", "rv_", "gain_db", "src", "var_", "lufs", "Library") if w in text]
    report(not err and [sorted(t.keys()) for t in aa["takes"]] == [["letter", "take"]] * 5 and not leaks and aa.get("anonymous") is True,
           "anonymous prepare: only numbers and letters, no file, revision, gain, label or metrics", f"{leaks} {text[:200]}")
    seen = {}
    for k in range(1, 6):
        r = legacy("preview_audio", {"audition": aida, "take": k, "kind": "audio", "length_s": 1, "media": True})
        body = r.get("structuredContent", {})
        txt = r["content"][0]["text"] if r.get("content") else ""
        bad = [w for w in ("render-", "rv_", "gain_db", "src", "var_") if w in txt]
        if r.get("isError") or bad or "file" in body or "revision" in body:
            seen[k] = ("leak", bad, txt[:120])
            continue
        seen[k] = (body.get("summary", {}).get("silent"), *rms_db(r["content"][1]["data"]))
    report(all(v[0] != "leak" for v in seen.values()), "anonymous previews name no file, revision or gain",
           json.dumps({k: v[:3] for k, v in seen.items() if v[0] == "leak"})[:300])
    ok_vals = {k: v for k, v in seen.items() if v[0] != "leak"}
    levels = sorted(round(v[1], 1) for v in ok_vals.values() if v[0] is False)
    report(len(levels) == 4 and levels[-1] - levels[0] < 0.3, "the four sounding takes reach the client at one matched level (gain applied once)", json.dumps(levels))
    same = [v[2] for v in ok_vals.values() if v[0] is False]
    report(len(same) == 4 and len({hashlib.sha256(b).hexdigest() for b in same}) == 3,
           "identical A/A takes give identical audio; the gain-only duplicates differ only by the gain undone", str(len({hashlib.sha256(b).hexdigest() for b in same})))
    report(sum(1 for v in ok_vals.values() if v[0] is True) == 1, "the silent take plays silent (no gain makes it louder)")
    r = legacy("preview_audio", {"audition": aida, "take": "C", "kind": "waveform", "width": 200, "height": 60, "media": True})
    report(not r.get("isError") and r["content"][1]["mimeType"] == "image/png" and r["structuredContent"]["letter"] == "C", "a take by letter, as an image")
    err, text, st = tool("audition_takes", {"action": "status", "audition": aida})
    report(not err and not any("gain_db" in t or "file" in t for t in st["takes"]) and "rv_" not in text, "anonymous status: no gain or file before the pick", text[:200])
    err, text, vt = tool("audition_takes", {"action": "vote", "audition": aida, "take": 1, "feedback": "model: brighter"})
    report(not err and "revision" not in vt["recorded"] and "rv_" not in text, "a model vote is recorded without showing the revision", text[:200])
    err, text, _ = tool("audition_takes", {"action": "status", "audition": aida})
    report("choice" not in json.loads(text) if not err else False, "a model vote is no choice: the audition stays hidden")
    err, text, _ = tool("preview_audio", {"audition": aida, "take": 1, "file": an[0]})
    report(err and "pinned" in text, "audition and file together are refused")
    err, text, _ = tool("preview_audio", {"audition": aida, "take": 9})
    report(err and "1 to 5" in text, "an unknown take is refused", text[:120])
    err, text, _ = tool("preview_audio", {"audition": "aud_gone", "take": 1})
    report(err and "unknown audition" in text, "an expired or unknown audition is refused", text[:120])
    err, text, _ = tool("audition_takes", {"action": "prepare", "anonymous": True, "blind": False, "takes": an[:2]})
    report(err and "blind" in text, "anonymous needs blind", text[:120])
    err, text, nm = tool("audition_takes", {"action": "prepare", "anonymous": True, "level_match": False, "takes": an[:2]})
    raw = []
    for k in (1, 2):
        r = legacy("preview_audio", {"audition": nm.get("audition"), "take": k, "kind": "audio", "length_s": 1, "media": True})
        raw.append(round(rms_db(r["content"][1]["data"])[0], 1) if not r.get("isError") else None)
    report(None not in raw and abs(abs(raw[0] - raw[1]) - 6.0) < 0.3, "level_match off: the takes play as rendered (6 dB apart)", json.dumps(raw))
    rerendered = os.path.join(cache, "render-3103-0.wav")
    before = os.stat(rerendered)
    render("3103-0", 2.0, tone(550, -3, 0))  # re-rendered at the same path
    os.utime(rerendered, ns=(before.st_atime_ns, before.st_mtime_ns))  # same size and time: only the content tells
    errs = []
    for k in range(1, 6):
        err, text, _ = tool("preview_audio", {"audition": aida, "take": k, "kind": "audio", "length_s": 1})
        if err:
            errs.append(text)
    report(len(errs) == 1 and "re-rendered" in errs[0] and "render-" not in errs[0] and "rv_" not in errs[0],
           "a take re-rendered at the same path is refused, naming only its letter", (errs or [""])[0][:160])

    # --- an audition still waiting for the pick is kept: a long session makes more than the decided ones kept ------
    many = [render(f"4{k:03d}-0", 0.5, tone(300 + 10 * k, -9, 0)) for k in range(26)]
    opened = []
    for k in range(25):
        err, text, a = tool("audition_takes", {"action": "prepare", "takes": [many[k], many[k + 1]]})
        opened.append(a.get("audition"))
    err, text, ls = tool("audition_takes", {"action": "list"})
    kept = {x["audition"] for x in ls.get("auditions", [])}
    report(not err and all(o in kept for o in opened) and aid not in kept and aid3 not in kept,
           "25 open auditions are all kept; the decided ones make room", json.dumps(sorted(kept))[:200])
    dropped = []
    for k in range(100):
        err, text, a = tool("audition_takes", {"action": "prepare", "takes": [many[k % 25], many[k % 25 + 1]]})
        dropped += a.get("dropped_open", [])
    report(opened[0] in dropped,
           "beyond 100 open auditions the oldest go, and the answer says which", json.dumps(dropped[:3]))

    # a damaged audition list is never treated as empty: nothing is saved over it
    lst = os.path.join(support, "auditions.json")
    with open(lst, "w") as f:
        f.write('[{"id": "aud_cut_off", "takes": [')
    err, text, _ = tool("audition_takes", {"action": "prepare", "takes": [many[0], many[1]]})
    err2, text2, _ = tool("audition_takes", {"action": "list"})
    report(err and "cannot be read" in text and err2 and open(lst).read() == '[{"id": "aud_cut_off", "takes": [',
           "a damaged audition list: an error that names it, and the file stays as it was", text[:200])
    os.remove(lst)
finally:
    host.terminate()
    try:
        host.wait(timeout=5)
    except Exception:
        host.kill()

print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
