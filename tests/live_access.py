# SPDX-License-Identifier: Apache-2.0
"""Real stdio clients against a disposable project in a clean local test account.

Run with --bridge=PATH. Never replace an existing access policy. The temporary
default is always more restrictive than an unconfigured account.
"""
import argparse
from contextlib import contextmanager, closing
import json
import os
from pathlib import Path
import secrets
import tempfile
import time

from live_checks import snapshot
from live_test import disposable, sine_wav, tool
from stdio_client import Bridge


@contextmanager
def temporary_policy(path):
    """Publish complete files atomically. Refuse concurrent changes."""
    path.parent.mkdir(parents=True, exist_ok=True)
    owned = None

    def write(**config):
        nonlocal owned
        content = json.dumps(config).encode()
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
            pending = Path(f.name)
            f.write(content)
        try:
            if owned is None:
                os.link(pending, path)  # exclusive, also refuses symlinks
            else:
                if path.is_symlink() or path.read_bytes() != owned:
                    raise RuntimeError("access policy changed outside the test")
                pending.replace(path)
            owned = content
        finally:
            pending.unlink(missing_ok=True)

    try:
        yield write
    finally:
        if owned is not None:
            if path.is_symlink() or path.read_bytes() != owned:
                raise RuntimeError("leaving externally changed access policy untouched")
            path.unlink()


class Client:
    def __init__(self, bridge, name):
        self.bridge = bridge
        self.seq = 1
        response = bridge.request(dict(jsonrpc="2.0", id=1, method="initialize", params=dict(
            protocolVersion="2025-11-25", capabilities={}, clientInfo=dict(name=name, version="1"))))
        assert response and "result" in response, response
        bridge.send(dict(jsonrpc="2.0", method="notifications/initialized"))

    def start(self, name, args, progress=False):
        self.seq += 1
        params = dict(name=name, arguments=args)
        if progress:
            params["_meta"] = {"progressToken": self.seq}
        self.bridge.send(dict(jsonrpc="2.0", id=self.seq, method="tools/call", params=params))

    def result(self, *, error=None, on_progress=None):
        deadline = time.monotonic() + 120
        while True:
            msg = self.bridge.read(deadline-time.monotonic())
            assert msg, "stdio timeout or EOF"
            if msg.get("method") == "notifications/progress" and on_progress:
                assert msg["params"]["progressToken"] == self.seq
                on_progress()
                on_progress = None
            if "id" not in msg:
                continue
            assert msg["id"] == self.seq and "result" in msg and not on_progress, msg
            r = msg["result"]
            if error:
                assert r.get("isError") and error in r["content"][0]["text"].lower(), r
                return
            assert not r.get("isError"), r.get("content")
            return r["structuredContent"]

    def call(self, name, args=None, **options):
        self.start(name, args or {})
        return self.result(**options)


def first_edit(editor, configure, project):
    """Keep automatic observation off under default pause. Test the first edit after resume."""
    track = editor.call("add_track", {"type": "midi", "name": "Coverage First Edit"})["id"]
    ask = dict(action="arm", track=track, to=13, analyses=["harmony"], settle_s=0.5, **{"from": 9})
    pitches = [40, 47, 52, 55, 60]
    try:
        editor.call("create_part", dict(track=track, name="Coverage Chord", start=9, end=10))
        editor.call("write_notes", dict(track=track, start=9, notes=[
            dict(pitch=p, start=0, length=4, velocity=80) for p in pitches]))
        editor.call("review_passage", ask, error="observer is paused")
        configure(default="observe")
        part, = editor.call("find_events", dict(tracks=[track], kind="midi"))["events"]
        editor.call("set_selection", dict(parts=[part["id"]]))
        for category, name, where in [("Editors", "Open Key Editor in Window", "project"),
                                      ("Edit", "Select All", "focused")]:
            assert editor.call("run_command", {"category": category, "name": name, "in": where})["executed"]
            time.sleep(.25)
        assert editor.call("review_passage", ask)["armed"]
        print("ACTION Press Up once in the Cubase Key Editor within two minutes.", flush=True)
        deadline = time.monotonic() + 120
        while time.monotonic() < deadline:
            review = editor.call("review_passage", dict(action="check", wait_s=4))
            if review["state"] == "ready":
                break
        assert review["state"] == "ready", review
        voicings = review["analyses"]["harmony"]["voicings"]
        assert voicings["revision"] and {v["voicing"] for v in voicings["alternatives"]} == {"close", "open"}
        parts = editor.call("get_notes", dict(track=track))["parts"]
        assert sorted(n["pitch"] for p in parts for n in p["notes"]) == [p+1 for p in pitches]
        assert editor.call("review_passage", dict(action="check"))["state"] == "idle"
        assert editor.call("review_passage", dict(action="status"))["reviews_delivered"] == 1
        print("PASS first manual edit after resume, no duplicate")
    finally:
        editor.call("review_passage", dict(action="disarm"))
        if editor.call("cubase_status")["project"]["id"] != project:
            raise RuntimeError("active project changed")
        editor.call("update_track", dict(track=track, delete=True))


def exercise(bridge, policy, track, project, manual):
    writer, reader = secrets.token_hex(24), secrets.token_hex(24)
    keys = {"coverage-editor": writer, "coverage-listener": reader}

    def configure(default="paused", paused=False, mode="full"):
        policy(default=default, paused=paused, keys=keys,
               clients={"coverage-editor": mode, "coverage-listener": "observe"})

    configure()
    def connect(key):
        return closing(Bridge(bridge, 7720, env=dict(os.environ, CUBASE_MCP_KEY=key)))

    window = {"from": 3, "to": 5}
    with connect(writer) as a, connect(reader) as b, connect("invalid") as c:
        editor = Client(a, "coverage-editor")
        listener = Client(b, "coverage-listener")
        wrong = Client(c, "coverage-editor")
        wrong.call("export_mix", window, error="paused")
        listener.call("update_track", {"track": track, "name": "blocked"}, error="observe")
        status = editor.call("cubase_status")
        assert status["project"]["id"] == project and status["access"]["mode"] == "full"
        assert not status["access"]["paused"] and status["watcher"]["paused"]
        cursor = listener.call("get_events")["cursor"]
        listener.start("wait_for_event", {"cursor": cursor, "types": ["render.finished"], "timeout_s": 30})
        mix = editor.call("export_mix", window)
        assert Path(mix["file"]).stat().st_size > 44
        seen = listener.result()
        assert any(e.get("tool") == "export_mix" for e in seen["events"]), seen
        assert editor.call("analyze_audio", {"file": mix["file"]})["level"]["peak_dbfs"] > -40
        assert editor.call("cubase_status")["watcher"]["paused"]
        print("PASS #140 keyed export, audio and concurrent event delivery with default paused")
        # A long wait must stop when its grant is revoked, even with no matching event.
        listener.start("wait_for_event", {"timeout_s": 30, "types": ["project.closed"]})
        time.sleep(.5)
        keys["coverage-listener"] = secrets.token_hex(24)
        configure()
        listener.result(error="paused")
        assert editor.call("cubase_status")["access"]["mode"] == "full"
        with connect(keys["coverage-listener"]) as replacement:
            connected = Client(replacement, "coverage-listener")
            assert connected.call("cubase_status")["access"]["mode"] == "observe"
            connected.call("get_mixer")
        print("PASS pending wait revoked and new bridge reconnected with rotated key")
        baseline = snapshot(editor.call)
        for action in (dict(paused=True), dict(mode="paused")):
            editor.start("export_mix", {"from": "0s", "to": "900s", "tracks": [track]}, progress=True)
            editor.result(error="paused", on_progress=lambda: configure(**action))
            editor.call("get_mixer", error="paused")
            configure()
            assert snapshot(editor.call) == baseline
            assert Path(editor.call("export_mix", window)["file"]).is_file()
        print("PASS global and client pause during export, stdio error, restoration and retry")
        if manual:
            first_edit(editor, configure, project)
        configure(default="observe", mode="assist")
        assert editor.call("cubase_status")["access"]["mode"] == "assist"
        editor.call("run_command", {"category": "Edit", "name": "Undo"}, error="consent")
        assert not editor.call("cubase_status")["watcher"]["paused"]
        print("PASS live policy reload and restricted command")


def check_account():
    root = Path(os.environ["LOCALAPPDATA"]) if os.name == "nt" else Path.home() / "Library/Application Support"
    path = root / "cubase-mcp/access.json"
    if path.exists() or path.is_symlink():
        raise FileExistsError("Use a clean test account. Existing access policy will not be modified.")
    if tool("cubase_status")["access"]["mode"] != "full":
        raise RuntimeError("expected an unconfigured full-access scratch account")
    return path


def run(bridge, manual=False):
    path = check_account()
    project = tool("cubase_status")["project"]["id"]
    ok, why = disposable(tool("project_overview"), [], tool("get_markers")["markers"])
    if not ok:
        raise RuntimeError(why)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        wav = str(Path(folder) / "Coverage.wav")
        sine_wav(wav, seconds=6)
        track = tool("import_audio", {"track_name": "Coverage", "files": [{"path": wav, "pos": 3}]})["track"]["id"]
        try:
            with temporary_policy(path) as policy:
                exercise(bridge, policy, track, project, manual)
        finally:
            if tool("cubase_status")["project"]["id"] != project:
                raise RuntimeError("active project changed")
            tool("update_track", {"track": track, "delete": True})
    print("PASS policy and test track removed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bridge", required=True, type=Path)
    parser.add_argument("--manual-review", action="store_true", help="wait for a real Key Editor transposition")
    args = parser.parse_args()
    run(args.bridge, args.manual_review)
