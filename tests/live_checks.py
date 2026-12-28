# SPDX-License-Identifier: Apache-2.0
"""Independent checks for the live MCP runner."""
import ast
import json
from pathlib import Path

from wav_samples import left_channel


def plan(source, only, opt_in):
    tree = ast.parse(Path(source).read_text(encoding="utf-8"))
    names = [node.args[0].value for node in ast.walk(tree) if isinstance(node, ast.Call)
             and isinstance(node.func, ast.Name) and node.func.id == "step"]
    if len(set(names)) != len(names) or not names:
        raise ValueError("invalid scenario registry")
    if only is None:
        return set(names) - opt_in
    unknown = set(only) - set(names)
    if unknown or not only:
        raise ValueError(f"unknown live scenarios: {sorted(unknown)}")
    selected = set(only) | {"import_audio"}
    if selected & {"gestures", "automation_write_switch", "send_plugin_lanes"}:
        selected.add("automation_targets")
    if "automation_targets" in selected:
        selected.add("automation_cleanup")
    return selected


def snapshot(tool):
    project = tool("project_overview")
    # Any result can carry news about the user; it is not part of the state.
    locators = {k: v for k, v in tool("locators").items() if k != "since_your_last_call"}
    return {"project": tool("cubase_status")["project"]["id"], "tracks": project["tracks"], "tempo": project["tempo"], "meter": project["time_signature"],
            "mixer": tool("get_mixer")["channels"], "locators": locators,
            "position": tool("transport", {"action": "position"})["position"],
            "markers": tool("get_markers")["markers"]}


def assistant_edit_ignored(result, status):
    # A late notification with no content delta can produce nothing_confirmed.
    # Require positive attribution, the new baseline, and zero delivered reviews.
    events = result["events"]
    return (result["state"] in {"idle", "nothing_confirmed"} and result.get("baseline_updated")
            and events["assistant_edits_ignored"] >= 1 and not events.get("events_missed")
            and status["armed"] is True and status["reviews_delivered"] == 0
            and not any(result.get(k) for k in ("passage", "analyses", "fresh_parts", "changed_parts", "removed_parts")))


def conflict(result, change_set):
    items = result["plan"]
    return result["change_set"] == change_set and bool(items) and all(x["status"] == "conflict" for x in items)


def reverted(result):
    return all(x["status"] == "conflict" for x in result["plan"])


def roundtrip(first, last, expected):
    return len(first) == len(last) == len(expected) and all(abs(x["beats"] - y) < 1 / 480 for x, y in zip(last, expected))


def manifest_ok(path):
    path = Path(path)
    rows = json.loads(path.read_text(encoding="utf-8"))["versions"]
    if [r["name"] for r in rows] != ["One", "Two", "Three"]:
        return False
    complete, stopped, pending = rows
    if len({r["file"] for r in rows}) != 3 or any(Path(r["file"]).parent != path.parent for r in rows):
        return False
    return (complete["status"] == "written and verified" and complete["verified"] is True
            and Path(complete["file"]).is_file() and Path(complete["file"]).stat().st_size > 44
            and pending["status"] == "not rendered (cancelled)" and not Path(pending["file"]).exists()
            and all(r["verified"] is False and not r.get("problems") for r in (stopped, pending))
            and stopped["status"] == "cancelled while rendering: no file" and not Path(stopped["file"]).exists()
            and not any(path.parent.glob(".writing-*")))


def tone_hz(path, frm=0.1, to=0.9):
    """Count positive crossings on channel one, including IEEE float and extensible WAV."""
    samples, rate = left_channel(path)
    a, b = int(len(samples) * frm), int(len(samples) * to)
    ups = sum(samples[i - 1] < 0 <= samples[i] for i in range(a + 1, b))
    return ups * rate / (b - a)


def isolated(active, muted):
    """-20 dBFS peak stereo fixture, RMS -23.01 dBFS. Allow float roundoff below -120 dBFS."""
    return active is not None and abs(active + 23.01) < .5 and (muted is None or muted < -120)


def input_matches(want, got, choices, tracks):
    # The audio menu adds a localized parent category to routed channel names.
    # A selected channel may be shown by its bare name. Never strip hardware port labels.
    if want == got:
        return True
    def decorated(c):
        return c and (c.startswith(got + " - ") or c.endswith(" - " + got))
    if not got or not want or not decorated(want):
        return False
    matches = [t for t in tracks if t["name"] == got]
    return (len(matches) == 1 and matches[0]["type"] in {"fx", "group"}
            and [c for c in choices if c == got or decorated(c)] == [want])
