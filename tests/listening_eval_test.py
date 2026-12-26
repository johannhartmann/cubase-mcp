#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""CI tests of the listening evaluation (issue #80): fixtures and scoring, without a model or Cubase."""
import json
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import listening_eval as le  # noqa: E402
EVAL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "listening_eval.py")

failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail and not ok else ""))


tmp = tempfile.mkdtemp(prefix="listening-eval-")
try:
    m1 = le.fixtures(os.path.join(tmp, "a"), 1)
    with tempfile.TemporaryDirectory() as isolated:
        copy = os.path.join(isolated, "reused")
        le.prepare_fixtures(copy, 1, os.path.join(tmp, "a"))
        with open(os.path.join(copy, "audio", "melody.wav"), "ab") as stream:
            stream.write(b"changed")
        try:
            le.prepare_fixtures(os.path.join(isolated, "bad"), 1, copy)
        except ValueError:
            report(True, "modified fixture is rejected")
        else:
            report(False, "modified fixture is rejected")
        report(os.path.getsize(os.path.join(copy, "audio", "melody.wav")) >
               os.path.getsize(os.path.join(tmp, "a", "audio", "melody.wav")), "fixture copies are isolated")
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
    # a variant differs from the original only in the bars its key names (the noise and the level of every other
    # note stay sample-identical), and the gain-only copy is the original 6 dB down
    import wave
    def samples(n):
        w = wave.open(os.path.join(tmp, "a", "audio", n + ".wav"))
        raw = w.readframes(w.getnframes())
        return [int.from_bytes(raw[i:i + 2], "little", signed=True) for i in range(0, len(raw), 2)]
    orig = samples("original")
    bar_n = int(json.load(open(os.path.join(tmp, "a", "keys", "original.json")))["bar_s"] * le.RATE)
    stray = {}
    for v in ("drum_break", "bass_dropout", "added_arpeggio", "dense"):
        ch = json.load(open(os.path.join(tmp, "a", "keys", v + ".json")))["change"]
        x = samples(v)
        # the key's bars, plus the release of the last note into the next bar (no note is longer than a bar)
        allowed = set(ch["bars"]) | {b + 1 for b in ch["bars"]}
        bad = sorted({i // bar_n + 1 for i, (a, b) in enumerate(zip(orig, x)) if abs(a - b) > 1 and i // bar_n + 1 not in allowed})
        if bad or not any(abs(a - b) > 1 for a, b in zip(orig, x)):
            stray[v] = bad or "no difference at all"
    report(not stray, "each variant differs from the original only in its key's bars", json.dumps(stray))
    g = samples("gain_only")
    report(all(abs(b - a * 10 ** (-6 / 20)) <= 1.5 for a, b in zip(orig, g)), "the gain-only copy is the original 6 dB down, nothing else")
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
    r = le.score(key("melody"), {"condition": "helper", "audio_received": False, "role": "lead", "notes": [dict(n) for n in mel]})
    report(r["delivery"] == "file + helper (no audio heard)" and r.get("role_given") == "lead" and
           r["transcription"]["reference"] == len(mel) and r["transcription"]["f1"] == 1.0,
           "helper condition without hearing: scored as file + helper; the agent's own role name maps to the only part", r)
    r = le.score(key("melody"), {"condition": "audio", "audio_received": False, "role": "melody", "notes": []})
    report(r.get("scored") is False, "audio condition without audio: a delivery failure, not scored", r)
    r = le.score(key("melody"), {"condition": "measurements", "audio_received": False, "role": "melody", "notes": [dict(n) for n in mel]})
    report(r["scored"] and r["delivery"] == "measurements only", "the measurements-only condition is scored as such")

    r = le.score(key("aa_copy"), {"condition": "audio", "audio_received": True, "preferred": "B", "changed": []})
    report(r["preference"].startswith("false preference"), "A/A: a preference is a false claim")
    r = le.score(key("aa_copy"), {"condition": "audio", "audio_received": True, "preferred": "No preference", "changed": []})
    report(r["preference"].startswith("correct"), "A/A: 'no preference' (or neither, none) is no preference")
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

    base = le.baseline(os.path.join(tmp, "base"), os.path.join(tmp, "a"))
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
    # the local helper's record, a result field the server writes, or a fixture name; anything else is an invented name
    known = set(re.findall(r"[a-z]+_[a-z_]+", tool_doc)) | set(re.findall(r"[a-z]+_[a-z_]+", open(le.HELPER).read())) | names
    # ... or a result field the server writes (tools/list documents arguments, not every result field)
    import glob
    for src in glob.glob(os.path.join(le.ROOT, "source", "*.cpp")):
        code = open(src, errors="replace").read()
        known |= set(re.findall(r'\{"([a-z]+_[a-z_]+)",', code)) | set(re.findall(r'\["([a-z]+_[a-z_]+)"\] =', code)) | \
            set(re.findall(r'\] = "([a-z]+_[a-z_]+)";', code))  # a value the server sets, e.g. a state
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
    # the Agent Skills standard (agentskills.io/specification): a folder with SKILL.md; name 1-64 of a-z, 0-9 and
    # single inner hyphens, the folder's name; description 1-1024; compatibility at most 500; only the standard's
    # fields; the body under 500 lines; references relative to the skill and present
    fields = {"name", "description", "license", "compatibility", "metadata", "allowed-tools"}
    off = {}
    for sk in sorted(os.listdir(skills_dir)):
        text = open(os.path.join(skills_dir, sk, "SKILL.md")).read()
        head = text.split("---\n")[1] if text.startswith("---\n") else ""
        fm = dict(re.findall(r"^([a-z-]+): ?(.*)$", head, re.M))
        bad = []
        if not re.fullmatch(r"[a-z0-9]+(-[a-z0-9]+)*", fm.get("name", "")) or len(fm["name"]) > 64 or fm["name"] != sk:
            bad.append("name")
        if not 1 <= len(fm.get("description", "")) <= 1024:
            bad.append("description")
        if "compatibility" in fm and not 1 <= len(fm["compatibility"]) <= 500:
            bad.append("compatibility")
        bad += [f"field {k}" for k in fm if k not in fields]
        if len(text.splitlines()) >= 500:
            bad.append("body of 500 lines or more")
        for ref in re.findall(r"\]\(([^)#:]+)\)", text):
            if os.path.isabs(ref) or not os.path.exists(os.path.join(skills_dir, sk, ref)):
                bad.append(f"reference {ref}")
        if bad:
            off[sk] = bad
    # an agent loads the skills: no evaluation case, fixture or expected answer may be in them (issue #80)
    # (a fixture name that is also a field the server writes, such as silent, names that field)
    import glob as _g
    server_fields = set()
    for src in _g.glob(os.path.join(le.ROOT, "source", "*.cpp")):
        server_fields |= set(re.findall(r'"([a-z_]+)"', open(src, errors="replace").read()))
    leaks = {}
    for dirpath, _, files in os.walk(skills_dir):
        for fn in files:
            text = open(os.path.join(dirpath, fn), errors="replace").read()
            hit = sorted({c["id"] for c in cases["cases"] if c["id"] in text} |
                         {n for n in names if f"`{n}`" in text and n not in server_fields} |
                         ({"Evaluation section"} if "## Evaluation" in text else set()))
            if hit:
                leaks[os.path.relpath(os.path.join(dirpath, fn), skills_dir)] = hit
    report(not leaks, "no skill names an evaluation case, a fixture or its expected answer", json.dumps(leaks))
    report(not off, "every skill follows the Agent Skills standard (front matter, folder name, length, references)", json.dumps(off))
    cmd, why = le.agent_command({"CUBASE_MCP_EVAL_AGENT": json.dumps(["agent", "-C", "{dir}", "{prompt}"])})
    report(cmd == ["agent", "-C", "{dir}", "{prompt}"], "live runner: the agent client is any command (no client built in)", f"{cmd} {why}")
    bad_cmds = [{}, {"CUBASE_MCP_EVAL_AGENT": "agent {prompt}"}, {"CUBASE_MCP_EVAL_AGENT": json.dumps(["agent"])}]
    report(all(le.agent_command(e)[0] is None for e in bad_cmds), "live runner: no, malformed or prompt-less agent command: nothing runs")
    report(le.skills_dirs({}) == [os.path.join(".agents", "skills")] and
           le.skills_dirs({"CUBASE_MCP_EVAL_SKILLS_DIR": "skills" + os.pathsep + "x/skills"}) == ["skills", "x/skills"],
           "live runner: the skills go where the client loads them (.agents/skills unless set)")
    try:
        le.skills_dirs({"CUBASE_MCP_EVAL_SKILLS_DIR": "../outside"})
        report(False, "live runner: a skills folder outside the run's folder is refused")
    except ValueError:
        report(True, "live runner: a skills folder outside the run's folder is refused")
    # cubase-tool-guide is a map of the tools, not a listening workflow: tests/skills_test.py checks it against tools/list
    workflows = set(os.listdir(skills_dir)) - {"cubase-tool-guide"}
    report({c["skill"] for c in cases["cases"]} >= workflows, "every listening skill has an evaluation case",
           str(workflows - {c["skill"] for c in cases["cases"]}))
    report(all("answer" not in json.dumps(c["prompt"]).lower() and "pitch" not in c["prompt"].lower() for c in cases["cases"]),
           "case prompts carry no answer key")
    # live runner with a stand-in agent: it hears the clip only when it is there, and writes answer.json
    fake = os.path.join(tmp, "fake_agent.py")
    open(fake, "w").write(
        "import json, os, subprocess, sys\n"
        "d = sys.argv[1]; clip = os.path.join(d, 'clip.wav'); heard = os.path.exists(clip)\n"
        "j = json.loads(subprocess.run([sys.executable, '-I', sys.argv[2], 'notes', clip], capture_output=True, text=True).stdout or '{}') if heard else {}\n"
        "notes = [{'t': n['onset_s'], 'len': n['release_s'] - n['onset_s'], 'pitch': n['midi_candidates'][0]['midi']} for n in j.get('notes', []) if n.get('midi_candidates')]\n"
        "if not os.path.exists(os.path.join(d, '.agents', 'skills', 'cubase-listening', 'SKILL.md')):\n"
        "    sys.exit(3)  # the skills must be in the run's folder\n"
        "json.dump({'condition': 'x', 'audio_received': heard, 'role': 'melody', 'notes': notes}, open(os.path.join(d, 'answer.json'), 'w'))\n")
    env = dict(os.environ, CUBASE_MCP_EVAL_LIVE="1",
               CUBASE_MCP_EVAL_AGENT=json.dumps([sys.executable, "-I", fake, "{dir}", le.HELPER, "{prompt}"]))
    rep_path = os.path.join(tmp, "live.json")
    r = subprocess.run([sys.executable, EVAL, "live", "--fixture-template", os.path.join(tmp, "a"), "--only", "listen-melody,listen-silence",
                        "--conditions", "audio,measurements", "--out", rep_path], env=env, capture_output=True, text=True, timeout=900)
    live_rep = json.load(open(rep_path)) if os.path.exists(rep_path) else {}
    runs = {(x["case"], x["condition"]): x for x in live_rep.get("results", [])}
    report(r.returncode == 0 and len(runs) == 4, "live runner: each case under each condition, the skills in its folder", r.stderr[-400:])
    mel = runs.get(("listen-melody", "audio"), {}).get("score", {})
    report(json.dumps(mel).find('"f1": 1.0') >= 0 or (mel.get("transcription", {}) or {}).get("f1", 0) >= 0.9,
           "live runner: the frozen answer is scored against the hidden key", json.dumps(mel)[:300])
    meas = runs.get(("listen-melody", "measurements"), {})
    report(meas.get("score", {}).get("delivery") == "measurements only" and len(meas.get("answer_sha256", "")) == 16,
           "live runner: no audio in the measurements condition, answer hashed", json.dumps(meas)[:300])
    # a comparison case gets both versions, the original first; the prompt says which is which
    seen = os.path.join(tmp, "seen.json")
    lister = [sys.executable, "-c", "import json, os, sys; json.dump(sorted(os.listdir('.')), open(sys.argv[1], 'w')); "
              "json.dump({'condition': 'x', 'audio_received': True, 'preferred': 'same', 'changed': []}, open('answer.json', 'w'))",
              seen, "{prompt}"]
    aa = next(c for c in cases["cases"] if c["id"] == "listen-aa")
    work_root = tempfile.mkdtemp(dir=tmp)
    rep = le.run_case(aa, "audio", os.path.join(tmp, "a"), lister, 60, work_root)
    listed = json.load(open(seen)) if os.path.exists(seen) else []
    report({"first.wav", "second.wav"} <= set(listed) and "clip.wav" not in listed and
           rep.get("score", {}).get("preference") == "correct: no preference",
           "live runner: a comparison case gets the original and the other version", json.dumps([listed, rep])[:400])
    env2 = dict(env, CUBASE_MCP_EVAL_USD_PER_RUN="1")
    r2 = subprocess.run([sys.executable, EVAL, "live", "--fixture-template", os.path.join(tmp, "a"), "--only", "listen-melody", "--budget-usd", "2"], env=env2,
                        capture_output=True, text=True, timeout=900)
    b = json.loads(r2.stdout) if r2.returncode == 0 else {}
    report(b.get("runs") == 2 and len(b.get("skipped_for_budget", [])) == 2, "live runner: stops at the budget", r2.stdout[-300:])
    r3 = subprocess.run([sys.executable, EVAL, "live"], env={k: v for k, v in env.items() if k != "CUBASE_MCP_EVAL_LIVE"},
                        capture_output=True, text=True, timeout=60)
    report(r3.returncode == 2, "live runner: opt-in only")
finally:
    shutil.rmtree(tmp)
print(f"{failures} failure(s)")
sys.exit(1 if failures else 0)
