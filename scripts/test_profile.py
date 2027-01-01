#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Local test profiles. Live runs are explicit and use the MCP for Cubase clients."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
FAST = {"incremental_rollback", "locator_ramp", "stereo_import", "verified_status"}
CORE = FAST | {"change_sets", "rollback_scope", "rollback_identity", "midi", "project_summary", "events"}
AREAS = {
    "audio": {"audio events", "render_contexts", "export_delivery", "long renders"},
    "midi": {"midi_file", "export_midi", "lyrics", "tempo"},
    "mix": {"routing", "set_mixer volume", "set_mixer mute", "set_mixer pan", "sends", "automation"},
    "preset": {"presets", "sound audition", "instrument params"},
}


def changed(base):
    # Include staged, unstaged and untracked inputs, even after committing locally.
    def git(*args):
        return subprocess.check_output(["git", *args], text=True).splitlines()
    try:
        return set(git("diff", "--name-only", base, "--")) | set(git("ls-files", "--others", "--exclude-standard"))
    except subprocess.CalledProcessError:
        return {"unknown"}


def selection(profile, paths):
    """None means the complete standard suite, including both load tests."""
    if profile == "full":
        return None
    if profile == "fast":
        return FAST.copy()
    selected = CORE.copy()
    for path in paths:
        if path.startswith(("docs/", ".claude/")) or path.endswith(".md"):
            continue
        if path.startswith("companion/"):
            continue
        # Central host paths, test infrastructure and unknown changes fail open to full coverage.
        if not path.startswith(("source/", "tests/")) or path in {
                "source/project_api.cpp", "source/tools.cpp", "source/watch.cpp", "tests/live_test.py"}:
            return None
        areas = [v for k, v in AREAS.items() if k in Path(path).stem]
        if not areas:
            return None
        selected.update(*areas)
    return selected


def live_commands(profile, paths, build, companion):
    subset = selection(profile, paths)
    py = [sys.executable, "-u"]
    main = py + ["tests/live_test.py"]
    if subset is not None:
        main.append("--only=" + ",".join(sorted(subset)))
    yield "live", main
    windows = platform.system() == "Windows"
    bridge = build / ("bin/cubase-mcp-stdio.exe" if windows else "bin/Release/cubase-mcp-stdio")
    if profile == "full":
        yield "host", py + ["tests/live_host_selection.py", str(bridge)]
        yield "access", py + ["tests/live_access.py", "--bridge=" + str(bridge)]
        for name in ("audio_cleanup", "audio_comp", "organizer", "workflows", "resilience"):
            yield name, py + [f"tests/live_{name}.py"]
        yield "musical", py + ["tests/live_workflows.py", "--musical"]
        if windows:
            yield "delivery", py + ["tests/windows/live_delivery.py"]
    if subset is None:
        yield "scale", py + ["tests/live_scale.py"]
        yield "instrument", py + ["tests/live_instrument_scale.py"]
    if profile != "fast":
        yield "protocol", py + ["tests/protocol_test.py", "http://127.0.0.1:7720/mcp"]
        if not windows:
            yield "companion", [str(companion), str(bridge)]


def fingerprint(paths, metadata):
    h = hashlib.sha256(json.dumps(metadata, sort_keys=True).encode())
    for path in sorted(paths):
        # Include file identity, mode and content, never filesystem timestamps.
        h.update(json.dumps([str(path), path.stat().st_mode]).encode())
        h.update(hashlib.sha256(path.read_bytes()).digest())
    return h.hexdigest()


# Offline suites read these trees; generated documentation is a test input too.
# Build products are hashed separately, after a successful incremental build.
INPUT_TREES = ("source", "tests", "scripts", "tools/abi", "cmake", "interfaces", "packaging", "companion", ".agents")
INPUT_FILES = ("CMakeLists.txt", "README.md", "docs/tools.md", "docs/compatibility.md", "docs/sdk-integration.md",
               "docs/interface-index.md", "docs/images/logo/E4-white.svg")
SDK_SUFFIXES = {".h", ".hpp", ".hxx", ".c", ".cpp", ".cxx", ".cc", ".m", ".mm", ".inc", ".inl", ".cmake"}
ENV_NAMES = {"PATH", "HOME", "USERPROFILE", "LOCALAPPDATA", "APPDATA", "TMPDIR", "TMP", "TEMP", "LANG", "TZ",
             "CC", "CXX", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "LIBRARY_PATH",
             "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "SDKROOT", "DEVELOPER_DIR", "MACOSX_DEPLOYMENT_TARGET",
             "CI", "CLAUDE_CONFIG_DIR", "CODEX_HOME"}
ENV_PREFIXES = ("LC_", "PYTHON", "DYLD_", "LD_", "CUBASE_MCP_")


def relevant_environment(env):
    return {k: v for k, v in env.items() if k in ENV_NAMES or k.startswith(ENV_PREFIXES)}


def source_inputs(root=Path(".")):
    files = set()
    def scan_failure(error):
        raise error
    for folder in (*INPUT_TREES, "third_party"):
        for base, dirs, names in os.walk(root / folder, onerror=scan_failure):
            dirs[:] = [d for d in dirs if d not in (".git", "__pycache__", ".build")]
            for name in names:
                path = Path(base) / name
                if name == ".git" or name.endswith((".pyc", ".DS_Store")):
                    continue
                if folder == "third_party" and path.suffix not in SDK_SUFFIXES and name != "CMakeLists.txt":
                    continue
                files.add(path)
    files.update(root / name for name in INPUT_FILES)
    return files


def inputs(build, port):
    files = source_inputs()
    for folder in ("bin/Release", "generated", "VST3/Release"):
        files.update(p for p in (build / folder).rglob("*") if p.is_file())
    files.add(build / "CMakeCache.txt")
    for item in (build / "CMakeCache.txt").read_text().splitlines():
        if item.startswith(("CMAKE_C_COMPILER:FILEPATH=", "CMAKE_CXX_COMPILER:FILEPATH=",
                            "CMAKE_OBJCXX_COMPILER:FILEPATH=", "CMAKE_MAKE_PROGRAM:FILEPATH=")):
            files.add(Path(item.split("=", 1)[1]).resolve())
    versions = [subprocess.check_output(cmd, text=True).strip() for cmd in
                (["cmake", "--version"], ["cc", "--version"], ["xcrun", "--show-sdk-path"],
                 ["xcrun", "--show-sdk-build-version"], ["git", "--version"], ["bash", "--version"])]
    for name in ("cmake", "cc", "bash", "git", "python3"):
        files.add(Path(shutil.which(name)).resolve())
    # Only settings that affect tool resolution, compilation or test execution.
    # Values enter the digest, never the receipt or logs.
    env = relevant_environment(os.environ)
    return fingerprint(files, [platform.platform(), platform.machine(), sys.version, versions, env, port, "all-v2"])



def reusable(profile, stamp, key, ci):
    if not key or profile != "regression" or ci:
        return False
    try:
        return stamp.read_text().strip() == key
    except (OSError, UnicodeError):
        return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=["fast", "regression", "full"])
    parser.add_argument("--base", default="origin/main")
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--companion", type=Path)
    parser.add_argument("--port", type=int, default=7761)
    parser.add_argument("--live", action="store_true", help="also exercise an empty Cubase scratch project")
    parser.add_argument("--live-only", action="store_true", help="use built clients and the installed extension")
    parser.add_argument("--fresh", action="store_true", help="ignore previous offline results")
    parser.add_argument("--evidence", action="store_true", help="record a clean full live run for a release")
    args = parser.parse_args()
    if args.evidence and (args.profile != "full" or not (args.live or args.live_only)):
        parser.error("--evidence requires a full live run")
    if args.live and args.live_only:
        parser.error("choose either --live or --live-only")
    os.chdir(ROOT)
    build = args.build.resolve()
    build.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix=args.profile + "-", dir=build))
    print("Logs", out, flush=True)
    elapsed = {}

    def run(name, cmd):
        start = time.monotonic()
        log = out / (name + ".log")
        env = dict(os.environ, PYTHONUTF8="1")
        if args.profile == "full" and name != "offline":
            env["CUBASE_MCP_LIVE_COVERAGE"] = "1"
        with log.open("w", encoding="utf-8") as stream:
            if name in {"access", "lifecycle"} and args.evidence:
                # Surface interactive instructions while keeping the diagnostic log.
                if name == "access":
                    cmd = [*cmd, "--manual-review"]
                with subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, env=env, encoding="utf-8") as proc:
                    for line in proc.stdout:
                        stream.write(line)
                        if line.startswith("ACTION "):
                            print(line, end="", flush=True)
                    code = proc.wait()
            else:
                code = subprocess.call(cmd, stdout=stream, stderr=subprocess.STDOUT, env=env)
        elapsed[name] = round(time.monotonic() - start, 3)
        print(name, elapsed[name], "s", "FAILED" if code else "passed", flush=True)
        (out / "seconds.json").write_text(json.dumps(elapsed, indent=2))
        if code:
            print(log.read_text(encoding="utf-8", errors="replace")[-2000:], file=sys.stderr)
            raise SystemExit(code)

    if not args.live_only:
        if not (build / "CMakeCache.txt").exists():
            run("configure", ["cmake", "-S", ".", "-B", build, "-DCMAKE_BUILD_TYPE=Release"])
        run("build", ["cmake", "--build", build, "--config", "Release", "-j", "4"])
        stamp = build / ".offline-all.sha256"
        cacheable = args.profile != "fast" and not os.getenv("CI")
        def key():
            if cacheable:
                try:
                    return inputs(build, args.port)
                except (OSError, TypeError, subprocess.CalledProcessError) as error:
                    print("Cannot validate prior run, testing fresh:", error)
            return None
        before = key()
        if not args.fresh and reusable(args.profile, stamp, before, os.getenv("CI")):
            print("Reused matching local offline suite (all groups)")
        else:
            if cacheable:
                stamp.unlink(missing_ok=True)
            group = "fast" if args.profile == "fast" else "all"
            run("offline", ["scripts/ci_tests.sh", build, out / "offline", str(args.port), group])
            if before and before == key():
                tmp = out / "receipt"
                tmp.write_text(before + "\n")
                tmp.replace(stamp)
    if args.live or args.live_only:
        companion = args.companion or build / "companion/companion-live-test"
        commands = list(live_commands(args.profile, changed(args.base) if args.profile == "regression" else [],
                                      build, companion))
        if any(name == "companion" for name, _ in commands) and not companion.is_file():
            parser.error("build the companion with scripts/build_companion.sh or specify --companion")
        # Refuse stale installed code before editing the project.
        sys.path.insert(0, str(ROOT / "tests"))
        import live_test
        live_test.URL = "http://127.0.0.1:7720/mcp"
        expected = subprocess.check_output([sys.executable, "scripts/source_hash.py"], text=True).strip()
        active = live_test.tool("diagnostics", client="cubase-mcp profile", args={})["source_hash"]
        if active != expected:
            parser.error(f"installed MCP build {active} differs from source {expected}")
        if args.profile == "full":
            import live_evidence
            from live_access import check_account
            check_account()
            advertised = live_evidence.catalog()
        if args.evidence:
            host = live_test.tool("cubase_status")["cubase"]
            revision, expected = live_evidence.identity()
            if active != expected or live_evidence.git("status", "--porcelain", "--untracked-files=no"):
                parser.error("release evidence requires a clean committed build")
        for name, cmd in commands:
            run(name, cmd)
            if name == "live":
                lines = (out / "live.log").read_text(encoding="utf-8").splitlines()
                for line in lines:
                    if line.startswith(("TOTALS ", "OPTIONAL GAPS ")):
                        print(line)
                phases = [json.loads(line[7:]) for line in lines if line.startswith("TIMING ")]
                (out / "timings.json").write_text(json.dumps(phases, indent=2))
                for phase in sorted(phases, key=lambda x: -x["seconds"])[:8]:
                    print("slowest", phase["phase"], phase["seconds"], "s")

        if args.evidence:
            input("ACTION Close the previous scratch project. Create one new unsaved project under "
                  "cubase-mcp-scratch and press Enter when it is open. ")
            run("lifecycle", [sys.executable, "-u", "tests/live_lifecycle.py"])
            run("existing", [sys.executable, "-u", "tests/live_resilience.py", "--existing"])
        if args.profile == "full":
            if advertised != live_evidence.catalog():
                raise ValueError("tool catalog changed during the live run")
            tools = live_evidence.coverage(out, elapsed, advertised)
            (out / "coverage.json").write_text(json.dumps(tools, indent=2), encoding="utf-8")
        if args.evidence:
            if live_evidence.git("rev-parse", "HEAD") != revision:
                parser.error("checkout changed during the live run")
            live_evidence.record(out, host, active, elapsed, tools)


if __name__ == "__main__":
    main()
