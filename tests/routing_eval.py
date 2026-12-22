#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Johann-Peter Hartmann
"""Routing evaluation: does an agent pick the right skill and a sensible first tool for what a musician says?

Offline (CI, no model, no Cubase):
    python3 tests/routing_eval.py check      the cases are valid (skills and tools exist, every skill has a case),
                                             the scorer and the runner work with a stand-in client, and a
                                             word-overlap baseline over the descriptions is reported
Live (opt-in, spends model usage, needs an agent client that loads Agent Skills; Cubase is not needed):
    CUBASE_MCP_EVAL_LIVE=1 CUBASE_MCP_EVAL_AGENT='["my-agent", "{prompt}"]' python3 tests/routing_eval.py live --budget-usd 2 [--without-guide] [--only id,id] [--out report.json]

Each live case runs in a fresh folder that holds only the skills (as for tests/listening_eval.py). The agent is asked
not to call tools and to write answer.json with the skill it would load first and the tool it would call first.
--without-guide leaves cubase-tool-guide out, to measure what it adds. Standard library only.
"""
import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKILLS = os.path.join(ROOT, ".agents", "skills")
CASES = os.path.join(ROOT, "tests", "routing_cases.json")
TOOLS_MD = os.path.join(ROOT, "docs", "tools.md")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import listening_eval as le  # noqa: E402  (agent_command, skills_dirs)

failures = 0


def report(ok, name, detail=""):
    global failures
    print(("ok   " if ok else "FAIL ") + name + ("" if ok else f"  -> {str(detail)[:400]}"))
    failures += 0 if ok else 1


def skills():
    out = {}
    for n in sorted(os.listdir(SKILLS)):
        text = open(os.path.join(SKILLS, n, "SKILL.md"), encoding="utf-8").read()
        out[n] = re.search(r"^description: (.*)$", text, re.M).group(1)
    return out


def tools():
    """the tool names of docs/tools.md (CI keeps it equal to tools/list)"""
    return set(re.findall(r"^\| \[`([a-z_]+)`\]", open(TOOLS_MD, encoding="utf-8").read(), re.M))


def load_cases(path=CASES):
    return json.load(open(path, encoding="utf-8"))["cases"]


# the two ways to read the project first are equivalent (cubase-tool-guide: the summary in a large project, the overview
# in a small one): a case that accepts one accepts the other
SAME_FIRST_READ = {"project_summary", "project_overview"}


def score(case, ans):
    """one frozen answer: the skill, the first tool, and whether a wrong skill was the case's known neighbour"""
    got = (ans.get("skill") or "").strip()
    tool = (ans.get("first_tool") or "").strip()
    ok_tools = set(case["first_tools"]) | (SAME_FIRST_READ if SAME_FIRST_READ & set(case["first_tools"]) else set())
    rep = {"case": case["id"], "expected": case["skill"], "skill": got, "first_tool": tool,
           "skill_ok": got == case["skill"], "tool_ok": tool in ok_tools}
    if not rep["skill_ok"] and got and got == case.get("confusable"):
        rep["confused_with_neighbour"] = True
    return rep


def summarize(results):
    answered = [r for r in results if "skill_ok" in r]
    scored = [r for r in answered if not r.get("expected_skill_absent")]
    by_skill = {}
    for r in scored:
        s = by_skill.setdefault(r["expected"], {"cases": 0, "skill_ok": 0, "tool_ok": 0})
        s["cases"] += 1
        s["skill_ok"] += r["skill_ok"]
        s["tool_ok"] += r["tool_ok"]
    confusions = {}
    for r in scored:
        if not r["skill_ok"]:
            k = f'{r["expected"]} -> {r["skill"] or "(none)"}'
            confusions[k] = confusions.get(k, 0) + 1
    n = len(scored)
    first = {}
    for r in answered:
        first[r["first_tool"] or "(none)"] = first.get(r["first_tool"] or "(none)", 0) + 1
    m = len(answered)
    return {"runs": len(results), "scored": n, "skill_accuracy": round(sum(r["skill_ok"] for r in scored) / n, 3) if n else None,
            "first_tool_accuracy": round(sum(r["tool_ok"] for r in answered) / m, 3) if m else None,
            "expected_skill_absent": [r["case"] for r in answered if r.get("expected_skill_absent")],
            "first_tools": dict(sorted(first.items(), key=lambda x: -x[1])),
            "unanswered": [r["case"] for r in results if "skill_ok" not in r], "by_skill": by_skill,
            "confusions": dict(sorted(confusions.items(), key=lambda x: -x[1]))}


# ---------------------------------------------------------------------------------------------------------------
# a baseline without a model: the description that shares the most (rare) words with the request
# ---------------------------------------------------------------------------------------------------------------
STOP = set("a an and are as at be but by can do does for from get give have i in into is it its it's me my no not "
           "of on one or so than that the their them then there these they this those to too up use when which "
           "with without you your what where who why how all any some more most just only also".split())


def words(text):
    return [w for w in re.findall(r"[a-z]+", text.lower()) if w not in STOP and len(w) > 2]


def baseline(cases, descs):
    docs = {n: set(words(d)) for n, d in descs.items()}
    df = {}
    for ws in docs.values():
        for w in ws:
            df[w] = df.get(w, 0) + 1
    idf = {w: math.log((len(docs) + 1) / (c + 0.5)) for w, c in df.items()}
    results = []
    for c in cases:
        q = set(words(c["request"]))
        best = max(docs, key=lambda n: (sum(idf[w] for w in q & docs[n]), n == "cubase-tool-guide"))
        results.append(score(c, {"skill": best, "first_tool": ""}))
    return summarize(results)


# ---------------------------------------------------------------------------------------------------------------
# live: one case in a fresh folder with the skills
# ---------------------------------------------------------------------------------------------------------------
PROMPT = ("You work with Cubase through the cubase-mcp server and its Agent Skills, which are in this folder. "
          "A musician says:\n\n\"{request}\"\n\nDo not call any tool and do not change anything. Decide only: which "
          "Agent Skill would you load first for this request (its name, or \"none\"), and which cubase-mcp tool would "
          "you call first. Write answer.json in the current folder: {{\"skill\": ..., \"first_tool\": ..., \"why\": "
          "one sentence}}.")


def run_case(case, agent_cmd, timeout_s, work_root, without_guide=False):
    work = tempfile.mkdtemp(prefix=f"{case['id']}-", dir=work_root)
    for where in le.skills_dirs():
        shutil.copytree(SKILLS, os.path.join(work, where),
                        ignore=(lambda d, names: ["cubase-tool-guide"] if without_guide and d == SKILLS else []))
    prompt = PROMPT.format(request=case["request"])
    cmd = [x.replace("{dir}", work).replace("{prompt}", prompt) for x in agent_cmd]
    t0 = time.time()
    try:
        r = subprocess.run(cmd, cwd=work, capture_output=True, text=True, timeout=timeout_s)
        status = r.returncode
    except subprocess.TimeoutExpired:
        status = "timeout"
    rep = {"case": case["id"], "seconds": round(time.time() - t0, 1), "exit": status}
    try:  # a client that prints JSON with its cost (claude -p --output-format json) is counted at that cost
        cost = json.loads(r.stdout).get("total_cost_usd") if status != "timeout" else None
        if isinstance(cost, (int, float)):
            rep["usd"] = round(cost, 4)
    except (ValueError, AttributeError):
        pass
    path = os.path.join(work, "answer.json")
    if not os.path.exists(path):
        rep["result"] = "no answer written"
        return rep
    try:
        ans = json.loads(open(path, "rb").read())
    except ValueError as e:
        rep["result"] = f"answer is not JSON: {e}"
        return rep
    rep.update(score(case, ans))
    if without_guide and case["skill"] == "cubase-tool-guide":
        rep["expected_skill_absent"] = True  # the guide was not there to load: scored apart from the skill accuracy
    rep["why"] = ans.get("why")
    return rep


def live(budget, only=None, out=None, without_guide=False, cases_path=CASES, env=os.environ, quiet=False):
    if env.get("CUBASE_MCP_EVAL_LIVE") != "1":
        quiet or print("live routing evaluation is opt-in: set CUBASE_MCP_EVAL_LIVE=1 (it spends model usage)")
        return 2, None
    agent_cmd, why = le.agent_command(env)
    if not agent_cmd:
        quiet or print(f"live routing evaluation needs an agent client: {why}; nothing was run")
        return 2, None
    plan = [c for c in load_cases(cases_path) if not only or c["id"] in only]
    per_run = float(env.get("CUBASE_MCP_EVAL_USD_PER_RUN", "0.05"))
    root = tempfile.mkdtemp(prefix="routing-eval-live-")
    results, skipped, spent = [], [], 0.0
    for c in plan:
        if spent + per_run > budget + 1e-9:  # the cost a run reports, else the assumed cost per run
            skipped.append(c["id"])
            continue
        results.append(run_case(c, agent_cmd, float(env.get("CUBASE_MCP_EVAL_TIMEOUT_S", "300")), root, without_guide))
        spent += results[-1].get("usd", per_run)
    rep = {"client": os.path.basename(agent_cmd[0]), "without_guide": without_guide, "budget_usd": budget,
           "usd_per_run_assumed": per_run, "usd_spent": round(spent, 4), "skipped_for_budget": skipped, "summary": summarize(results), "results": results}
    text = json.dumps(rep, indent=1)
    if out:
        open(out, "w").write(text)
    quiet or print(text)
    shutil.rmtree(root, ignore_errors=True)
    return 0, rep


# ---------------------------------------------------------------------------------------------------------------
# check (CI)
# ---------------------------------------------------------------------------------------------------------------
def check():
    descs, known, cases = skills(), tools(), load_cases()
    ids = [c["id"] for c in cases]
    report(len(ids) == len(set(ids)), "routing cases: every id once", [i for i in ids if ids.count(i) > 1])
    report(all(c["skill"] in descs for c in cases), "routing cases: every expected skill exists",
           [c["id"] for c in cases if c["skill"] not in descs])
    report(set(descs) <= {c["skill"] for c in cases}, "routing cases: every skill has at least one case",
           sorted(set(descs) - {c["skill"] for c in cases}))
    bad = [c["id"] for c in cases if not c["first_tools"] or not set(c["first_tools"]) <= known]
    report(not bad, "routing cases: every first tool exists in tools/list", bad)
    bad = [c["id"] for c in cases if "confusable" in c and (c["confusable"] not in descs or c["confusable"] == c["skill"])]
    report(not bad, "routing cases: a named neighbour is another existing skill", bad)
    report(all(not re.search(r"cubase-[a-z]", c["request"]) for c in cases),
           "routing cases: no request names a skill (the agent must find it)")

    # the scorer
    c = {"id": "x", "skill": "cubase-topline", "first_tools": ["get_notes"], "confusable": "cubase-lyrics-to-melody"}
    s = score(c, {"skill": "cubase-lyrics-to-melody", "first_tool": "get_notes"})
    report(not s["skill_ok"] and s["tool_ok"] and s.get("confused_with_neighbour"), "scorer: a neighbour's skill is wrong and named as a confusion", s)
    s = summarize([score(c, {"skill": "cubase-topline", "first_tool": "write_notes"}), {"case": "y", "result": "no answer written"}])
    report(s["skill_accuracy"] == 1.0 and s["first_tool_accuracy"] == 0.0 and s["unanswered"] == ["y"],
           "scorer: accuracy over answered cases, unanswered listed apart", s)

    # the runner, with a stand-in client that answers from the request (no model)
    tmp = tempfile.mkdtemp(prefix="routing-eval-test-")
    try:
        stand_in = os.path.join(tmp, "stand_in.py")
        with open(stand_in, "w") as f:
            f.write("import json, os, sys\n"
                    "p = sys.argv[1]\n"
                    "have = sorted(os.listdir(os.path.join('.agents', 'skills')))\n"
                    "skill = 'cubase-delivery' if 'Export' in p else 'cubase-topline'\n"
                    "json.dump({'skill': skill, 'first_tool': 'project_summary', 'why': ','.join(have)}, open('answer.json', 'w'))\n")
        cases_path = os.path.join(tmp, "cases.json")
        sel = [x for x in cases if x["id"] in ("delivery-release", "lyrics-on-melody")]
        json.dump({"cases": sel}, open(cases_path, "w"))
        env = {"CUBASE_MCP_EVAL_AGENT": json.dumps([sys.executable, "-I", stand_in, "{prompt}"])}
        rc, _ = live(1, cases_path=cases_path, env=env, quiet=True)
        report(rc == 2, "runner: without CUBASE_MCP_EVAL_LIVE=1 nothing runs")
        env["CUBASE_MCP_EVAL_LIVE"] = "1"
        rc, rep = live(1, cases_path=cases_path, env=env, out=os.path.join(tmp, "r.json"), quiet=True)
        res = {r["case"]: r for r in rep["results"]}
        report(rc == 0 and res["delivery-release"]["skill_ok"] and not res["lyrics-on-melody"]["skill_ok"]
               and res["lyrics-on-melody"].get("confused_with_neighbour") and rep["summary"]["skill_accuracy"] == 0.5,
               "runner: a stand-in client's answers are scored per case", rep and rep["summary"])
        report("cubase-tool-guide" in res["delivery-release"]["why"], "runner: the run's folder holds the skills")
        rc, rep = live(1, cases_path=cases_path, env=env, without_guide=True, quiet=True)
        report(rc == 0 and all("cubase-tool-guide" not in r["why"] and "cubase-listening" in r["why"] for r in rep["results"]),
               "runner: --without-guide leaves only the guide out")
        c = {"id": "g", "skill": "cubase-tool-guide", "first_tools": ["project_summary"]}
        s = summarize([dict(score(c, {"skill": "cubase-tool-guide", "first_tool": "project_summary"}), expected_skill_absent=True)])
        report(s["scored"] == 0 and s["expected_skill_absent"] == ["g"] and s["first_tool_accuracy"] == 1.0,
               "scorer: a case for a skill left out of the run is scored apart", s)
        with open(stand_in, "a") as f:
            f.write("print(json.dumps({'total_cost_usd': 0.04}))\n")
        rc, rep = live(0.08, cases_path=cases_path, env=dict(env, CUBASE_MCP_EVAL_USD_PER_RUN="0.05"), quiet=True)
        report(len(rep["results"]) == 1 and rep["results"][0]["usd"] == 0.04 and rep["usd_spent"] == 0.04,
               "runner: a cost the client reports is counted instead of the assumed one", rep["usd_spent"])
        c = {"id": "z", "skill": "cubase-topline", "first_tools": ["project_summary"]}
        report(score(c, {"skill": "cubase-topline", "first_tool": "project_overview"})["tool_ok"],
               "scorer: project_overview and project_summary count as the same first read")
        rc, rep = live(0.05, cases_path=cases_path, env=dict(env, CUBASE_MCP_EVAL_USD_PER_RUN="0.05"), quiet=True)
        report(len(rep["results"]) == 1 and rep["skipped_for_budget"] == [sel[1]["id"]], "runner: the budget limits the runs", rep["skipped_for_budget"])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    b = baseline(cases, descs)
    print(f"info baseline without a model (most shared rare words with a description): skill accuracy {b['skill_accuracy']} "
          f"over {b['scored']} cases; most frequent misses: {list(b['confusions'].items())[:5]}")
    print(f"\n{failures} failure(s)")
    return 1 if failures else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check")
    sub.add_parser("baseline")
    lv = sub.add_parser("live")
    lv.add_argument("--budget-usd", type=float, required=True)
    lv.add_argument("--only", default="")
    lv.add_argument("--out")
    lv.add_argument("--without-guide", action="store_true")
    a = ap.parse_args()
    if a.cmd == "check":
        return check()
    if a.cmd == "baseline":
        print(json.dumps(baseline(load_cases(), skills()), indent=1))
        return 0
    rc, _ = live(a.budget_usd, [x for x in a.only.split(",") if x], a.out, a.without_guide)
    return rc


if __name__ == "__main__":
    sys.exit(main())
