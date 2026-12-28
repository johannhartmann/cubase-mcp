# SPDX-License-Identifier: Apache-2.0
"""Compare the public MCP wire contract with the previous release, using a local test host."""
import argparse
import json
import subprocess
from pathlib import Path
import urllib.request


def snapshot(url):
    body = {"jsonrpc": "2.0", "id": 1, "method": "tools/list", "params": {}}
    req = urllib.request.Request(url, json.dumps(body).encode(), {"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=15) as response:
        catalog = json.load(response)["result"]["tools"]

    def strip(value):
        if isinstance(value, dict):
            return {k: strip(v) for k, v in value.items() if k not in ("description", "title") or isinstance(v, dict)}
        if isinstance(value, list):
            return list(map(strip, value))
        return value

    return {t["name"]: strip({key: t[key] for key in ("inputSchema", "annotations", "outputSchema") if key in t})
            for t in catalog}


def changes(old, new):
    def compare(path, a, b):
        if not isinstance(a, dict) or not isinstance(b, dict):
            if a != b:
                yield "changed " + path
            return
        for key in sorted(a.keys() | b.keys()):
            x, y = a.get(key), b.get(key)
            if key == "properties":
                for field in sorted(x or {}):
                    if field not in (y or {}):
                        yield "removed " + path + "." + field
                    else:
                        yield from compare(path + "." + field, x[field], y[field])
            elif key == "required":
                for field in sorted(set(y or []) - set(x or [])):
                    yield "required " + path + "." + field
            elif key == "enum" and x and y:
                if any(v not in y for v in x):
                    yield "narrowed " + path + ".enum"
            elif key == "type" and x and y:
                before = set(x if isinstance(x, list) else [x])
                after = set(y if isinstance(y, list) else [y])
                if "number" in after:
                    after.add("integer")
                if not before <= after:
                    yield "narrowed " + path + ".type"
            elif key == "items":
                yield from compare(path + "[]", x, y)
            elif x != y or (key in a) != (key in b):
                yield "changed " + path + "." + key

    for name in sorted(old):
        if name not in new:
            yield "removed " + name
            continue
        yield from compare(name, old[name].get("inputSchema", {}), new[name].get("inputSchema", {}))
        for key in ("annotations", "outputSchema"):
            if old[name].get(key) != new[name].get(key):
                yield "changed " + name + "." + key


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("url")
    parser.add_argument("--record", type=Path)
    parser.add_argument("--policies", required=False)
    args = parser.parse_args()
    current = snapshot(args.url)
    # Documentation uses debug mode. Classify tools by the production catalog,
    # including debug endpoints such as raw_request without a debug_ prefix.
    if args.policies:
        policies = json.loads(subprocess.check_output([args.policies, "--policies"]))
        current = {name: schema for name, schema in current.items() if name in policies}
    if args.record:
        args.record.write_text(json.dumps(current, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    else:
        baseline = json.loads(Path("tests/contracts/v1.0.4.json").read_text(encoding="utf-8"))
        delta = list(changes(baseline, current))
        if not args.policies:
            parser.error("comparison requires the compiled --policies test binary")
        expected = json.loads(Path("tests/contracts/policies-v1.0.4.json").read_text(encoding="utf-8"))
        if set(expected) != set(baseline):
            raise ValueError("incomplete policy baseline")
        for tool, previous in expected.items():
            for field, value in previous.items():
                if policies.get(tool, {}).get(field) != value:
                    delta.append(f"changed {tool}.{field}")
        print("Public MCP tools:", len(current), "added:", sorted(current.keys() - baseline.keys()))
        for change in delta:
            print(change)
        if delta:
            raise SystemExit("Unreviewed MCP compatibility changes against v1.0.4")
