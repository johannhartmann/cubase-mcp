#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Songwriting pilot: three methods with the same budget on the same briefs, in a disposable Cubase project.

  direct    one draft, no skills: a hook written and sung straight away
  chain     the existing skills one after another: cubase-topline, cubase-lyrics-to-melody, cubase-vocal-direction
  variants  cubase-song-session: several ideas, versions of the key moment, blind choice (cubase-song-audition)

Per run it counts failures, lock violations (song.py check), renders against the budget, the number of really
different ideas (song.py dupes), whether the hook was sung, and the time taken. Per brief the three final hooks go
into a blind audition with an identical and a level-only control, and into a second round in another order; the
musician picks in the companion's blind comparison window, and `report` reads how stable the preferences were
(rounds_compared) and whether the controls held (control_checks). `report` then takes the picked auditions out of
the musician's list; `cleanup` takes out all of this run's, also the ones nobody picked.

The agent client is any command that loads Agent Skills and calls MCP tools (CUBASE_MCP_EVAL_AGENT, as for
tests/listening_eval.py); nothing here is specific to one client, and model spending is opt-in:

  python3 tests/song_pilot.py run --out DIR [--briefs s1,v2] [--methods direct,chain,variants] [--budget 6]
  python3 tests/song_pilot.py report --out DIR
  python3 tests/song_pilot.py cleanup --out DIR

The twelve briefs are for finding faults in the methods. A comparison worth reporting needs further briefs that no
method was tuned on.
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SKILLS = os.path.join(ROOT, ".agents", "skills")
SONG_PY = os.path.join(SKILLS, "cubase-song-session", "scripts", "song.py")
RENDERS = os.path.expanduser("~/Library/Caches/cubase-mcp/renders")
URL = os.environ.get("CUBASE_MCP_URL", "http://127.0.0.1:7720/mcp")
sys.path.insert(0, HERE)
import listening_eval as le  # noqa: E402  (agent_command, skills_dirs)
from audition_cleanup import forget as forget_auditions  # noqa: E402

METHODS = {
    "direct": [],
    "chain": ["cubase-listening", "cubase-topline", "cubase-lyrics-to-melody", "cubase-vocal-direction"],
    "variants": ["cubase-listening", "cubase-song-session", "cubase-song-audition", "cubase-topline", "cubase-lyrics-to-melody",
                 "cubase-vocal-direction"],
}
BARS = 24  # bars per run in the project: a lead-in, an eight-bar hook and room


def briefs(path=os.path.join(HERE, "song_pilot_briefs.json")):
    return json.load(open(path))["briefs"]


class Mcp:
    """the MCP for Cubase server over HTTP"""

    def __init__(self, url=URL):
        self.url = url

    def __call__(self, name, args=None, timeout=300):
        body = {"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": name, "arguments": args or {}}}
        req = urllib.request.Request(self.url, json.dumps(body).encode(), {"Content-Type": "application/json", "User-Agent": "song-pilot"})
        r = json.load(urllib.request.urlopen(req, timeout=timeout))
        if "error" in r:
            raise RuntimeError(f"{name}: {r['error']}")
        r = r["result"]
        if r.get("isError"):
            raise RuntimeError(f"{name}: {r['content'][0]['text']}")
        return r.get("structuredContent") or json.loads(r["content"][0]["text"])


def region(index):
    """bars [first, first + BARS) of the index-th run"""
    first = 1 + index * BARS
    return first, first + BARS


def prefix(brief, method):
    return f"Pilot {brief['id']} {method}"


def prompt(brief, method, budget, first, last, folder):
    """What the agent gets: the brief, where it may work, the budget and what to leave behind. Never another method's
    instructions, never another run's result."""
    p = prefix(brief, method)
    lines = [
        f"Write the hook of a song (about eight bars: the chorus's key moment) for this brief and let it be heard sung.",
        f"Title: {brief['title']}. Scene: {brief['scene']} Tempo: {brief['tempo']} BPM.",
    ]
    if brief["start"] == "vocal":
        lines.append(f"The musician hummed an idea: the MIDI track '{p} Motif' holds it. Keep its shape recognisable.")
    elif brief["start"] == "track":
        lines.append(f"The musician brings a backing: the chord track and the track '{p} Backing' from bar {first + 1}.")
    elif brief["start"] == "given":
        lines.append(f"The words are given and stay as they are (lines separated by /): {brief['lyrics']}")
    lines += [
        f"Work only in the open Cubase project, from bar {first} to bar {last}, on tracks whose names start with '{p}'"
        " (add tracks with that prefix as needed). Do not save the project.",
        "Sing the hook with sing_melody in English (a synthetic voice).",
        f"Budget: at most {budget} sung renders (sing_melody calls) in all.",
        "At the end write result.json in the current folder: {\"candidate\": the chosen candidate's id or null,"
        " \"voice_track\": the singing track's name, \"from\": bar, \"to\": bar} for the final sung hook.",
    ]
    if method == "direct":
        lines.append("Write one draft straight away; do not compare versions.")
    elif method == "chain":
        lines.append("Use the skills one after another, one candidate each: cubase-topline for the melody,"
                     " cubase-lyrics-to-melody for the words, cubase-vocal-direction for the sung demo.")
    else:
        lines.append(f"The song folder is {folder}: keep the brief, the candidates and the reviews there.")
        lines.append("Follow cubase-song-session: open several ideas, version the key moment, choose blind with"
                     " cubase-song-audition, then deliver the hook sung.")
        lines.append("This run is unattended: the musician listens to your audition after it ends. Do not wait for"
                     " a pick: deliver the candidate your reviews rank first as the sung hook, and add"
                     " \"audition\": its id to result.json.")
    return "\n".join(lines)


def setup(mcp, brief, method, first):
    """the brief's material in the project at the run's bars"""
    p = prefix(brief, method)
    mcp("set_tempo", {"bpm": brief["tempo"], "at": first, "until": first + BARS})
    if brief["start"] == "vocal":
        mcp("add_track", {"type": "midi", "name": p + " Motif"})
        # the part first: notes written right at a tempo change could land just before a part write_notes makes
        mcp("create_part", {"track": p + " Motif", "start": first + 1, "end": first + 3})
        mcp("write_notes", {"track": p + " Motif", "start": first + 1,
                            "notes": [{"start": s, "length": l, "pitch": n} for s, l, n in brief["motif"]]})
    if brief["start"] == "track":
        mcp("write_chords", {"chords": [{"pos": first + 1 + i, "chord": c} for i, c in enumerate(brief["chords"])]})
        mcp("add_track", {"type": "instrument", "name": p + " Backing"})
        piano = [x for x in mcp("list_presets", {"query": "Piano", "kind": "instrument", "limit": 20}).get("presets", [])]
        if piano:
            mcp("load_preset", {"track": p + " Backing", "preset": piano[0]["preset"]})
        notes = []
        for i, c in enumerate(brief["chords"]):
            for k, n in enumerate(chord_pitches(c)):
                notes.append({"start": i * 4.0, "length": 3.9, "pitch": n, "velocity": 70})
        mcp("write_notes", {"track": p + " Backing", "start": first + 1, "notes": notes})


def chord_pitches(name):
    """a plain voicing (root position around C3) for a chord name such as Am, Dmaj7, A7, Em7"""
    roots = {"C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3, "E": 4, "F": 5, "F#": 6, "Gb": 6, "G": 7, "G#": 8, "Ab": 8,
             "A": 9, "A#": 10, "Bb": 10, "B": 11}
    root = name[:2] if name[:2] in roots else name[:1]
    q = name[len(root):]
    iv = {"": [0, 4, 7], "m": [0, 3, 7], "7": [0, 4, 7, 10], "m7": [0, 3, 7, 10], "maj7": [0, 4, 7, 11]}.get(q, [0, 4, 7])
    base = 48 + roots[root]
    return [base + i for i in iv]


def renders_between(t0, t1):
    return sorted(f for f in glob.glob(os.path.join(RENDERS, "render-*.wav")) if t0 <= os.path.getmtime(f) <= t1)


def sung_calls(mcp):
    """the sing_melody calls that went through, from the server's change history"""
    out = set()
    for c in mcp("list_changes", {"limit": 100})["change_sets"]:
        for r in mcp("list_changes", {"change_set": c["change_set"]})["records"]:
            if r.get("tool") == "sing_melody" and "error" not in r:
                out.add(r["seq"])
    return out


def song_check(folder):
    """song.py check and dupes on a run's folder: (errors, lock violations, candidates, ideas)"""
    if not os.path.exists(os.path.join(folder, "brief.json")):
        return {"errors": ["no song folder"], "lock_violations": 0, "candidates": 0, "ideas": 0}
    c = subprocess.run([sys.executable, SONG_PY, "check", folder], capture_output=True, text=True)
    d = subprocess.run([sys.executable, SONG_PY, "dupes", folder], capture_output=True, text=True)
    check = json.loads(c.stdout or "{}")
    dupes = json.loads(d.stdout or "{}")
    errors = check.get("errors", [])
    cands = len(glob.glob(os.path.join(folder, "candidates", "*", "song.json")))
    # dupes groups the candidates into ideas (a transposition is the same idea); too short to compare counts apart
    ideas = len(dupes.get("ideas", [])) + len(dupes.get("too_short", []))
    # no candidate on record (a method that keeps none): the number of ideas is unknown, not zero
    return {"errors": errors, "lock_violations": sum(1 for e in errors if "lock" in json.dumps(e)), "candidates": cands,
            "ideas": ideas if cands else None}


def run_one(mcp, brief, method, index, budget, agent_cmd, out, timeout_s):
    first, last = region(index)
    work = tempfile.mkdtemp(prefix=f"{brief['id']}-{method}-", dir=out)
    for where in le.skills_dirs():
        for sk in METHODS[method]:
            shutil.copytree(os.path.join(SKILLS, sk), os.path.join(work, where, sk))
    folder = os.path.join(work, "song")
    subprocess.run([sys.executable, SONG_PY, "init", folder, "--title", brief["title"], "--language", "en",
                    "--tempo", str(brief["tempo"])], capture_output=True, check=True)
    clear_prefix(mcp, prefix(brief, method))  # left over from an aborted run of the same brief and method
    setup(mcp, brief, method, first)
    text = prompt(brief, method, budget, first, last, folder)
    cmd = [x.replace("{dir}", work).replace("{prompt}", text) for x in agent_cmd]
    sung0 = sung_calls(mcp)
    t0 = time.time()
    try:
        proc = subprocess.run(cmd, cwd=work, capture_output=True, text=True, timeout=timeout_s)
        exit_code, tail = proc.returncode, (proc.stdout or "")[-2000:]
    except subprocess.TimeoutExpired:
        exit_code, tail = None, "timeout"
    t1 = time.time()
    rec = {"brief": brief["id"], "start": brief["start"], "method": method, "bars": [first, last], "work": work,
           "seconds": round(t1 - t0), "exit": exit_code, "agent_tail": tail}
    rec.update(song_check(folder))
    rec["renders"] = len(renders_between(t0, t1))
    rec["sung_lines"] = len(sung_calls(mcp) - sung0)
    rec["over_budget"] = rec["sung_lines"] > budget
    result = None
    try:
        result = json.load(open(os.path.join(work, "result.json")))
    except (OSError, ValueError):
        pass
    rec["result"] = result
    rec["failed"] = exit_code != 0 or not result or not result.get("voice_track")
    if not rec["failed"]:
        # what sounds: instrument and audio tracks (a MIDI track has no mixer channel of its own)
        tracks = [t["name"] for t in mcp("project_overview")["tracks"]
                  if t["name"].startswith(prefix(brief, method)) and t.get("type") in ("instrument", "audio", "sampler")]
        try:
            x = mcp("export_mix", {"from": result["from"], "to": result["to"], "tracks": tracks})
            a = mcp("analyze_audio", {"file": x["file"]})
            rec["hook"] = {"file": x["file"], "revision": x["revision"], "silent": a.get("silent"),
                           "lufs": a.get("loudness", {}).get("integrated_lufs"), "length_s": x.get("length_s")}
            rec["sung"] = not a.get("silent")
        except RuntimeError as e:
            rec["hook"] = {"error": str(e)[:300]}
            rec["sung"] = False
    rec["usable"] = not rec["failed"] and rec.get("sung", False) and not rec["lock_violations"]
    return rec


def clear(mcp, brief):
    """the brief's tracks out of the project once its audition is rendered (the audition plays the files): every
    sung line is a voice instance of its own, and they add up over a run"""
    clear_prefix(mcp, f"Pilot {brief['id']}")


def clear_prefix(mcp, p):
    """delete the tracks named p or "p ..." (never fails: a track left over costs time, not the result)"""
    try:
        names = [t["name"] for t in mcp("project_overview")["tracks"] if t["name"] == p or t["name"].startswith(p + " ")]
    except Exception as e:  # noqa: BLE001
        print(f"{p}: tracks not cleared ({e})")
        return
    for n in reversed(names):
        try:
            mcp("update_track", {"track": n, "delete": True})
        except Exception as e:  # noqa: BLE001
            print(f"{p}: could not delete {n}: {e}")


def audition(mcp, recs):
    """the brief's final hooks, blind, with an identical and a level-only control, and a second round"""
    takes = [{"file": r["hook"]["file"], "revision": r["hook"]["revision"], "label": r["method"]}
             for r in recs if r.get("hook", {}).get("file") and not r["hook"].get("silent")]
    if len(takes) < 2:
        return None
    a = mcp("audition_takes", {"action": "prepare", "takes": takes, "anonymous": True,
                               "controls": [{"kind": "copy", "of": 1}, {"kind": "gain", "of": 2, "gain_db": -3}]})
    b = mcp("audition_takes", {"action": "prepare", "round_of": a["audition"], "anonymous": True})
    return {"first": a["audition"], "second": b["audition"], "takes": len(takes)}


def run(args):
    agent_cmd, why = le.agent_command()
    if not agent_cmd:
        sys.exit(why)
    mcp = Mcp()
    os.makedirs(args.out, exist_ok=True)
    chosen = [b for b in briefs() if not args.briefs or b["id"] in args.briefs.split(",")]
    methods = args.methods.split(",")
    state_path = os.path.join(args.out, "pilot.json")
    state = json.load(open(state_path)) if os.path.exists(state_path) else {"runs": [], "auditions": {}}
    # after the bars every earlier run used (a run dropped from the state to run again keeps its old bars)
    index = max((r["bars"][0] - 1) // BARS + 1 for r in state["runs"]) if state["runs"] else 0
    done = {(r["brief"], r["method"]) for r in state["runs"]}
    for b in chosen:
        if all((b["id"], m) in done for m in methods):
            continue  # a resumed run: never pay twice for a brief already run
        recs = []
        for m in methods:
            if (b["id"], m) in done:
                recs += [r for r in state["runs"] if (r["brief"], r["method"]) == (b["id"], m)]
                continue
            try:
                r = run_one(mcp, b, m, index, args.budget, agent_cmd, args.out, args.timeout)
            except Exception as e:  # noqa: BLE001 - Cubase or the setup failed, not the method: not recorded, a resume runs it again
                index += 1
                print(f"brief {b['id']} {m}: not run ({e}); a resumed pilot runs it again")
                wait_for_cubase(mcp)
                continue
            index += 1
            recs.append(r)
            state["runs"].append(r)
            save_state(state_path, state)
            print(json.dumps({k: r.get(k) for k in ("brief", "method", "failed", "usable", "ideas", "renders", "seconds")}))
        try:
            au = audition(mcp, recs)
            if au:
                state["auditions"][b["id"]] = au
                print(f"brief {b['id']}: pick in the companion's blind comparison window (audition {au['first']}, then {au['second']})")
        except Exception as e:  # noqa: BLE001 - the runs are kept; only this brief's audition is missing
            print(f"brief {b['id']}: no audition ({e})")
            wait_for_cubase(mcp)
        finally:
            if not args.keep_tracks:
                clear(mcp, b)  # also after a failure: sung voices left behind slow every later run
            save_state(state_path, state)


def save_state(path, state):
    """written whole, then moved into place: a crash while writing never leaves a broken state to resume from"""
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(state, f, indent=1)
    os.replace(tmp, path)


def wait_for_cubase(mcp, patience_s=600, step_s=15):
    """after a failure: go on once Cubase's main thread answers again; stop the pilot (resumable) when it does not"""
    deadline = time.time() + patience_s
    while True:
        try:
            st = mcp("cubase_status", timeout=20)
            if st.get("main_thread", {}).get("responding", True):
                return
            why = st.get("note", "main thread not answering")
        except Exception as e:  # noqa: BLE001
            why = str(e)
        if time.time() > deadline:
            sys.exit(f"Cubase does not answer ({why}): the pilot stops here; run it again to resume")
        time.sleep(step_s)


def summarize(state, reveal=None):
    """per method: runs, failures, lock violations, usable demos, seconds per usable demo, ideas per run; per brief:
    how stable the blind preferences were and whether the controls held (when the musician picked)"""
    out = {"methods": {}, "briefs": {}}
    for m in sorted({r["method"] for r in state["runs"]}):
        rs = [r for r in state["runs"] if r["method"] == m]
        usable = [r for r in rs if r.get("usable")]
        out["methods"][m] = {
            "runs": len(rs), "failed": sum(1 for r in rs if r.get("failed")),
            "lock_violations": sum(r.get("lock_violations", 0) for r in rs),
            "over_budget": sum(1 for r in rs if r.get("over_budget")),
            "usable": len(usable),
            "seconds_per_usable": round(sum(r.get("seconds", 0) for r in rs) / len(usable)) if usable else None,
            "ideas_per_run": (round(sum(r["ideas"] for r in counted) / len(counted), 2)
                              if (counted := [r for r in rs if r.get("ideas") is not None]) else None),
        }
    for bid, au in state.get("auditions", {}).items():
        entry = {"auditions": [au["first"], au["second"]]}
        st = reveal(au["first"]) if reveal else None
        if st and st.get("revealed"):
            entry["rounds"] = st.get("rounds_compared")
            entry["controls"] = st.get("control_checks")
            entry["controls_held"] = all(c.get("verdict") == "no_preference" for c in st.get("control_checks") or [])
            entry["choice"] = (st.get("choice") or {}).get("label")
        else:
            entry["waiting"] = "the musician has not picked yet"
        out["briefs"][bid] = entry
    return out


def report(args):
    state = json.load(open(os.path.join(args.out, "pilot.json")))
    mcp = Mcp()

    def reveal(aid):
        try:
            return mcp("audition_takes", {"action": "reveal", "audition": aid})
        except RuntimeError:
            return None

    s = summarize(state, reveal)
    json.dump(s, open(os.path.join(args.out, "summary.json"), "w"), indent=1)
    print(json.dumps(s, indent=1))
    # a picked audition is in the summary now: out of the musician's list; one still waiting stays for the pick
    done = [a for e in s["briefs"].values() if "choice" in e for a in e["auditions"]]
    if done:
        print(f"removed {forget_auditions(done)} picked auditions of this run from the list")


def cleanup(args):
    state = json.load(open(os.path.join(args.out, "pilot.json")))
    ids = [a[k] for a in state.get("auditions", {}).values() for k in ("first", "second")]
    print(f"removed {forget_auditions(ids)} auditions of this run from the list")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--out", required=True)
    r.add_argument("--briefs", default="")
    r.add_argument("--methods", default="direct,chain,variants")
    r.add_argument("--budget", type=int, default=6)
    r.add_argument("--timeout", type=int, default=3600)
    r.add_argument("--keep-tracks", action="store_true", help="leave each brief's tracks in the project")
    p = sub.add_parser("report")
    p.add_argument("--out", required=True)
    c = sub.add_parser("cleanup")
    c.add_argument("--out", required=True)
    a = ap.parse_args()
    for m in getattr(a, "methods", "direct").split(","):
        if m not in METHODS:
            ap.error(f"unknown method {m}")
    {"run": run, "report": report, "cleanup": cleanup}[a.cmd](a)


if __name__ == "__main__":
    main()
