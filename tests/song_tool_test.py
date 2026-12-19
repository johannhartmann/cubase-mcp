#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""CI tests of the song folder helper (cubase-song-session/scripts/song.py), without Cubase or a model."""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SONG = os.path.join(ROOT, ".agents", "skills", "cubase-song-session", "scripts", "song.py")
failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail and not ok else ""))


def run(*args):
    r = subprocess.run([sys.executable, "-I", SONG, *args], capture_output=True, text=True)
    try:
        return r.returncode, json.loads(r.stdout)
    except ValueError:
        return r.returncode, {"raw": r.stdout + r.stderr}


def edit(d, cid, fn):
    p = os.path.join(d, "candidates", cid, "song.json")
    s = json.load(open(p, encoding="utf-8"))
    fn(s)
    json.dump(s, open(p, "w", encoding="utf-8"), ensure_ascii=False)


tmp = tempfile.mkdtemp(prefix="song-tool-")
try:
    d = os.path.join(tmp, "song")
    code, out = run("init", d, "--title", "Ich dreh noch 'ne Runde", "--language", "de", "--tempo", "108")
    report(code == 0 and all(os.path.isdir(os.path.join(d, x)) for x in ("candidates", "renders", "reviews")),
           "init makes the folder with brief, candidates, renders, reviews", json.dumps(out))
    code, out = run("init", d, "--title", "again")
    report(code == 1 and json.load(open(os.path.join(d, "brief.json")))["title"].startswith("Ich"), "init never overwrites a brief")

    # get_notes output: parts with notes, start in beats from 'from', pitch a number
    gn = {"parts": [{"id": "prt_1", "notes": [
        {"id": "nt_a", "pitch": 64, "start": 3.5, "length": 0.5, "velocity": 90},
        {"id": "nt_b", "pitch": 67, "start": 4.0, "length": 1.25, "velocity": 100},
        {"id": "nt_c", "pitch": 64, "start": 5.5, "length": 0.25, "velocity": 80},
        {"id": "nt_d", "pitch": 64, "start": 5.75, "length": 0.25, "velocity": 80},
        {"id": "nt_e", "pitch": 69, "start": 6.0, "length": 1.5, "velocity": 110},
        {"id": "nt_f", "pitch": 67, "start": 7.5, "length": 0.5, "velocity": 90}]}]}
    gp = os.path.join(tmp, "notes.json")
    json.dump(gn, open(gp, "w"))
    code, out = run("new", d, "A01", "--notes", gp)
    s = json.load(open(os.path.join(d, "candidates", "A01", "song.json")))
    report(code == 0 and [n["start_tick"] for n in s["notes"]] == [1680, 1920, 2640, 2760, 2880, 3600] and
           s["notes"][4]["duration_ticks"] == 720 and s["notes"][0]["cubase_id"] == "nt_a",
           "new reads get_notes: beats to ticks at 480 per quarter, Cubase ids kept", json.dumps(s["notes"][:2]))
    code, out = run("new", d, "A01")
    report(code == 1, "new refuses an existing candidate")

    def words(s):
        s["syllables"] = [{"id": f"s{i + 1}", "text": t, "note_ids": [f"n{i + 1}"], "lexical_stress": st, "focus": False}
                          for i, (t, st) in enumerate([("Ich", False), ("dreh", True), ("noch", False), ("'ne", False), ("Run", True), ("de", False)])]
        s["syllables"][4]["focus"] = True
        s["locked"] = ["n5.start_tick", "n5.duration_ticks", "n5.midi", "s5.text"]
        s["start"] = "sentence"
    edit(d, "A01", words)
    code, out = run("check", d)
    report(code == 0 and out["ok"] and out["candidates"] == ["A01"], "a complete candidate passes", json.dumps(out))

    code, out = run("notes", d, "A01", "--part-start", "3")
    report(code == 0 and out["notes"][0] == {"pitch": 64, "start": 0.5, "length": 0.5, "velocity": 90} and len(out["notes"]) == 6,
           "notes gives write_notes / create_variations notes from the part start", json.dumps(out)[:300])
    code, out = run("notes", d, "A01", "--part-start", "4")
    report(code == 1, "notes refuses a part that starts after a note")

    # a child copies the parent; a locked note may not move unless released
    code, out = run("new", d, "A02", "--parent", "A01")
    edit(d, "A02", lambda s: s["notes"][4].update(start_tick=2900))
    code, out = run("check", d)
    report(code == 1 and any("locked n5.start_tick of A01 changed" in e for e in out["errors"]), "moving a locked note is an error", json.dumps(out))
    edit(d, "A02", lambda s: s.update(released=["n5.start_tick"]))
    code, out = run("check", d)
    report(code == 0, "a released lock may change", json.dumps(out))
    edit(d, "A02", lambda s: s["syllables"][4].update(text="Rou"))
    code, out = run("check", d)
    report(code == 1 and any("s5.text" in e for e in out["errors"]), "changing a locked syllable is an error", json.dumps(out))
    edit(d, "A02", lambda s: s["syllables"][4].update(text="Run"))

    # format errors
    edit(d, "A02", lambda s: s["syllables"].append({"id": "s7", "text": "x", "note_ids": ["n99"]}))
    code, out = run("check", d)
    report(code == 1 and any("s7" in e for e in out["errors"]), "a syllable on a missing note is an error")
    edit(d, "A02", lambda s: s["syllables"].pop())
    edit(d, "A02", lambda s: s["syllables"][2].update(note_ids=["n1"]))
    code, out = run("check", d)
    report(any("n1 carries" in w for w in out.get("warnings", [])) and any("starts before" in e for e in out["errors"]),
           "two syllables on one note warn; syllables out of order are an error", json.dumps(out))
    edit(d, "A02", lambda s: s["syllables"][2].update(note_ids=["n3"]))
    edit(d, "A02", lambda s: s["evidence"].update(heard=True))
    code, out = run("check", d)
    report(code == 1 and any("no render" in e for e in out["errors"]), "heard without a render is an error")
    edit(d, "A02", lambda s: s["evidence"].update(heard=False, sung_audio="sung"))
    code, out = run("check", d)
    report(code == 1 and any("sung_audio" in e for e in out["errors"]), "sung_audio is missing, rendered or recorded")
    edit(d, "A02", lambda s: s["evidence"].update(sung_audio="missing"))
    edit(d, "A02", lambda s: s.update(parent="A03"))
    code, out = run("check", d)
    report(code == 1 and any("parent A03 does not exist" in e for e in out["errors"]), "a missing parent is an error")
    edit(d, "A02", lambda s: s.update(parent="A01"))
    edit(d, "A01", lambda s: s.update(parent="A02"))
    code, out = run("check", d)
    report(code == 1 and any("cycle" in e for e in out["errors"]), "parents in a cycle are an error")
    edit(d, "A01", lambda s: s.update(parent=None))

    # reviews
    rv = {"format": "cubase-song/1", "audition": "aud_x", "candidates": ["A01", "A02"], "outcome": "keep",
          "passes": [{"kind": "audio_only", "audio_received": False, "critique": []}]}
    json.dump(rv, open(os.path.join(d, "reviews", "r1.json"), "w"))
    code, out = run("check", d)
    report(code == 1 and any("without a pass that received audio" in e for e in out["errors"]), "a verdict without audio is an error")
    rv["passes"][0].update(audio_received=True, critique=[{"t": 3.2, "issue": "title word masked"}])
    json.dump(rv, open(os.path.join(d, "reviews", "r1.json"), "w"))
    code, out = run("check", d)
    report(code == 1 and any("counter-proposal" in e for e in out["errors"]), "a critique needs a time and a counter-proposal")
    rv["passes"][0]["critique"][0]["try"] = "move the snare off beat 1 of bar 3"
    json.dump(rv, open(os.path.join(d, "reviews", "r1.json"), "w"))
    code, out = run("check", d)
    report(code == 0, "a review with times and counter-proposals passes", json.dumps(out))

    # duplicates: a transposition is the same idea, a new rhythm is not; other words are flagged
    run("new", d, "B01", "--parent", "A01")
    edit(d, "B01", lambda s: [n.update(midi=n["midi"] + 5) for n in s["notes"]] and None)
    edit(d, "B01", lambda s: s.update(locked=[], released=["n5", "s5"]))
    edit(d, "B01", lambda s: s["syllables"][1].update(text="fahr"))
    run("new", d, "C01", "--parent", "A01")
    edit(d, "C01", lambda s: s.update(locked=[], released=["n1", "n2", "n3", "n4", "n5", "n6", "s5"]))

    def other(s):
        for i, n in enumerate(s["notes"]):
            n.update(start_tick=i * 960, duration_ticks=240, midi=[60, 72, 59, 71, 62, 74][i])
    edit(d, "C01", other)
    code, out = run("dupes", d)
    groups = [sorted(g) for g in out.get("ideas", [])]
    pair = [p for p in out.get("same_idea", []) if {p["a"], p["b"]} == {"A01", "B01"}]
    report(code == 0 and ["C01"] in groups and any({"A01", "B01"} <= set(g) for g in groups) and pair and pair[0]["transposed"]
           and pair[0]["different_words"], "dupes: a transposition is one idea, other words are flagged, a new rhythm is apart", json.dumps(out)[:500])

    # a hesitation of a sixteenth is the same idea; the same rhythm on other pitches is not
    run("new", d, "E01", "--parent", "A01")
    edit(d, "E01", lambda s: [n.update(start_tick=n["start_tick"] + 120) for n in s["notes"] if n["id"] in ("n3", "n4")] and None)
    edit(d, "E01", lambda s: s.update(released=["n5"]) or s["notes"][4].update(start_tick=s["notes"][4]["start_tick"] + 60))
    run("new", d, "F01", "--parent", "A01")
    edit(d, "F01", lambda s: s.update(released=["n1", "n2", "n3", "n4", "n5", "n6", "s5"]))
    edit(d, "F01", lambda s: [n.update(midi=m) for n, m in zip(s["notes"], [60, 72, 55, 67, 52, 76])] and None)
    code, out = run("dupes", d)
    groups = [sorted(g) for g in out.get("ideas", [])]
    report(any({"A01", "E01"} <= set(g) for g in groups) and not any({"A01", "F01"} <= set(g) for g in groups) and out["too_short"] == [],
           "dupes: a pushed or held-back note keeps the idea, the same rhythm on other pitches does not", json.dumps(groups))

    code, out = run("check", os.path.join(tmp, "nowhere"))
    report(code == 1 and not out["ok"], "check of a folder without brief is an error")
    code, out = run("init", os.path.join(tmp, "x"), "--title", "t", "--meter", "4/5")
    report(code == 2, "a meter like 4/5 is a usage error")
finally:
    shutil.rmtree(tmp)

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
