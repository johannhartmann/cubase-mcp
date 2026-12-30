#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Local listening helpers for MCP for Cubase skills (issue #79). Python standard library only: no models, no downloads,
nothing leaves this machine. They give candidates to check by ear, never the answer.

  listen.py notes FILE.wav [--from S] [--to S]     onsets, releases and MIDI pitch candidates of isolated notes
  listen.py ab A.wav B.wav [--from S] [--to S] [--out DIR] [--no-match]
                                                    one common range, explicit gains, no clipping: two WAVs to compare
  listen.py record ...                              a listening record (see SKILL.md), checked and printed as JSON

Every answer is JSON on stdout. WAV only (16/24/32-bit PCM or 32-bit float, any rate, mono or more channels).
"""
import argparse
import json
import math
import os
import struct
import sys
import wave

NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]


# ---------------------------------------------------------------------------------------------------------------
# reading and writing
# ---------------------------------------------------------------------------------------------------------------
def read_wav(path):
    """(rate, channels as lists of floats in [-1, 1]); 32-bit float WAVs too (wave refuses format 3)"""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(f"{os.path.basename(path)} is not a WAV file")
    pos, fmt, body = 12, None, None
    while pos + 8 <= len(data):
        cid, size = data[pos:pos + 4], struct.unpack("<I", data[pos + 4:pos + 8])[0]
        chunk = data[pos + 8:pos + 8 + size]
        if cid == b"fmt ":
            fmt = struct.unpack("<HHIIHH", chunk[:16])
        elif cid == b"data":
            body = chunk
        pos += 8 + size + (size & 1)
    if not fmt or body is None:
        raise ValueError(f"{os.path.basename(path)} has no fmt or data chunk")
    tag, nch, rate, _, _, bits = fmt
    if tag == 0xFFFE:  # extensible: the sub format decides
        tag = 3 if bits == 32 and struct.unpack("<H", data[data.find(b"fmt ") + 8 + 24:data.find(b"fmt ") + 8 + 26])[0] == 3 else 1
    width = bits // 8
    n = len(body) // (width * nch)
    if tag == 3 and bits == 32:
        vals = struct.unpack(f"<{n * nch}f", body[:n * nch * 4])
    elif tag == 1 and bits == 16:
        vals = [v / 32768.0 for v in struct.unpack(f"<{n * nch}h", body[:n * nch * 2])]
    elif tag == 1 and bits == 24:
        vals = []
        for i in range(n * nch):
            b = body[i * 3:i * 3 + 3]
            v = b[0] | (b[1] << 8) | (b[2] << 16)
            vals.append((v - (1 << 24) if v & 0x800000 else v) / 8388608.0)
    elif tag == 1 and bits == 32:
        vals = [v / 2147483648.0 for v in struct.unpack(f"<{n * nch}i", body[:n * nch * 4])]
    else:
        raise ValueError(f"{os.path.basename(path)}: {bits}-bit format {tag} is not read here")
    return rate, [list(vals[c::nch]) for c in range(nch)]


def write_wav16(path, rate, channels):
    n = min(len(c) for c in channels)
    with wave.open(path, "wb") as w:
        w.setnchannels(len(channels)), w.setsampwidth(2), w.setframerate(rate)
        frames = bytearray()
        for i in range(n):
            for c in channels:
                frames += struct.pack("<h", max(-32768, min(32767, int(round(c[i] * 32767)))))
        w.writeframes(bytes(frames))


def mono(channels):
    n = min(len(c) for c in channels)
    return [sum(c[i] for c in channels) / len(channels) for i in range(n)]


def cut(rate, channels, t0, t1):
    a, b = int(round(t0 * rate)), int(round(t1 * rate)) if t1 is not None else None
    return [c[a:b] for c in channels]


def db(x):
    return 20 * math.log10(x) if x > 1e-12 else -240.0


# ---------------------------------------------------------------------------------------------------------------
# notes: onsets and releases from the level, pitch from autocorrelation (YIN's difference function)
# ---------------------------------------------------------------------------------------------------------------
def yin(x, rate, fmin=50.0, fmax=2000.0):
    """(frequency, aperiodicity 0..1): low aperiodicity = one clear period; None if there is none"""
    n = len(x)
    tmin, tmax = max(2, int(rate / fmax)), min(n // 2, int(rate / fmin))
    if tmax <= tmin + 2:
        return None, 1.0
    w = n - tmax
    d = [0.0] * (tmax + 1)
    for tau in range(tmin, tmax + 1):
        s = 0.0
        for i in range(0, w, 2):  # every second sample: plenty for pitch, half the time
            e = x[i] - x[i + tau]
            s += e * e
        d[tau] = s
    # cumulative mean normalised difference
    cm, run = [1.0] * (tmax + 1), 0.0
    for tau in range(1, tmax + 1):
        run += d[tau] if tau >= tmin else 0.0
        cm[tau] = d[tau] * (tau - tmin + 1) / run if tau >= tmin and run > 0 else 1.0
    best = None
    for tau in range(tmin + 1, tmax):
        if cm[tau] < 0.15 and cm[tau] <= cm[tau - 1] and cm[tau] <= cm[tau + 1]:
            best = tau
            break
    if best is None:
        best = min(range(tmin + 1, tmax), key=lambda t: cm[t])
    a, b, c = cm[best - 1], cm[best], cm[best + 1]
    den = a - 2 * b + c
    shift = 0.5 * (a - c) / den if abs(den) > 1e-12 else 0.0
    return rate / (best + shift), max(0.0, min(1.0, b))


def goertzel(x, rate, f):
    w = 2 * math.pi * f / rate
    c, s1, s2 = 2 * math.cos(w), 0.0, 0.0
    for i, v in enumerate(x):
        hann = 0.5 - 0.5 * math.cos(2 * math.pi * i / max(1, len(x) - 1))
        s1, s2 = v * hann + c * s1 - s2, s1
    return s1 * s1 + s2 * s2 - c * s1 * s2


def fundamental_share(x, rate, f):
    """the energy at f against the energy at its first eight harmonics: near 0 when f is only a common period"""
    e = [goertzel(x, rate, f * k) for k in range(1, 9) if f * k < rate / 2]
    tot = sum(e)
    return e[0] / tot if tot > 0 else 0.0


def midi_of(f):
    m = 69 + 12 * math.log2(f / 440.0)
    return m


def name_of(m):
    """Cubase's note name: MIDI 60 is C3"""
    return f"{NOTE_NAMES[m % 12]}{m // 12 - 2}"


def pitch_split(x, rate, hop, a, b):
    """split envelope frames [a, b) where the pitch steps to a new steady note"""
    dec = max(1, rate // 12000)  # 12 kHz is plenty for the pitch of a voice or a lead
    r = rate / dec
    step, size = int(0.03 * rate), int(0.04 * rate)
    lo, hi = a * hop, b * hop
    if hi - lo < 3 * size:
        return [(a, b)]
    track = []  # (sample, midi or None)
    for s0 in range(lo + size // 2, hi - size, step):
        frame = [sum(x[i:i + dec]) / dec for i in range(s0, s0 + size, dec)]
        f, ap = yin(frame, r, fmin=60.0, fmax=1500.0)
        track.append((s0, midi_of(f) if f and ap < 0.3 else None))
    cuts, ref = [], None
    for k, (s0, m) in enumerate(track):
        if m is None:
            continue
        if ref is None:
            ref = m
            continue
        nxt = next((mm for _, mm in track[k + 1:k + 3] if mm is not None), None)
        if abs(m - ref) > 0.5 and nxt is not None and abs(nxt - m) < 0.5:
            cuts.append(s0 // hop)
            ref = m
    pieces, cur = [], a
    for c in cuts:
        if c - cur > 10 and b - c > 10:
            pieces.append((cur, c))
            cur = c
    pieces.append((cur, b))
    return pieces


def notes(path, t0=0.0, t1=None):
    rate, ch = read_wav(path)
    ch = cut(rate, ch, t0, t1)
    x = mono(ch)
    hop = max(1, int(rate * 0.005))
    win = hop * 4
    env = []
    for i in range(0, max(0, len(x) - win), hop):
        s = 0.0
        for v in x[i:i + win]:
            s += v * v
        env.append(math.sqrt(s / win))
    peak = max(env) if env else 0.0
    out = {"source": os.path.basename(path), "sample_rate": rate, "from_s": t0, "to_s": t0 + len(x) / rate if x else t0,
           "method": "level envelope (5 ms hop, on above -30 dB of the peak, off below -40 dB) and YIN pitch over the "
                     "steady middle of each note; a held sound is split where its pitch steps (legato); candidates include the octaves YIN confuses",
           "notes": []}
    if peak < 10 ** (-70 / 20):
        out["silent"] = True
        out["limits"] = "silence (below -70 dBFS): no notes"
        return out
    on_t, off_t = peak * 10 ** (-30 / 20), peak * 10 ** (-40 / 20)
    segs, start = [], None
    for k, v in enumerate(env):
        if start is None and v >= on_t:
            start = k
        elif start is not None and v < off_t:
            segs.append((start, k))
            start = None
    if start is not None:
        segs.append((start, len(env)))
    # a level rise inside a held segment is a new onset (legato notes): split where the envelope jumps by 6 dB in 20 ms
    split = []
    for a, b in segs:
        cur = a
        for k in range(a + 4, b):
            if env[k] > 2.0 * env[k - 4] and env[k - 4] > off_t and k - cur > 10:
                split.append((cur, k - 2))
                cur = k - 2
        split.append((cur, b))
    # a pitch change with no level change is a new note too (legato, slurs): track the pitch every 30 ms and split where
    # it moves by more than half a semitone and stays there
    split = [piece for a, b in split for piece in pitch_split(x, rate, hop, a, b)]
    for a, b in split:
        # sample-accurate: the first and last samples above a tenth of this note's peak, inside the frames found
        lo, hi = a * hop, min(len(x), b * hop + win)
        seg_pk = max((abs(v) for v in x[lo:hi]), default=0.0)
        thr = 0.1 * seg_pk
        i0 = next((i for i in range(lo, hi) if abs(x[i]) >= thr), lo)
        i1 = next((i for i in range(hi - 1, lo, -1) if abs(x[i]) >= thr), hi)
        on, off = t0 + i0 / rate, t0 + i1 / rate
        if off - on < 0.03:  # too short for a pitch: listed as a hit, never as a note
            out.setdefault("short_hits", []).append({"onset_s": round(on, 3), "release_s": round(off, 3)})
            continue
        s0 = int(round((on - t0 + 0.25 * (off - on)) * rate))
        s1 = int(round((on - t0 + 0.75 * (off - on)) * rate))
        s1 = min(s1, s0 + int(0.08 * rate))
        frame = x[s0:s1]
        f, ap = yin(frame, rate) if len(frame) > rate // 40 else (None, 1.0)
        note = {"onset_s": round(on, 3), "release_s": round(off, 3)}
        if f is None or ap > 0.5:
            note["midi_candidates"] = []
            note["uncertain"] = True
            note["why"] = "no clear period (noise, a chord or overlapping notes)"
        elif fundamental_share(frame, rate, f) < 0.03:
            note["midi_candidates"] = []
            note["hz_period"] = round(f, 2)
            note["uncertain"] = True
            note["why"] = ("the common period has (almost) no energy of its own: several tones at once (a chord or "
                           "overlapping notes), or a sound without a fundamental")
        else:
            m = midi_of(f)
            r = int(round(m))
            cands = [{"midi": r, "name": name_of(r), "cents": round((m - r) * 100), "confidence": round(1 - ap, 2)}]
            for alt in (r - 12, r + 12):
                if 0 <= alt <= 127:
                    cands.append({"midi": alt, "name": name_of(alt), "cents": round((m - r) * 100), "confidence": round((1 - ap) * 0.3, 2),
                                  "why": "octave error is the usual mistake of this method"})
            note["midi_candidates"] = cands
            note["hz"] = round(f, 2)
            note["uncertain"] = ap > 0.2
            if ap > 0.2:
                note["why"] = "the period is not clean (several tones, noise or a fast change)"
        out["notes"].append(note)
    out["limits"] = ("isolated, mostly monophonic notes; chords and overlaps are marked uncertain, not resolved; onsets "
                     "within 20 ms of each other merge; legato steps smaller than half a semitone or shorter than 60 ms are not split; events shorter than 30 ms (hats, clicks) are in short_hits, without "
                     "pitch; times are seconds of this file (add a bar anchor to place them); names follow Cubase (MIDI 60 = "
                     "C3): pass the midi number")
    return out


# ---------------------------------------------------------------------------------------------------------------
# A/B: one range, explicit gain, no clipping
# ---------------------------------------------------------------------------------------------------------------
def resample(x, src, dst):
    if src == dst:
        return x
    n = int(len(x) * dst / src)
    out = []
    for i in range(n):
        p = i * src / dst
        k = int(p)
        frac = p - k
        a = x[k] if k < len(x) else 0.0
        b = x[k + 1] if k + 1 < len(x) else a
        out.append(a + (b - a) * frac)
    return out


def rms(chs):
    n = sum(len(c) for c in chs)
    return math.sqrt(sum(v * v for c in chs for v in c) / n) if n else 0.0


def ab(pa, pb, t0=0.0, t1=None, outdir=None, match=True, headroom_db=-1.0):
    ra, ca = read_wav(pa)
    rb, cb = read_wav(pb)
    rate = max(ra, rb)
    notes_ = []
    if ra != rb:
        notes_.append(f"sample rates differ ({ra} and {rb} Hz): both resampled to {rate} Hz (linear; fine for judging, not for nulling)")
        ca = [resample(c, ra, rate) for c in ca]
        cb = [resample(c, rb, rate) for c in cb]
    if len(ca) != len(cb):
        notes_.append("channel counts differ: both folded to mono")
        ca, cb = [mono(ca)], [mono(cb)]
    ca, cb = cut(rate, ca, t0, t1), cut(rate, cb, t0, t1)
    n = min(len(ca[0]), len(cb[0]))
    if len(ca[0]) != len(cb[0]):
        notes_.append(f"lengths differ: both cut to the common {n / rate:.3f} s")
    ca, cb = [c[:n] for c in ca], [c[:n] for c in cb]
    la, lb = rms(ca), rms(cb)
    ga = gb = 0.0
    if match and la > 1e-9 and lb > 1e-9:
        # the louder one comes down to the quieter (never up)
        if la > lb:
            ga = db(lb) - db(la)
        else:
            gb = db(la) - db(lb)
    pk = max(max((abs(v) for c in ca for v in c), default=0) * 10 ** (ga / 20), max((abs(v) for c in cb for v in c), default=0) * 10 ** (gb / 20))
    if pk > 10 ** (headroom_db / 20):
        extra = headroom_db - db(pk)
        ga += extra
        gb += extra
        notes_.append(f"both turned down a further {-extra:.2f} dB so neither clips (peak {headroom_db} dBFS)")
    out = {"range_s": [t0, t0 + n / rate], "sample_rate": rate, "gain_db": {"a": round(ga, 2), "b": round(gb, 2)},
           "level_matched": match, "notes": notes_,
           "rule": "apply these gains once; an audition take from preview_audio(audition, take) already carries its gain (#76): do not match it again"}
    if outdir:
        os.makedirs(outdir, exist_ok=True)
        fa, fb = os.path.join(outdir, "a.wav"), os.path.join(outdir, "b.wav")
        write_wav16(fa, rate, [[v * 10 ** (ga / 20) for v in c] for c in ca])
        write_wav16(fb, rate, [[v * 10 ** (gb / 20) for v in c] for c in cb])
        out["files"] = {"a": fa, "b": fb}
    la2, lb2 = la * 10 ** (ga / 20), lb * 10 ** (gb / 20)
    out["rms_dbfs_after"] = {"a": round(db(la2), 2), "b": round(db(lb2), 2)}
    if match and la > 1e-9 and lb > 1e-9:
        # gain-only pair: after matching, are they the same signal?
        d = math.sqrt(sum((x * 10 ** (ga / 20) - y * 10 ** (gb / 20)) ** 2 for c1, c2 in zip(ca, cb) for x, y in zip(c1, c2)) / max(1, n * len(ca)))
        out["difference_after_match_db"] = round(db(d) - db(la2), 1)
        if out["difference_after_match_db"] < -40:
            out["notes"].append("after level matching they are the same signal: any difference heard is level, not sound")
    return out


# ---------------------------------------------------------------------------------------------------------------
# the listening record
# ---------------------------------------------------------------------------------------------------------------
RECORD_FIELDS = {
    "source": "render file name, audition take (aud_…/B) or reference id (ref_…): never a guess",
    "revision": "the revision the clip was made from (rv_…), so the record survives a re-render",
    "clip_offset_s": "seconds from the start of the clip heard",
    "time": "project seconds or position (9.1.1.0), or reference seconds: say which",
    "bar_anchor": "optional: a bar line inside the clip (seconds) and its label, to place what was heard",
    "observed": "what was heard, in musical words (the last syllable drops under the guitar)",
    "measurement": "the number behind it, with its tool (analyze_audio band level, listen.py notes ...)",
    "uncertainty": "what could make it wrong (octave, overlap, level, a render that differs between passes)",
    "next": "the comparison that would decide it (B with the guitar 2 dB down, same range)",
}


def record(args):
    rec = {k: getattr(args, k) for k in RECORD_FIELDS if getattr(args, k, None) not in (None, "")}
    missing = [k for k in ("source", "revision", "clip_offset_s", "observed", "next") if k not in rec]
    if missing:
        raise ValueError("a listening record needs " + ", ".join(missing))
    return {"record": rec, "fields": RECORD_FIELDS}


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    n = sub.add_parser("notes")
    n.add_argument("file")
    n.add_argument("--from", dest="t0", type=float, default=0.0)
    n.add_argument("--to", dest="t1", type=float)
    a = sub.add_parser("ab")
    a.add_argument("a")
    a.add_argument("b")
    a.add_argument("--from", dest="t0", type=float, default=0.0)
    a.add_argument("--to", dest="t1", type=float)
    a.add_argument("--out")
    a.add_argument("--no-match", action="store_true")
    r = sub.add_parser("record")
    for k in RECORD_FIELDS:
        r.add_argument("--" + k.replace("_", "-"), dest=k, type=float if k == "clip_offset_s" else str)
    args = p.parse_args(argv)
    try:
        if args.cmd == "notes":
            res = notes(args.file, args.t0, args.t1)
        elif args.cmd == "ab":
            res = ab(args.a, args.b, args.t0, args.t1, args.out, not args.no_match)
        else:
            res = record(args)
    except (ValueError, OSError) as e:
        print(json.dumps({"error": str(e)}))
        return 2
    print(json.dumps(res, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
