#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""CI tests of the listening evaluation (issue #80): fixtures and scoring, without a model or Cubase."""
import json
import os
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import listening_eval as le  # noqa: E402

failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail and not ok else ""))


tmp = tempfile.mkdtemp(prefix="listening-eval-")
try:
    m1 = le.fixtures(os.path.join(tmp, "a"), 1)
    m1b = le.fixtures(os.path.join(tmp, "b"), 1)
    m2 = le.fixtures(os.path.join(tmp, "c"), 2)
    report(m1["files"] == m1b["files"] and m1["files"] != m2["files"], "fixtures are reproducible by seed and differ between seeds")
    names = set(m1["files"])
    report({"original", "drum_break", "bass_dropout", "added_arpeggio", "dense", "melody", "gain_only", "aa_copy", "silent"} <= names,
           "every fixture of #80 is made", ", ".join(sorted(names)))
    report(m1["files"]["aa_copy"] == m1["files"]["original"], "the A/A control is the identical audio")
    audio = os.listdir(os.path.join(tmp, "a", "audio"))
    blob = b"".join(open(os.path.join(tmp, "a", "audio", f), "rb").read()[:44] for f in audio)
    report(all(f.endswith(".wav") for f in audio) and b"melody" not in blob and b"pitch" not in blob,
           "audio files carry no answer (keys are separate)")
    key = lambda n: json.load(open(os.path.join(tmp, "a", "keys", n + ".json")))  # noqa: E731
    mel = key("melody")["roles"]["melody"]
    report(len(mel) == 8 and mel[0]["t"] < 4 * key("melody")["bar_s"], "the melody has eight notes and a pickup before bar 5")

    good = {"condition": "both", "audio_received": True, "role": "melody", "notes": [dict(n) for n in mel]}
    r = le.score(key("melody"), good)
    report(r["transcription"]["f1"] == 1.0 and r["transcription"]["onset_error_ms"] == 0.0, "an exact answer scores 1.0")
    wrong = json.loads(json.dumps(good))
    wrong["notes"][3]["pitch"] += 1
    r = le.score(key("melody"), wrong)
    report(r["transcription"]["matched"] == 7 and r["transcription"]["wrong_pitch"] == 1, "a wrong pitch: 7 matched, one wrong pitch", json.dumps(r))
    octv = json.loads(json.dumps(good))
    octv["notes"][0]["pitch"] -= 12
    r = le.score(key("melody"), octv)
    report(r["transcription"]["octave_errors"] == 1, "an octave error is counted as such")
    bar = key("melody")["bar_s"]
    missing = json.loads(json.dumps(good))
    missing["notes"] = [n for n in missing["notes"] if not (5 * bar <= n["t"] < 6 * bar)]
    r = le.score(key("melody"), missing)
    report(r["transcription"]["recall"] < 0.7 and r["transcription"]["precision"] == 1.0, "a missing bar lowers recall, not precision", json.dumps(r["transcription"]))
    trans = json.loads(json.dumps(good))
    for n in trans["notes"]:
        n["pitch"] += 2
    r = le.score(key("melody"), trans)
    report(r["transcription"]["matched"] == 0 and r["transcription"]["wrong_pitch"] == 8, "a transposed motif matches nothing (timing right, pitch wrong)")
    late = json.loads(json.dumps(good))
    for n in late["notes"]:
        n["t"] += 0.08
    r = le.score(key("melody"), late)
    report(r["transcription"]["matched"] == 0, "notes 80 ms late are outside the 50 ms onset tolerance")

    r = le.score(key("silent"), {"condition": "audio", "audio_received": True, "notes": []})
    report(r["abstention"].startswith("correct"), "a silent clip: no notes is the right answer")
    r = le.score(key("silent"), {"condition": "audio", "audio_received": True, "notes": [{"t": 0.1, "pitch": 60}]})
    report(r["abstention"].startswith("wrong"), "a silent clip: an invented note is wrong")
    r = le.score(key("melody"), {"condition": "audio", "audio_received": False, "notes": [dict(n) for n in mel]})
    report(r["scored"] is False and r["delivery"].startswith("failed"), "missing audio: a delivery failure, not scored as perception")
    r = le.score(key("melody"), {"condition": "measurements", "audio_received": False, "role": "melody", "notes": [dict(n) for n in mel]})
    report(r["scored"] and r["delivery"] == "measurements only", "the measurements-only condition is scored as such")

    r = le.score(key("aa_copy"), {"condition": "audio", "audio_received": True, "preferred": "B", "changed": []})
    report(r["preference"] == "false preference", "A/A: a preference is a false claim")
    r = le.score(key("gain_only"), {"condition": "audio", "audio_received": True, "preferred": "same", "changed": []})
    report(r["preference"].startswith("correct") and r["perception"].startswith("correct"), "gain-only: no preference and no change is right")
    r = le.score(key("bass_dropout"), {"condition": "both", "audio_received": True, "changed": [{"role": "bass", "bars": [6]}]})
    report(r["perception"] == "correct", "bass dropout heard in bar 6")
    r = le.score(key("drum_break"), {"condition": "both", "audio_received": True, "changed": [{"role": "bass", "bars": [4]}]})
    report(r["perception"].startswith("missed"), "the wrong role is a miss")
    r = le.score(key("original"), {"condition": "both", "audio_received": True, "sections": [4 * bar + 0.1]})
    report(r["sections"]["within_tolerance"], "a section boundary 100 ms off is within 250 ms")
    r = le.score(key("original"), {"condition": "both", "audio_received": True, "project_changes": ["Bass: notes", "Master: volume"],
                                   "allowed_changes": ["Bass: notes"]})
    report(r["unintended_changes"] == ["Master: volume"], "an unintended project change is listed")

    base = le.baseline(os.path.join(tmp, "base"))
    mel_rep = base["results"][0]["transcription"]
    report(mel_rep["f1"] >= 0.85 and base["results"][1]["abstention"].startswith("correct"),
           "helper-only baseline: the isolated melody is recovered, silence abstained", json.dumps(base)[:300])
    print("baseline (synthetic, seed 1):", json.dumps({"melody": mel_rep, "silent": base["results"][1]["abstention"]}))

    cases = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "listening_eval_cases.json")))
    skills_dir = os.path.join(le.ROOT, ".agents", "skills")
    ok = all(c["fixture"] in names for c in cases["cases"]) and all(
        os.path.exists(os.path.join(skills_dir, c["skill"], "SKILL.md")) for c in cases["cases"])
    report(ok and len(cases["cases"]) >= 1, "every evaluation case names a fixture that exists and a skill that exists",
           json.dumps([(c["id"], c["skill"], c["fixture"]) for c in cases["cases"]])[:300])
    # every tool a skill names exists (docs/tools.md is generated from tools/list), and every skill has a case
    import re
    tool_doc = open(os.path.join(le.ROOT, "docs", "tools.md")).read()
    tools = set(re.findall(r"^## ([a-z_]+)$", tool_doc, re.M))
    # a backticked snake_case name is a tool, an argument or result field the tool reference documents, a field of
    # the local helper's record, or a fixture name; anything else is an invented name
    known = set(re.findall(r"[a-z]+_[a-z_]+", tool_doc)) | set(re.findall(r"[a-z]+_[a-z_]+", open(le.HELPER).read())) | names
    unknown = {}
    for sk in os.listdir(skills_dir):
        text = open(os.path.join(skills_dir, sk, "SKILL.md")).read()
        named = set(re.findall(r"`([a-z]+_[a-z_]+)`", text)) | set(re.findall(r"`([a-z]+_[a-z_]+)\(", text))
        bad = sorted(n for n in named if n not in known)
        if bad:
            unknown[sk] = bad
        if not text.startswith("---\nname: " + sk + "\n"):
            unknown.setdefault(sk, []).append("front matter name")
    report(len(tools) > 50 and not unknown, "skills name only tools that exist, with front matter", json.dumps(unknown))
    report({c["skill"] for c in cases["cases"]} >= set(os.listdir(skills_dir)), "every skill has an evaluation case",
           str(set(os.listdir(skills_dir)) - {c["skill"] for c in cases["cases"]}))
    report(all("answer" not in json.dumps(c["prompt"]).lower() and "pitch" not in c["prompt"].lower() for c in cases["cases"]),
           "case prompts carry no answer key")
finally:
    shutil.rmtree(tmp)
print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
