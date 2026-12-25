#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks analyze_audio against reference signals (EBU Tech 3341/3342 style).

    build/bin/Release/cubase-mcp-testhost 7799 &
    python3 tests/audio_test.py http://127.0.0.1:7799/mcp

Runs without Cubase: analyze_audio with 'file' does not need the host. Standard library only.
"""
import array
import json
import math
import os
import random
import struct
import sys
import urllib.request
import tmpdirs  # removes its temp folders at exit

URL = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:7799/mcp"
DIR = tmpdirs.mkdtemp(prefix="cubase-mcp-audio-")
failures = 0


def analyze(**args):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "analyze_audio", "arguments": args}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(req, timeout=120))["result"]
    if r.get("isError"):
        raise RuntimeError(r["content"][0]["text"])
    return r["structuredContent"]


def check(name, value, want, tol):
    global failures
    ok = value is not None and abs(value - want) <= tol
    failures += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {value} (want {want} ± {tol})")


def check_true(name, cond, detail=""):
    global failures
    failures += not cond
    print(f"{'ok  ' if cond else 'FAIL'} {name} {detail}")


def sine(freq, dbfs, seconds, rate=48000, phase=0.0):
    a = 10 ** (dbfs / 20)
    return [a * math.sin(2 * math.pi * freq * i / rate + phase) for i in range(int(seconds * rate))]


def write(name, chans, rate=48000, kind="pcm24", mask=3):
    """kind: pcm16, pcm24, float32, ext24 (WAVE_FORMAT_EXTENSIBLE), aiff16, sowt16"""
    path = os.path.join(DIR, name)
    n, nch = len(chans[0]), len(chans)
    if kind.startswith(("aiff", "sowt")):
        little = kind.startswith("sowt")
        frames = b"".join(struct.pack("<h" if little else ">h", max(-32768, min(32767, round(chans[c][i] * 32768))))
                          for i in range(n) for c in range(nch))
        mant, exp = math.frexp(rate)  # 80-bit extended
        ext = struct.pack(">HQ", exp - 1 + 16383, int(mant * 2 ** 64))
        comm = struct.pack(">hIh", nch, n, 16) + ext + ((b"sowt" + b"\x00\x00") if little else b"")
        ssnd = struct.pack(">II", 0, 0) + frames
        body = (b"AIFC" if little else b"AIFF") + b"COMM" + struct.pack(">I", len(comm)) + comm + b"SSND" + struct.pack(">I", len(ssnd)) + ssnd
        open(path, "wb").write(b"FORM" + struct.pack(">I", len(body)) + body)
        return path
    if kind == "float32":
        tag, bits = 3, 32
        frames = b"".join(struct.pack("<f", chans[c][i]) for i in range(n) for c in range(nch))
    else:
        tag, bits = 1, (16 if kind == "pcm16" else 24)
        scale = 2 ** (bits - 1)
        out = bytearray()
        for i in range(n):
            for c in range(nch):
                v = max(-scale, min(scale - 1, round(chans[c][i] * scale)))
                out += v.to_bytes(bits // 8, "little", signed=True)
        frames = bytes(out)
    block = nch * bits // 8
    if kind == "ext24":
        fmt = struct.pack("<HHIIHHHHI", 0xFFFE, nch, rate, rate * block, block, bits, 22, bits, mask) + struct.pack("<H", 1) + b"\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71"
    else:
        fmt = struct.pack("<HHIIHH", tag, nch, rate, rate * block, block, bits)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(frames)) + frames
    open(path, "wb").write(b"RIFF" + struct.pack("<I", len(body)) + body)
    return path


# 1. EBU 3341 case 1/2: stereo 1 kHz sine at -23 / -33 dBFS reads -23 / -33 LUFS
s23 = sine(1000, -23, 20)
p = write("sine-23.wav", [s23, s23])
r = analyze(file=p)
check("integrated -23 dBFS sine", r["loudness"]["integrated_lufs"], -23.0, 0.1)
check("peak", r["level"]["peak_dbfs"], -23.0, 0.1)
check("rms", r["level"]["rms_dbfs"], -26.0, 0.1)
check("crest", r["level"]["crest_db"], 3.0, 0.1)
check("correlation", r["stereo"]["correlation"], 1.0, 0.01)
check_true("not silent", not r["silent"])
s33 = sine(1000, -33, 20)
check("integrated -33 dBFS sine", analyze(file=write("sine-33.wav", [s33, s33]))["loudness"]["integrated_lufs"], -33.0, 0.1)

# 2. EBU 3341 case 3: gating (-36 / -23 / -36 dBFS for 10 / 60 / 10 s) reads -23 LUFS
g = sine(1000, -36, 10) + sine(1000, -23, 60) + sine(1000, -36, 10)
check("gated integrated", analyze(file=write("gate.wav", [g, g], kind="pcm16"))["loudness"]["integrated_lufs"], -23.0, 0.1)

# 3. EBU 3342 case 1: -20 then -30 dBFS for 20 s each -> loudness range 10 LU
l = sine(1000, -20, 20) + sine(1000, -30, 20)
check("loudness range", analyze(file=write("lra.wav", [l, l], kind="pcm16"))["loudness"]["range_lu"], 10.0, 1.0)

# 4. true peak: fs/4 sine at 45 deg phase, samples hit 0.707 of the amplitude
tp = sine(12000, -6.02, 2, phase=math.pi / 4)
r = analyze(file=write("tp.wav", [tp, tp], kind="float32"))
check("sample peak (fs/4, 45 deg)", r["level"]["peak_dbfs"], -9.03, 0.1)
check("true peak", r["level"]["true_peak_dbtp"], -6.02, 0.3)

# 5. the same signal in other file formats gives the same loudness
for kind in ("pcm16", "float32", "ext24", "aiff16", "sowt16"):
    s = sine(1000, -23, 5, rate=44100)
    v = analyze(file=write(f"fmt-{kind}.{'aif' if kind[:4] in ('aiff', 'sowt') else 'wav'}", [s, s], rate=44100, kind=kind))
    check(f"format {kind} @44.1k", v["loudness"]["integrated_lufs"], -23.0, 0.15)

# 6. silence, phase, clipping
z = [0.0] * 48000
r = analyze(file=write("silence.wav", [z, z]))
check_true("silence detected", r["silent"] and r["loudness"]["integrated_lufs"] is None, str(r["notes"]))
s = sine(440, -10, 2)
r = analyze(file=write("phase.wav", [s, [-x for x in s]]))
check("anti-phase correlation", r["stereo"]["correlation"], -1.0, 0.01)
check_true("anti-phase note", any("phase" in n for n in r["notes"]))
r = analyze(file=write("left.wav", [s23, [0.0] * len(s23)]))
check("left only: left rms", r["stereo"]["rms_dbfs_left"], -26.0, 0.1)
check_true("left only: right channel silent, balance undefined",
           r["stereo"]["rms_dbfs_right"] is None and r["stereo"]["balance_db"] is None, json.dumps(r["stereo"]))
c = [max(-1.0, min(1.0, 2 * x)) for x in sine(100, 0, 1)]
r = analyze(file=write("clip.wav", [c, c], kind="float32"))
check_true("clipping reported", r["level"]["clipped_samples"] > 0 and any("Clipping" in n for n in r["notes"]))
# 16 bit, clipped on the positive side only: +full scale is 32767/32768, below 1.0
pos = [min(1.0, 2 * x) if x > 0 else x for x in sine(100, 0, 1)]
r = analyze(file=write("clip16.wav", [pos, pos], kind="pcm16"))
check_true("16 bit: positive clipping counted", r["level"]["clipped_samples"] > 1000 and any("Clipping" in n for n in r["notes"]),
           json.dumps(r["level"]))
r = analyze(file=write("full16.wav", [[0.9999, -0.5] * 100, [0.0] * 200], kind="pcm16"))
check_true("16 bit: a sample below full scale is no clipping", r["level"]["clipped_samples"] == 0, json.dumps(r["level"]))

# 6b. surround weights by the channel mask (BS.1770-4): one channel at -23 dBFS reads -26 LUFS at weight 1.0 and
# 1.5 dB more at 1.41; LFE is not measured
def one_channel(name, nch, idx, mask):
    t = sine(1000, -23, 5)
    return analyze(file=write(name, [t if c == idx else [0.0] * len(t) for c in range(nch)], kind="ext24", mask=mask))["loudness"]["integrated_lufs"]
check("7.1 side left (weight 1.41)", one_channel("71-sl.wav", 8, 6, 0x63F), -24.5, 0.15)
check("7.1 back left (weight 1.0)", one_channel("71-bl.wav", 8, 4, 0x63F), -26.0, 0.15)
check("5.1 written with back channels: back left is the surround", one_channel("51-bl.wav", 6, 4, 0x3F), -24.5, 0.15)
check("5.1 with side channels: side right", one_channel("51-sr.wav", 6, 5, 0x60F), -24.5, 0.15)
check("quad (FL FR BL BR): back left is the surround", one_channel("quad-bl.wav", 4, 2, 0x33), -24.5, 0.15)
check_true("5.1: LFE is not measured", one_channel("51-lfe.wav", 6, 3, 0x3F) is None)
check("7.1 front centre", one_channel("71-c.wav", 8, 2, 0x63F), -26.0, 0.15)

# 7. spectrum: a 100 Hz sine lands in 'bass' at its RMS level
s = sine(100, -12, 4)
r = analyze(file=write("bass.wav", [s, s]))
bands = {b["band"]: b["level_db"] for b in r["spectrum"]["bands"]}
check("bass band level", bands["bass"], -15.0, 0.3)
check_true("bass dominates", all(v is None or v < bands["bass"] - 30 for k, v in bands.items() if k != "bass"), str(bands))
s = sine(3000, -12, 4)
check("centroid of 3 kHz sine", analyze(file=write("hm.wav", [s, s]))["spectrum"]["centroid_hz"], 3000, 30)

# 8. timeline and comparison
q = sine(1000, -30, 4) + sine(1000, -20, 4)
p1 = write("before.wav", [q, q])
r = analyze(file=p1, compare_to=p1)
check_true("identical with itself", r["compare"]["identical"] and r["compare"]["loudness_lu"] == 0, json.dumps(r["compare"]))
tl = r["timeline"]
check("timeline first piece", tl[0]["loudness_lufs"], -30.0, 0.2)
check("timeline last piece", tl[-1]["loudness_lufs"], -20.0, 0.2)
louder = [x * 2 for x in q]
r = analyze(file=write("after.wav", [louder, louder]), compare_to=p1)
check("compare: +6 dB", r["compare"]["loudness_lu"], 6.0, 0.1)
check("compare: difference level", r["compare"]["difference_db"], 0.0, 0.1)
check("compare: per-piece change", r["timeline"][0]["change_lu"], 6.0, 0.2)
check_true("compare: not identical", not r["compare"]["identical"])

# 9. errors
try:
    analyze(file=os.path.join(DIR, "missing.wav"))
    check_true("missing file is an error", False)
except RuntimeError as e:
    check_true("missing file is an error", "cannot open" in str(e), str(e))

# --- compare_reference (issue #18): known gain and EQ differences ---------------------------------
def compare_ref(**args):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "compare_reference", "arguments": args}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(req, timeout=120))["result"]
    if r.get("isError"):
        raise RuntimeError(r["content"][0]["text"])
    return r["structuredContent"]


def tones(levels, seconds=6, rate=48000):
    """sum of sines: {freq: dBFS}"""
    parts = [sine(f, d, seconds, rate, phase=0.3 * k) for k, (f, d) in enumerate(levels.items())]
    return [sum(v) for v in zip(*parts)]


def band_diff(r, name):
    return next((b["difference_db"] for b in r["level_matched"]["tonal_balance"]["bands"] if b["band"] == name), None)


base = {40: -24, 100: -20, 400: -22, 1000: -22, 3000: -26, 5000: -28, 10000: -32}  # every band has its own tone
mixf = write("ref-mix.wav", [tones(base)] * 2)
quiet = write("ref-quiet.wav", [tones({f: d - 6 for f, d in base.items()})] * 2)
r = compare_ref(file=mixf, reference=quiet)
check("reference 6 dB quieter: loudness difference", r["raw"]["loudness_lu"], 6.0, 0.2)
check("gain only: no tonal difference in the bass", band_diff(r, "bass"), 0.0, 0.2)
check("gain only: no tonal difference in the mids", band_diff(r, "mid"), 0.0, 0.2)
check_true("gain only: no band singled out", "largest" not in r["level_matched"]["tonal_balance"])
check("gain only: crest factor equal", r["level_matched"]["dynamics"]["crest_db"]["difference"], 0.0, 0.2)
boosted = write("ref-bass.wav", [tones({**base, 100: -14})] * 2)
r = compare_ref(file=mixf, reference=boosted)
check("reference with 6 dB more bass: the mix has 6 dB less bass", band_diff(r, "bass"), -6.0, 0.5)
check("... the other bands stay at 0", band_diff(r, "mid"), 0.0, 0.3)
check_true("... and that is the largest tonal difference", r["level_matched"]["tonal_balance"].get("largest") == "bass",
           r["level_matched"]["tonal_balance"].get("largest", ""))
r441 = write("ref-441.wav", [tones(base, rate=44100)] * 2, rate=44100)
r = compare_ref(file=mixf, reference=r441)
check("44.1 kHz reference of the same signal: same loudness", r["raw"]["loudness_lu"], 0.0, 0.2)
check("... and the same tonal balance", band_diff(r, "bass"), 0.0, 0.3)
check_true("... the sample rates are named in limits", any("sample rates" in x for x in r["limits"]))
long = [v for v in [0.0] * (48000 * 4)] + tones(base, seconds=6)
r = compare_ref(file=mixf, reference=write("ref-offset.wav", [long, long]), reference_from=4, reference_to="0:10")
check("reference_from/to pick the excerpt", r["raw"]["loudness_lu"], 0.0, 0.2)
z = [0.0] * 48000 * 2
r = compare_ref(file=mixf, reference=write("ref-silent.wav", [z, z]))
check_true("silent reference: not comparable, with the reason", r["comparable"] is False and "silent" in r["why"], r.get("why", ""))
try:
    compare_ref(file=mixf, reference=quiet, reference_from=60)
    check_true("reference_from beyond the file is refused", False)
except RuntimeError as e:
    check_true("reference_from beyond the file is refused", "outside" in str(e), str(e)[:80])

# --- compare_structure (issue #65): song form from generated songs with known sections ---------------
# 120 BPM, 4/4, four-bar sections: intro (pad), verse (+ bass, kick, hats), chorus (+ a wide lead, louder), outro (pad)

FRATE = 24000
BAR = 2 * FRATE  # 120 BPM, 4/4


def write_f32(name, L, R, rate=FRATE):
    path = os.path.join(DIR, name)
    inter = array.array("f", [0.0]) * (2 * len(L))
    inter[0::2] = array.array("f", L)
    inter[1::2] = array.array("f", R)
    data = inter.tobytes()
    fmt = struct.pack("<HHIIHH", 3, 2, rate, rate * 8, 8, 32)
    body = b"WAVE" + b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(data)) + data
    open(path, "wb").write(b"RIFF" + struct.pack("<I", len(body)) + body)
    return path


def layer_bars():
    rnd = random.Random(7)
    t = [i / FRATE for i in range(BAR)]
    pad = [0.05 * (math.sin(2 * math.pi * 330 * x) + math.sin(2 * math.pi * 440 * x) + math.sin(2 * math.pi * 554 * x)) for x in t]
    beat = BAR // 4
    bass = [0.0] * BAR
    kick = [0.0] * BAR
    hats = [0.0] * BAR
    for b in range(4):
        for i in range(beat):
            x = i / FRATE
            bass[b * beat + i] = 0.25 * math.exp(-x * 3) * (math.sin(2 * math.pi * 55 * x) + 0.5 * math.sin(2 * math.pi * 110 * x))
        if b in (0, 2):
            for i in range(int(0.12 * FRATE)):
                x = i / FRATE
                kick[b * beat + i] = 0.5 * math.exp(-x * 30) * math.sin(2 * math.pi * (90 - 200 * x) * x)
    prev = 0.0
    noise = []
    for i in range(int(0.03 * FRATE)):
        v = rnd.uniform(-1, 1)
        noise.append(v - prev)
        prev = v
    for e in range(8):
        s = e * beat // 2
        for i, v in enumerate(noise):
            hats[s + i] = 0.15 * v * math.exp(-i / FRATE * 120)
    leadL = [0.06 * (math.sin(2 * math.pi * 880 * x) + 0.5 * math.sin(2 * math.pi * 2640 * x)) for x in t]
    leadR = [0.06 * (math.sin(2 * math.pi * 883 * x + 1.0) + 0.5 * math.sin(2 * math.pi * 2652 * x + 2.0)) for x in t]
    return pad, bass, kick, hats, leadL, leadR


PAD, BASS, KICK, HATS, LEADL, LEADR = layer_bars()


def bar(kind, gain=1.0, lead=None):
    """one bar of a section kind: (L, R)"""
    L = list(PAD)
    if kind in ("verse", "chorus"):
        L = [a + b + c + d for a, b, c, d in zip(PAD, BASS, KICK, HATS)]
    R = list(L)
    lg = 1.0 if kind == "chorus" else 0.0
    if lead is not None:
        lg = lead
    if lg:
        L = [a + lg * b for a, b in zip(L, LEADL)]
        R = [a + lg * b for a, b in zip(R, LEADR)]
    g = gain * (1.4 if kind == "chorus" else 1.0)
    return [0.5 * g * v for v in L], [0.5 * g * v for v in R]


def song(plan):
    """plan: list of (kind, bars, options{gain_from_bar: (bar, gain), crossfade: bars})"""
    L, R = [], []
    for kind, n, opt in plan:
        for k in range(n):
            gain = opt.get("gain", 1.0)
            if "gain_from_bar" in opt and k >= opt["gain_from_bar"][0]:
                gain *= opt["gain_from_bar"][1]
            lead = None
            if "lead_ramp" in opt:  # the lead fades in over the first bars (an ambiguous boundary)
                ramp = opt["lead_ramp"]
                lead = min(1.0, (k + 1) / (ramp + 1))
            l, r = bar(kind, gain, lead)
            L += l
            R += r
    return L, R


def sparse(seconds=48, seed=3):
    rnd = random.Random(seed)
    n = seconds * FRATE
    L = [0.03 * math.sin(2 * math.pi * 330 * i / FRATE) for i in range(n)]
    t = 0.7
    while t < seconds - 1:
        s = int(t * FRATE)
        for i in range(int(0.1 * FRATE)):
            L[s + i] += 0.4 * math.exp(-i / FRATE * 25) * math.sin(2 * math.pi * 70 * i / FRATE)
        t += rnd.uniform(1.3, 4.1)
    return L, list(L)


SONG = [("intro", 4, {}), ("verse", 4, {}), ("chorus", 4, {}), ("verse", 4, {}), ("chorus", 4, {}), ("outro", 4, {})]


def structure(**args):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "compare_structure", "arguments": args}}
    req = urllib.request.Request(URL, json.dumps(body).encode(), {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(req, timeout=300))["result"]
    if r.get("isError"):
        raise RuntimeError(r["content"][0]["text"])
    return r["structuredContent"]


def starts(form):
    return [s["from_s"] for s in form["sections"]]


L, R = song(SONG)
song_f = write_f32("form-song.wav", L, R)
gain_f = write_f32("form-gain.wav", [0.5 * v for v in L], [0.5 * v for v in R])
r = structure(reference=song_f, file=song_f)
ref = r["reference"]
r0_key = ref.get("key", {})
check("form: tempo inferred", ref["tempo"].get("bpm"), 120.0, 0.6)
check_true("form: tempo marked as inferred, with a confidence", ref["tempo"]["source"] == "inferred" and ref["tempo"]["confidence"] >= 0.5, json.dumps(ref["tempo"]))
check_true("form: the six known sections", starts(ref) == [0, 8, 16, 24, 32, 40], str(starts(ref)))
check_true("form: bars from the inferred tempo", [s.get("bar") for s in ref["sections"]] == [1, 5, 9, 13, 17, 21], str([s.get("bar") for s in ref["sections"]]))
roles = [s["inferred"]["role"] for s in ref["sections"]]
check_true("form: roles inferred (intro, verse, chorus, outro) and marked as inferred", roles == ["intro", "verse", "chorus", "verse", "chorus", "outro"]
           and all(s["boundary"]["source"] == "inferred" for s in ref["sections"]), str(roles))
check_true("form: measured apart from inferred", all("loudness_lufs" in s["measured"] and "role" in s["inferred"] for s in ref["sections"]))
v2c = next(t for t in r["comparison"]["transitions"] if t["from"].startswith("verse") and t["to"].startswith("chorus"))
check_true("form: verse to chorus gets louder and wider, with time and bar", v2c["reference"]["level_lu"] > 3 and v2c["reference"]["width_db"] > 10
           and v2c["reference"]["at_s"] == 16 and v2c["reference"]["bar"] == 9, json.dumps(v2c["reference"]))
i2v = r["comparison"]["transitions"][0]
check_true("form: the low end enters with the verse", any("low end enters" in x for x in i2v["reference"]["likely"]), json.dumps(i2v["reference"]["likely"]))
check_true("form: the same file has no differences and no proposal",
           all(not t.get("differences") for t in r["comparison"]["transitions"]) and r["comparison"]["proposal"] == [], json.dumps(r["comparison"]["proposal"]))

# gain alone never changes the arrangement: a copy 6 dB quieter, and a 6 dB step inside a verse
r = structure(reference=song_f, file=gain_f)
check_true("gain-only copy: the same sections", starts(r["project"]) == starts(r["reference"]), str(starts(r["project"])))
check_true("gain-only copy: no transition differences, no proposal",
           all(not t.get("differences") for t in r["comparison"]["transitions"]) and r["comparison"]["proposal"] == [], json.dumps(r["comparison"]))
check("gain-only copy: transitions measure the same change", r["comparison"]["transitions"][1]["project"]["level_lu"], r["comparison"]["transitions"][1]["reference"]["level_lu"], 0.15)
check_true("gain-only copy: the dynamics (peak over loudness) of every transition the same",
           all(t["project"] and t["reference"]["plr_db"] is not None and abs(t["project"]["plr_db"] - t["reference"]["plr_db"]) < 0.3
               for t in r["comparison"]["transitions"]), json.dumps([(t["reference"]["plr_db"], (t["project"] or {}).get("plr_db")) for t in r["comparison"]["transitions"]]))
# a squashed chorus (clipped to a third of its peak): the same arrangement, denser dynamics at verse -> chorus (#65)
peak = max(abs(v) for v in L)
lim = peak / 3


def squash(x, i):
    return max(-lim, min(lim, x)) * 2.0 if 16 * FRATE <= i < 24 * FRATE or 32 * FRATE <= i < 40 * FRATE else x


sq_f = write_f32("form-squashed.wav", [squash(v, i) for i, v in enumerate(L)], [squash(v, i) for i, v in enumerate(R)])
r = structure(reference=song_f, file=sq_f)
v2c = next(t for t in r["comparison"]["transitions"] if t["from"].startswith("verse") and t["to"].startswith("chorus"))
check_true("squashed chorus: verse to chorus differs in dynamics (peak over loudness), not in arrangement",
           any(d.startswith("dynamics") for d in v2c.get("differences", [])) and v2c["project"]["plr_db"] < v2c["reference"]["plr_db"] - 3 and
           not any(p["kind"] in ("repeat", "omit") for p in r["comparison"]["proposal"]),
           json.dumps({"diff": v2c.get("differences"), "ref": v2c["reference"]["plr_db"], "proj": v2c["project"]["plr_db"]}))
L3, R3 = song([("intro", 4, {}), ("verse", 4, {"gain_from_bar": (2, 2.0)}), ("chorus", 4, {"lead_ramp": 3}), ("verse", 4, {}), ("chorus", 4, {}), ("outro", 4, {})])
amb_f = write_f32("form-ambiguous.wav", L3, R3)
r = structure(reference=amb_f, file=song_f)
ref = r["reference"]
check_true("gain step inside a verse: no boundary there", 12 not in starts(ref), str(starts(ref)))
check_true("... reported as a level change instead", any(abs(x["at_s"] - 12) < 0.01 and abs(x["change_db"] - 6) < 1 for x in ref["level_changes"]), json.dumps(ref["level_changes"]))
# a reference that is one section with only a gain step: no form to follow, no omit or lengthen proposals
Lg, Rg = song([("verse", 8, {"gain_from_bar": (4, 2.0)})])
g_f = write_f32("form-gain-only.wav", Lg, Rg)
r = structure(reference=g_f, file=song_f, reference_sections=[{"from": "0s", "to": "16s", "name": "all"}])
check_true("a one-section reference with a gain step: a level change, no section proposals",
           len(r["reference"]["sections"]) == 1 and r["reference"]["level_changes"] and
           not any(p["kind"] in ("omit", "repeat", "shorten", "lengthen") for p in r["comparison"]["proposal"]) and r["comparison"].get("proposal_note"),
           json.dumps({"secs": len(r["reference"]["sections"]), "lc": r["reference"]["level_changes"], "prop": r["comparison"]["proposal"]})[:400])
r = structure(reference=amb_f, file=song_f, reference_sections=[{"from": "0s", "to": "8s", "name": "intro"}, {"from": "8s", "to": "16s", "name": "verse"},
                                                                {"from": "16s", "to": "48s", "name": "rest"}])
check_true("... also when the sections are given", any(abs(x["at_s"] - 12) < 0.01 for x in r["reference"]["level_changes"]),
           json.dumps(r["reference"]["level_changes"]))
amb = [s for s in ref["sections"] if s["boundary"].get("ambiguous")]
check_true("a lead fading in over bars: an ambiguous boundary with a range and lower confidence",
           len(amb) == 1 and amb[0]["boundary"]["between_s"][0] <= 16 <= amb[0]["boundary"]["between_s"][1] + 2 and amb[0]["boundary"]["confidence"] < 0.6, json.dumps(amb))

# --- keys and tempo changes (#65): inferred from the audio, marked as inferred -----------------------------
check_true("key: the generated song (A major pad, bass and lead on A) is in A major",
           r0_key.get("key") == "A major" or r0_key.get("or") == "A major", json.dumps(r0_key))


def chord_song(plan, bpm=120.0, drums=True):
    """plan: list of (tonic pitch class, minor, bars); I-IV-V-I triads (one per bar) over a root bass, a kick on beats"""
    beat = 60.0 / bpm
    barn = int(4 * beat * FRATE)
    rnd = random.Random(11)
    hat = [rnd.uniform(-1, 1) for _ in range(int(0.03 * FRATE))]
    hat = [0.3 * (hat[i] - (hat[i - 1] if i else 0)) * math.exp(-i / FRATE * 120) for i in range(len(hat))]
    L = []
    for tonic, minor, bars in plan:
        third = 3 if minor else 4
        for k in range(bars):
            deg = [0, 5, 7, 0][k % 4]
            root = 57 + (tonic - 9 + deg) % 12  # around A3
            notes = [root, root + (third if deg != 7 else 4), root + 7, root - 12]
            fs = [440 * 2 ** ((n - 69) / 12) for n in notes]
            for i in range(barn):
                x = i / FRATE
                v = sum(0.06 * math.sin(2 * math.pi * f * x) for f in fs)
                if drums:
                    xb = x % beat
                    ib = int(round(xb * FRATE))
                    v += hat[ib] if ib < len(hat) else 0
                L.append(v)
    return L, list(L)


Lk, Rk = chord_song([(0, False, 8), (0, False, 8)])           # C major throughout
Lt, Rt = chord_song([(2, False, 8), (2, False, 8)])           # the same, two semitones up (D major)
Lm, Rm = chord_song([(0, False, 8), (2, False, 8)])           # C major, then a modulation to D major
c_f, d_f, m_f = write_f32("key-c.wav", Lk, Rk), write_f32("key-d.wav", Lt, Rt), write_f32("key-mod.wav", Lm, Rm)
halves = [{"from": "0s", "to": "16s", "name": "A"}, {"from": "16s", "to": "32s", "name": "B"}]
r = structure(reference=c_f, file=d_f, reference_sections=halves, sections=halves)
check_true("key: C major and the transposed copy in D major, inferred", r["reference"]["key"].get("key") == "C major" and
           r["project"]["key"].get("key") == "D major" and r["reference"]["key"].get("inferred") is True,
           json.dumps([r["reference"]["key"], r["project"]["key"]]))
check_true("key: each aligned section reports the transposition (+2 semitones)",
           all(a.get("key", {}).get("relation") == "+2 semitones" for a in r["comparison"]["alignment"]), json.dumps([a.get("key") for a in r["comparison"]["alignment"]]))
r = structure(reference=m_f, file=c_f, reference_sections=halves, sections=halves)
ks = [s["inferred"]["key"].get("key") for s in r["reference"]["sections"]]
t = r["comparison"]["transitions"][0]
check_true("key: a modulation C -> D in the reference, per section", ks == ["C major", "D major"], str(ks))
check_true("key: ... named as a difference where the project stays in C", any(d.startswith("key:") for d in t.get("differences", [])), json.dumps(t.get("differences")))
Ln, Rn = chord_song([(9, True, 8)])                            # A minor (i-iv-V-i)
r = structure(reference=write_f32("key-am.wav", Ln, Rn), file=c_f)
check_true("key: a minor key (A minor)", r["reference"]["key"].get("key") == "A minor", json.dumps(r["reference"]["key"]))
nrnd = random.Random(5)
noise = [0.2 * nrnd.uniform(-1, 1) for _ in range(16 * FRATE)]
nz = write_f32("key-noise.wav", noise, noise)
r = structure(reference=nz, file=nz)
check_true("key: noise has no key, with the reason", r["reference"]["key"].get("known") is False and "pitch" in r["reference"]["key"].get("why", ""),
           json.dumps(r["reference"]["key"]))
# a tempo change: 120 BPM, then 150 BPM (the same chords: the sound does not change, given sections)
La, Ra = chord_song([(0, False, 8)], bpm=120)
Lb, Rb = chord_song([(0, False, 10)], bpm=150)
tc_f = write_f32("tempo-change.wav", La + Lb, Ra + Rb)
secs = [{"from": "0s", "to": "16s", "name": "slow"}, {"from": "16s", "to": "32s", "name": "fast"}]
r = structure(reference=tc_f, file=c_f, reference_sections=secs)
tch = r["reference"]["tempo"].get("changes", [])
bpms = [s["inferred"].get("bpm") for s in r["reference"]["sections"]]
check_true("tempo change in the reference: listed with the section's own tempo, and the bars are marked as estimates",
           len(tch) == 1 and any(b and abs(b - 120) < 2 for b in bpms) and any(b and abs(b - 150) < 2 for b in bpms)
           and any("tempo changes" in x for x in r["reference"]["limits"]), json.dumps({"changes": tch, "bpms": bpms}))
r = structure(reference=c_f, file=c_f, reference_sections=halves, sections=halves)
check_true("one tempo: no tempo changes listed", not r["reference"]["tempo"].get("changes"), json.dumps(r["reference"]["tempo"]))

# a missing verse: the project plays chorus, chorus where the reference has chorus, verse, chorus
L2, R2 = song([("intro", 4, {}), ("verse", 4, {}), ("chorus", 4, {}), ("chorus", 4, {}), ("outro", 4, {})])
miss_f = write_f32("form-missing.wav", L2, R2)
r = structure(reference=song_f, file=miss_f)
rep = [p for p in r["comparison"]["proposal"] if p["kind"] == "repeat"]
check_true("missing verse: one repeat proposed, of the project's verse, before its second chorus",
           len(rep) == 1 and rep[0]["repeat_project_section"] == 1 and rep[0]["insert_before_project_section"] == 3, json.dumps(r["comparison"]["proposal"]))
check_true("... the repeated chorus is split and marked as a repetition", any(s["boundary"].get("repeat") for s in r["project"]["sections"]), str(starts(r["project"])))

# user-marked sections, a longer intro in the project, a pickup: aligned by name, lengths in bars
named = [{"name": n, "from": 8 * i, "to": 8 * (i + 1)} for i, n in enumerate(["Intro", "Verse 1", "Chorus 1", "Verse 2", "Chorus 2", "Outro"])]
L4, R4 = song([("intro", 8, {})] + SONG[1:])
long_f = write_f32("form-long-intro.wav", L4, R4)
proj_named = [{"name": "Intro", "from": 0, "to": 16}] + [{"name": n, "from": 8 + 8 * i, "to": 16 + 8 * i} for i, n in enumerate(["Verse 1", "Chorus 1", "Verse 2", "Chorus 2", "Outro"], 1)]
r = structure(reference=song_f, reference_sections=named, reference_bpm=120, file=long_f, sections=proj_named, bpm=120)
check_true("user sections: kept as given and aligned by name", r["comparison"]["aligned_by"] == "section names"
           and all(s["boundary"]["source"] == "user" for s in r["reference"]["sections"]), r["comparison"]["aligned_by"])
sh = [p for p in r["comparison"]["proposal"] if p["kind"] == "shorten"]
check_true("longer intro: shorten it from 8 to 4 bars", len(sh) == 1 and sh[0]["project_section"] == 0 and sh[0]["project_bars"] == 8 and sh[0]["reference_bars"] == 4,
           json.dumps(r["comparison"]["proposal"]))
check_true("... the first chorus arrives 4 bars later in the project", r["comparison"]["first_chorus"]["reference"] == 8 and r["comparison"]["first_chorus"]["project"] == 12,
           json.dumps(r["comparison"].get("first_chorus")))
pick = [0.0] * FRATE + L  # one second of silence before the song: bar 1 is given
r = structure(reference=write_f32("form-pickup.wav", pick, [0.0] * FRATE + R), reference_bpm=120, reference_first_bar=1, file=song_f)
check_true("given first bar after a pickup: the verse starts at bar 5", any(s.get("bar") == 5 and abs(s["from_s"] - 9) < 0.01 for s in r["reference"]["sections"]),
           str([(s["from_s"], s.get("bar")) for s in r["reference"]["sections"]]))

# a sparse instrumental: no reliable tempo, no invented sections or roles
Ls, Rs = sparse()
r = structure(reference=write_f32("form-sparse.wav", Ls, Rs), file=song_f)
ref = r["reference"]
check_true("sparse: tempo uncertain, no bars", ref["tempo"].get("confidence", 0) < 0.35 and "bar" not in ref["sections"][0], json.dumps(ref["tempo"]))
check_true("sparse: one section, role unknown, the reason in limits", len(ref["sections"]) == 1 and ref["sections"][0]["inferred"]["role"] == "unknown"
           and any("no change of sound" in x for x in ref["limits"]), json.dumps(ref["limits"]))
before = os.path.getmtime(song_f), os.path.getsize(song_f)
structure(reference=song_f, file=gain_f)
check_true("the reference file is left as it was", (os.path.getmtime(song_f), os.path.getsize(song_f)) == before)
try:
    structure(reference=song_f, file=gain_f, sections=[{"from": 0, "to": 8}, {"from": 4, "to": 12}])
    check_true("overlapping sections are refused", False)
except RuntimeError as e:
    check_true("overlapping sections are refused", "overlap" in str(e), str(e)[:80])

# --- check_delivery (issue #66): delivery files and codec previews, decoded and compared -------------------
def delivery(url=None, **args):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "check_delivery", "arguments": args}}
    req = urllib.request.Request(url or URL, json.dumps(body).encode(), {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(req, timeout=600))["result"]
    if r.get("isError"):
        raise RuntimeError(r["content"][0]["text"])
    return r["structuredContent"]


import hashlib  # noqa: E402
rnd = random.Random(5)
music = [0.35 * math.sin(2 * math.pi * 220 * i / 48000) + 0.1 * rnd.uniform(-1, 1) for i in range(48000 * 6)]
vocal = [0.3 * math.sin(2 * math.pi * (600 + 40 * math.sin(i / 9000)) * i / 48000) for i in range(48000 * 6)]
full_d = write("dl-full.wav", [[a + b for a, b in zip(music, vocal)]] * 2, kind="float32")
inst_d = write("dl-instrumental.wav", [music] * 2, kind="float32")
gain_d = write("dl-full-6db.wav", [[0.5 * (a + b) for a, b in zip(music, vocal)]] * 2, kind="float32")
hot_d = write("dl-hot.wav", [[max(-0.995, min(0.995, 1.6 * (a + b))) for a, b in zip(music, vocal)]] * 2, kind="float32")
silent_d = write("dl-silent.wav", [[0.0] * (48000 * 6)] * 2, kind="float32")
digest = {f: hashlib.sha256(open(f, "rb").read()).hexdigest() for f in (full_d, inst_d, hot_d)}
prev = os.path.join(DIR, "previews")
r = delivery(files=[{"name": "Full", "file": full_d}, {"name": "Instrumental", "file": inst_d}, gain_d, silent_d], expected_seconds=6)
v = {x["name"]: x for x in r["versions"]}
check_true("delivery: full mix and instrumental verified, the same length", v["Full"]["verified"] and v["Instrumental"]["verified"]
           and v["Full"]["frames"] == v["Instrumental"]["frames"] == 288000, json.dumps(v["Full"])[:200])
check("delivery: gain-only version is 6 dB quieter", v["dl-full-6db"]["integrated_lufs"] - v["Full"]["integrated_lufs"], -6.0, 0.1)
check_true("delivery: the silent file fails with the reason", not v["dl-silent"]["verified"] and any("silent" in p for p in v["dl-silent"]["problems"]),
           json.dumps(v["dl-silent"]["problems"]))
check_true("delivery: a failed version invalidates alignment", not r["alignment"]["aligned"], json.dumps(r["alignment"]))
check_true("delivery: aligned verified pair", delivery(files=[full_d, inst_d], expected_seconds=6)["alignment"]["aligned"], "")
r = delivery(files=[full_d], expected_seconds=7)
check_true("delivery: a wrong length is a problem", not r["versions"][0]["verified"] and "expected" in r["versions"][0]["problems"][0], json.dumps(r["versions"][0]["problems"]))
r = delivery(files=[{"name": "Full", "file": full_d}, {"name": "Hot", "file": hot_d}], encode=["aac", "mp3", "opus"], preview_folder=prev)
pv = {x["name"]: {p["codec"]: p for p in x["previews"]} for x in r["versions"]}
aac = pv["Full"]["aac"]
check_true("delivery: AAC preview made outside the process and decoded", aac["available"] and os.path.exists(aac["file"]), json.dumps(aac)[:200])
check_true("delivery: AAC codec delay and padding accounted for (aligned, same length)", abs(aac["delay_samples"]) <= 1 and aac["length_difference_samples"] == 0
           and aac["match"] > 0.95, json.dumps(aac)[:300])
check("delivery: AAC keeps the loudness", aac["loudness_change_lu"], 0.0, 0.3)
check_true("delivery: a hot master clips after AAC decoding", pv["Hot"]["aac"]["clips"] and pv["Hot"]["aac"]["decoded"]["samples_at_or_over_full_scale"] > 0,
           json.dumps(pv["Hot"]["aac"])[:300])
check_true("delivery: the quieter master does not clip after decoding", not aac["clips"], json.dumps(aac["decoded"]))
mp3 = pv["Full"]["mp3"]
if mp3.get("encoder") == "lame":
    check_true("delivery: configured LAME actually encodes and decodes MP3",
               mp3["available"] and mp3.get("match", 0) > 0.9 and abs(mp3["loudness_change_lu"]) < 1,
               json.dumps(mp3)[:400])
check_true("delivery: a codec this Mac cannot encode is reported (or measured if it can)",
           (mp3["available"] is False and mp3.get("why")) or (mp3["available"] and "loudness_change_lu" in mp3), json.dumps(mp3)[:200])
check_true("delivery: Opus preview reported (made or unavailable with a reason)", pv["Full"]["opus"]["available"] or pv["Full"]["opus"].get("why"), json.dumps(pv["Full"]["opus"])[:200])
check_true("delivery: the WAVs are untouched", all(hashlib.sha256(open(f, "rb").read()).hexdigest() == h for f, h in digest.items()))
# a preview folder of the caller's: a file already there under the preview's name is not replaced
with open(aac["file"], "wb") as f:
    f.write(b"someone else's file")
r = delivery(files=[{"name": "Full", "file": full_d}], encode=["aac"], preview_folder=prev)
again = r["versions"][0]["previews"][0]
check_true("delivery: an existing file in the preview folder is not replaced", again["available"] is False and "already a file" in again.get("why", "")
           and open(aac["file"], "rb").read() == b"someone else's file", json.dumps(again)[:200])
# a Mac without the encoder (afconvert missing): every codec is reported unavailable with the reason, the WAV verified
if len(sys.argv) > 2:
    import socket
    import subprocess
    import time
    port = int(URL.rsplit(":", 1)[1].split("/")[0]) + 40
    host = subprocess.Popen([sys.argv[2], str(port)], env=dict(os.environ, CUBASE_MCP_AFCONVERT="/nonexistent/afconvert"),
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(50):
            try:
                socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
                break
            except OSError:
                time.sleep(0.1)
        r = delivery(url=f"http://127.0.0.1:{port}/mcp", files=[{"name": "Full", "file": full_d}], encode=["aac", "mp3"])
        prevs = r["versions"][0]["previews"]
        check_true("delivery: without an encoder every codec is unavailable with the reason, the WAV still verified",
                   r["versions"][0]["verified"] and len(prevs) == 2 and all(p["available"] is False and p.get("why") for p in prevs),
                   json.dumps(prevs)[:300])
        check_true("delivery: ... and the WAVs are untouched", all(hashlib.sha256(open(f, "rb").read()).hexdigest() == h for f, h in digest.items()))
    finally:
        host.terminate()
        host.wait(timeout=10)
try:
    delivery(files=["relative.wav"])
    check_true("delivery: a relative path is refused", False)
except RuntimeError as e:
    check_true("delivery: a relative path is refused", "absolute" in str(e), str(e)[:80])

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
