#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The Agent Skills as clients get them: over MCP (Skills extension, SEP-2640) and as the plugin package.

    python3 tests/skills_test.py cubase-mcp-testhost cubase-mcp-stdio [port]
"""
import hashlib
import http.client
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SKILLS = os.path.join(ROOT, ".agents", "skills")
TESTHOST, BRIDGE = sys.argv[1], sys.argv[2]
PORT = int(sys.argv[3]) if len(sys.argv) > 3 else 7799
EXT = "io.modelcontextprotocol/skills"
V = "2026-07-28"
META = {"io.modelcontextprotocol/protocolVersion": V, "io.modelcontextprotocol/clientInfo": {"name": "skills_test", "version": "1"},
        "io.modelcontextprotocol/clientCapabilities": {}}
failures = 0


def check(name, cond, detail=""):
    global failures
    print(("ok   " if cond else "FAIL ") + name + ("" if cond else f"  -> {str(detail)[:400]}"))
    failures += 0 if cond else 1


def tree(root):
    """path -> bytes of every file that is part of a skill"""
    out = {}
    for d, dirs, names in os.walk(root):
        dirs[:] = [x for x in dirs if x != "__pycache__" and not x.startswith(".")]
        for n in names:
            if not n.startswith("."):
                p = os.path.join(d, n)
                with open(p, "rb") as f:
                    out[os.path.relpath(p, root)] = f.read()
    return out


def rpc(method, params=None, modern=False, name=None):
    h = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
    params = dict(params or {})
    if modern:
        params["_meta"] = META
        h.update({"MCP-Protocol-Version": V, "Mcp-Method": method})
        if name:
            h["Mcp-Name"] = name
    c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=30)
    c.request("POST", "/mcp", json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}), h)
    r = c.getresponse()
    return r.status, json.loads(r.read())


def check_skills(label, call):
    """skills/list, skills/get and resources/read serve exactly the files of .agents/skills"""
    skills = call("skills/list")["result"]["skills"]
    check(f"{label}: skills/list has every skill once",
          sorted(s["frontmatter"]["name"] for s in skills) == sorted(os.listdir(SKILLS)), [s["uri"] for s in skills])
    served = {}
    for s in skills:
        for r in s["resources"]:
            served[r["uri"][len("skill://"):]] = (r["digest"], r["size"])
    check(f"{label}: the entries list every file with its digest and size",
          served == {p: ("sha256:" + hashlib.sha256(b).hexdigest(), len(b)) for p, b in FILES.items()},
          set(served) ^ set(FILES))
    bad = []
    for p, b in FILES.items():
        got = call("resources/read", {"uri": "skill://" + p}).get("result", {}).get("contents", [{}])[0]
        if got.get("text", "").encode() != b or got.get("uri") != "skill://" + p:
            bad.append(p)
    check(f"{label}: resources/read gives the files byte for byte", not bad, bad)
    bad = []
    for s in skills:
        text = FILES[s["uri"][len("skill://"):]].decode()
        fm = dict(x.split(": ", 1) for x in re.match(r"---\n(.*?)\n---\n", text, re.S).group(1).splitlines())
        if fm != s["frontmatter"] or call("skills/get", {"uri": s["uri"]}).get("result", {}).get("skill") != s:
            bad.append(s["uri"])
    check(f"{label}: front matter verbatim, skills/get gives the same entry", not bad, bad)
    for uri in ("skill://no-such/SKILL.md", "skill://cubase-listening/scripts/listen.py"):
        check(f"{label}: skills/get {uri} -> -32602", call("skills/get", {"uri": uri}).get("error", {}).get("code") == -32602)


def package(tmp):
    out = os.path.join(tmp, "plugin")
    subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "build_plugin.py"), out], check=True, stdout=subprocess.DEVNULL)

    def load(p):
        with open(os.path.join(out, p), encoding="utf-8") as f:
            return json.load(f)
    check("plugin: skills/ is .agents/skills, unchanged", tree(os.path.join(out, "skills")) == FILES)
    version = re.search(r"^project\(CubaseMCP VERSION ([0-9.]+)", open(os.path.join(ROOT, "CMakeLists.txt")).read(), re.M).group(1)
    manifests = ("plugin.json", ".claude-plugin/plugin.json", "gemini-extension.json")
    check("plugin: every manifest has this version and the same name",
          all(load(m)["version"] == version and load(m)["name"] == "cubase-mcp" for m in manifests))
    # Agent Plugins 1.0.0: closed objects
    p = load("plugin.json")
    known = {"$schema", "name", "version", "description", "author", "homepage", "repository", "license", "keywords", "extensions"}
    check("plugin: plugin.json is an Agent Plugins 1.0.0 manifest",
          p["$schema"] == "https://agent-plugins.org/schemas/1.0.0/plugin.schema.json" and set(p) <= known
          and set(p["author"]) <= {"name", "email", "url"}, p)
    url = "http://127.0.0.1:7720/mcp"
    # Codex shows a plugin's tools only up to 64 KB: it gets the server as its own entry, the plugin brings the skills
    check("plugin: no mcp.json (Codex gets the server as its own entry)", not os.path.exists(os.path.join(out, "mcp.json")))
    check("plugin: the same server for Antigravity", load("mcp_config.json") == {"mcpServers": {"cubase-mcp": {"serverUrl": url}}})
    check("plugin: the same server for Claude Code and Gemini CLI",
          load(".mcp.json") == {"mcpServers": {"cubase-mcp": {"type": "http", "url": url}}}
          and load("gemini-extension.json")["mcpServers"] == {"cubase-mcp": {"httpUrl": url}})
    for c in (".claude-plugin/marketplace.json", ".agents/plugins/marketplace.json"):
        d = load(c)
        check(f"plugin: {c} offers cubase-mcp@cubase-mcp", d["name"] == "cubase-mcp" and [x["name"] for x in d["plugins"]] == ["cubase-mcp"], d)
    with open(os.path.join(out, "README.md"), encoding="utf-8") as f:
        readme = f.read()
    check("plugin: the README names every skill and has no placeholder left",
          all(f"skills/{n}/SKILL.md" in readme for n in os.listdir(SKILLS)) and not re.search(r"@[A-Z_]+@", readme))
    claude = shutil.which("claude")
    if claude:
        env = dict(os.environ, CLAUDE_CONFIG_DIR=os.path.join(tmp, "claude"))
        r = subprocess.run([claude, "plugin", "validate", "--strict", out], capture_output=True, text=True, env=env)
        check("plugin: claude plugin validate --strict", r.returncode == 0, r.stdout[-400:] + r.stderr[-200:])
    agy = shutil.which("agy") or "/Applications/Gemini.app/Contents/Helpers/agy"
    if os.path.exists(agy):
        home = os.path.join(tmp, "agy")
        os.mkdir(home)
        r = subprocess.run([agy, "plugin", "install", out], capture_output=True, text=True, timeout=60, env={"HOME": home, "PATH": "/usr/bin:/bin"})
        check("plugin: agy plugin install takes the skills and the server",
              r.returncode == 0 and f"{len(os.listdir(SKILLS))} installed" in r.stdout and "1 installed (cubase-mcp)" in r.stdout, r.stdout + r.stderr)


def offline_bridge():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    b = subprocess.Popen([BRIDGE, "--port", str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)

    def call(method, params=None):
        b.stdin.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}) + "\n")
        b.stdin.flush()
        return json.loads(b.stdout.readline())
    try:
        r = call("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "skills_test", "version": "1"}})
        caps = r["result"]["capabilities"]
        check("bridge without Cubase: declares resources and the Skills extension", "resources" in caps and EXT in caps["extensions"], caps)
        check_skills("bridge without Cubase", call)
    finally:
        b.stdin.close()
        b.wait(timeout=10)


def tool_guide(tools):
    """cubase-tool-guide is the map: it names only tools that exist, every tool but the debug ones, and every skill"""
    # The guide covers optional tools too; sing_melody is absent on machines without Omnivocal.
    tools = set(tools) | {"sing_melody"}
    text = FILES[os.path.join("cubase-tool-guide", "SKILL.md")].decode()
    named = set(re.findall(r"`([a-z]+(?:_[a-z]+)+|undo|transport|locators|diagnostics)`", text))
    fields = {"dry_run", "undo_steps", "before_undo", "after_undo", "since_your_last_call", "raw_request"}  # debug tools: only with CUBASE_MCP_DEBUG
    check("tool guide: every tool it names exists", named - fields <= set(tools), sorted(named - fields - set(tools)))
    missing = [t for t in tools if t not in named and not t.startswith("debug_") and t != "raw_request"]
    check("tool guide: it names every tool except the debug tools", not missing, missing)
    skills = set(re.findall(r"`(cubase-[a-z-]+)`", text))
    check("tool guide: it hands over to every other skill, and only to skills that exist",
          skills == set(os.listdir(SKILLS)) - {"cubase-tool-guide"}, sorted(skills ^ (set(os.listdir(SKILLS)) - {"cubase-tool-guide"})))
    # routing rules: each description says what it is not for and which skill to use instead (DCC-MCP's "Not for ...")
    bad = []
    for n in os.listdir(SKILLS):
        d = re.search(r"^description: (.*)$", FILES[os.path.join(n, "SKILL.md")].decode(), re.M).group(1)
        rule = d[d.find("Not for "):] if "Not for " in d else ""
        targets = set(re.findall(r"cubase-[a-z-]+", rule))
        if n != "cubase-tool-guide" and (not targets or not targets <= set(os.listdir(SKILLS)) or n in targets) or len(d) > 1024:
            bad.append(n)
    check("routing: every description says what it is not for and names an existing skill instead (at most 1024 characters)", not bad, bad)
    others = [n for n in os.listdir(SKILLS) if n != "cubase-tool-guide"
              and "cubase-tool-guide" not in re.search(r"^compatibility: (.*)$", FILES[os.path.join(n, "SKILL.md")].decode(), re.M).group(1)]
    check("tool guide: every other skill names it in its compatibility", not others, others)


FILES = tree(SKILLS)
host = subprocess.Popen([TESTHOST, str(PORT)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
tmp = tempfile.mkdtemp()
try:
    for _ in range(100):
        with socket.socket() as s:
            if s.connect_ex(("127.0.0.1", PORT)) == 0:
                break
        time.sleep(0.05)
    _, r = rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "skills_test", "version": "1"}})
    caps = r["result"]["capabilities"]
    check("initialize declares resources and the Skills extension", "resources" in caps and EXT in caps.get("extensions", {}), caps)
    check_skills("2025-11-25", lambda m, p=None: rpc(m, p)[1])
    check("2025-11-25: an unknown resource -> -32002", rpc("resources/read", {"uri": "skill://x/y"})[1].get("error", {}).get("code") == -32002)
    _, r = rpc("resources/list")
    check("resources/list has every file", sorted(x["uri"] for x in r["result"]["resources"]) == sorted("skill://" + p for p in FILES))
    check("resources/templates/list is empty", rpc("resources/templates/list")[1]["result"] == {"resourceTemplates": []})

    _, r = rpc("server/discover", modern=True)
    caps = r["result"]["capabilities"]
    check(f"{V}: server/discover declares it, next to the Events extension", "resources" in caps and len(caps["extensions"]) == 2, caps)
    check_skills(V, lambda m, p=None: rpc(m, p, modern=True, name=p["uri"] if m == "resources/read" else None)[1])
    _, r = rpc("skills/list", modern=True)
    check(f"{V}: skills/list has resultType and cache hints",
          r["result"].get("resultType") == "complete" and "ttlMs" in r["result"] and "cacheScope" in r["result"], list(r["result"]))
    check(f"{V}: an unknown resource -> -32602",
          rpc("resources/read", {"uri": "skill://x/y"}, modern=True, name="skill://x/y")[1].get("error", {}).get("code") == -32602)
    st, r = rpc("resources/read", {"uri": "skill://cubase-listening/SKILL.md"}, modern=True, name="skill://other")
    check(f"{V}: Mcp-Name must name the resource", st == 400 and r["error"]["code"] == -32020, (st, r))
    tool_guide([t["name"] for t in rpc("tools/list")[1]["result"]["tools"]])
    offline_bridge()
    package(tmp)
finally:
    host.terminate()
    host.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f"\n{failures} failure(s)")
sys.exit(1 if failures else 0)
