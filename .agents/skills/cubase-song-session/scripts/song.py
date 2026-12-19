#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""The song folder of a songwriting session: brief, candidates, reviews. Python standard library only; nothing leaves
this machine. It checks the record; it never judges the music.

  song.py init DIR --title T [--language de] [--tempo 108] [--meter 4/4]
                                       a song folder with brief.json, candidates/, renders/, reviews/
  song.py new DIR ID [--parent P] [--notes FILE] [--from-beats B]
                                       a candidate; --notes reads get_notes output (JSON), --parent copies the parent
  song.py check DIR                    every file against the format, and every lock against the parent
  song.py notes DIR ID [--part-start B]
                                       the candidate's notes for write_notes or create_variations kind notes
  song.py dupes DIR [--threshold 0.85] candidates that are the same idea (transposition included)

Every answer is JSON on stdout; the exit code is 0 when it is ok, 1 when the record has errors, 2 for a usage error.
Positions are ticks from the song start (bar 1 at tick 0, 480 per quarter); pitches are MIDI numbers (60 = C3).
"""
import argparse
import difflib
import json
import os
import re
import sys

FORMAT = "cubase-song/1"
PPQ = 480
STARTS = ("sentence", "vocal", "track", "given")
SUNG = ("missing", "rendered", "recorded")
SCORE = ("draft", "checked")
OUTCOMES = ("keep", "change", "equal", "undecidable")
ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def save(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
        f.write("\n")


def cand_path(d, cid):
    return os.path.join(d, "candidates", cid, "song.json")


def candidates(d):
    root = os.path.join(d, "candidates")
    if not os.path.isdir(root):
        return {}
    out = {}
    for cid in sorted(os.listdir(root)):
        p = cand_path(d, cid)
        if os.path.exists(p):
            out[cid] = p
    return out


def meter_of(text):
    m = re.fullmatch(r"(\d+)/(\d+)", text or "")
    if not m or int(m.group(1)) < 1 or int(m.group(2)) not in (1, 2, 4, 8, 16, 32):
        raise ValueError(f"meter '{text}' is not like 4/4")
    return [int(m.group(1)), int(m.group(2))]


# ---- init / new ----------------------------------------------------------------------------------------------

def cmd_init(a):
    if os.path.exists(os.path.join(a.dir, "brief.json")):
        return {"ok": False, "errors": [f"{a.dir} already has a brief.json; nothing was changed"]}, 1
    brief = {
        "format": FORMAT,
        "title": a.title,
        "language": a.language,
        "tempo": [{"tick": 0, "bpm": a.tempo}],
        "meter": [{"bar": 1, "signature": meter_of(a.meter)}],
        "start": None,
        "artist": {"voice": None, "range_midi": None, "listener": None, "situation": None},
        "fixed": [],
        "free": [],
        "references": [],
        "budget": {"ideas": 6, "concepts": 3, "versions": 3, "repairs_per_spot": 2},
        "gates": {"concept": None, "hook": None, "final": None},
        "open": [],
    }
    save(os.path.join(a.dir, "brief.json"), brief)
    for sub in ("candidates", "renders", "reviews"):
        os.makedirs(os.path.join(a.dir, sub), exist_ok=True)
    return {"ok": True, "dir": os.path.abspath(a.dir), "brief": brief}, 0


def notes_from_cubase(data, from_beats):
    """get_notes output (parts with notes, or a flat list) to the record's notes: ticks from the song start."""
    if isinstance(data, dict) and "structuredContent" in data:
        data = data["structuredContent"]
    flat = []
    if isinstance(data, dict):
        for part in data.get("parts", []):
            flat += part.get("notes", [])
        flat += data.get("notes", [])
    elif isinstance(data, list):
        flat = data
    out = []
    for n in sorted(flat, key=lambda n: (float(n["start"]), n["pitch"]["number"] if isinstance(n["pitch"], dict) else n["pitch"])):
        pitch = n["pitch"]["number"] if isinstance(n["pitch"], dict) else n["pitch"]
        if not isinstance(pitch, int):
            raise ValueError(f"note pitch {pitch!r} is not a MIDI number")
        note = {"id": f"n{len(out) + 1}",
                "start_tick": round((float(n["start"]) + from_beats) * PPQ),
                "duration_ticks": max(1, round(float(n.get("length", 1)) * PPQ)),
                "midi": pitch}
        if "velocity" in n:
            note["velocity"] = n["velocity"]
        if "id" in n:
            note["cubase_id"] = n["id"]
        out.append(note)
    return out


def cmd_new(a):
    if not os.path.exists(os.path.join(a.dir, "brief.json")):
        return {"ok": False, "errors": [f"{a.dir} has no brief.json (song.py init first)"]}, 1
    if not ID.match(a.id):
        return {"ok": False, "errors": [f"candidate id '{a.id}': letters, digits, '.', '_' and '-', at most 64"]}, 2
    path = cand_path(a.dir, a.id)
    if os.path.exists(path):
        return {"ok": False, "errors": [f"candidate {a.id} exists; edit it and raise its revision instead"]}, 1
    brief = load(os.path.join(a.dir, "brief.json"))
    song = {"format": FORMAT, "candidate": a.id, "parent": None, "parent_revision": None, "revision": 1,
            "concept": None, "start": None, "ppq": PPQ, "tempo": brief.get("tempo"), "meter": brief.get("meter"),
            "window": None, "phrases": [], "notes": [], "syllables": [], "lyrics": "", "locked": [], "released": [],
            "change": None, "cubase": {}, "evidence": {"score": "draft", "sung_audio": "missing", "heard": False, "renders": []}}
    if a.parent:
        pp = cand_path(a.dir, a.parent)
        if not os.path.exists(pp):
            return {"ok": False, "errors": [f"no candidate {a.parent} to copy"]}, 1
        par = load(pp)
        for k in ("concept", "start", "tempo", "meter", "window", "phrases", "notes", "syllables", "lyrics", "locked"):
            song[k] = par.get(k, song[k])
        song["parent"], song["parent_revision"] = a.parent, par.get("revision")
    if a.notes:
        song["notes"] = notes_from_cubase(load(a.notes), a.from_beats)
        song["syllables"] = [s for s in song["syllables"] if set(s.get("note_ids", [])) <= {n["id"] for n in song["notes"]}]
    save(path, song)
    return {"ok": True, "candidate": a.id, "file": os.path.abspath(path), "notes": len(song["notes"])}, 0


# ---- check -----------------------------------------------------------------------------------------------------

def field(obj, path):
    """'n5' is the whole object, 'n5.start_tick' one field."""
    return obj if path is None else obj.get(path)


def lock_targets(song):
    by = {}
    for n in song.get("notes", []):
        by[n.get("id")] = n
    for s in song.get("syllables", []):
        by[s.get("id")] = s
    return by


def check_brief(b, errs):
    if b.get("format") != FORMAT:
        errs.append(f"brief.json: format is not {FORMAT}")
    if not isinstance(b.get("title"), str) or not b["title"].strip():
        errs.append("brief.json: no title")
    if b.get("start") not in (None,) + STARTS:
        errs.append(f"brief.json: start is one of {', '.join(STARTS)}")
    bud = b.get("budget", {})
    for k in ("ideas", "concepts", "versions", "repairs_per_spot"):
        if not isinstance(bud.get(k), int) or bud[k] < 1:
            errs.append(f"brief.json: budget.{k} is a whole number of at least 1")
    for g, v in (b.get("gates") or {}).items():
        if g not in ("concept", "hook", "final"):
            errs.append(f"brief.json: unknown gate '{g}'")
        elif v is not None and not (isinstance(v, dict) and v.get("by") == "musician" and v.get("choice")):
            errs.append(f"brief.json: gate {g} is null until the musician decides, then {{by: musician, choice, note}}")


def check_song(cid, s, errs, warns):
    w = lambda m: errs.append(f"{cid}: {m}")  # noqa: E731
    if s.get("format") != FORMAT:
        w(f"format is not {FORMAT}")
    if s.get("candidate") != cid:
        w(f"candidate is '{s.get('candidate')}', its folder is '{cid}'")
    if not isinstance(s.get("revision"), int) or s["revision"] < 1:
        w("revision is a whole number of at least 1")
    if s.get("ppq") != PPQ:
        w(f"ppq is {PPQ}")
    if s.get("start") not in (None,) + STARTS:
        w(f"start is one of {', '.join(STARTS)}")
    for t in s.get("tempo") or []:
        if not (isinstance(t.get("tick"), int) and isinstance(t.get("bpm"), (int, float)) and 20 <= t["bpm"] <= 400):
            w(f"tempo event {t} needs tick and bpm (20-400)")
    ticks = [t.get("tick") for t in s.get("tempo") or []]
    if ticks and (ticks[0] != 0 or ticks != sorted(ticks)):
        w("tempo events start at tick 0, in order")
    ids, notes = set(), s.get("notes", [])
    for n in notes:
        nid = n.get("id")
        if not isinstance(nid, str) or not nid or nid in ids:
            w(f"note id {nid!r} is missing or repeated")
        ids.add(nid)
        if not (isinstance(n.get("start_tick"), int) and n["start_tick"] >= 0):
            w(f"note {nid}: start_tick is a whole number >= 0")
        if not (isinstance(n.get("duration_ticks"), int) and n["duration_ticks"] > 0):
            w(f"note {nid}: duration_ticks is a whole number > 0")
        if not (isinstance(n.get("midi"), int) and 0 <= n["midi"] <= 127):
            w(f"note {nid}: midi is 0-127")
    sids, used = set(), {}
    last = -1
    for sy in s.get("syllables", []):
        sid = sy.get("id")
        if not isinstance(sid, str) or not sid or sid in sids or sid in ids:
            w(f"syllable id {sid!r} is missing or repeated")
        sids.add(sid)
        if not isinstance(sy.get("text"), str) or not sy["text"]:
            w(f"syllable {sid}: no text")
        nids = sy.get("note_ids", [])
        if not nids or any(x not in ids for x in nids):
            w(f"syllable {sid}: note_ids name notes of this candidate")
            continue
        first = min(n["start_tick"] for n in notes if n["id"] in nids)
        if first < last:
            w(f"syllable {sid} starts before the syllable before it")
        last = first
        for x in nids:
            used.setdefault(x, []).append(sid)
        for k in ("lexical_stress", "focus"):
            if k in sy and not isinstance(sy[k], bool):
                w(f"syllable {sid}: {k} is true or false")
    for x, ss in used.items():
        if len(ss) > 1:
            warns.append(f"{cid}: note {x} carries {', '.join(ss)}: write the split on the held note (at_tick) or give each its own note")
    targets = lock_targets(s)
    for lk in s.get("locked", []):
        base, _, f = str(lk).partition(".")
        if base not in targets:
            w(f"lock '{lk}' names nothing in this candidate")
        elif f and f not in targets[base]:
            w(f"lock '{lk}': {base} has no field {f}")
    ev = s.get("evidence", {})
    if ev.get("score") not in SCORE:
        w(f"evidence.score is one of {', '.join(SCORE)}")
    if ev.get("sung_audio") not in SUNG:
        w(f"evidence.sung_audio is one of {', '.join(SUNG)}")
    if not isinstance(ev.get("heard"), bool):
        w("evidence.heard is true or false")
    if ev.get("heard") and not ev.get("renders"):
        w("evidence.heard is true but no render is named")
    ch = s.get("change")
    if ch is not None:
        if not isinstance(ch, dict) or not isinstance(ch.get("base_revision"), int) or not ch.get("expected"):
            w("change names base_revision, the ids touched and the expected effect")


def check_locks(cid, s, par, errs, warns):
    if s.get("parent_revision") != par.get("revision"):
        warns.append(f"{cid}: parent {s['parent']} is now revision {par.get('revision')}, this was made from {s.get('parent_revision')}: locks checked against the current one")
    mine, theirs = lock_targets(s), lock_targets(par)
    released = set(map(str, s.get("released", [])))
    for lk in par.get("locked", []):
        lk = str(lk)
        base, _, f = lk.partition(".")
        if lk in released or base in released:
            continue
        if base not in mine:
            errs.append(f"{cid}: locked {lk} of {s['parent']} is gone (not released)")
        elif field(mine[base], f or None) != field(theirs.get(base, {}), f or None):
            errs.append(f"{cid}: locked {lk} of {s['parent']} changed (not released)")


def check_review(name, r, cands, errs):
    w = lambda m: errs.append(f"reviews/{name}: {m}")  # noqa: E731
    if r.get("format") != FORMAT:
        w(f"format is not {FORMAT}")
    if not r.get("audition"):
        w("no audition id")
    for c in r.get("candidates", []):
        if c not in cands:
            w(f"names candidate {c}, which does not exist")
    if r.get("outcome") not in OUTCOMES:
        w(f"outcome is one of {', '.join(OUTCOMES)}")
    for p in r.get("passes", []):
        if p.get("kind") not in ("audio_only", "with_brief", "reversed", "control"):
            w(f"pass kind {p.get('kind')!r}")
        if not isinstance(p.get("audio_received"), bool):
            w("each pass says audio_received (true or false)")
        for c in p.get("critique", []):
            if not isinstance(c.get("t"), (int, float)) or not c.get("try"):
                w("each critique has a time t (seconds in the clip) and a counter-proposal (try)")
    if r.get("outcome") in ("keep", "change") and not any(p.get("audio_received") for p in r.get("passes", [])):
        w(f"outcome {r['outcome']} without a pass that received audio")


def cmd_check(a):
    errs, warns = [], []
    bp = os.path.join(a.dir, "brief.json")
    if not os.path.exists(bp):
        return {"ok": False, "errors": [f"{a.dir} has no brief.json"]}, 1
    try:
        check_brief(load(bp), errs)
    except ValueError as e:
        errs.append(f"brief.json: {e}")
    songs = {}
    for cid, p in candidates(a.dir).items():
        try:
            songs[cid] = load(p)
        except ValueError as e:
            errs.append(f"{cid}: not JSON ({e})")
            continue
        check_song(cid, songs[cid], errs, warns)
    for cid, s in songs.items():
        seen, cur = {cid}, s
        while cur.get("parent"):
            p = cur["parent"]
            if p not in songs:
                errs.append(f"{cid}: parent {p} does not exist")
                break
            if p in seen:
                errs.append(f"{cid}: the parents form a cycle")
                break
            seen.add(p)
            cur = songs[p]
        if s.get("parent") in songs:
            check_locks(cid, s, songs[s["parent"]], errs, warns)
    rd = os.path.join(a.dir, "reviews")
    for fn in sorted(os.listdir(rd)) if os.path.isdir(rd) else []:
        if fn.endswith(".json"):
            try:
                check_review(fn, load(os.path.join(rd, fn)), songs, errs)
            except ValueError as e:
                errs.append(f"reviews/{fn}: not JSON ({e})")
    return {"ok": not errs, "candidates": sorted(songs), "errors": errs, "warnings": warns}, 0 if not errs else 1


# ---- notes / dupes ------------------------------------------------------------------------------------------------

def cmd_notes(a):
    p = cand_path(a.dir, a.id)
    if not os.path.exists(p):
        return {"ok": False, "errors": [f"no candidate {a.id}"]}, 1
    s = load(p)
    out = []
    for n in sorted(s.get("notes", []), key=lambda n: (n["start_tick"], n["midi"])):
        start = n["start_tick"] / PPQ - a.part_start
        if start < 0:
            return {"ok": False, "errors": [f"note {n['id']} starts before the part (--part-start {a.part_start})"]}, 1
        x = {"pitch": n["midi"], "start": round(start, 6), "length": round(n["duration_ticks"] / PPQ, 6)}
        if "velocity" in n:
            x["velocity"] = n["velocity"]
        out.append(x)
    return {"ok": True, "candidate": a.id, "revision": s.get("revision"), "notes": out}, 0


def shape(s):
    """What makes a melody this idea: intervals, onset distances and rests; transposition does not change it."""
    ns = sorted(s.get("notes", []), key=lambda n: (n["start_tick"], -n["midi"]))
    mel = []
    for n in ns:  # the top note of a chord is the melody
        if mel and mel[-1]["start_tick"] == n["start_tick"]:
            continue
        mel.append(n)
    toks = []
    for a, b in zip(mel, mel[1:]):
        ioi = max(1, round((b["start_tick"] - a["start_tick"]) / (PPQ / 4)))  # in sixteenths
        rest = b["start_tick"] - (a["start_tick"] + a["duration_ticks"]) >= PPQ / 4
        toks.append((b["midi"] - a["midi"], ioi, rest))
    return toks


def similarity(a, b):
    """0-1: the intervals aligned, and on each aligned step the onset distance within a sixteenth (a small push or
    hesitation is the same idea) and the same rest. Intervals weigh most: the same rhythm on other pitches is
    another melody."""
    m = difflib.SequenceMatcher(None, [t[0] for t in a], [t[0] for t in b], autojunk=False)
    w = 0.0
    for blk in m.get_matching_blocks():
        for k in range(blk.size):
            x, y = a[blk.a + k], b[blk.b + k]
            w += 0.6 + 0.3 * (abs(x[1] - y[1]) <= 1) + 0.1 * (x[2] == y[2])
    return 2 * w / (len(a) + len(b))


def words(s):
    return " ".join(sy.get("text", "") for sy in s.get("syllables", [])).strip().lower()


def cmd_dupes(a):
    songs = {cid: load(p) for cid, p in candidates(a.dir).items()}
    ids = sorted(songs)
    shapes = {c: shape(songs[c]) for c in ids}
    parent = {c: c for c in ids}

    def root(c):
        while parent[c] != c:
            parent[c] = parent[parent[c]]
            c = parent[c]
        return c
    pairs = []
    for i, x in enumerate(ids):
        for y in ids[i + 1:]:
            sx, sy = shapes[x], shapes[y]
            if len(sx) < 2 or len(sy) < 2:
                continue
            r = similarity(sx, sy)
            if r >= a.threshold:
                parent[root(y)] = root(x)
                pairs.append({"a": x, "b": y, "similarity": round(r, 3),
                              "transposed": sx == sy and songs[x]["notes"] and songs[y]["notes"] and
                              songs[x]["notes"][0]["midi"] != songs[y]["notes"][0]["midi"],
                              "different_words": bool(words(songs[x])) and bool(words(songs[y])) and words(songs[x]) != words(songs[y])})
    groups = {}
    for c in ids:
        groups.setdefault(root(c), []).append(c)
    return {"ok": True, "threshold": a.threshold,
            "ideas": [g for g in groups.values()],
            "same_idea": pairs,
            "too_short": [c for c in ids if len(shapes[c]) < 2],
            "note": "One group is one idea; keep both texts where different_words is true. too_short: under three notes, not compared."}, 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    q = sub.add_parser("init")
    q.add_argument("dir")
    q.add_argument("--title", required=True)
    q.add_argument("--language", default="en")
    q.add_argument("--tempo", type=float, default=120.0)
    q.add_argument("--meter", default="4/4")
    q = sub.add_parser("new")
    q.add_argument("dir")
    q.add_argument("id")
    q.add_argument("--parent")
    q.add_argument("--notes", help="get_notes output saved as JSON")
    q.add_argument("--from-beats", type=float, default=0.0, help="the 'from' of that get_notes call, in beats from the song start")
    q = sub.add_parser("check")
    q.add_argument("dir")
    q = sub.add_parser("notes")
    q.add_argument("dir")
    q.add_argument("id")
    q.add_argument("--part-start", type=float, default=0.0, help="beats from the song start to the part's start")
    q = sub.add_parser("dupes")
    q.add_argument("dir")
    q.add_argument("--threshold", type=float, default=0.85)
    a = p.parse_args(argv)
    try:
        out, code = {"init": cmd_init, "new": cmd_new, "check": cmd_check, "notes": cmd_notes, "dupes": cmd_dupes}[a.cmd](a)
    except (ValueError, KeyError, TypeError, OSError) as e:
        out, code = {"ok": False, "errors": [f"{type(e).__name__}: {e}"]}, 2
    json.dump(out, sys.stdout, ensure_ascii=False, indent=2)
    print()
    return code


if __name__ == "__main__":
    sys.exit(main())
