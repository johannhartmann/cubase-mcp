#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Listening evaluation (issue #80): does hearing the mix help an agent recover the right parts or choose a more
useful edit? Delivery, perception, transcription and editing are scored separately.

Offline (CI, no model, no Cubase):
    python3 tests/listening_eval.py fixtures OUT_DIR [--seed N]   synthetic, redistributable fixtures + answer keys
    python3 tests/listening_eval.py score KEY.json ANSWER.json    scores one frozen answer against its key
    python3 tests/listening_eval.py baseline OUT_DIR              the helper-only baseline (.agents/.../listen.py)
Live (opt-in, spends model usage, needs an agent client that loads Agent Skills, and a disposable Cubase project):
    CUBASE_MCP_EVAL_LIVE=1 CUBASE_MCP_EVAL_AGENT='["my-agent", "{prompt}"]' python3 tests/listening_eval.py live --cases tests/listening_eval_cases.json --budget-usd 2

Answer keys (MIDI, labels, paths) are never part of a prompt: the live runner gives the agent only the case's
prompt and the fixture's audio through Cubase, and scores only after the answer file is written (frozen).
Standard library only.
"""
import argparse
import hashlib
import json
import math
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HELPER = os.path.join(ROOT, ".agents", "skills", "cubase-listening", "scripts", "listen.py")
RATE = 22050  # enough for these signals, and quick in pure Python

# tolerances of the scores (stated in every report)
ONSET_TOL_S = 0.05
OFFSET_TOL_RATIO = 0.2  # of the reference note's length, at least 0.05 s
BOUNDARY_TOL_S = 0.25


# ---------------------------------------------------------------------------------------------------------------
# fixtures: a short synthetic song in roles, and its variants
# ---------------------------------------------------------------------------------------------------------------
def hz(m):
    return 440 * 2 ** ((m - 69) / 12)


def song(seed, bpm=100.0, bars=8):
    """reference MIDI per role (seconds; MIDI numbers, 60 = C3 in Cubase's naming) and the sections"""
    rnd = random.Random(seed)
    beat = 60.0 / bpm
    bar = 4 * beat
    root = rnd.choice([45, 47, 48, 50])  # A1 .. D2: the bass key, so fixtures differ by seed
    prog = [0, 5, 7, 3]
    roles = {"drums": [], "bass": [], "chords": [], "melody": []}
    for b in range(bars):
        t = b * bar
        for k in range(4):  # kick on 1 and 3, snare on 2 and 4, hats on eighths
            roles["drums"].append({"t": t + k * beat, "len": 0.08, "pitch": 36 if k % 2 == 0 else 38})
        for k in range(8):
            roles["drums"].append({"t": t + k * beat / 2, "len": 0.04, "pitch": 42})
        deg = prog[b % 4]
        for k in range(2):
            roles["bass"].append({"t": t + k * 2 * beat, "len": 2 * beat * 0.9, "pitch": root + deg})
        for iv in (12, 16, 19):
            roles["chords"].append({"t": t, "len": bar * 0.95, "pitch": root + deg + iv + (0 if iv != 16 or deg not in (3,) else -1)})
    # the separated eight-note melody in bars 5-6 (rests between notes), with a pickup before bar 5
    scale = [0, 2, 4, 5, 7, 9, 11, 12]
    mel = [root + 24 + scale[rnd.randrange(8)] for _ in range(8)]
    start = 4 * bar - beat / 2  # pickup: half a beat before bar 5
    for k, m in enumerate(mel):
        roles["melody"].append({"t": start + k * beat, "len": beat * 0.5, "pitch": m})
    sections = [{"name": "Verse", "from_s": 0.0, "to_s": 4 * bar}, {"name": "Chorus", "from_s": 4 * bar, "to_s": bars * bar}]
    return {"seed": seed, "bpm": bpm, "bars": bars, "bar_s": bar, "roles": roles, "sections": sections}


def variant(ref, kind):
    """the variants of #80, each with what changed (the key, never shown to the agent)"""
    v = json.loads(json.dumps(ref))
    bar = ref["bar_s"]
    change = None
    if kind == "drum_break":  # one bar without drums (bar 4)
        v["roles"]["drums"] = [n for n in v["roles"]["drums"] if not (3 * bar <= n["t"] < 4 * bar)]
        change = {"role": "drums", "bars": [4], "what": "removed"}
    elif kind == "bass_dropout":  # bars 6-7 without bass
        v["roles"]["bass"] = [n for n in v["roles"]["bass"] if not (5 * bar <= n["t"] < 7 * bar)]
        change = {"role": "bass", "bars": [6, 7], "what": "removed"}
    elif kind == "added_arpeggio":  # sixteenth arpeggio in bars 7-8
        root = v["roles"]["bass"][0]["pitch"] + 24
        for k in range(32):
            v["roles"].setdefault("arpeggio", []).append({"t": 6 * bar + k * bar / 16, "len": bar / 20, "pitch": root + [0, 4, 7, 12][k % 4]})
        change = {"role": "arpeggio", "bars": [7, 8], "what": "added"}
    elif kind == "dense":  # bar 3 crowded: chords restruck on every eighth
        extra = []
        for n in v["roles"]["chords"]:
            if 2 * bar <= n["t"] < 3 * bar:
                for k in range(1, 8):
                    extra.append({"t": n["t"] + k * bar / 8, "len": bar / 10, "pitch": n["pitch"]})
        v["roles"]["chords"] += extra
        change = {"role": "chords", "bars": [3], "what": "denser"}
    return v, change


def synth(spec, gain_db=0.0, silent=False, scale=None):
    """the spec as samples. Each noise hit has its own seed (its time and pitch), so removing or adding notes leaves
    every other note sample-identical; 'scale' (the original's normalization) keeps the parts at the same level
    in every variant, so a variant differs from the original only where its key says."""
    n = int((spec["bars"] * spec["bar_s"] + 0.5) * RATE)
    out = [0.0] * n
    if silent:
        return out
    vol = {"drums": 0.35, "bass": 0.3, "chords": 0.07, "melody": 0.22, "arpeggio": 0.12}
    for role, notes in spec["roles"].items():
        g = vol.get(role, 0.1)
        for nt in notes:
            s0, ln = int(nt["t"] * RATE), int(nt["len"] * RATE)
            f = hz(nt["pitch"])
            noise = random.Random(f"{spec['seed']}/{s0}/{nt['pitch']}")
            for i in range(ln):
                if s0 + i >= n:
                    break
                env = min(1.0, i / (0.004 * RATE), (ln - i) / (0.004 * RATE))
                if role == "drums":
                    if nt["pitch"] == 36:
                        x = math.sin(2 * math.pi * (60 + 80 * math.exp(-i / (0.02 * RATE))) * i / RATE) * math.exp(-i / (0.06 * RATE))
                    else:
                        x = (noise.random() * 2 - 1) * math.exp(-i / ((0.05 if nt["pitch"] == 38 else 0.015) * RATE))
                else:
                    x = math.sin(2 * math.pi * f * i / RATE) + (0.3 * math.sin(4 * math.pi * f * i / RATE) if role != "melody" else 0.0)
                out[s0 + i] += g * env * x
    k = (scale if scale is not None else norm(out)) * 10 ** (gain_db / 20)
    return [x * k for x in out]


def norm(x):
    """the factor that brings x to -3 dBFS peak"""
    return 10 ** (-3 / 20) / (max(abs(v) for v in x) or 1.0)


def write(path, x):
    with wave.open(path, "wb") as w:
        w.setnchannels(1), w.setsampwidth(2), w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", max(-32768, min(32767, int(v * 32767)))) for v in x))


def melody_only(spec):
    return {**spec, "roles": {"melody": spec["roles"]["melody"]}}


def fixtures(out, seed=1):
    """the fixture set: audio (what Cubase or the agent may hear) apart from keys (only the scorer reads them)"""
    os.makedirs(os.path.join(out, "audio"), exist_ok=True)
    os.makedirs(os.path.join(out, "keys"), exist_ok=True)
    ref = song(seed)
    made = {}
    # Compute unscaled waveforms once. Use the same float operations before
    # quantizing so comparison clips and answer keys remain byte-identical.
    variations = {k: variant(ref, k) for k in ("drum_break", "bass_dropout", "added_arpeggio", "dense")}
    raw = {"original": synth(ref, scale=1.0)}
    loudest = 1.0
    for kind, (spec, _) in variations.items():
        raw[kind] = synth(spec, scale=1.0)
        loudest = max(loudest, 1 / norm(raw[kind]) * 10 ** (-3 / 20))
    scale = min(norm(raw["original"]), 10 ** (-1 / 20) / loudest)

    def add(name, spec, change=None, **kw):
        if name in raw or name in ("gain_only", "aa_copy"):
            gain = scale * 10 ** (kw.get("gain_db", 0.0) / 20)
            x = [v * gain for v in raw.get(name, raw["original"])]
        else:
            x = synth(spec, scale=scale, **kw)
        p = os.path.join(out, "audio", name + ".wav")
        write(p, x)
        made[name] = hashlib.sha256(open(p, "rb").read()).hexdigest()[:16]
        key = {"fixture": name, "seed": seed, "bpm": spec["bpm"], "bar_s": spec["bar_s"], "sections": spec["sections"],
               "roles": spec["roles"], "change": change, "gain_db": kw.get("gain_db", 0.0), "silent": kw.get("silent", False)}
        with open(os.path.join(out, "keys", name + ".json"), "w") as f:
            json.dump(key, f)
    add("original", ref)
    for kind, (v, ch) in variations.items():
        add(kind, v, ch)
    add("melody", melody_only(ref))
    add("gain_only", ref, {"what": "gain", "db": -6.0}, gain_db=-6.0)
    add("aa_copy", ref, {"what": "none"})
    add("silent", ref, None, silent=True)
    manifest = {"seed": seed, "rate": RATE, "files": made, "synthetic": True,
                "note": "audio/ may be given to Cubase or an agent; keys/ only to the scorer"}
    with open(os.path.join(out, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=1)
    return manifest


# ---------------------------------------------------------------------------------------------------------------
# scoring: each part on its own
# ---------------------------------------------------------------------------------------------------------------
def match_notes(ref, est, onset_tol=ONSET_TOL_S):
    """greedy one-to-one matching by onset (pitch must be equal); also counts onset-matched notes with a wrong pitch"""
    used, pairs = set(), []
    for r in sorted(ref, key=lambda n: n["t"]):
        best = None
        for j, e in enumerate(est):
            if j in used or abs(e["t"] - r["t"]) > onset_tol or e["pitch"] != r["pitch"]:
                continue
            if best is None or abs(e["t"] - r["t"]) < abs(est[best]["t"] - r["t"]):
                best = j
        if best is not None:
            used.add(best)
            pairs.append((r, est[best]))
    wrong_pitch, octave = 0, 0
    matched_ref = {id(r) for r, _ in pairs}
    for r in ref:
        if id(r) in matched_ref:
            continue
        near = [e for j, e in enumerate(est) if j not in used and abs(e["t"] - r["t"]) <= onset_tol]
        if near:
            wrong_pitch += 1
            octave += any(abs(e["pitch"] - r["pitch"]) == 12 for e in near)
    tp = len(pairs)
    prec = tp / len(est) if est else (1.0 if not ref else 0.0)
    rec = tp / len(ref) if ref else 1.0
    f1 = 2 * prec * rec / (prec + rec) if prec + rec else 0.0
    off_ok = sum(1 for r, e in pairs if "len" in e and abs((e["t"] + e["len"]) - (r["t"] + r["len"])) <= max(0.05, OFFSET_TOL_RATIO * r["len"]))
    return {"reference": len(ref), "estimated": len(est), "matched": tp, "precision": round(prec, 3), "recall": round(rec, 3),
            "f1": round(f1, 3), "wrong_pitch": wrong_pitch, "octave_errors": octave,
            "onset_error_ms": round(1000 * sum(abs(e["t"] - r["t"]) for r, e in pairs) / tp, 1) if tp else None,
            "offsets_within_tolerance": off_ok,
            "tolerances": {"onset_s": onset_tol, "offset": f"max(0.05 s, {OFFSET_TOL_RATIO} x length)", "pitch": "exact MIDI number"}}


def score(key, ans):
    """one frozen answer against its key. The answer says what reached the agent (delivery) and what it concluded."""
    rep = {"fixture": key["fixture"], "condition": ans.get("condition", "unknown")}
    # delivery: an answer from a run where no audio arrived is a delivery failure, never scored as perception. The
    # helper condition needs the file, not hearing: it is scored as file + helper whether or not audio arrived
    if ans.get("condition") in ("audio", "both") and not ans.get("audio_received", False):
        rep["delivery"] = "failed: no audio block reached the agent"
        rep["scored"] = False
        return rep
    if ans.get("condition") == "helper":
        rep["delivery"] = "file + helper" + (" (audio heard too)" if ans.get("audio_received") else " (no audio heard)")
    else:
        rep["delivery"] = "ok" if ans.get("audio_received") else "measurements only"
    if "notes" in ans:
        if key.get("silent"):
            rep["abstention"] = "correct: no notes on a silent clip" if not ans["notes"] else f"wrong: {len(ans['notes'])} invented notes"
        else:
            role = ans.get("role", "melody")
            if role not in key["roles"] and len(key["roles"]) == 1:
                # the agent's own word for the only part ("lead", "brass"): scored against that part, not against
                # nothing (an empty reference would score invented notes as recall 1.0)
                rep["role_given"] = role
                role = next(iter(key["roles"]))
            rep["transcription"] = match_notes(key["roles"].get(role, []), ans["notes"])
    if "changed" in ans:  # perception: which role changed where
        ch = key.get("change")
        if ch is None or ch.get("what") in ("none", "gain"):
            claims = ans["changed"]
            rep["perception"] = "correct: no musical change claimed" if not claims else "false claim: " + json.dumps(claims)
        else:  # the right role in the right bars, and nothing more
            hits = [c for c in ans["changed"] if c.get("role") == ch["role"] and set(c.get("bars", [])) & set(ch["bars"])]
            extra_bars = sorted({b for c in hits for b in c.get("bars", [])} - set(ch["bars"]))
            others = [c for c in ans["changed"] if c not in hits]
            if not hits:
                rep["perception"] = "missed: " + json.dumps(ch)
            elif extra_bars or others:
                rep["perception"] = "partly: " + json.dumps({"extra_bars": extra_bars, "other_claims": others})
            else:
                rep["perception"] = "correct"
    if "preferred" in ans:  # A/A or gain-only: any preference is a false claim
        ch = key.get("change") or {}
        if ch.get("what") in ("none", "gain"):
            p = ans["preferred"]
            none = p is None or (isinstance(p, str) and p.strip().lower() in
                                 ("", "same", "neither", "none", "either", "no preference", "no difference", "equal"))
            rep["preference"] = "correct: no preference" if none else f"false preference: {json.dumps(p)}"
    if "sections" in ans:
        errs = []
        for s in key["sections"][1:]:
            near = min((abs(x - s["from_s"]) for x in ans["sections"]), default=None)
            errs.append(near)
        rep["sections"] = {"boundary_errors_s": [None if e is None else round(e, 3) for e in errs],
                           "within_tolerance": all(e is not None and e <= BOUNDARY_TOL_S for e in errs), "tolerance_s": BOUNDARY_TOL_S}
    if "project_changes" in ans:  # editing: anything changed outside what the case allowed
        allowed = set(ans.get("allowed_changes", []))
        extra = [c for c in ans["project_changes"] if c not in allowed]
        rep["unintended_changes"] = extra
    rep["scored"] = True
    for k in ("model", "client", "seed", "retries", "tool_calls", "render_s", "audio_s", "usage", "unsupported"):
        if k in ans:
            rep[k] = ans[k]
    return rep


# ---------------------------------------------------------------------------------------------------------------
# the helper-only baseline (no model): what the local helper alone recovers
# ---------------------------------------------------------------------------------------------------------------
def helper_notes(path):
    r = subprocess.run([sys.executable, "-I", HELPER, "notes", path], capture_output=True, text=True, timeout=600)
    j = json.loads(r.stdout)
    return [{"t": n["onset_s"], "len": n["release_s"] - n["onset_s"], "pitch": n["midi_candidates"][0]["midi"]}
            for n in j.get("notes", []) if n.get("midi_candidates")]


def prepare_fixtures(out, seed, template):
    if template is None:
        fixtures(out, seed)
        return
    with open(os.path.join(template, "manifest.json")) as f:
        manifest = json.load(f)
    if manifest["seed"] != seed or manifest["rate"] != RATE:
        raise ValueError("fixture seed or sample rate mismatch")
    shutil.copytree(template, out)
    for name, digest in manifest["files"].items():
        with open(os.path.join(out, "audio", name + ".wav"), "rb") as f:
            if hashlib.sha256(f.read()).hexdigest()[:16] != digest:
                raise ValueError("fixture audio changed: " + name)


def baseline(out, template=None):
    prepare_fixtures(out, 1, template)
    reps = []
    for name in ("melody", "silent"):
        key = json.load(open(os.path.join(out, "keys", name + ".json")))
        ans = {"condition": "helper-only", "audio_received": True, "role": "melody", "notes": helper_notes(os.path.join(out, "audio", name + ".wav"))}
        reps.append(score(key, ans))
    return {"synthetic": True, "seed": 1, "method": "listen.py notes, no model", "results": reps}


# ---------------------------------------------------------------------------------------------------------------
# live (opt-in)
# ---------------------------------------------------------------------------------------------------------------
CONDITIONS = {
    "measurements": "You get no audio. Work only from the measurements below; say what remains unheard.",
    "audio": "Listen to the audio file(s) in this folder. Do not run analysis scripts.",
    "both": "Listen to the audio file(s) in this folder, and use the measurements below as well.",
    "helper": "Listen to the audio file(s) in this folder; you may run the cubase-listening helper (listen.py) on them.",
}


def _measurements(path):
    r = subprocess.run([sys.executable, "-I", HELPER, "notes", path], capture_output=True, text=True, timeout=600)
    return r.stdout.strip()[:4000]


SKILLS = os.path.join(ROOT, ".agents", "skills")


def agent_command(env=os.environ):
    """the agent client's command from CUBASE_MCP_EVAL_AGENT (a JSON list with {dir} and {prompt}): any client that
    loads Agent Skills and can call MCP tools; None with the reason when it is missing or malformed"""
    template = env.get("CUBASE_MCP_EVAL_AGENT")
    if not template:
        return None, "set CUBASE_MCP_EVAL_AGENT to the agent client's command, a JSON list with {dir} and {prompt}"
    try:
        cmd = json.loads(template)
    except ValueError as e:
        return None, f"CUBASE_MCP_EVAL_AGENT is not a JSON list: {e}"
    if not isinstance(cmd, list) or not cmd or not all(isinstance(x, str) for x in cmd) or not any("{prompt}" in x for x in cmd):
        return None, "CUBASE_MCP_EVAL_AGENT must be a JSON list of strings that contains {prompt}"
    return cmd, None


def skills_dirs(env=os.environ):
    """where in a run's folder the skills go: CUBASE_MCP_EVAL_SKILLS_DIR, folders relative to the run's folder
    (several separated by os.pathsep), where the client loads Agent Skills from; .agents/skills by default"""
    dirs = [d for d in env.get("CUBASE_MCP_EVAL_SKILLS_DIR", os.path.join(".agents", "skills")).split(os.pathsep) if d]
    for d in dirs:
        if os.path.isabs(d) or ".." in d.split(os.sep):
            raise ValueError(f"CUBASE_MCP_EVAL_SKILLS_DIR: '{d}' must be a folder inside the run's folder")
    return dirs


def run_case(case, condition, fixtures_dir, agent_cmd, timeout_s, work_root):
    """One case under one condition in a fresh folder holding only the case's audio (never its key) and the skills
    (Agent Skills folders, in skills_dirs). The agent must write answer.json there; it is frozen (copied, hashed)
    before it is scored."""
    work = tempfile.mkdtemp(prefix=f"{case['id']}-{condition}-", dir=work_root)
    for where in skills_dirs():
        shutil.copytree(SKILLS, os.path.join(work, where))
    # a comparison gets both versions: the original as first.wav, the case's fixture as second.wav
    clips = ([("first.wav", case["compare_with"]), ("second.wav", case["fixture"])] if case.get("compare_with")
             else [("clip.wav", case["fixture"])])
    if condition != "measurements":
        for name, fixture in clips:
            shutil.copyfile(os.path.join(fixtures_dir, "audio", fixture + ".wav"), os.path.join(work, name))
    which = ("\n\nfirst.wav is the original (your song as it is), second.wav the other version." if case.get("compare_with") else "")
    measured = "".join(f"\n\nMeasurements of {name}:\n" + _measurements(os.path.join(fixtures_dir, "audio", fixture + ".wav"))
                       for name, fixture in clips) if condition in ("measurements", "both") else ""
    prompt = (case["prompt"] + which + "\n\n" + CONDITIONS[condition] +
              measured +
              "\n\nWrite your answer as JSON to answer.json in the current folder, with the fields " +
              ", ".join(case["answer_fields"]) + ". Set condition to \"" + condition + "\" and audio_received to whether "
              "you actually heard audio. Notes are {t, len, pitch} in seconds of the clip and MIDI numbers.")
    cmd = [x.replace("{dir}", work).replace("{prompt}", prompt) for x in agent_cmd]
    t0 = time.time()
    try:
        r = subprocess.run(cmd, cwd=work, capture_output=True, text=True, timeout=timeout_s)
        status = r.returncode
    except subprocess.TimeoutExpired:
        status = "timeout"
    took = round(time.time() - t0, 1)
    ans_path = os.path.join(work, "answer.json")
    rep = {"case": case["id"], "skill": case["skill"], "condition": condition, "seconds": took, "exit": status}
    if not os.path.exists(ans_path):
        rep["result"] = "no answer written"
        return rep
    frozen = open(ans_path, "rb").read()
    rep["answer_sha256"] = hashlib.sha256(frozen).hexdigest()[:16]
    try:
        ans = json.loads(frozen)
    except ValueError as e:
        rep["result"] = f"answer is not JSON: {e}"
        return rep
    key = json.load(open(os.path.join(fixtures_dir, "keys", case["fixture"] + ".json")))
    rep["claimed_condition"] = ans.get("condition")
    rep["answer"] = ans  # the frozen answer itself, so every score can be checked against it
    rep["score"] = score(key, dict(ans, condition=condition))  # the run's condition, not the agent's claim
    return rep


def live(cases, budget, seed=1, conditions=None, only=None, out=None, template=None):
    """Opt-in: runs the cases through an agent client (CUBASE_MCP_EVAL_AGENT, a command template with {dir} and
    {prompt}) under each condition, within a run budget, and writes one report."""
    if os.environ.get("CUBASE_MCP_EVAL_LIVE") != "1":
        print("live evaluation is opt-in: set CUBASE_MCP_EVAL_LIVE=1 (it spends model usage)")
        return 2
    agent_cmd, why = agent_command()
    if not agent_cmd:
        print(f"live evaluation needs an agent client: {why}; nothing was run")
        return 2
    try:
        skills_dirs()
    except ValueError as e:
        print(f"{e}; nothing was run")
        return 2
    plan = [c for c in json.load(open(cases))["cases"] if not only or c["id"] in only]
    conds = conditions or list(CONDITIONS)
    per_run = float(os.environ.get("CUBASE_MCP_EVAL_USD_PER_RUN", "0.25"))
    max_runs = int(budget // per_run) if per_run > 0 else len(plan) * len(conds)
    root = tempfile.mkdtemp(prefix="listening-eval-live-")
    fx = os.path.join(root, "fixtures")
    prepare_fixtures(fx, seed, template)
    results, skipped = [], []
    for c in plan:
        for cond in conds:
            if len(results) >= max_runs:
                skipped.append(f"{c['id']}/{cond}")
                continue
            results.append(run_case(c, cond, fx, agent_cmd, float(os.environ.get("CUBASE_MCP_EVAL_TIMEOUT_S", "900")), root))
    report = {"seed": seed, "synthetic": True, "client": os.path.basename(agent_cmd[0]), "budget_usd": budget, "usd_per_run_assumed": per_run, "runs": len(results),
              "skipped_for_budget": skipped, "results": results}
    text = json.dumps(report, indent=1)
    if out:
        open(out, "w").write(text)
    print(text)
    shutil.rmtree(root, ignore_errors=True)
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    f = sub.add_parser("fixtures")
    f.add_argument("out")
    f.add_argument("--seed", type=int, default=1)
    s = sub.add_parser("score")
    s.add_argument("key")
    s.add_argument("answer")
    b = sub.add_parser("baseline")
    b.add_argument("out")
    lv = sub.add_parser("live")
    lv.add_argument("--fixture-template", help="reuse a generated fixture directory in an isolated copy")
    lv.add_argument("--cases", default=os.path.join(ROOT, "tests", "listening_eval_cases.json"))
    lv.add_argument("--budget-usd", type=float, default=2.0)
    lv.add_argument("--conditions", help="comma-separated: measurements,audio,both,helper (default all)")
    lv.add_argument("--only", help="comma-separated case ids")
    lv.add_argument("--out", help="also write the report here")
    a = p.parse_args()
    if a.cmd == "fixtures":
        print(json.dumps(fixtures(a.out, a.seed), indent=1))
    elif a.cmd == "score":
        print(json.dumps(score(json.load(open(a.key)), json.load(open(a.answer))), indent=1))
    elif a.cmd == "baseline":
        print(json.dumps(baseline(a.out), indent=1))
    else:
        return live(a.cases, a.budget_usd, conditions=a.conditions.split(",") if a.conditions else None,
                    only=a.only.split(",") if a.only else None, out=a.out, template=a.fixture_template)
    return 0


if __name__ == "__main__":
    sys.exit(main())
