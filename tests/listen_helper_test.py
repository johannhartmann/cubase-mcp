#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Tests of .agents/skills/cubase-listening/scripts/listen.py (issue #79) on synthetic audio: silence, an eight-note
phrase with rests, overlapping tones, a pickup, mismatched sample rates and a gain-only pair. The expected answers
live only here, never in a listener's prompt."""
import json
import math
import os
import struct
import subprocess
import sys
import wave
import tmpdirs  # removes its temp folders at exit

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HELPER = os.path.join(ROOT, ".agents", "skills", "cubase-listening", "scripts", "listen.py")
failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail and not ok else ""))


def wav(path, rate, seconds, fn, channels=1, bits=16):
    n = int(rate * seconds)
    with wave.open(path, "wb") as w:
        w.setnchannels(channels), w.setsampwidth(bits // 8), w.setframerate(rate)
        fr = bytearray()
        for i in range(n):
            v = fn(i / rate)
            for _ in range(channels):
                if bits == 16:
                    fr += struct.pack("<h", max(-32768, min(32767, int(v * 32767))))
                else:
                    iv = max(-8388608, min(8388607, int(v * 8388607)))
                    fr += struct.pack("<i", iv)[:3]
        w.writeframes(bytes(fr))
    return path


def hz(m):
    return 440 * 2 ** ((m - 69) / 12)


def run(*args):
    r = subprocess.run([sys.executable, "-I", HELPER, *args], capture_output=True, text=True, timeout=300)
    return json.loads(r.stdout)


tmp = tmpdirs.mkdtemp(prefix="listen-helper-")

# silence
s = wav(os.path.join(tmp, "silence.wav"), 48000, 1.0, lambda t: 0.0)
r = run("notes", s)
report(r.get("silent") is True and r["notes"] == [], "silence: no notes, said so", json.dumps(r)[:200])

# an eight-note phrase with rests (and a pickup at 0.1 s): C major up, 0.2 s notes, 0.1 s rests, 24-bit
phrase = [60, 62, 64, 65, 67, 69, 71, 72]
starts = [0.1 + k * 0.3 for k in range(8)]


def phr(t):
    for m, st in zip(phrase, starts):
        if st <= t < st + 0.2:
            env = min(1.0, (t - st) / 0.005, (st + 0.2 - t) / 0.005)
            return 0.4 * env * math.sin(2 * math.pi * hz(m) * (t - st))
    return 0.0


p = wav(os.path.join(tmp, "phrase.wav"), 44100, 2.7, phr, bits=24)
r = run("notes", p)
got = [(n["midi_candidates"][0]["midi"] if n["midi_candidates"] else None, n["onset_s"], n["release_s"]) for n in r["notes"]]
ok = len(got) == 8 and all(g[0] == m for g, m in zip(got, phrase)) and \
    all(abs(g[1] - st) < 0.015 and abs(g[2] - (st + 0.2)) < 0.03 for g, st in zip(got, starts))
report(ok, "eight notes with rests: pitches, onsets (incl. the pickup at 0.1 s) and releases within 15 / 30 ms", json.dumps(got))
report(all(not n["uncertain"] for n in r["notes"]) and all(len(n["midi_candidates"]) == 3 for n in r["notes"]),
       "clean notes: certain, with the octave alternatives listed")
r2 = run("notes", p, "--from", "0.9", "--to", "1.6")
report([n["midi_candidates"][0]["midi"] for n in r2["notes"]] == [65, 67] and abs(r2["notes"][0]["onset_s"] - 1.0) < 0.015,
       "a range: only its notes, times still in seconds of the file", json.dumps(r2["notes"])[:200])

# overlapping tones (a tritone held together): uncertain, never a confident single pitch
ov = wav(os.path.join(tmp, "overlap.wav"), 48000, 0.6,
         lambda t: 0.3 * math.sin(2 * math.pi * hz(60) * t) + 0.3 * math.sin(2 * math.pi * hz(66) * t) if 0.05 < t < 0.55 else 0.0)
r = run("notes", ov)
report(len(r["notes"]) == 1 and r["notes"][0]["uncertain"] is True, "overlapping tones: one event, marked uncertain", json.dumps(r["notes"])[:200])

# A/B: mismatched sample rates and a gain-only pair
a = wav(os.path.join(tmp, "a.wav"), 48000, 1.0, lambda t: 0.5 * math.sin(2 * math.pi * 220 * t))
b = wav(os.path.join(tmp, "b.wav"), 48000, 1.0, lambda t: 0.25 * math.sin(2 * math.pi * 220 * t))
r = run("ab", a, b, "--out", os.path.join(tmp, "ab"))
report(abs(r["gain_db"]["a"] + 6.02) < 0.1 and r["gain_db"]["b"] == 0 and r["difference_after_match_db"] < -40 and
       any("same signal" in x for x in r["notes"]) and abs(r["rms_dbfs_after"]["a"] - r["rms_dbfs_after"]["b"]) < 0.05,
       "gain-only pair: the louder comes down, and after matching it is the same signal", json.dumps(r)[:300])
r = run("ab", a, b, "--no-match")
report(r["gain_db"] == {"a": 0.0, "b": 0.0} and "difference_after_match_db" not in r, "no matching: gains stay 0")
c = wav(os.path.join(tmp, "c.wav"), 44100, 0.8, lambda t: 0.99 * math.sin(2 * math.pi * 220 * t))
r = run("ab", a, c)
report(r["sample_rate"] == 48000 and any("sample rates differ" in x for x in r["notes"]) and any("lengths differ" in x for x in r["notes"]) and
       abs(r["range_s"][1] - 0.8) < 0.01, "mismatched rates and lengths: resampled, one common range, said", json.dumps(r)[:300])
loud = wav(os.path.join(tmp, "loud.wav"), 48000, 1.0, lambda t: 0.999 * (1 if math.sin(2 * math.pi * 100 * t) >= 0 else -1) * 0.5 + 0.49 * math.sin(2 * math.pi * 3000 * t))
r = run("ab", loud, a, "--out", os.path.join(tmp, "ab2"))
pk = 0
for f in r["files"].values():
    with wave.open(f) as w:
        sm = struct.unpack(f"<{w.getnframes() * w.getnchannels()}h", w.readframes(w.getnframes()))
        pk = max(pk, max(abs(v) for v in sm))
report(pk / 32767 <= 10 ** (-1 / 20) + 1e-3, "no clipping: both files peak at or below -1 dBFS", str(pk))

# the record
r = run("record", "--source", "render-123.wav", "--revision", "rv_abc", "--clip-offset-s", "1.5", "--observed", "last syllable masked",
        "--next", "guitar -2 dB, same range")
report(r["record"]["clip_offset_s"] == 1.5 and "uncertainty" in r["fields"], "a listening record with its fields")
r = run("record", "--source", "x.wav")
report("error" in r and "revision" in r["error"], "a record without revision, offset, observation or next is refused", json.dumps(r))
r = run("notes", os.path.join(tmp, "missing.wav"))
report("error" in r, "a missing file is an error, not a crash")

for root, dirs, files in os.walk(tmp, topdown=False):
    for f in files:
        os.remove(os.path.join(root, f))
    for d in dirs:
        os.rmdir(os.path.join(root, d))
os.rmdir(tmp)
print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
