#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""CI tests of the songwriting pilot runner (tests/song_pilot.py), without Cubase or a model: briefs, prompts,
the run record from a stand-in agent and a stand-in server, the blind audition and the summary."""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import song_pilot as sp  # noqa: E402

failures = 0


def report(ok, name, detail=""):
    global failures
    failures += not ok
    print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail and not ok else ""))


bs = sp.briefs()
starts = {}
for b in bs:
    starts[b["start"]] = starts.get(b["start"], 0) + 1
report(len(bs) == 12 and starts == {"sentence": 3, "vocal": 3, "track": 3, "given": 3} and len({b["id"] for b in bs}) == 12,
       "twelve briefs, three per start", json.dumps(starts))
need = {"vocal": "motif", "track": "chords", "given": "lyrics"}
report(all(need[b["start"]] in b for b in bs if b["start"] in need) and all(b.get("title") and b.get("scene") and b.get("tempo") for b in bs),
       "every brief has its material", "")
blob = json.dumps(bs).lower()
report(not any(w in blob for w in ("max martin", "taylor", "beyonc", "drake")), "no real person in the briefs")

# prompts: the brief, the bars, the budget, the deliverable; only the method's own instructions
p = {m: sp.prompt(bs[3], m, 6, 25, 49, "/tmp/song") for m in sp.METHODS}
report(all("bar 25 to bar 49" in x and "at most 6 sung renders" in x and "result.json" in x and "Pilot v1 " + m in x for m, x in p.items()),
       "every prompt names the bars, the track prefix, the budget and result.json", p["direct"][:300])
report("Motif" in p["direct"] and "cubase-song-session" not in p["direct"] and "cubase-topline" not in p["direct"],
       "the direct prompt names no skill and the hummed motif's track", p["direct"])
report("cubase-song-session" in p["variants"] and "/tmp/song" in p["variants"] and "cubase-song-session" not in p["chain"] and
       "cubase-topline" in p["chain"] and "/tmp/song" not in p["chain"],
       "chain and variants get only their own instructions")
report(sp.region(0) == (1, 25) and sp.region(2) == (49, 73), "every run has its own bars")
report(sp.chord_pitches("Am") == [57, 60, 64] and sp.chord_pitches("Dmaj7") == [50, 54, 57, 61] and sp.chord_pitches("A7") == [57, 61, 64, 67],
       "plain voicings for the backing")


class FakeMcp:
    def __init__(self, render):
        self.calls, self.render = [], render
        self.tracks, self.types = [], {}

    def __call__(self, name, args=None, timeout=0):
        args = args or {}
        self.calls.append((name, args))
        if name == "add_track":
            self.tracks.append(args["name"])
            self.types[args["name"]] = args["type"]
            return {"id": "trk_x"}
        if name == "project_overview":
            return {"tracks": [{"name": n, "type": self.types[n]} for n in self.tracks] + [{"name": "Stereo Out", "type": "output"}]}
        if name == "update_track" and args.get("delete"):
            self.tracks.remove(args["track"])
            return {}
        if name == "list_changes":  # one line sung per look, a refused one and another tool beside it
            if "change_set" not in args:
                self.looks = getattr(self, "looks", 0) + 1
                return {"change_sets": [{"change_set": "cs_1"}]}
            return {"records": [{"seq": 100 + i, "tool": "sing_melody"} for i in range(self.looks)] +
                    [{"seq": 1, "tool": "sing_melody", "error": "refused"}, {"seq": 2, "tool": "write_notes"}]}
        if name == "export_mix":
            return {"file": self.render, "revision": "rv_1", "length_s": 8.0}
        if name == "analyze_audio":
            return {"silent": False, "loudness": {"integrated_lufs": -18.0}}
        if name == "list_presets":
            return {"presets": [{"preset": "vstsound://x/piano.vstpreset"}]}
        if name == "audition_takes":
            return {"audition": "aud_round2" if "round_of" in args else "aud_round1"}
        return {}


tmp = tempfile.mkdtemp(prefix="song-pilot-")
try:
    render = os.path.join(tmp, "render.wav")
    open(render, "wb").write(b"RIFF")
    # a stand-in agent: writes a candidate from notes, a transposed copy (the same idea) and result.json
    agent = os.path.join(tmp, "agent.py")
    open(agent, "w").write(f'''import json, os, subprocess, sys
song = os.path.join(os.getcwd(), "song")
notes = {{"parts": [{{"notes": [{{"id": "a", "pitch": 60 + i, "start": i * 0.5, "length": 0.5}} for i in range(6)]}}]}}
json.dump(notes, open("n.json", "w"))
up = {{"parts": [{{"notes": [{{"id": "a", "pitch": 65 + i, "start": i * 0.5, "length": 0.5}} for i in range(6)]}}]}}
json.dump(up, open("u.json", "w"))
import urllib.request
subprocess.run([sys.executable, {sp.SONG_PY!r}, "new", song, "A01", "--notes", "n.json"], check=True, capture_output=True)
subprocess.run([sys.executable, {sp.SONG_PY!r}, "new", song, "A02", "--notes", "u.json"], check=True, capture_output=True)
json.dump({{"candidate": "A01", "voice_track": "Pilot v1 chain Voice", "from": 26, "to": 30}}, open("result.json", "w"))
print("done", sys.argv[1][:40])
''')
    os.environ["CUBASE_MCP_EVAL_SKILLS_DIR"] = os.path.join(".agents", "skills")
    mcp = FakeMcp(render)
    mcp("add_track", {"type": "instrument", "name": "Pilot v1 chain Leftover"})  # from an aborted run
    real_clear = sp.clear_prefix

    def clear_then_agent(m, p):  # the stand-in agent cannot add tracks: its voice track appears after the clean-up
        real_clear(m, p)
        left.extend(m.tracks)
        m("add_track", {"type": "instrument", "name": "Pilot v1 chain Voice"})
    left = []
    sp.clear_prefix = clear_then_agent
    out = os.path.join(tmp, "out")
    os.makedirs(out)
    try:
        rec = sp.run_one(mcp, bs[3], "chain", 1, 6, [sys.executable, agent, "{prompt}"], out, 60)
    finally:
        sp.clear_prefix = real_clear
    report(left == [], "a run first removes tracks left over from an aborted run of the same brief and method", json.dumps(left))
    skills = sorted(os.listdir(os.path.join(rec["work"], ".agents", "skills")))
    report(skills == sorted(sp.METHODS["chain"]), "the run's folder holds only the method's skills", json.dumps(skills))
    report(("add_track", {"type": "midi", "name": "Pilot v1 chain Motif"}) in mcp.calls and
           any(c[0] == "create_part" and c[1]["start"] == 26 for c in mcp.calls) and
           any(c[0] == "write_notes" and c[1]["track"] == "Pilot v1 chain Motif" and c[1]["start"] == 26 for c in mcp.calls),
           "the hummed motif is written at the run's bars", json.dumps(mcp.calls[:4]))
    report(rec["exit"] == 0 and not rec["failed"] and rec["usable"] and rec["candidates"] == 2 and rec["ideas"] == 1,
           "the run record: done, usable, two candidates, one idea (a transposition is the same idea)",
           json.dumps({k: rec.get(k) for k in ("exit", "failed", "usable", "candidates", "ideas", "errors")}))
    report(rec["sung_lines"] == 1 and not rec["over_budget"], "only the lines this run sang count against the budget", str(rec["sung_lines"]))
    ex = [c for c in mcp.calls if c[0] == "export_mix"]
    report(ex and ex[0][1]["from"] == 26 and ex[0][1]["tracks"] == ["Pilot v1 chain Voice"], "the hook is rendered from the run's sounding tracks only", json.dumps(ex))
    # a lock broken by the agent counts
    edit = os.path.join(rec["work"], "song", "candidates", "A01", "song.json")
    s = json.load(open(edit))
    s["locked"] = ["n1.midi"]
    json.dump(s, open(edit, "w"))
    subprocess.run([sys.executable, sp.SONG_PY, "new", os.path.join(rec["work"], "song"), "A03", "--parent", "A01"], capture_output=True)
    c3 = os.path.join(rec["work"], "song", "candidates", "A03", "song.json")
    s = json.load(open(c3))
    s["notes"][0]["midi"] = 61
    json.dump(s, open(c3, "w"))
    chk = sp.song_check(os.path.join(rec["work"], "song"))
    report(chk["lock_violations"] >= 1, "a broken lock is counted", json.dumps(chk))
    # an agent that fails leaves a failed, unusable run
    bad = os.path.join(tmp, "bad.py")
    open(bad, "w").write("import sys; sys.exit(3)\n")
    r2 = sp.run_one(FakeMcp(render), bs[0], "direct", 2, 6, [sys.executable, bad, "{prompt}"], out, 60)
    report(r2["failed"] and not r2["usable"] and not os.path.exists(os.path.join(r2["work"], ".agents", "skills", "cubase-topline")),
           "a failed agent is a failed run; direct gets no skills")
    # the blind audition: the three hooks, two controls, a second round
    a = sp.audition(mcp, [rec, dict(rec, method="direct"), dict(rec, method="variants")])
    prep = [c[1] for c in mcp.calls if c[0] == "audition_takes"]
    report(a == {"first": "aud_round1", "second": "aud_round2", "takes": 3} and prep[0]["anonymous"] and len(prep[0]["controls"]) == 2 and
           prep[1]["round_of"] == "aud_round1", "the hooks go blind into an audition with controls and a second round", json.dumps(prep))
    report(sp.audition(mcp, [rec]) is None, "one hook alone is no audition")
    state = {"runs": [rec, r2], "auditions": {"v1": a}}
    waiting = sp.summarize(state)
    report(waiting["briefs"]["v1"].get("waiting") and waiting["methods"]["chain"]["usable"] == 1 and waiting["methods"]["direct"]["failed"] == 1,
           "the summary counts per method and waits for the musician's pick", json.dumps(waiting))
    picked = sp.summarize(state, lambda aid: {"revealed": True, "choice": {"label": "chain"},
                                              "rounds_compared": {"by_voter": [{"by": "companion", "verdict": "stable"}]},
                                              "control_checks": [{"verdict": "no_preference"}, {"verdict": "split"}]})
    report(picked["briefs"]["v1"]["choice"] == "chain" and picked["briefs"]["v1"]["controls_held"] is False and
           picked["briefs"]["v1"]["rounds"]["by_voter"][0]["verdict"] == "stable",
           "after the pick: the choice, the rounds and a control that did not hold", json.dumps(picked["briefs"]))
    # a resumed run never pays twice: briefs already run are skipped, their records kept for the audition
    st = os.path.join(tmp, "resume")
    os.makedirs(st)
    json.dump({"runs": [dict(rec, brief=b["id"], method=m) for b in bs[:1] for m in sp.METHODS], "auditions": {}},
              open(os.path.join(st, "pilot.json"), "w"))
    calls = []
    real = sp.run_one
    at = []
    sp.run_one = lambda *a, **k: calls.append(a[1]["id"]) or at.append(a[3]) or dict(rec, brief=a[1]["id"], method=a[2])
    os.environ["CUBASE_MCP_EVAL_AGENT"] = json.dumps([sys.executable, agent, "{prompt}"])
    try:
        mcp2 = FakeMcp(render)
        sp.Mcp = lambda: mcp2
        sp.run(argparse.Namespace(out=st, briefs=f"{bs[0]['id']},{bs[1]['id']}", methods="direct,chain,variants", budget=6, timeout=60, keep_tracks=False))
    finally:
        sp.run_one = real
    report(calls == [bs[1]["id"]] * 3, "a resumed pilot skips the briefs already run", json.dumps(calls))
    report(at == [2, 3, 4], "a resumed pilot works after the bars already used", json.dumps(at))

    # a run that fails in Cubase is not recorded (a resume runs it again), the pilot goes on, the tracks still go
    st2 = os.path.join(tmp, "flaky")
    os.makedirs(st2)
    cleared, waited = [], []

    def flaky(*a, **k):
        if a[2] == "chain":
            raise TimeoutError("timed out")
        return dict(rec, brief=a[1]["id"], method=a[2], bars=list(sp.region(a[3])))
    real_wait, real_clear2 = sp.wait_for_cubase, sp.clear
    sp.run_one, sp.wait_for_cubase, sp.clear = flaky, lambda m: waited.append(1), lambda m, b: cleared.append(b["id"])
    try:
        sp.run(argparse.Namespace(out=st2, briefs=f"{bs[0]['id']},{bs[1]['id']}", methods="direct,chain,variants", budget=6,
                                  timeout=60, keep_tracks=False))
    finally:
        sp.run_one, sp.wait_for_cubase, sp.clear = real, real_wait, real_clear2
    saved = json.load(open(os.path.join(st2, "pilot.json")))
    report(sorted((r["brief"], r["method"]) for r in saved["runs"]) ==
           sorted((b["id"], m) for b in bs[:2] for m in ("direct", "variants")) and len(waited) == 2 and
           cleared == [bs[0]["id"], bs[1]["id"]] and not os.path.exists(os.path.join(st2, "pilot.json.tmp")),
           "a run that fails in Cubase: not recorded, the pilot goes on, each brief's tracks still go, the state is whole",
           json.dumps([saved["runs"] and [(r["brief"], r["method"]) for r in saved["runs"]], waited, cleared]))

    class Stalled:
        def __call__(self, name, args=None, timeout=0):
            return {"main_thread": {"responding": False}, "note": "not answered for 40 s"}
    try:
        sp.wait_for_cubase(Stalled(), patience_s=0, step_s=0)
        stopped = ""
    except SystemExit as e:
        stopped = str(e)
    report("does not answer" in stopped and "resume" in stopped, "a Cubase that stays blocked stops the pilot, resumable", stopped)
    mcp3 = FakeMcp(render)
    for n_ in ("Pilot v1 chain Voice", "Pilot v1 chain Melody", "Pilot v10 direct Voice", "Other"):
        mcp3("add_track", {"name": n_, "type": "instrument"})
    sp.clear(mcp3, bs[3])
    report(mcp3.tracks == ["Pilot v10 direct Voice", "Other"], "after its audition a brief's tracks leave the project, no others", json.dumps(mcp3.tracks))

    # the test's auditions leave the musician's list again (audition_cleanup), nothing else is touched
    import audition_cleanup as ac
    sup = os.path.join(tmp, "support")
    os.makedirs(os.path.join(sup, "audition-choices"))
    json.dump([{"id": "aud_mine"}, {"id": "aud_test1"}, {"id": "aud_test2"}], open(os.path.join(sup, "auditions.json"), "w"))
    open(os.path.join(sup, "audition-choices", "aud_test1.json"), "w").write("{}")
    open(os.path.join(sup, "audition-choices", "aud_mine.json"), "w").write("{}")
    n = ac.forget(["aud_test1", "aud_test2", "aud_gone"], sup)
    left = json.load(open(os.path.join(sup, "auditions.json")))
    report(n == 2 and left == [{"id": "aud_mine"}] and os.listdir(os.path.join(sup, "audition-choices")) == ["aud_mine.json"]
           and not [f for f in os.listdir(sup) if "tmp" in f], "a test's auditions and choices are removed, the musician's stay", json.dumps(left))
    open(os.path.join(sup, "auditions.json"), "w").write("{ broken")
    report(ac.forget(["aud_mine"], sup) == 0 and open(os.path.join(sup, "auditions.json")).read() == "{ broken",
           "an auditions file that cannot be read is left as it is")
    report(ac.forget([], os.path.join(tmp, "nowhere")) == 0, "nothing to remove, no file: nothing happens")
finally:
    shutil.rmtree(tmp, ignore_errors=True)

print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
